# XMODEM Utilities for Z80-MBC2-V (CP/M 2.2 & CP/M 3.0)

Based on [xmodem80](https://github.com) by Mats Engstrom (SmallRoomLabs, MIT License), adapted and extended for the **Z80-MBC2-V** virtual I/O subsystem (IOS) and W5500 Ethernet controller.

## Features

- **XMODEM-1K (1024-byte `STX` packets + CRC-16 CCITT)** and **legacy XMODEM (128-byte `SOH` packets + Checksum/CRC-16)** supported automatically.
- **Automatic Telnet RAW mode (`TFLAG_RAW_MODE`):** Both `XR` and `XS` automatically enable raw binary pass-through (`opcode 0x44`) on the active Telnet socket at startup and restore normal line/IAC handling on exit.
- **Fast Z80 loops (`djnz`) and table-driven CRC-16** tuned for 5/10 MHz Z80 operation.

## Usage

### `XR.COM` — Receive file on CP/M
```text
XR <filename> [-T]
```
### `XS.COM` — Send file on CP/M
```text
XS <filename>
```

