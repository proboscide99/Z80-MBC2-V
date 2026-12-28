/* NET.C - Driver I/O verso ATmega1284P Socket 6 (HI-TECH C v3.09) */
#include <sys.h>
#include "net.h"

#define PORT_DATA       0x00
#define PORT_OPCODE     0x01

#define OP_NET_OPEN     0x4E
#define OP_NET_PARAMS   0x4F
#define OP_NET_WRITE    0x50
#define OP_NET_CLOSE    0x51

#define OP_NET_STATUS   0xCB
#define OP_NET_READ     0xCC

/* Apre connessione TCP verso "host_o_ip:porta" con timeout ~3 sec */
unsigned char net_open(hostport)
char *hostport;
{
    char *p;
    unsigned char st;
    unsigned int avail;
    unsigned int timeout, d;

    outp(PORT_OPCODE, OP_NET_OPEN);
    p = hostport;
    while (*p) {
        outp(PORT_DATA, *p++);
    }
    outp(PORT_DATA, 0x00);

    for (timeout = 0; timeout < 200; timeout++) {
        net_status(&st, &avail);
        if (st == NET_ST_CONNECTED || st == NET_ST_CLOSE_WAIT) {
            return NET_ERR_OK;
        }
        if (st == NET_ST_ERROR || st == NET_ST_CLOSED) {
            return NET_ERR_CONNECT;
        }
        for (d = 0; d < 400; d++) {
            /* NOP */
        }
    }
    net_close();
    return NET_ERR_TIMEOUT;
}

/* Legge stato socket (1 byte) e byte pronti in FIFO RX W5500 (2 byte) */
void net_status(status, bytes_waiting)
unsigned char *status;
unsigned int *bytes_waiting;
{
    unsigned char lsb, msb;

    outp(PORT_OPCODE, OP_NET_STATUS);
    *status = inp(PORT_DATA);
    lsb     = inp(PORT_DATA);
    msb     = inp(PORT_DATA);
    *bytes_waiting = ((unsigned int)msb << 8) | lsb;
}

/* Legge fino a 128 byte dal Socket 6 */
unsigned char net_read(buf, len)
unsigned char *buf;
unsigned char len;
{
    unsigned char i;

    if (len == 0) return 0;
    if (len > NET_CHUNK_MAX) len = NET_CHUNK_MAX;

    outp(PORT_OPCODE, OP_NET_PARAMS);
    outp(PORT_DATA, len);

    outp(PORT_OPCODE, OP_NET_READ);
    for (i = 0; i < len; i++) {
        buf[i] = inp(PORT_DATA);
    }
    return len;
}

/* Scrive fino a 128 byte sul Socket 6 */
unsigned char net_write(buf, len)
unsigned char *buf;
unsigned char len;
{
    unsigned char i;

    if (len == 0) return 0;
    if (len > NET_CHUNK_MAX) len = NET_CHUNK_MAX;

    outp(PORT_OPCODE, OP_NET_PARAMS);
    outp(PORT_DATA, len);

    outp(PORT_OPCODE, OP_NET_WRITE);
    for (i = 0; i < len; i++) {
        outp(PORT_DATA, buf[i]);
    }
    return len;
}

/* Chiude il Socket 6 */
void net_close()
{
    outp(PORT_OPCODE, OP_NET_CLOSE);
    outp(PORT_DATA, 0x01);
}

