// ----------------------------------------------------------------------------------------
// net_client.cpp - Generic TCP/DNS Client Bridge for Z80-MBC2-V (W5500 Sockets 6 & 7)
//
// Exposes a FujiNet-style network stream interface to the Z80 via IOS opcodes:
//   - Socket 6 (TCP): outbound client connections (HTTP, Telnet, raw TCP)
//   - Socket 7 (UDP): lightweight RFC 1035 DNS A-record resolver
// ----------------------------------------------------------------------------------------

#include <Arduino.h>
#include <string.h>
#include <stdlib.h>
#include "w5500.h"
#include "net_client.h"

extern NetConfig netcfg;
extern bool eth_ok;

// Shared transfer buffer (used sequentially for TX chunks, RX chunks, and DNS packets)
uint8_t  net_xfer_buf[NET_XFER_BUFSIZE];
// Null-terminated "host:port" destination string received from Z80 (OP_NET_OPEN)
char     net_host_buf[NET_HOST_MAXLEN];
// Byte count requested by Z80 for the next NETWRITE or NETREAD burst
uint8_t  net_datalen = 0;
// Cached 3-byte response for OP_NET_STATUS: [status, rx_avail_LSB, rx_avail_MSB]
uint8_t  net_status_cache[3] = { NET_ST_CLOSED, 0, 0 };

static bool net_connect_failed = false;
static uint16_t local_ephemeral_port = 49152; // Dynamic source port range (49152..65535)

// ----------------------------------------------------------------------------------------
// Initializes W5500 hardware TX/RX buffer sizes for Socket 6 (TCP) and Socket 7 (DNS)
// ----------------------------------------------------------------------------------------
void net_client_init(void)
{
  wizWrite(Sn_RXBUF_SIZE, S_REG(NET_CLIENT_SOCKET), NET_W5500_BUF_SIZE);
  wizWrite(Sn_TXBUF_SIZE, S_REG(NET_CLIENT_SOCKET), NET_W5500_BUF_SIZE);
  wizWrite(Sn_RXBUF_SIZE, S_REG(NET_DNS_SOCKET), NET_W5500_BUF_SIZE);
  wizWrite(Sn_TXBUF_SIZE, S_REG(NET_DNS_SOCKET), NET_W5500_BUF_SIZE);

  net_connect_failed = false;
  net_datalen = 0;
}

// ----------------------------------------------------------------------------------------
// Parses a dotted-quad IPv4 string ("a.b.c.d") into a 4-byte array without dynamic RAM.
// Returns true if valid IPv4 address, false otherwise (indicating a hostname to resolve).
// ----------------------------------------------------------------------------------------
static bool parse_ipv4(const char *str, uint8_t ip[4])
{
  uint8_t part = 0;
  uint16_t val = 0;
  bool has_digit = false;

  while (*str) {
    char c = *str++;
    if (c >= '0' && c <= '9') {
      val = val * 10 + (c - '0');
      if (val > 255) return false;
      has_digit = true;
    } else if (c == '.') {
      if (!has_digit || part >= 3) return false;
      ip[part++] = (uint8_t)val;
      val = 0;
      has_digit = false;
    } else {
      return false;
    }
  }
  if (!has_digit || part != 3) return false;
  ip[3] = (uint8_t)val;
  return true;
}

