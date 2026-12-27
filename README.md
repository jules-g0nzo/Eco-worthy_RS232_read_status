# Eco-worthy_RS232_read_status
A utility to read the battery status of the Eco-worthy LFP48100002 48V 100AH server rack battery, over the RS232 port. This runs on Linux.

Generated using Claude AI. Also documented by Claude.

Build using:
gcc -Wall -O2 -o read_batts2 read_batts2.c

Run as:
./read_batts2 [path to com port]    eg. /dev/ttyUSB0


# Eco-Worthy battery RS232 protocol

Notes and Linux C programs for reading Eco-Worthy 48 V 100 Ah batteries (label ECO-LFP4810002, JBD UP16S BMS) over RS232. Written 27 December 2026.

The batteries speak JBD's "UP" protocol: binary request and reply at 9600 baud, laid out much like Modbus RTU but with JBD's own read function, 0x78. One request, for the block starting at register 0x1000, returns all of a battery's live readings, including every cell voltage. With the RS232 cable on battery 1, the same request sent to address 2 returns battery 2's readings.

The BMS (battery management system) in battery 1 is a JBD UP16S019, firmware 12.4.9. Each field below is marked by how well it is known:

- **Confirmed:** seen on these two batteries on 26 December 2026, and consistent with other readings or a second protocol.
- **Notes:** taken from public reverse-engineering notes. The value looked plausible here, but its meaning has not been checked.

## Contents

