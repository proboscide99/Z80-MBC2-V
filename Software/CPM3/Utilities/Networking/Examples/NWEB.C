/* NWEB.C - Browser testuale HTTP/1.0 in streaming per CP/M (HI-TECH C v3.09)
 * Uso: NWEB <host[:porta]> [percorso]
 * Esempio: NWEB frogfind.com /
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <conio.h>
#include "net.h"

#define SCREEN_ROWS     23
#define SCREEN_COLS     79

#define ST_HTTP_HDR     0
#define ST_TEXT         1
#define ST_TAG          2
#define ST_SKIP_BLOCK   3
#define ST_ENTITY       4

unsigned char rxbuf[128];
char req[256];
char tagbuf[32];
char entbuf[12];
char locbuf[128];
char hdr_line[128];
char hostport[80];
char host_only[64];

char *block_tags[] = {
    "br", "br/", "p", "/p", "div", "/div",
    "li", "tr", "h1", "/h1", "h2", "/h2",
    "h3", "/h3", "hr", NULL
};

char *ent_names[] = {
    "amp", "lt", "gt", "quot", "apos", "nbsp", "#39", "#34", "#38", NULL
};

char *ent_chars = "&<>\"' '\"&";

int line_cnt = 0;
int col_cnt  = 0;
int last_was_space = 1;
int quit_flag = 0;

int state = ST_HTTP_HDR;
int tag_idx = 0;
int ent_idx = 0;
int http_code = 0;
int hline_idx = 0;

/* Invia una stringa spezzandola in blocchi da max 128 byte */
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

/* Stampa un carattere gestendo word-wrap e paginazione 23 righe */
void out_char(c)
char c;
{
    int ch;

    if (quit_flag) return;
    if (c == '\r') return;

    if (c == '\n') {
        if (col_cnt == 0 && last_was_space) return;
        putchar('\r');
        putchar('\n');
        col_cnt = 0;
        last_was_space = 1;
        line_cnt++;
    } else if (c == ' ' || c == '\t') {
        if (last_was_space || col_cnt == 0) return;
        putchar(' ');
        col_cnt++;
        last_was_space = 1;
    } else {
        if (col_cnt >= SCREEN_COLS) {
            putchar('\r');
            putchar('\n');
            col_cnt = 0;
            line_cnt++;
        }
        putchar(c);
        col_cnt++;
        last_was_space = 0;
    }

    if (line_cnt >= SCREEN_ROWS) {
        printf("-- [Spazio/Invio: continua, Q: esci] --");
        fflush(stdout);
        ch = getch();
        printf("\r                                        \r");
        fflush(stdout);
        if (ch == 'q' || ch == 'Q' || ch == 0x03 || ch == 0x1B) {
            quit_flag = 1;
        }
        line_cnt = 0;
    }
}

/* Decodifica entita' HTML cosmetiche (&amp; &lt; &gt; &quot; &nbsp; ecc.) */
int decode_entity(ent)
char *ent;
{
    char **np;
    char *cp;

    np = ent_names;
    cp = ent_chars;
    while (*np != NULL) {
        if (strcmp(ent, *np) == 0) {
            return (int)(*cp);
        }
        np++;
        cp++;
    }
    return '?';
}

void norm_tag()
{
    char *p;
    p = tagbuf;
    while (*p) {
        if (*p >= 'A' && *p <= 'Z') {
            *p = *p + 32;
        }
        p++;
    }
}

void process_tag()
{
    char **tp;

    norm_tag();
    if (strcmp(tagbuf, "script") == 0 || strcmp(tagbuf, "style") == 0) {
        state = ST_SKIP_BLOCK;
        return;
    }
    tp = block_tags;
    while (*tp != NULL) {
        if (strcmp(tagbuf, *tp) == 0) {
            out_char('\n');
            if (strcmp(tagbuf, "li") == 0) {
                out_char('*');
                out_char(' ');
            }
            break;
        }
        tp++;
    }
}

int starts_with(str, prefix)
char *str;
char *prefix;
{
    char c1, c2;
    while (*prefix) {
        c1 = *str++;
        c2 = *prefix++;
        if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
        if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
        if (c1 != c2) return 0;
    }
    return 1;
}

void handle_hdr_char(c)
unsigned char c;
{
    char *p;

    if (c == '\r') return;
    if (c != '\n') {
        if (hline_idx < 126) hdr_line[hline_idx++] = c;
        return;
    }

    hdr_line[hline_idx] = '\0';
    if (hline_idx == 0) {
        if (http_code >= 300 && http_code < 400) {
            printf("\r\n[HTTP %d Redirect]\r\n", http_code);
            if (locbuf[0]) printf("Nuovo URL: %s\r\n", locbuf);
            fflush(stdout);
            quit_flag = 1;
        } else {
            printf("[HTTP %d]\r\n----------------------------------------------------------------------\r\n", http_code);
            fflush(stdout);
            line_cnt += 2;
            state = ST_TEXT;
        }
        return;
    }

    if (starts_with(hdr_line, "http/") && strlen(hdr_line) >= 12) {
        http_code = atoi(hdr_line + 9);
    } else if (starts_with(hdr_line, "location:")) {
        p = hdr_line + 9;
        while (*p == ' ') p++;
        strncpy(locbuf, p, 127);
        locbuf[127] = '\0';
    }
    hline_idx = 0;
}

