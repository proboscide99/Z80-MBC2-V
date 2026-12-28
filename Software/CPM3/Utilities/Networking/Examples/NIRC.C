/* NIRC.C - Interactive IRC client for CP/M (HI-TECH C v3.09)
 * Usage: NIRC [server[:port]] [nickname] [channel]
 * Example: NIRC irc.efnet.org z80mbc2 #retrocomputing
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cpm.h>
#include "net.h"

unsigned char rxbuf[128];
char srv_line[512];
char tx_line[512];
char kbd_line[160];
char hostport[80];
char nick[24];
char chan[48];

int srv_idx = 0;
int kbd_idx = 0;
int running = 1;

void irc_send(s)
char *s;
{
    unsigned int left;
    unsigned char chunk;
    unsigned char *p;

    p = (unsigned char *)s;
    left = strlen(s);
    while (left > 0) {
        chunk = (left > 128) ? 128 : (unsigned char)left;
        net_write(p, chunk);
        p += chunk;
        left -= chunk;
    }
}

void handle_srv_line()
{
    char *p;
    char *cmd;
    char *target;
    char *msg;
    char *bang;

    if (srv_line[0] == '\0') return;

    /* Auto-reply to server PING */
    if (strncmp(srv_line, "PING ", 5) == 0) {
        sprintf(tx_line, "PONG %s\r\n", srv_line + 5);
        irc_send(tx_line);
        return;
    }

    p = srv_line;
    if (*p == ':') {
        p++;
        bang = strchr(p, '!');
        cmd = strchr(p, ' ');
        if (cmd) {
            *cmd++ = '\0';
            if (bang && bang < cmd) *bang = '\0';

            if (strncmp(cmd, "PRIVMSG ", 8) == 0) {
                target = cmd + 8;
                msg = strchr(target, ' ');
                if (msg) {
                    *msg++ = '\0';
                    if (*msg == ':') msg++;
                    /* Auto-reply to CTCP VERSION */
                    if (*msg == 0x01 && strncmp(msg + 1, "VERSION", 7) == 0) {
                        sprintf(tx_line, "NOTICE %s :\x01VERSION NIRC for Z80-MBC2-V CP/M\x01\r\n", p);
                        irc_send(tx_line);
                        return;
                    }
                    printf("\r[%s] <%s> %s\r\n> ", target, p, msg);
                    fflush(stdout);
                    return;
                }
            } else if (strncmp(cmd, "JOIN ", 5) == 0) {
                target = cmd + 5;
                if (*target == ':') target++;
                printf("\r* %s joined %s\r\n> ", p, target);
                fflush(stdout);
                return;
            } else if (strncmp(cmd, "PART ", 5) == 0 || strncmp(cmd, "QUIT ", 5) == 0) {
                printf("\r* %s left\r\n> ", p);
                fflush(stdout);
                return;
            }
            /* Restore string before printing numeric/MOTD server lines */
            *(cmd - 1) = ' ';
            if (bang && bang < cmd) *bang = '!';
        }
    }

    printf("\r%s\r\n> ", srv_line);
    fflush(stdout);
}

void handle_kbd_line()
{
    char *sp;

    if (kbd_line[0] == '\0') {
        printf("\r> ");
        fflush(stdout);
        return;
    }

    if (kbd_line[0] == '/') {
        if (strncmp(kbd_line, "/quit", 5) == 0) {
            irc_send("QUIT :Z80-MBC2-V CP/M\r\n");
            running = 0;
            return;
        } else if (strncmp(kbd_line, "/join ", 6) == 0) {
            strncpy(chan, kbd_line + 6, 47);
            chan[47] = '\0';
            sprintf(tx_line, "JOIN %s\r\n", chan);
            irc_send(tx_line);
        } else if (strncmp(kbd_line, "/nick ", 6) == 0) {
            strncpy(nick, kbd_line + 6, 23);
            nick[23] = '\0';
            sprintf(tx_line, "NICK %s\r\n", nick);
            irc_send(tx_line);
        } else if (strncmp(kbd_line, "/msg ", 5) == 0) {
            sp = strchr(kbd_line + 5, ' ');
            if (sp) {
                *sp++ = '\0';
                sprintf(tx_line, "PRIVMSG %s :%s\r\n", kbd_line + 5, sp);
                irc_send(tx_line);
            }
        } else if (strncmp(kbd_line, "/raw ", 5) == 0) {
            sprintf(tx_line, "%s\r\n", kbd_line + 5);
            irc_send(tx_line);
        } else {
            printf("Commands: /join #chan | /msg nick text | /nick name | /raw cmd | /quit\r\n");
        }
    } else if (chan[0] != '\0') {
        sprintf(tx_line, "PRIVMSG %s :%s\r\n", chan, kbd_line);
        irc_send(tx_line);
    } else {
        printf("No channel joined. Use /join #channel\r\n");
    }

    printf("> ");
    fflush(stdout);
}