// ----------------------------------------------------------------------------------------
// Minimal RFC 1035 DNS A-record resolver over UDP (Socket 7).
// Builds the query and parses the reply in-place inside 'net_xfer_buf' (zero heap usage).
// ----------------------------------------------------------------------------------------
static bool dns_resolve(const char *hostname, uint8_t out_ip[4])
{
  if (!eth_ok || !w5500_spi_bus_available()) return false;
  if (netcfg.dns1[0] == 0 && netcfg.dns1[1] == 0) return false;

  w5500_close_socket(NET_DNS_SOCKET, 50);

  // Open UDP socket on an ephemeral local port
  wizWrite(Sn_MR, S_REG(NET_DNS_SOCKET), MR_UDP);
  wizWrite16(Sn_PORT, S_REG(NET_DNS_SOCKET), 53000 + (millis() & 0x03FF));
  wizWrite(Sn_CR, S_REG(NET_DNS_SOCKET), CR_OPEN);
  if (!w5500_wait_command(NET_DNS_SOCKET, 50)) return false;

  // Build 12-byte DNS standard query header
  uint8_t pos = 0;
  uint16_t tx_id = (uint16_t)millis();
  net_xfer_buf[pos++] = (tx_id >> 8) & 0xFF;  // Transaction ID MSB
  net_xfer_buf[pos++] = tx_id & 0xFF;         // Transaction ID LSB
  net_xfer_buf[pos++] = 0x01;                 // Flags: Standard Query + Recursion Desired (RD)
  net_xfer_buf[pos++] = 0x00;
  net_xfer_buf[pos++] = 0x00; net_xfer_buf[pos++] = 0x01; // QDCOUNT = 1 question
  net_xfer_buf[pos++] = 0x00; net_xfer_buf[pos++] = 0x00; // ANCOUNT = 0
  net_xfer_buf[pos++] = 0x00; net_xfer_buf[pos++] = 0x00; // NSCOUNT = 0
  net_xfer_buf[pos++] = 0x00; net_xfer_buf[pos++] = 0x00; // ARCOUNT = 0

  // Encode QNAME labels (e.g. "example.com" -> \x07example\x03com\x00)
  const char *p = hostname;
  while (*p && pos < (NET_XFER_BUFSIZE - 10)) {
    const char *dot = strchr(p, '.');
    uint8_t label_len = dot ? (uint8_t)(dot - p) : (uint8_t)strlen(p);
    if (label_len == 0 || label_len > 63 || (pos + label_len + 6) >= NET_XFER_BUFSIZE) {
      w5500_close_socket(NET_DNS_SOCKET, 20);
      return false;
    }
    net_xfer_buf[pos++] = label_len;
    memcpy(&net_xfer_buf[pos], p, label_len);
    pos += label_len;
    p += label_len;
    if (*p == '.') p++;
  }
  net_xfer_buf[pos++] = 0x00;                             // QNAME root terminator
  net_xfer_buf[pos++] = 0x00; net_xfer_buf[pos++] = 0x01; // QTYPE = A (IPv4 host address)
  net_xfer_buf[pos++] = 0x00; net_xfer_buf[pos++] = 0x01; // QCLASS = IN (Internet)

  // Set target DNS server IP (netcfg.dns1) and UDP port 53
  wizBurstWrite(Sn_DIPR, S_REG(NET_DNS_SOCKET), netcfg.dns1, 4);
  wizWrite16(Sn_DIPR + 4, S_REG(NET_DNS_SOCKET), 53);

  // Copy DNS packet into W5500 Socket 7 TX circular buffer (handling wrap-around)
  const uint16_t tx_buf_size = NET_TXBUF_MASK + 1;
  uint16_t tx_wr = wizRead16(Sn_TX_WR, S_REG(NET_DNS_SOCKET));
  uint16_t offset = tx_wr & NET_TXBUF_MASK;
  if (offset + pos <= tx_buf_size) {
    wizBurstWrite(offset, S_TXB(NET_DNS_SOCKET), net_xfer_buf, pos);
  } else {
    uint16_t first = tx_buf_size - offset;
    wizBurstWrite(offset, S_TXB(NET_DNS_SOCKET), net_xfer_buf, first);
    wizBurstWrite(0, S_TXB(NET_DNS_SOCKET), net_xfer_buf + first, pos - first);
  }
  wizWrite16(Sn_TX_WR, S_REG(NET_DNS_SOCKET), tx_wr + pos);
  wizWrite(Sn_CR, S_REG(NET_DNS_SOCKET), CR_SEND);
  w5500_wait_command(NET_DNS_SOCKET, 50);

  // Wait up to 1500 ms for the UDP DNS reply
  uint32_t t0 = millis();
  bool found = false;
  const uint16_t rx_buf_size = NET_RXBUF_MASK + 1;

  while ((millis() - t0) < 1500) {
    uint16_t rsr = wizRead16(Sn_RX_RSR, S_REG(NET_DNS_SOCKET));
    if (rsr >= 20) { // Minimum valid reply: 8-byte W5500 UDP header + 12-byte DNS header
      uint16_t rx_rd = wizRead16(Sn_RX_RD, S_REG(NET_DNS_SOCKET));
      uint16_t to_read = (rsr > NET_XFER_BUFSIZE) ? NET_XFER_BUFSIZE : rsr;
      uint16_t roff = rx_rd & NET_RXBUF_MASK;

      if (roff + to_read <= rx_buf_size) {
        wizBurstRead(roff, S_RXB(NET_DNS_SOCKET), net_xfer_buf, to_read);
      } else {
        uint16_t first = rx_buf_size - roff;
        wizBurstRead(roff, S_RXB(NET_DNS_SOCKET), net_xfer_buf, first);
        wizBurstRead(0, S_RXB(NET_DNS_SOCKET), net_xfer_buf + first, to_read - first);
      }
      // Consume the entire UDP datagram in W5500 RX buffer
      wizWrite16(Sn_RX_RD, S_REG(NET_DNS_SOCKET), rx_rd + rsr);
      wizWrite(Sn_CR, S_REG(NET_DNS_SOCKET), CR_RECV);
      w5500_wait_command(NET_DNS_SOCKET, 20);

      // Offset 0..7 = W5500 UDP header (src IP, src port, len); 8..19 = DNS header; 20+ = Question
      uint16_t idx = 20;
      uint16_t ancount = ((uint16_t)net_xfer_buf[14] << 8) | net_xfer_buf[15];

      // Skip Question QNAME (handling DNS compression pointers 0xC0)
      while (idx < to_read && net_xfer_buf[idx] != 0) {
        if ((net_xfer_buf[idx] & 0xC0) == 0xC0) { idx += 2; break; }
        idx += net_xfer_buf[idx] + 1;
      }
      if (idx < to_read && net_xfer_buf[idx] == 0) idx++;
      idx += 4; // Skip QTYPE (2B) + QCLASS (2B)

      // Iterate through Answer Resource Records looking for TYPE=A (1) and RDLENGTH=4
      for (uint16_t a = 0; a < ancount && (idx + 12) <= to_read; a++) {
        if ((net_xfer_buf[idx] & 0xC0) == 0xC0) idx += 2;
        else {
          while (idx < to_read && net_xfer_buf[idx] != 0) idx += net_xfer_buf[idx] + 1;
          idx++;
        }
        if ((idx + 10) > to_read) break;
        uint16_t rtype = ((uint16_t)net_xfer_buf[idx] << 8) | net_xfer_buf[idx + 1];
        uint16_t rdlen = ((uint16_t)net_xfer_buf[idx + 8] << 8) | net_xfer_buf[idx + 9];
        idx += 10; // Skip TYPE(2) + CLASS(2) + TTL(4) + RDLENGTH(2)
        if (rtype == 1 && rdlen == 4 && (idx + 4) <= to_read) {
          memcpy(out_ip, &net_xfer_buf[idx], 4);
          found = true;
          break;
        }
        idx += rdlen; // Skip non-A records (e.g. CNAME)
      }
      break;
    }
    delay(5);
  }

  w5500_close_socket(NET_DNS_SOCKET, 20);
  return found;
}

