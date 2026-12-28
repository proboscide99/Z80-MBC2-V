# NETUTILS — TCP/IP & Internet Utilities for Z80-MBC2-V (CP/M)

A standalone suite of native CP/M networking tools written in K&R C for **HI-TECH C v3.09**, built on top of the **Z80-MBC2-V IOS Network Extension** (WIZnet W5500 hardware TCP/IP + UDP DNS offload).

## Architecture

Following a **FujiNet-inspired offload model**, the Z80 CPU delegates socket management, DNS resolution, and TCP/IP framing to the ATmega1284P + W5500 via standard Z80 I/O opcodes (`0x4E`–`0x51`, `0xCB`–`0xCC`), leaving almost all TPA memory free for CP/M applications.

- **`NET.H` / `NET.C` (`NET.OBJ`):** Reusable BSD-like socket library (`net_open`, `net_status`, `net_read`, `net_write`, `net_close`) supporting `"host:port"` strings with automatic DNS lookup (Socket 7 UDP) and TCP streaming (Socket 6).

## Included Utilities

| Command | Description | Usage Example |
| :--- | :--- | :--- |
| **`NTCP.COM`** | Raw TCP client & interactive line diagnostic tool | `NTCP 192.168.0.60:2301` |
| **`TELNET.COM`** | Interactive RFC 854 Telnet client with IAC negotiation & ANSI pass-through (`CTRL-X` to quit) | `TELNET telehack.com` |
| **`NGET.COM`** | Streaming HTTP/1.0 file downloader to CP/M disk | `NGET example.com / INDEX.HTM` |
| **`NWEB.COM`** | Streaming HTTP/1.0 plain-text web browser with HTML tag/entity parser & pager | `NWEB frogfind.com` |
| **`NTIME.COM`** | Syncs the DS3231 hardware RTC (`opcode 0x52`) via HTTP `Date:` header with automatic CET/CEST | `NTIME` |
| **`NWTHR.COM`** | Plain-text weather forecast client via `wttr.in` | `NWTHR BOMPORTO` |
| **`NIRC.COM`** | Interactive IRC client (port `6667`) with automatic `PING`/`PONG` handling | `NIRC irc.libera.chat z80mbc2` |

## Building (HI-TECH C v3.09 on CP/M)

Compile the shared network library once:
```text
C -C NET.C