main(argc, argv)
int argc;
char **argv;
{
    unsigned char st, to_read, n, i, c;
    unsigned int avail;
    int ch, err;

    if (argc >= 2) {
        if (strchr(argv[1], ':') == NULL) sprintf(hostport, "%s:6667", argv[1]);
        else { strncpy(hostport, argv[1], 79); hostport[79] = '\0'; }
    } else {
        strcpy(hostport, "irc.efnet.org:6667");
    }

    if (argc >= 3) {
        strncpy(nick, argv[2], 23);
        nick[23] = '\0';
    } else {
        strcpy(nick, "z80mbc2-v");
    }

    if (argc >= 4) {
        strncpy(chan, argv[3], 47);
        chan[47] = '\0';
    } else {
        chan[0] = '\0';
    }

    printf("Connecting to %s as %s (CTRL-X or ESC to quit)...\r\n", hostport, nick);
    fflush(stdout);

    err = net_open(hostport);
    if (err != NET_ERR_OK) {
        printf("Error: connection failed (code %d).\r\n", err);
        return;
    }

    sprintf(tx_line, "NICK %s\r\nUSER %s 0 * :Z80-MBC2-V CP/M\r\n", nick, nick);
    irc_send(tx_line);

    if (chan[0] != '\0') {
        sprintf(tx_line, "JOIN %s\r\n", chan);
        irc_send(tx_line);
    }

    printf("Connected! Type /join #channel to enter a channel, /quit or CTRL-X to exit.\r\n> ");
    fflush(stdout);

    while (running) {
        /* 1. Non-blocking keyboard input with local line editing */
        ch = bdos(6, 0xFF);
        if (ch != 0) {
            if (ch == 0x03 || ch == 0x18 || ch == 0x1B) { /* CTRL-C, CTRL-X, or ESC */
                irc_send("QUIT :Z80-MBC2-V\r\n");
                break;
            } else if (ch == '\r' || ch == '\n') {
                putchar('\r');
                putchar('\n');
                kbd_line[kbd_idx] = '\0';
                kbd_idx = 0;
                handle_kbd_line();
            } else if (ch == 0x08 || ch == 0x7F) {
                if (kbd_idx > 0) {
                    kbd_idx--;
                    printf("\b \b");
                    fflush(stdout);
                }
            } else if (ch >= 32 && ch < 127 && kbd_idx < 158) {
                kbd_line[kbd_idx++] = (char)ch;
                putchar(ch);
                fflush(stdout);
            }
        }

        /* 2. Incoming IRC lines from Socket 6 */
        net_status(&st, &avail);
        if (avail > 0) {
            to_read = (avail > 128) ? 128 : (unsigned char)avail;
            n = net_read(rxbuf, to_read);
            for (i = 0; i < n; i++) {
                c = rxbuf[i];
                if (c == '\r') continue;
                if (c == '\n') {
                    srv_line[srv_idx] = '\0';
                    srv_idx = 0;
                    handle_srv_line();
                } else if (srv_idx < 510) {
                    srv_line[srv_idx++] = (char)c;
                }
            }
        } else if (st == NET_ST_CLOSED || st == NET_ST_ERROR) {
            break;
        }
    }

    net_close();
    printf("\r\n[Disconnected from IRC (status=%u)]\r\n", st);
}

