#ifndef NET_CLIENT_H
#define NET_CLIENT_H

#include <stdint.h>
#include <stdbool.h>
#include "w5500.h"

#define NET_W5500_BUF_SIZE  W5500_BUFFER_SIZE_2K
#define NET_TXBUF_MASK      0x07FF                          // 2KB mask
#define NET_RXBUF_MASK      0x07FF                          // 2KB mask

#define NET_CLIENT_SOCKET   6
#define NET_DNS_SOCKET      7
#define NET_XFER_BUFSIZE    255
#define NET_HOST_MAXLEN     128                             // lunghezza massima nome del dominio

#define NET_ST_CONNECTING   0
#define NET_ST_CONNECTED    1
#define NET_ST_CLOSE_WAIT   2
#define NET_ST_CLOSED       3
#define NET_ST_ERROR        255

extern uint8_t  net_xfer_buf[NET_XFER_BUFSIZE];
extern char     net_host_buf[NET_HOST_MAXLEN];
extern uint8_t  net_datalen;
extern uint8_t  net_status_cache[3];

void    net_client_init(void);
void    net_client_open(const char *hostport);
uint8_t net_client_get_status(uint16_t *rx_avail);
uint8_t net_client_write(const uint8_t *data, uint8_t len);
uint8_t net_client_read(uint8_t *data, uint8_t len);
void    net_client_close(void);

#endif