- [Serial connection](#serial-connection)
- [Message format](#message-format)
- [Registers](#registers)
- [Reading multiple batteries](#reading-multiple-batteries)
- [Fault and alarm bits](#fault-and-alarm-bits)
- [The batteries and the Pi](#the-batteries-and-the-pi)
- [Programs](#programs)
- [Not yet confirmed](#not-yet-confirmed)
- [Other protocols on the port](#other-protocols-on-the-port)
- [Sources](#sources)

## Serial connection

The port runs at 9600 baud, 8 data bits, no parity, 1 stop bit, with no flow control. On the Pi it is `/dev/ttyUSB0`. The battery stayed silent until it was sent a request.

| Pin on the battery's RS232 jack | Signal | Connects to |
| --- | --- | --- |
| 3 | TX (battery sends) | RX on the adapter |
| 4 | RX (battery receives) | TX on the adapter |
| 5 | GND | GND on the adapter |
| 6 | 14 V on newer manuals | Leave unconnected |

The pin numbers come from published copies of the Eco-Worthy manual, so check them against the printed one before wiring. Use a true RS232 adapter, not a 3.3 V TTL one.

## Message format

Requests and replies share one layout. All numbers are high byte first, except the CRC, which is low byte first.

| Byte | Size | Field | Meaning |
| --- | --- | --- | --- |
| 0 | 1 | Address | Battery number, 1 to 15 |
| 1 | 1 | Function | 0x78 to read |
| 2 | 2 | Start register | For example 0x1000 |
| 4 | 2 | End register | An address, not a count: for example 0x10A0 |
| 6 | 2 | Data length | 0 in a request, number of data bytes in a reply |
| 8 | N | Data | Replies only |
| 8 + N | 2 | CRC | CRC-16/MODBUS over every byte before it |

To read battery 1's status, send these 10 bytes:

```
01 78 10 00 10 A0 00 00 7F B2
```

The reply starts with the header below, followed by 158 data bytes (0x9E) and the CRC:

```
01 78 10 00 10 A0 00 9E
```

Accept a reply only if the address, function and both registers match the request, the length is above zero and the CRC is right. Allow 2 seconds for a reply, then retry. The slowest one measured took 0.8 seconds.

The CRC starts at 0xFFFF and uses the reflected polynomial 0xA001:

```c
uint16_t crc16(const uint8_t *p, size_t n)
{
    uint16_t crc = 0xFFFF;

    while (n--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++)
            crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    return crc;     /* send the low byte first */
}
```

> [!WARNING]
> Function 0x79 writes settings. It has never been sent to these batteries, and a wrong write could change their protection limits.

## Registers

Three blocks were read successfully and decoded. The programs `ecobatt` and `read_batts2` use only the first.

| Block | Contents | Request for battery 1 | Data bytes |
| --- | --- | --- | --- |
| 0x1000 to 0x10A0 | Live status | `01 78 10 00 10 A0 00 00 7F B2` | 158 |
| 0x1C00 to 0x1CA0 | Serial numbers and dates | `01 78 1C 00 1C A0 00 00 7C 2E` | 136 |
| 0x2810 to 0x283C | BMS model and firmware | `01 78 28 10 28 3C 00 00 77 87` | 44 |

### Live status, 0x1000

Offsets count from the first data byte, which is byte 8 of the reply. Fields are 2 bytes unless the table says otherwise. The example is battery 1 at 23:23 on 26 December 2026.

| Offset | Field | Conversion | Example | Basis |
| --- | --- | --- | --- | --- |
| 0 | Pack voltage | raw / 100 V | 5239 = 52.39 V | Confirmed |
| 2 | Second pack voltage | raw / 100 V | 0 on battery 1, 52.38 V on battery 2 | Confirmed |
| 4 | Current, 4 bytes | (raw - 300000) / 100 A | 299777 = -2.23 A | Confirmed discharging (negative) |
| 8 | State of charge | raw / 100 % | 5447 = 54.47% | Confirmed |
| 10 | Remaining capacity | raw / 100 Ah | 5393 = 53.93 Ah | Confirmed |
| 12 | Full capacity | raw / 100 Ah | 9900 = 99.00 Ah | Confirmed |
| 14 | Rated capacity | raw / 100 Ah | 10000 = 100 Ah | Confirmed |
| 16 | MOSFET temperature | (raw - 500) / 10 Â°C | 646 = 14.6 Â°C | Notes |
| 18 | Ambient temperature | (raw - 500) / 10 Â°C | 655 = 15.5 Â°C | Notes |
| 20 | State | 0 idle, 1 charging, 2 discharging | 2 | Confirmed for 2 only |
| 22 | State of health | % | 99 | Notes |
| 24 | Protection bits, 4 bytes | See [Fault and alarm bits](#fault-and-alarm-bits) | 0 | Notes |
| 28 | Alarm bits, 4 bytes | See [Fault and alarm bits](#fault-and-alarm-bits) | 0 | Notes |
| 32 | Switches | Bit 0 discharge on, bit 1 charge on | 3 = both on | Confirmed for both on |
| 34 | External state | Bits, not decoded | 4 | Notes |
| 36 | Charge cycles | Count | 208 | Confirmed |
| 38, 40 | Highest cell: number, voltage | mV | Cell 16, 3276 mV | Confirmed |
| 42, 44 | Lowest cell: number, voltage | mV | Cell 2, 3274 mV | Confirmed |
| 46 | Average cell voltage | mV | 3274 | Confirmed |
| 48, 50 | Warmest sensor: number, temperature | (raw - 500) / 10 Â°C | Sensor 3, 14.5 Â°C | Confirmed |
| 52, 54 | Coldest sensor: number, temperature | (raw - 500) / 10 Â°C | Sensor 2, 14.2 Â°C | Confirmed |
| 56 | Average cell temperature | (raw - 500) / 10 Â°C | 643 = 14.3 Â°C | Confirmed |
| 58, 60 | Charge voltage and current limits | raw / 10 V, raw / 10 A | 58.4 V, 200 A | Notes |
| 62, 64 | Discharge voltage and current limits | raw / 10 V, raw / 10 A | 44.8 V, 200 A | Notes |
| 66 | Number of cells | Count | 16 | Confirmed |
| 68 to 98 | Cell voltages 1 to 16 | mV, 2 bytes each | 3275, 3274, ... | Confirmed |
| 100 | Number of cell temperature sensors | Count | 4 | Confirmed |
| 102 to 108 | Cell temperatures 1 to 4 | (raw - 500) / 10 Â°C | 14.4, 14.2, 14.5, 14.3 Â°C | Confirmed |
| 110 | Unknown | Always 0 so far | 0 | Notes |
| 112 | Cells being balanced | Bit 0 is cell 1 | 0 | Notes |
| 114 | Firmware | High byte major, low byte minor | 0x0C04 = 12.4 | Confirmed on battery 1 |
| 116 | Pack serial, 30 bytes | Text, padded with zeros | JBD48100000 | Confirmed |
| 146 | Batteries seen | Count | 2 | Confirmed |
| 148 | Batteries online | Bit 0 is battery 1, bit 1 is battery 2 | 3 = both | Confirmed for two |
| 150 to 156 | Fixed value 0x5AA6, then protocol settings | Not decoded | 0x5AA6, 0, 0, 0 | Notes |

Offsets from 100 onwards assume 16 cells and 4 sensors. Code should work them out from the two counts, because everything after the cell list moves if they change.

The pack serial reads JBD48100000 on both batteries, so it cannot tell them apart.

### Serial numbers and dates, 0x1C00

| Offset | Field | Battery 1 | Basis |
| --- | --- | --- | --- |
| 4 | Balancing starts at, mV | 3400 | Notes |
| 6 | Balancing difference, mV | 30 | Notes |
| 16 | BMS serial, 30 bytes of text | UP16S019xxxxxxxxxxxxxxxxxx | Confirmed |
| 46, 48, 50 | BMS year, month, day | 2025, 4, 26 | Notes |
| 52 | Pack serial, 30 bytes of text | JBD48100000 | Confirmed |
| 82, 84, 86 | Pack year, month, day | 2025, 3, 18 | Notes |
| 88 | Manufacturer code, 30 bytes of text | ECO-LFP48100-3U-xxxxxx | Confirmed |

### BMS model and firmware, 0x2810

| Offset | Field | Battery 1 | Basis |
| --- | --- | --- | --- |
| 0 | Model ID | 40 | Notes |
| 2 | Hardware revision | 2 | Notes |
| 4, 6, 8 | Firmware major, minor, patch | 12, 4, 9 | Confirmed (12.4 also appears in the status block) |
| 12 | BMS model, 16 bytes of text | UP16S019.16S100A | Confirmed |
| 28 | Project code, 16 bytes of text | XMDZ04 | Notes |

## Reading multiple batteries

Connect RS232 to battery 1 only, then change the address byte to choose a battery. In a 3-minute test, both batteries answered all 36 requests each.

```mermaid
flowchart LR
    pi["Raspberry Pi<br>/dev/ttyUSB0"]
    b1["Battery 1, address 1<br>only DIP switch 1 on"]
    b2["Battery 2, address 2<br>only DIP switch 2 on"]
    pi ---|"RS232, 9600 baud"| b1
    b1 ---|"RS485 link"| b2
```

### Set the addresses

The address comes from DIP switches 1 to 4, read as a binary number with switch 1 as the lowest bit. Restart the batteries after changing them: here, correcting the switches and restarting is what made both readable.

| Battery | Switches on | Status request | Tested |
| --- | --- | --- | --- |
| 1, holds the RS232 cable | 1 | `01 78 10 00 10 A0 00 00 7F B2` | Yes |
| 2 | 2 | `02 78 10 00 10 A0 00 00 3F A7` | Yes |
| 3 | 1 and 2 | `03 78 10 00 10 A0 00 00 FE 6B` | No |
| 4 | 3 | `04 78 10 00 10 A0 00 00 BF 8D` | No |

The notes on the manual say the link cable runs between the RS485-2 ports, and that addresses go up to 15.

### Read them in this order

1. Read the status block at address 1.
2. Take the online value at offset 148. If bit 0 is not set, stop: the connected battery is not battery 1, so its DIP switches need checking.
3. For each other bit that is set, send the status request with that battery's address. Bit 1 means address 2, bit 2 means address 3, and so on.
4. Treat a battery whose bit is not set as absent. Do not request it.

With both batteries working, battery 1 reports 2 seen and an online value of 3. Battery 2's own reply shows 1 and 2.

### Why a reply is not proof of a second battery

A battery that is not set as battery 1 answers status requests for every address from 0 to 15 with its own data. This happened here while the DIP switches were wrong: address 2 replied correctly, but with the connected battery's readings. Its online value was 2, so the check in step 2 catches this. With the switches right, address 3 is silent, but address 0 still returns battery 1's data.

### How battery 2's reply differs

- **Shorter:** it has 150 data bytes, not 158. It ends after the online value.
- **Whole-percent charge:** it reports 46.00% when 46.42 of 99.00 Ah is 46.9%. Divide remaining by full capacity for a finer figure.
- **Slower to update:** its values change about every 10 seconds, so faster polling gains little.
- **Short firmware field:** offset 114 reads 0x0004, without the major version.
- **No identity:** requests to address 2 for blocks 0x1C00, 0x2000 and 0x2810 return battery 1's details. Battery 2's BMS serial and model cannot be read this way.

The current limits at offsets 60 and 64 read 200 A on battery 1 and 100 A on battery 2. Battery 1 read 100 A when it saw only itself, so it appears to report the total for all batteries.

## Fault and alarm bits

Both fields read 0 on these batteries, so every meaning here comes from the public notes. An alarm is an early warning; a protection means the BMS has acted. The two fields number their bits differently.

| Condition | Protection bit (offset 24) | Alarm bit (offset 28) |
| --- | --- | --- |
| Cell voltage high | 0 | 0 |
| Cell voltage low | 1 | 1 |
| Pack voltage high | 2 | 2 |
| Pack voltage low | 3 | 3 |
| Charge current high | 4 (slow), 5 (fast) | 4 |
| Discharge current high | 6 (slow), 7 (fast) | 5 |
| Too hot to charge | 8 | 6 |
| Too cold to charge | 9 | 7 |
| Too hot to discharge | 10 | 8 |
| Too cold to discharge | 11 | 9 |
| MOSFET hot | 12 | 10 |
| Ambient hot | 13 | 11 |
| Ambient cold | 14 | 12 |
| Cell voltages too far apart | 15 | 13 |
| Temperatures too far apart | 16 | 14 |
| Charge too low | 17 | 15 |
| Short circuit | 18 | None |
| Fully charged | 25 | 18 |

Protection bits 19 to 24, 26 and 27 cover hardware faults such as a failed sensor or MOSFET. The two sources disagree on bit 23, so treat any of these as a general fault.

## The batteries and the Pi

| Item | Battery 1 | Battery 2 |
| --- | --- | --- |
| Address | 1 | 2 |
| BMS | JBD UP16S019.16S100A, firmware 12.4.9 | Not readable through battery 1 |
| BMS serial | UP16S019xxxxxxxxxxxxxxxxxx | Not readable through battery 1 |
| Manufacturer code | ECO-LFP48100-3U-xxxxxx | Not readable through battery 1 |
| Cycles, 26 December 2026 | 208 | 222 |
| Full capacity | 99.00 Ah | 99.00 Ah |

- **Part number:** the label reads ECO-LFP4810002, which Eco-Worthy's V3 and Cubix 100 manuals both use. The part number does not identify the BMS version, but the battery reports it.
- **Adapter:** a Magic Control MCT-232 USB adapter (USB ID 0711:0230) on a 64-bit Raspberry Pi running Debian 13.
- **Telling the batteries apart:** use the cycle count, because the pack serial is the same on both.

## Programs

All three only read. Build them with GCC:

```sh
gcc -Wall -O2 -o read_batts2 read_batts2.c
gcc -Wall -O2 -o ecobatt ecobatt.c
gcc -Wall -O2 -o bms_probe bms_probe.c
```

| Program | Purpose | Run it with | Tested on the Pi |
| --- | --- | --- | --- |
| `read_batts2.c` | One table of all batteries, written to `ttyDump2.dat` | `./read_batts2 /dev/ttyUSB0` | Yes |
| `ecobatt.c` | Readable report, with optional repeat and CSV log | `./ecobatt -i 30 -o log.csv` | Yes |
| `bms_probe.c` | Identifies the BMS on one battery | `./bms_probe -v /dev/ttyUSB0` | No, recorded replies only |

Reading both batteries takes about half a second. Two of about 50 `read_batts2` runs took 10 seconds. In the one that was traced, the delay was the Pi's SD card saving the file, not the batteries. Running it from `/tmp` showed no delay in 14 runs.

Only one program can use the port at a time.

### How ttyDump2.dat is filled

The file always has at least four rows, and shows Absent for any battery that battery 1 does not report.

| Column | Source in the status block | Unit |
| --- | --- | --- |
| Volt | Offset 0, times 10 | mV, in steps of 10 |
| Curr | Offset 4, minus 300000, times 10 | mA, in steps of 10 |
| Tempr | Ambient temperature, offset 18 | Thousandths of a Â°C |
| Tlow, Thigh | Lowest and highest cell temperature | Thousandths of a Â°C |
| Vlow, Vhigh | Lowest and highest cell voltage | mV |
| Base.St | State, offset 20 | Idle, Charge or Dischg |
| Volt.St | Pack voltage bits | Normal, Low or High |
| Curr.St | Overcurrent and short circuit bits | Normal or High |
| Temp.St | MOSFET and ambient temperature bits | Normal, Low or High |
| Coulomb | State of charge, offset 8 | Whole % |
| Time | The Pi's clock when the battery was read | Local time |
| B.V.St | Cell voltage bits | Normal, Low or High |
| B.T.St | Cell temperature bits | Normal, Low or High |

## Not yet confirmed

- Charging: positive current and state 1 have not been seen on these batteries.
- Faults and alarms: no bit has been seen set.
- Three or more batteries: only two were available.
- A battery dropping out: how quickly battery 1 clears its online bit is not known.

## Other protocols on the port

| Protocol | Result at 9600 baud |
| --- | --- |
| Older JBD, `DD A5 03 00 FF FD 77` | Replies with matching pack readings, but no way to choose a battery was tested |
| JBD function 0x45 | Replies only at the connected battery's own address (0 to 4 tried) |
| Standard Modbus RTU and ASCII, functions 03 and 04 | No reply (register 0, addresses 0 and 1 only) |
| Pylontech ASCII | No reply |

## Sources

- Replies recorded from both batteries on 26 December 2026
- [Protocol notes for Eco-Worthy batteries](https://gist.github.com/dmitrych5/e2fa4ef16b0b483808e4f4089846d0d0), by dmitrych5
- [jbd-up](https://github.com/rafe-walker/jbd-up), a Python reader with its own protocol notes and recorded replies
- [esphome-ecoworthy-bms](https://github.com/RAR/esphome-ecoworthy-bms), a second set of fault and alarm bits
- [Eco-Worthy Cubix 100 manual](https://cdn.shopify.com/s/files/1/0253/9752/6580/files/Cubix_100_Manual25.10.31-Online.pdf?v=1770963008), for the RS232 pins