// ----------------------------------------------------------------------------------------
// Opens an outbound TCP connection on Socket 6 to "host_or_ip:port" (default port 80).
// Non-blocking after issuing CR_CONNECT: caller polls net_client_get_status().
// ----------------------------------------------------------------------------------------
void net_client_open(const char *hostport)
{
  net_connect_failed = true;
  if (!eth_ok || !w5500_spi_bus_available()) return;

  // Ensure any previous session on Socket 6 is cleanly closed
  w5500_disconnect_socket(NET_CLIENT_SOCKET, 50, 100);

  // Split "host:port" into hostname and numeric TCP port
  char tmp[NET_HOST_MAXLEN];
  strncpy(tmp, hostport, NET_HOST_MAXLEN - 1);
  tmp[NET_HOST_MAXLEN - 1] = '\0';

  uint16_t port = 80;
  char *colon = strchr(tmp, ':');
  if (colon) {
    *colon = '\0';
    port = (uint16_t)atoi(colon + 1);
    if (port == 0) port = 80;
  }

  // Parse literal IPv4 or resolve domain name via DNS
  uint8_t target_ip[4];
  if (!parse_ipv4(tmp, target_ip)) {
    if (!dns_resolve(tmp, target_ip)) return;
  }

  // Cycle ephemeral source port to avoid TIME_WAIT collisions on remote servers
  local_ephemeral_port++;
  if (local_ephemeral_port < 49152) local_ephemeral_port = 49152;

  if (w5500_tcp_connect(NET_CLIENT_SOCKET, local_ephemeral_port, target_ip, port, 50) == 0) {
    net_connect_failed = false;
  }
}

