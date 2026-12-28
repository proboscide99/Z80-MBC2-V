/* NTCP.C - Test connessione TCP grezza senza troncamenti su 0x00 */
#include <stdio.h>
#include <string.h>
#include "net.h"

unsigned char buf[128];

main(argc, argv)
int argc;
char **argv;
{
    unsigned char st, n, i, c;
    unsigned int avail, loops;

    if (argc < 2) {
        printf("Uso: NTCP <ip_o_host:porta>\r\n");
        return;
    }

    printf("[1] Apertura socket verso %s...\r\n", argv[1]);
    if (net_open(argv[1]) != NET_ERR_OK) {
        printf("ERRORE: connessione fallita.\r\n");
        return;
    }
    printf("[2] Connesso! Invio stringa di prova...\r\n");
    net_write((unsigned char *)"\r\n", 2);

    printf("[3] Ricezione dati:\r\n");
    for (loops = 0; loops < 15000; loops++) {
        net_status(&st, &avail);
        if (avail > 0) {
            n = net_read(buf, (avail > 128) ? 128 : (unsigned char)avail);
            for (i = 0; i < n; i++) {
                c = buf[i];
                /* Ignora NULL (0x00) e comandi Telnet IAC (0xFF xx yy) */
                if (c == 0x00) continue;
                if (c == 0xFF && (i + 2) < n) { i += 2; continue; }
                putchar(c);
            }
            loops = 0; /* Resetta timeout finché arrivano dati */
        } else if (st == NET_ST_CLOSED || st == NET_ST_ERROR) {
            break;
        }
    }

    printf("\r\n[4] Chiusura socket...\r\n");
    net_close();
    printf("Test completato.\r\n");
}

