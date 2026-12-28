/* TELNET.C - Interactive RFC 854 Telnet client for CP/M (HI-TECH C v3.09)
 * Usage: TELNET <host[:port]>   (default port: 23)
 * Examples: TELNET telehack.com
 *           TELNET 192.168.0.60:2301
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cpm.h>
#include "net.h"

/* Telnet protocol constants (RFC 854) */
#define TEL_IAC     255
#define TEL_DONT    254
#define TEL_DO      253
#define TEL_WONT    252
#define TEL_WILL    251
#define TEL_SB      250
#define TEL_SE      240

#define OPT_ECHO    1
#define OPT_SGA     3

/* Telnet parser states */
#define TS_DATA     0
#define TS_IAC      1
#define TS_CMD      2
#define TS_SB       3
#define TS_SB_IAC   4

unsigned char rxbuf[128];
unsigned char txbuf[32];
char hostport[80];
int tstate = TS_DATA;
unsigned char tcmd = 0;

/* Send a 3-byte Telnet negotiation reply: IAC <verb> <opt> */
void send_tel_reply(verb, opt)
unsigned char verb, opt;
{
    unsigned char rep[3];
    rep[0] = TEL_IAC;
    rep[1] = verb;
    rep[2] = opt;
    net_write(rep, 3);
}

/* Process one incoming byte from the server, filtering IAC commands */
void process_rx_byte(c)
unsigned char c;
{
    if (tstate == TS_DATA) {
        if (c == TEL_IAC) {
            tstate = TS_IAC;
        } else if (c != '\0') {
            bdos(6, c); /* Direct Console Output (ANSI/VT102 pass-through) */
        }
        return;
    }

    if (tstate == TS_IAC) {
        if (c == TEL_IAC) {
            bdos(6, TEL_IAC);
            tstate = TS_DATA;
        } else if (c == TEL_WILL || c == TEL_WONT || c == TEL_DO || c == TEL_DONT) {
            tcmd = c;
            tstate = TS_CMD;
        } else if (c == TEL_SB) {
            tstate = TS_SB;
        } else {
            tstate = TS_DATA;
        }
        return;
    }

    if (tstate == TS_CMD) {
        if (tcmd == TEL_DO) {
            /* Accept SGA, refuse all other client-side options */
            if (c == OPT_SGA) send_tel_reply(TEL_WILL, c);
            else send_tel_reply(TEL_WONT, c);
        } else if (tcmd == TEL_WILL) {
            /* Accept server-side ECHO and SGA (BBS standard), refuse the rest */
            if (c == OPT_ECHO || c == OPT_SGA) send_tel_reply(TEL_DO, c);
            else send_tel_reply(TEL_DONT, c);
        }
        tstate = TS_DATA;
        return;
    }

    if (tstate == TS_SB) {
        if (c == TEL_IAC) tstate = TS_SB_IAC;
        return;
    }

    if (tstate == TS_SB_IAC) {
        if (c == TEL_SE) tstate = TS_DATA;
        else if (c != TEL_IAC) tstate = TS_SB;
    }
}

main(argc, argv)
int argc;
char **argv;
{
    unsigned char st, to_read, n, i, tx_len;
    unsigned int avail;
    int ch;

    if (argc < 2) {
        printf("Usage: TELNET <host[:port]>  (default port: 23)\r\n");
        printf("Ex.:   TELNET telehack.com\r\n");
        printf("       TELNET 192.168.0.60:2301\r\n");
        return;
    }

    if (strchr(argv[1], ':') == NULL) {
        sprintf(hostport, "%s:23", argv[1]);
    } else {
        strncpy(hostport, argv[1], 79);
        hostport[79] = '\0';
    }

    printf("Connecting to %s (press CTRL-X or CTRL-] to quit)...\r\n", hostport);
    fflush(stdout);

    if (net_open(hostport) != NET_ERR_OK) {
        printf("Error: connection failed to %s\r\n", hostport);
        return;
    }

    printf("Connected! Press CTRL-X or CTRL-] to disconnect.\r\n\r\n");
    fflush(stdout);

    while (1) {
        /* 1. Non-blocking CP/M console keyboard read */
        tx_len = 0;
        while (tx_len < 30) {
            ch = bdos(6, 0xFF);
            if (ch == 0) break;
            if (ch == 0x1D || ch == 0x18) { /* CTRL-] or CTRL-X: local escape */
                printf("\r\n[Disconnected]\r\n");
                net_close();
                return;
            }
            if (ch == '\r') {
                txbuf[tx_len++] = '\r';
                txbuf[tx_len++] = '\n'; /* Telnet NVT newline: CR LF */
            } else {
                txbuf[tx_len++] = (unsigned char)ch;
            }
        }
        if (tx_len > 0) {
            net_write(txbuf, tx_len);
        }

        /* 2. Streaming read from Socket 6 */
        net_status(&st, &avail);
        if (avail > 0) {
            to_read = (avail > 128) ? 128 : (unsigned char)avail;
            n = net_read(rxbuf, to_read);
            for (i = 0; i < n; i++) {
                process_rx_byte(rxbuf[i]);
            }
        } else if (st == NET_ST_CLOSED || st == NET_ST_ERROR) {
            break;
        }
    }

    net_close();
    printf("\r\n[Connection closed by foreign host]\r\n");
}

