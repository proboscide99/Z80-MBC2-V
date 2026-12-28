/* NWTHR.C - Resilient Plain-text HTTP Weather client via wttr.in (HI-TECH C v3.09)
 * Auto-detects Citadel caller's public IP via IOS opcode 0xC7 (Socket 1 / 0),
 * resolves City, Country via ip-api.com (HTTP port 80) without showing IPs,
 * and validates HTTP 200 status codes with graceful fallbacks.
 * Usage: NWTHR [city_or_ip]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/*#include <cpm.h>      */
#include <sys.h>
#include "net.h"

extern int bdos();

#define PORT_DATA           0x00
#define PORT_OPCODE         0x01
#define OP_SELTELNETSOCKET  0x43
#define OP_GETTELNETSTAT03  0xC2
#define OP_ETHREMOTEIP      0xC7

unsigned char rxbuf[128];
char req[256];
char status_line[96];
char target[64];
char raw_ip[24];
char city_query[64];
char loc_name[80];
char path[96];

int user_aborted()
{
    int ch;
    ch = bdos(6, 0xFF);
    return (ch == 0x03 || ch == 0x18 || ch == 0x1B);
}

int is_http_200(line)
char *line;
{
    if (strncmp(line, "HTTP/1.", 7) != 0) return 0;
    return (strncmp(line + 8, " 200", 4) == 0);
}

int is_ip_string(s)
char *s;
{
    int dots;
    dots = 0;
    while (*s) {
        if (*s == '.') dots++;
        else if (*s < '0' || *s > '9') return 0;
        s++;
    }
    return (dots == 3);
}

int is_public_ip(ip)
unsigned char *ip;
{
    if (ip[0] == 0 || ip[0] == 127) return 0;
    if (ip[0] == 10) return 0;
    if (ip[0] == 192 && ip[1] == 168) return 0;
    if (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) return 0;
    return 1;
}

