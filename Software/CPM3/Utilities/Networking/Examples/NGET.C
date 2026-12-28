/* NGET.C - Scarica una risorsa HTTP su file CP/M (HI-TECH C v3.09) */
#include <stdio.h>
#include <string.h>
#include "net.h"

unsigned char rxbuf[128];
char req[160];

/* Invia una stringa arbitraria spezzandola in blocchi da max 128 byte */
void send_str(s)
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

main(argc, argv)
int argc;
char **argv;
{
    FILE *fp;
    unsigned char st, to_read, n;
    unsigned int avail;
    unsigned long total;
    char *colon;
    char host_only[64];

    if (argc < 4) {
        printf("Uso: NGET <host:porta> <percorso> <file_out>\r\n");
        printf("Es.: NGET example.com:80 / INDEX.HTM\r\n");
        return;
    }

    strcpy(host_only, argv[1]);
    colon = strchr(host_only, ':');
    if (colon) *colon = '\0';

    printf("Connessione a %s...\r\n", argv[1]);
    if (net_open(argv[1]) != NET_ERR_OK) {
        printf("Errore connessione.\r\n");
        return;
    }

    fp = fopen(argv[3], "wb");
    if (!fp) {
        printf("Errore creazione file %s\r\n", argv[3]);
        net_close();
        return;
    }

    sprintf(req, "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n",
            argv[2], host_only);
    send_str(req);

    total = 0;
    while (1) {
        net_status(&st, &avail);
        if (avail > 0) {
            to_read = (avail > 128) ? 128 : (unsigned char)avail;
            n = net_read(rxbuf, to_read);
            fwrite(rxbuf, 1, n, fp);
            total += n;
            printf("\rScaricati: %lu byte", total);
        } else if (st == NET_ST_CLOSED || st == NET_ST_ERROR) {
            break;
        }
    }

    fclose(fp);
    net_close();
    printf("\r\nFatto! %lu byte salvati in %s\r\n", total, argv[3]);
}

