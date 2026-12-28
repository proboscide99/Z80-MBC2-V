# NETUTILS — TCP/IP & Internet Utilities for Z80-MBC2-V (CP/M)

A standalone suite of native CP/M networking tools written in K&R C for **HI-TECH C v3.09**, built on top of the Z80-MBC2-V IOS Network Extension.  

The compiler is on CP/M 3.0 drive C: as part of the standard sd-card content.

## Architecture

Following a **FujiNet-inspired offload model**, the Z80 CPU delegates socket management, DNS resolution, and TCP/IP framing to the IOS via standard Z80 I/O opcodes (`0x4E`–`0x51`, `0xCB`–`0xCC`), leaving almost all TPA memory free for CP/M applications.

- **`NET.H` / `NET.C` (`NET.OBJ`):** Reusable BSD-like socket library (`net_open`, `net_status`, `net_read`, `net_write`, `net_close`) supporting `"host:port"` strings with automatic DNS lookup (Socket 7 UDP) and TCP streaming (Socket 6).

## Included Utilities

| Command | Description | Usage Example |
| :--- | :--- | :--- |
| **`NTCP.COM`** | Raw TCP client & interactive line diagnostic tool | `NTCP 192.168.0.60:2301` |
| **`TELNET.COM`** | Interactive RFC 854 Telnet client with IAC negotiation & ANSI pass-through (`CTRL-X` to quit) | `TELNET telehack.com` |
| **`NGET.COM`** | Streaming HTTP/1.0 file downloader to CP/M disk | `NGET example.com / INDEX.HTM` |
| **`NWEB.COM`** | Streaming HTTP/1.0 plain-text web browser with HTML tag/entity parser & pager | `NWEB frogfind.com` |
| **`NTIME.COM`** | Syncs the DS3231 hardware RTC (`opcode 0x52`) via HTTP `Date:` header with automatic CET/CEST | `NTIME` |
| **`NWTHR.COM`** | Plain-text weather forecast client via `wttr.in` | `NWTHR MODENA` |
| **`NIRC.COM`** | Interactive IRC client (port `6667`) with automatic `PING`/`PONG` handling | `NIRC irc.libera.chat z80mbc2` |

## Building with HI-TECH C v3.09 on CP/M)

The library files and example programs should be located on the same drive (any drive).  

Compile the shared network library once:
```text
SUBMIT MKLIB
```

Compile utilities:
```text
SUBMIT BUILD [utility filename]
```

