/*
 * read_batts2 - read all Eco-Worthy batteries (JBD UP16S BMS) over RS232 and
 *               write one table to ttyDump2.dat in the current directory.
 *
 * Build:  gcc -Wall -Wextra -O2 -o read_batts2 read_batts2.c
 * Run:    ./read_batts2 /dev/ttyUSB0
 *
 * The cable goes to battery 1 (only DIP switch 1 on), which passes on the
 * readings of the others. Read-only: the only request sent is function 0x78,
 * "read pack status". Port settings are 9600 baud, 8N1.
 *
 * Units: Volt, Vlow, Vhigh in mV; Curr in mA, negative when discharging;
 * temperatures in thousandths of a degree C. Tempr is the BMS board's own
 * sensor, Tlow/Thigh are the coldest/warmest cell sensors.
 * Volt.St is the whole pack, B.V.St the cells; Temp.St is the BMS board,
 * B.T.St the cells. They read Normal, Low or High.
 *
 * Exit status: 0 file written, 1 file written but a battery that should have
 * answered did not, 2 error (the old file is left as it was).
 */
#define _DEFAULT_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define OUT_FILE  "ttyDump2.dat"
#define TMP_FILE  OUT_FILE ".tmp"
#define MIN_ROWS  4             /* always list at least this many batteries */
#define MAX_PACKS 15
#define REG_START 0x1000
#define REG_END   0x10A0
#define HEADER    8             /* addr, func, start(2), end(2), length(2) */
#define MAX_DATA  512
#define REPLY_MS  2000
#define TRIES     3

/* Protection bits (level 2) and alarm bits (level 1), from public notes */
#define P_CELL_HIGH  (1ul << 0)
#define P_CELL_LOW   (1ul << 1)
#define P_PACK_HIGH  (1ul << 2)
#define P_PACK_LOW   (1ul << 3)
#define P_CURRENT    (0xFul << 4 | 1ul << 18)   /* overcurrent, short */
#define P_CELL_HOT   (1ul << 8 | 1ul << 10)
#define P_CELL_COLD  (1ul << 9 | 1ul << 11)
#define P_BOARD_HOT  (1ul << 12 | 1ul << 13)
#define P_BOARD_COLD (1ul << 14)
#define P_FULL       (1ul << 25)                /* fully charged: no fault */
#define P_SHOWN      (0x7FFFul | 1ul << 18 | P_FULL)

#define A_CELL_HIGH  (1ul << 0)
#define A_CELL_LOW   (1ul << 1)
#define A_PACK_HIGH  (1ul << 2)
#define A_PACK_LOW   (1ul << 3)
#define A_CURRENT    (3ul << 4)
#define A_CELL_HOT   (1ul << 6 | 1ul << 8)
#define A_CELL_COLD  (1ul << 7 | 1ul << 9)
#define A_BOARD_HOT  (1ul << 10 | 1ul << 11)
#define A_BOARD_COLD (1ul << 12)
#define A_FULL       (1ul << 18)
#define A_SHOWN      (0x1FFFul | A_FULL)

static unsigned u16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }

static unsigned long u32(const uint8_t *p)
{
    return (unsigned long)u16(p) << 16 | u16(p + 2);
}

/* Raw value is tenths of a degree plus 500. */
static long millideg(const uint8_t *p) { return ((long)u16(p) - 500) * 100; }

static uint16_t crc16(const uint8_t *p, size_t n)
{
    uint16_t crc = 0xFFFF;

    while (n--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++)
            crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    return crc;
}

static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static int port_open(const char *path)
{
    struct termios t;
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);

    if (fd < 0)
        return -1;
    if (ioctl(fd, TIOCEXCL) < 0 || tcgetattr(fd, &t) < 0)
        return -1;
    cfmakeraw(&t);                              /* 8 data bits, no parity */
    t.c_cflag &= ~(CSTOPB | CRTSCTS);
    t.c_cflag |= CLOCAL | CREAD;
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    cfsetispeed(&t, B9600);
    cfsetospeed(&t, B9600);
    return tcsetattr(fd, TCSAFLUSH, &t) < 0 ? -1 : fd;
}

