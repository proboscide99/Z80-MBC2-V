/* NET.H - Libreria Socket/HTTP per Z80-MBC2-V (HI-TECH C v3.09) */
#ifndef _NET_H
#define _NET_H

#define NET_CHUNK_MAX       128

#define NET_ERR_OK          0
#define NET_ERR_TIMEOUT     1
#define NET_ERR_CONNECT     2

#define NET_ST_CONNECTING   0
#define NET_ST_CONNECTED    1
#define NET_ST_CLOSE_WAIT   2
#define NET_ST_CLOSED       3
#define NET_ST_ERROR        255

extern unsigned char net_open();
extern void          net_status();
extern unsigned char net_read();
extern unsigned char net_write();
extern void          net_close();

#endif