// ----------------------------------------------------------------------------------------
// Maps W5500 Socket 6 hardware state + RX byte count to abstract NET_ST_* codes.
// Returns NET_ST_CLOSE_WAIT if the server closed the socket while RX data remains unread.
// ----------------------------------------------------------------------------------------
uint8_t net_client_get_status(uint16_t *rx_avail)
{
  *rx_avail = 0;
  if (!eth_ok || net_connect_failed) return NET_ST_ERROR;
  if (!w5500_spi_bus_available()) return NET_ST_CONNECTING;

  uint8_t sr = w5500_socket_state(NET_CLIENT_SOCKET);
  *rx_avail = wizRead16(Sn_RX_RSR, S_REG(NET_CLIENT_SOCKET));

  switch (sr) {
    case SOCK_SYNSENT:
    case SOCK_INIT:
      return NET_ST_CONNECTING;
    case SOCK_ESTABLISHED:
      return NET_ST_CONNECTED;
    case SOCK_CLOSE_WAIT:
    case SOCK_CLOSED:
    case SOCK_FIN_WAIT:
    case SOCK_CLOSING:
    case SOCK_TIME_WAIT:
    case SOCK_LAST_ACK:
      return (*rx_avail > 0) ? NET_ST_CLOSE_WAIT : NET_ST_CLOSED;
    default:
      return NET_ST_ERROR;
  }
}

// ----------------------------------------------------------------------------------------
// Writes up to 'len' bytes directly into Socket 6 hardware TX circular buffer and sends.
// ----------------------------------------------------------------------------------------
uint8_t net_client_write(const uint8_t *data, uint8_t len)
{
  if (!eth_ok || len == 0 || !w5500_spi_bus_available()) return 0;
  if (w5500_socket_state(NET_CLIENT_SOCKET) != SOCK_ESTABLISHED) return 0;

  uint16_t fsr = wizRead16(Sn_TX_FSR, S_REG(NET_CLIENT_SOCKET));
  if (fsr < len) len = (uint8_t)fsr;
  if (len == 0) return 0;

  const uint16_t tx_buf_size = NET_TXBUF_MASK + 1;
  uint16_t tx_wr = wizRead16(Sn_TX_WR, S_REG(NET_CLIENT_SOCKET));
  uint16_t offset = tx_wr & NET_TXBUF_MASK;

  if (offset + len <= tx_buf_size) {
    wizBurstWrite(offset, S_TXB(NET_CLIENT_SOCKET), data, len);
  } else {
    uint16_t first = tx_buf_size - offset;
    wizBurstWrite(offset, S_TXB(NET_CLIENT_SOCKET), data, first);
    wizBurstWrite(0, S_TXB(NET_CLIENT_SOCKET), data + first, len - first);
  }

  wizWrite16(Sn_TX_WR, S_REG(NET_CLIENT_SOCKET), tx_wr + len);
  wizWrite(Sn_CR, S_REG(NET_CLIENT_SOCKET), CR_SEND);
  w5500_wait_command(NET_CLIENT_SOCKET, 50);

  return len;
}

// ----------------------------------------------------------------------------------------
// Reads up to 'len' bytes directly from Socket 6 hardware RX circular buffer.
// ----------------------------------------------------------------------------------------
uint8_t net_client_read(uint8_t *data, uint8_t len)
{
  if (!eth_ok || len == 0 || !w5500_spi_bus_available()) return 0;

  uint16_t rsr = wizRead16(Sn_RX_RSR, S_REG(NET_CLIENT_SOCKET));
  if (rsr == 0) return 0;
  if (rsr < len) len = (uint8_t)rsr;

  const uint16_t rx_buf_size = NET_RXBUF_MASK + 1;
  uint16_t rx_rd = wizRead16(Sn_RX_RD, S_REG(NET_CLIENT_SOCKET));
  uint16_t offset = rx_rd & NET_RXBUF_MASK;

  if (offset + len <= rx_buf_size) {
    wizBurstRead(offset, S_RXB(NET_CLIENT_SOCKET), data, len);
  } else {
    uint16_t first = rx_buf_size - offset;
    wizBurstRead(offset, S_RXB(NET_CLIENT_SOCKET), data, first);
    wizBurstRead(0, S_RXB(NET_CLIENT_SOCKET), data + first, len - first);
  }

  wizWrite16(Sn_RX_RD, S_REG(NET_CLIENT_SOCKET), rx_rd + len);
  wizWrite(Sn_CR, S_REG(NET_CLIENT_SOCKET), CR_RECV);
  w5500_wait_command(NET_CLIENT_SOCKET, 50);

  return len;
}

// ----------------------------------------------------------------------------------------
// Gracefully disconnects and closes TCP client Socket 6.
// ----------------------------------------------------------------------------------------
void net_client_close(void)
{
  if (eth_ok && w5500_spi_bus_available()) {
    w5500_disconnect_socket(NET_CLIENT_SOCKET, 50, 100);
  }
  net_connect_failed = false;
}