/* Find a valid reply from addr in buf. Returns its data length, 0 if none. */
static size_t find_reply(const uint8_t *buf, size_t n, unsigned addr,
                         const uint8_t **data)
{
    for (size_t i = 0; i + HEADER + 2 <= n; i++) {
        const uint8_t *f = buf + i;
        size_t len = u16(f + 6);

        if (f[0] != addr || f[1] != 0x78 || u16(f + 2) != REG_START ||
            u16(f + 4) != REG_END || len == 0 || len > MAX_DATA ||
            i + HEADER + len + 2 > n)
            continue;
        if (crc16(f, HEADER + len) !=
            (f[HEADER + len] | f[HEADER + len + 1] << 8))
            continue;
        *data = f + HEADER;
        return len;
    }
    return 0;
}

/* Check that the cell and temperature lists fit in the reply. Returns the
 * offset just after them, 0 if the reply makes no sense. */
static size_t lists_end(const uint8_t *d, size_t len)
{
    size_t cells, temps, at;

    if (len < 70)
        return 0;
    cells = u16(d + 66);
    at = 68 + 2 * cells;
    if (cells == 0 || cells > 32 || at + 2 > len)
        return 0;
    temps = u16(d + at);
    at += 2 + 2 * temps;
    return temps == 0 || temps > 8 || at > len ? 0 : at;
}

/* Read one battery. Returns data length, 0 if no usable reply, -1 if the
 * port failed. */
static int read_battery(int fd, unsigned addr, uint8_t out[MAX_DATA])
{
    uint8_t req[10] = { (uint8_t)addr, 0x78, REG_START >> 8, REG_START & 0xFF,
                        REG_END >> 8, REG_END & 0xFF, 0, 0 };
    uint16_t crc = crc16(req, HEADER);

    req[8] = (uint8_t)crc;
    req[9] = (uint8_t)(crc >> 8);

    for (int attempt = 0; attempt < TRIES; attempt++) {
        uint8_t buf[1024];
        size_t n = 0;
        long deadline;

        tcflush(fd, TCIOFLUSH);
        if (write(fd, req, sizeof req) != (ssize_t)sizeof req)
            return -1;

        deadline = now_ms() + REPLY_MS;
        while (n < sizeof buf) {
            struct pollfd pfd = { fd, POLLIN, 0 };
            long left = deadline - now_ms();
            const uint8_t *data;
            size_t len;
            ssize_t r;

            if (left <= 0)
                break;
            r = poll(&pfd, 1, (int)left);
            if (r < 0)
                return -1;
            if (r == 0)
                break;
            r = read(fd, buf + n, sizeof buf - n);
            if (r < 0 && errno == EAGAIN)
                continue;
            if (r == 0)
                errno = EIO;                    /* adapter unplugged */
            if (r <= 0)
                return -1;
            n += (size_t)r;

            len = find_reply(buf, n, addr, &data);
            if (len) {
                if (!lists_end(data, len))
                    break;
                memcpy(out, data, len);
                return (int)len;
            }
        }
    }
    return 0;
}

static const char *level(int low, int high)
{
    return high ? "High" : low ? "Low" : "Normal";
}

static void write_absent(FILE *f, unsigned addr)
{
    fprintf(f, "%-5u %-6s %-6s %-6s %-6s %-6s %-6s %-6s %-8s %-8s %-8s %-8s "
            "%-8s %-20s %-8s %s\n", addr, "-", "-", "-", "-", "-", "-", "-",
            "Absent", "-", "-", "-", "-", "-", "-", "-");
}