/* Reads caller's public IP from Socket 1 (Citadel) or Socket 0 (console bridge) */
int get_caller_ip(out_str)
char *out_str;
{
    unsigned char stat, sn, pstate;
    unsigned char ip[4];
    int i;

    outp(PORT_OPCODE, OP_GETTELNETSTAT03);
    stat = inp(PORT_DATA);

    for (sn = 1; sn <= 1; sn--) {
        if (stat & (1 << ((sn * 2) + 1))) {
            outp(PORT_OPCODE, OP_SELTELNETSOCKET);
            outp(PORT_DATA, sn);

            outp(PORT_OPCODE, OP_ETHREMOTEIP);
            for (i = 0; i < 4; i++) ip[i] = inp(PORT_DATA);
            pstate = inp(PORT_DATA);

            if (pstate != 1 && is_public_ip(ip)) {
                sprintf(out_str, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
                return 1;
            }
        }
        if (sn == 0) break;
    }
    return 0;
}

/* Resolves IPv4 to "City, Country" via http://ip-api.com<ip>?fields=country,city */
int resolve_ip_location(ip_str, out_city, out_display)
char *ip_str;
char *out_city;
char *out_display;
{
    unsigned char st, to_read, n, i, c;
    unsigned int avail, loops;
    int hdr_done, first_line, http_ok, blank_cnt, line_no, idx;
    char country[40];

    if (net_open("ip-api.com:80") != NET_ERR_OK) return 0;

    sprintf(req, "GET /line/%s?fields=country,city HTTP/1.0\r\nHost: ip-api.com\r\nConnection: close\r\n\r\n", ip_str);
    net_write((unsigned char *)req, (unsigned char)strlen(req));

    hdr_done = 0;
    first_line = 1;
    http_ok = 0;
    blank_cnt = 0;
    line_no = 0;
    idx = 0;
    loops = 0;
    out_city[0] = '\0';
    country[0] = '\0';

    while (loops < 10000) {
        if (user_aborted()) {
            net_close();
            return 0;
        }
        net_status(&st, &avail);
        if (avail > 0) {
            loops = 0;
            to_read = (avail > 128) ? 128 : (unsigned char)avail;
            n = net_read(rxbuf, to_read);
            for (i = 0; i < n; i++) {
                c = rxbuf[i];
                if (!hdr_done) {
                    if (c == '\r') continue;
                    if (c == '\n') {
                        if (first_line) {
                            status_line[idx] = '\0';
                            first_line = 0;
                            if (!is_http_200(status_line)) {
                                net_close();
                                return 0;
                            }
                            http_ok = 1;
                            idx = 0;
                        }
                        blank_cnt++;
                        if (blank_cnt >= 2) hdr_done = 1;
                    } else {
                        blank_cnt = 0;
                        if (first_line && idx < 94) status_line[idx++] = (char)c;
                    }
                } else if (http_ok) {
                    if (c == '\r') continue;
                    if (c == '\n') {
                        if (line_no == 0) country[idx] = '\0';
                        else if (line_no == 1) out_city[idx] = '\0';
                        line_no++;
                        idx = 0;
                    } else if (line_no == 0 && idx < 38) {
                        country[idx++] = (char)c;
                    } else if (line_no == 1 && idx < 62) {
                        out_city[idx++] = (char)c;
                    }
                }
            }
        } else if (st == NET_ST_CLOSED || st == NET_ST_ERROR) {
            break;
        } else {
            loops++;
        }
    }

    net_close();
    if (!http_ok || out_city[0] == '\0') return 0;
    if (country[0] != '\0') sprintf(out_display, "%s, %s", out_city, country);
    else strcpy(out_display, out_city);
    return 1;
}

/* Fetches and prints weather from wttr.in. Returns 1 on HTTP 200 success, 0 on error */
int fetch_wttr(query, hide_first_line)
char *query;
int hide_first_line;
{
    unsigned char st, to_read, n, i, c;
    unsigned int avail, loops;
    int hdr_done, first_line, http_ok, blank_cnt, skipped_body_line, idx, printed;
    char *p;
    char *d;

    p = query;
    d = path;
    *d++ = '/';
    while (*p && (d - path) < 80) {
        if (*p == ' ') *d++ = '+';
        else *d++ = *p;
        p++;
    }
    strcpy(d, "?0&T&q");

    if (net_open("wttr.in:80") != NET_ERR_OK) return 0;

    sprintf(req, "GET %s HTTP/1.0\r\nHost: wttr.in\r\nUser-Agent: curl/7.68.0\r\nConnection: close\r\n\r\n", path);
    net_write((unsigned char *)req, (unsigned char)strlen(req));

    hdr_done = 0;
    first_line = 1;
    http_ok = 0;
    blank_cnt = 0;
    skipped_body_line = 0;
    idx = 0;
    printed = 0;
    loops = 0;

    while (loops < 15000) {
        if (user_aborted()) {
            net_close();
            printf("\r\n[Aborted]\r\n");
            return 1;
        }
        net_status(&st, &avail);
        if (avail > 0) {
            loops = 0;
            to_read = (avail > 128) ? 128 : (unsigned char)avail;
            n = net_read(rxbuf, to_read);
            for (i = 0; i < n; i++) {
                c = rxbuf[i];
                if (!hdr_done) {
                    if (c == '\r') continue;
                    if (c == '\n') {
                        if (first_line) {
                            status_line[idx] = '\0';
                            first_line = 0;
                            if (!is_http_200(status_line)) {
                                net_close();
                                return 0;
                            }
                            http_ok = 1;
                            idx = 0;
                        }
                        blank_cnt++;
                        if (blank_cnt >= 2) hdr_done = 1;
                    } else {
                        blank_cnt = 0;
                        if (first_line && idx < 94) status_line[idx++] = (char)c;
                    }
                } else if (http_ok) {
                    if (hide_first_line && !skipped_body_line) {
                        if (c == '\n') skipped_body_line = 1;
                        continue;
                    }
                    if (c == '\n') putchar('\r');
                    putchar(c);
                    printed = 1;
                }
            }
            fflush(stdout);
        } else if (st == NET_ST_CLOSED || st == NET_ST_ERROR) {
            break;
        } else {
            loops++;
        }
    }

    net_close();
    return (http_ok && printed);
}

main(argc, argv)
int argc;
char **argv;
{
    int a, target_is_ip, ok;

    loc_name[0] = '\0';
    raw_ip[0] = '\0';

    if (argc >= 2) {
        target[0] = '\0';
        for (a = 1; a < argc; a++) {
            if (a > 1 && strlen(target) < 62) strcat(target, " ");
            strncat(target, argv[a], 63 - strlen(target));
        }
        target[63] = '\0';
    } else if (!get_caller_ip(target)) {
        strcpy(target, "Bomporto");
    }

    target_is_ip = is_ip_string(target);
    if (target_is_ip) {
        strcpy(raw_ip, target);
        if (resolve_ip_location(raw_ip, city_query, loc_name)) {
            strcpy(target, city_query);
            target_is_ip = 0;
            printf("Fetching weather for %s...\r\n\r\n", loc_name);
        } else {
            printf("Fetching weather for your location...\r\n\r\n");
        }
    } else {
        printf("Fetching weather for %s...\r\n\r\n", target);
    }
    fflush(stdout);

    ok = fetch_wttr(target, target_is_ip);

    /* Fallback 1: if ip-api city failed on wttr.in, retry using raw IP on wttr.in */
    if (!ok && raw_ip[0] != '\0' && !target_is_ip) {
        ok = fetch_wttr(raw_ip, 1);
    }

    /* Fallback 2: if caller IP lookup failed completely, fall back to Bomporto */
    if (!ok && raw_ip[0] != '\0' && strcmp(target, "Bomporto") != 0) {
        printf("Location unavailable, falling back to Bomporto...\r\n\r\n");
        fflush(stdout);
        ok = fetch_wttr("Bomporto", 0);
    }

    if (!ok) {
        printf("Weather service currently unavailable.\r\n");
    } else {
        printf("\r\n");
    }
}