int is_ent_char(c)
unsigned char c;
{
    return ((c >= '0' && c <= '9') ||
            (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') ||
            c == '#');
}

void handle_byte(c)
unsigned char c;
{
    char *ep;

    if (state == ST_HTTP_HDR) {
        handle_hdr_char(c);
        return;
    }

    if (state == ST_SKIP_BLOCK) {
        if (c == '<') {
            tag_idx = 0;
        } else if (c == '>') {
            tagbuf[tag_idx] = '\0';
            norm_tag();
            if (strcmp(tagbuf, "/script") == 0 || strcmp(tagbuf, "/style") == 0) {
                state = ST_TEXT;
            }
            tag_idx = 0;
        } else if (tag_idx < 30 && c != ' ' && c != '\n' && c != '\r') {
            tagbuf[tag_idx++] = c;
        }
        return;
    }

    if (state == ST_TAG) {
        if (c == '>') {
            if (tag_idx <= 30) tagbuf[tag_idx] = '\0';
            process_tag();
            state = ST_TEXT;
        } else if (tag_idx == 0 && (c == ' ' || c == '\n' || c == '\r')) {
            /* Ignora spazi iniziali dentro < ... > */
        } else if (c == ' ' || c == '\n' || c == '\r') {
            if (tag_idx <= 30) tagbuf[tag_idx] = '\0';
            tag_idx = 31;
        } else if (tag_idx < 30) {
            tagbuf[tag_idx++] = c;
        }
        return;
    }

    if (state == ST_ENTITY) {
        if (c == ';') {
            entbuf[ent_idx] = '\0';
            out_char((char)decode_entity(entbuf));
            state = ST_TEXT;
        } else if (ent_idx < 10 && is_ent_char(c)) {
            entbuf[ent_idx++] = c;
        } else {
            out_char('&');
            entbuf[ent_idx] = '\0';
            ep = entbuf;
            while (*ep) out_char(*ep++);
            out_char(c);
            state = ST_TEXT;
        }
        return;
    }

    if (c == '<') {
        tag_idx = 0;
        state = ST_TAG;
    } else if (c == '&') {
        ent_idx = 0;
        state = ST_ENTITY;
    } else {
        out_char(c);
    }
}

main(argc, argv)
int argc;
char **argv;
{
    char *path;
    char *colon;
    unsigned char st, to_read, n, i;
    unsigned int avail, idle_loops;
    char pathbuf[128];

    if (argc < 2) {
        printf("Uso: NWEB <host[:porta]> [percorso]\r\nEs.: NWEB frogfind.com /\r\n");
        return;
    }

    if (strchr(argv[1], ':') == NULL) {
        sprintf(hostport, "%s:80", argv[1]);
    } else {
        strncpy(hostport, argv[1], 79);
        hostport[79] = '\0';
    }

    strcpy(host_only, hostport);
    colon = strchr(host_only, ':');
    if (colon) *colon = '\0';

    if (argc >= 3) {
        strcpy(pathbuf, argv[2]);
    } else {
        printf("Percorso (Invio per /): ");
        fflush(stdout);
        gets(pathbuf);
        if (pathbuf[0] == '\0') strcpy(pathbuf, "/");
    }
    path = pathbuf;

    printf("Connessione a http://%s%s ...\r\n", host_only, path);
    fflush(stdout);

    if (net_open(hostport) != NET_ERR_OK) {
        printf("Errore: DNS o connessione fallita verso %s\r\n", hostport);
        return;
    }

    sprintf(req, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: Mozilla/4.0 (CP/M; Z80)\r\nConnection: close\r\n\r\n",
            path, host_only);
    send_str(req);

    locbuf[0] = '\0';
    line_cnt = 1;
    idle_loops = 0;

    while (!quit_flag) {
        net_status(&st, &avail);
        if (avail > 0) {
            idle_loops = 0;
            to_read = (avail > 128) ? 128 : (unsigned char)avail;
            n = net_read(rxbuf, to_read);
            for (i = 0; i < n && !quit_flag; i++) {
                handle_byte(rxbuf[i]);
            }
            fflush(stdout);
        } else if (st == NET_ST_CLOSED || st == NET_ST_ERROR) {
            break;
        } else {
            idle_loops++;
            if (idle_loops > 15000) {
                printf("\r\n[Timeout: nessuna risposta dal server]\r\n");
                break;
            }
        }
    }

    net_close();
    printf("\r\n----------------------------------------------------------------------\r\n[Fine pagina]\r\n");
}