static void write_battery(FILE *f, unsigned addr, const uint8_t *d)
{
    static const char *const base[] = { "Idle", "Charge", "Dischg" };
    unsigned cells = u16(d + 66), state = u16(d + 20);
    const uint8_t *t = d + 68 + 2 * cells;      /* sensor count, then list */
    unsigned vlow = 0xFFFF, vhigh = 0;
    long tlow, thigh;
    unsigned long prot = u32(d + 24), alarm = u32(d + 28);
    char coulomb[8], when[24];
    time_t now = time(NULL);

    for (unsigned i = 0; i < cells; i++) {
        unsigned mv = u16(d + 68 + 2 * i);

        if (mv < vlow)
            vlow = mv;
        if (mv > vhigh)
            vhigh = mv;
    }
    tlow = thigh = millideg(t + 2);
    for (unsigned i = 1; i < u16(t); i++) {
        long c = millideg(t + 2 + 2 * i);

        if (c < tlow)
            tlow = c;
        if (c > thigh)
            thigh = c;
    }
    snprintf(coulomb, sizeof coulomb, "%u%%", u16(d + 8) / 100);
    strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", localtime(&now));

    fprintf(f, "%-5u %-6u %-6ld %-6ld %-6ld %-6ld %-6u %-6u "
            "%-8s %-8s %-8s %-8s %-8s %-20s %-8s %s\n",
            addr, u16(d) * 10, ((long)u32(d + 4) - 300000L) * 10,
            millideg(d + 18), tlow, thigh, vlow, vhigh,
            state < 3 ? base[state] : "-",
            level((prot & P_PACK_LOW) || (alarm & A_PACK_LOW),
                  (prot & P_PACK_HIGH) || (alarm & A_PACK_HIGH)),
            level(0, (prot & P_CURRENT) || (alarm & A_CURRENT)),
            level((prot & P_BOARD_COLD) || (alarm & A_BOARD_COLD),
                  (prot & P_BOARD_HOT) || (alarm & A_BOARD_HOT)),
            coulomb, when,
            level((prot & P_CELL_LOW) || (alarm & A_CELL_LOW),
                  (prot & P_CELL_HIGH) || (alarm & A_CELL_HIGH)),
            level((prot & P_CELL_COLD) || (alarm & A_CELL_COLD),
                  (prot & P_CELL_HOT) || (alarm & A_CELL_HOT)));

    if ((prot & ~P_SHOWN) || (alarm & ~A_SHOWN))
        fprintf(stderr, "Battery %u: fault with no column in the table "
                "(protection 0x%08lX, alarm 0x%08lX)\n", addr, prot, alarm);
}

int main(int argc, char **argv)
{
    uint8_t data[MAX_DATA];
    unsigned mask = 0, rows = MIN_ROWS;
    int fd, len, missing = 0;
    size_t end;
    FILE *f;

    if (argc != 2) {
        fprintf(stderr, "Usage: %s <serial port>, for example %s "
                "/dev/ttyUSB0\n", argv[0], argv[0]);
        return 2;
    }
    fd = port_open(argv[1]);
    if (fd < 0) {
        perror(argv[1]);
        return 2;
    }

    /* The connected battery reports which addresses are online, bit 0 being
     * battery 1. Only those may be asked: a battery that is not the master
     * answers for every address with a copy of its own data. */
    len = read_battery(fd, 1, data);
    if (len < 0)
        goto port_error;
    if (len == 0) {
        fprintf(stderr, "No reply from the connected battery\n");
        missing = 1;
    } else {
        end = lists_end(data, (size_t)len);
        if (end + 40 <= (size_t)len)
            mask = u16(data + end + 38) & ((1u << MAX_PACKS) - 1);
        if (mask == 0)
            mask = 1;           /* not reported: trust only the one we have */
        if (!(mask & 1)) {
            fprintf(stderr, "The connected battery is not set as battery 1: "
                    "check the DIP switches\n");
            missing = 1;
        }
    }
    for (unsigned addr = MIN_ROWS + 1; addr <= MAX_PACKS; addr++)
        if (mask & 1u << (addr - 1))
            rows = addr;

    /* Write a temporary file and rename it, so that a program reading
     * ttyDump2.dat never sees half a table. */
    f = fopen(TMP_FILE, "w");
    if (!f) {
        perror(TMP_FILE);
        return 2;
    }
    fprintf(f, "Power Volt   Curr   Tempr  Tlow   Thigh  Vlow   Vhigh  "
            "Base.St  Volt.St  Curr.St  Temp.St  Coulomb  "
            "Time                 B.V.St   B.T.St\n");
    for (unsigned addr = 1; addr <= rows; addr++) {
        if (!(mask & 1u << (addr - 1))) {
            write_absent(f, addr);
            continue;
        }
        if (addr > 1) {         /* battery 1 has just been read */
            len = read_battery(fd, addr, data);
            if (len < 0) {
                fclose(f);
                remove(TMP_FILE);
                goto port_error;
            }
        }
        if (len == 0) {
            fprintf(stderr, "Battery %u is online but did not reply\n", addr);
            write_absent(f, addr);
            missing = 1;
        } else {
            write_battery(f, addr, data);
        }
    }
    close(fd);

    if (ferror(f) | fclose(f) || rename(TMP_FILE, OUT_FILE) != 0) {
        perror(OUT_FILE);
        remove(TMP_FILE);
        return 2;
    }
    return missing;

port_error:
    perror(argv[1]);
    close(fd);
    return 2;
}
