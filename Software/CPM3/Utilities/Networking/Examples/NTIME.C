/* NTIME.C - Sync DS3231 RTC via HTTP Date: header (HI-TECH C v3.09)
 * Usage: NTIME [host:port]   (default: example.com:80)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys.h>
#include "net.h"

#define PORT_DATA       0x00
#define PORT_OPCODE     0x01
#define OP_SETDATETIME  0x52
#define OP_GETDATETIME  0x84

unsigned char rxbuf[128];
char req[128];
char line[128];
char hostport[80];
char host_only[64];

char *months = "JanFebMarAprMayJunJulAugSepOctNovDec";
char *days   = "SunMonTueWedThuFriSat";

int mdays[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

int parse_month(s)
char *s;
{
    int m;
    for (m = 0; m < 12; m++) {
        if (strncmp(s, months + (m * 3), 3) == 0) return m + 1;
    }
    return 1;
}

int parse_wday(s)
char *s;
{
    int d;
    for (d = 0; d < 7; d++) {
        if (strncmp(s, days + (d * 3), 3) == 0) return d + 1;
    }
    return 1;
}

/* Italy timezone offset: +1 (CET) or +2 (CEST, last Sun Mar -> last Sun Oct) */
int italy_tz_offset(day, month, hour, wday)
int day, month, hour, wday;
{
    int last_sun;

    if (month < 3 || month > 10) return 1;
    if (month > 3 && month < 10) return 2;

    last_sun = day - (wday - 1);
    while (last_sun + 7 <= 31) last_sun += 7;

    if (month == 3) {
        if (day > last_sun) return 2;
        if (day == last_sun && hour >= 1) return 2;
        return 1;
    } else {
        if (day < last_sun) return 2;
        if (day == last_sun && hour < 1) return 2;
        return 1;
    }
}

void set_rtc(sec, min, hour, day, month, year)
int sec, min, hour, day, month, year;
{
    outp(PORT_OPCODE, OP_SETDATETIME);
    outp(PORT_DATA, (unsigned char)sec);
    outp(PORT_DATA, (unsigned char)min);
    outp(PORT_DATA, (unsigned char)hour);
    outp(PORT_DATA, (unsigned char)day);
    outp(PORT_DATA, (unsigned char)month);
    outp(PORT_DATA, (unsigned char)(year % 100));
}

void print_rtc(label)
char *label;
{
    unsigned char r_sec, r_min, r_hour, r_day, r_mon, r_yr, r_temp;

    outp(PORT_OPCODE, OP_GETDATETIME);
    r_sec  = inp(PORT_DATA);
    r_min  = inp(PORT_DATA);
    r_hour = inp(PORT_DATA);
    r_day  = inp(PORT_DATA);
    r_mon  = inp(PORT_DATA);
    r_yr   = inp(PORT_DATA);
    r_temp = inp(PORT_DATA);

    printf("%s: %02d/%02d/20%02d %02d:%02d:%02d (Temp: %d C)\r\n",
           label, r_day, r_mon, r_yr, r_hour, r_min, r_sec, (char)r_temp);
}

main(argc, argv)
int argc;
char **argv;
{
    char *colon;
    unsigned char st, to_read, n, i, c;
    unsigned int avail, loops;
    int lidx, found, tz;
    int sec, min, hour, day, month, year, wday, maxd;

    if (argc >= 2) {
        if (strchr(argv[1], ':') == NULL) sprintf(hostport, "%s:80", argv[1]);
        else { strncpy(hostport, argv[1], 79); hostport[79] = '\0'; }
    } else {
        strcpy(hostport, "example.com:80");
    }

    strcpy(host_only, hostport);
    colon = strchr(host_only, ':');
    if (colon) *colon = '\0';

    print_rtc("Current DS3231 RTC");

    printf("Syncing time via HTTP (%s)...\r\n", hostport);
    fflush(stdout);

    if (net_open(hostport) != NET_ERR_OK) {
        printf("Error: connection failed.\r\n");
        return;
    }

    sprintf(req, "HEAD / HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", host_only);
    net_write((unsigned char *)req, (unsigned char)strlen(req));

    lidx = 0;
    found = 0;
    loops = 0;

    while (!found && loops < 15000) {
        net_status(&st, &avail);
        if (avail > 0) {
            loops = 0;
            to_read = (avail > 128) ? 128 : (unsigned char)avail;
            n = net_read(rxbuf, to_read);
            for (i = 0; i < n && !found; i++) {
                c = rxbuf[i];
                if (c == '\r') continue;
                if (c == '\n') {
                    line[lidx] = '\0';
                    if (strncmp(line, "Date: ", 6) == 0 && strlen(line) >= 31) {
                        wday  = parse_wday(line + 6);
                        day   = atoi(line + 11);
                        month = parse_month(line + 14);
                        year  = atoi(line + 18);
                        hour  = atoi(line + 23);
                        min   = atoi(line + 26);
                        sec   = atoi(line + 29);
                        found = 1;
                    }
                    lidx = 0;
                } else if (lidx < 126) {
                    line[lidx++] = c;
                }
            }
        } else if (st == NET_ST_CLOSED || st == NET_ST_ERROR) {
            break;
        } else {
            loops++;
        }
    }

    net_close();

    if (!found) {
        printf("Error: Date header not found.\r\n");
        return;
    }

    printf("UTC received: %02d/%02d/%04d %02d:%02d:%02d\r\n",
           day, month, year, hour, min, sec);

    tz = italy_tz_offset(day, month, hour, wday);
    hour += tz;
    if (hour >= 24) {
        hour -= 24;
        day++;
        maxd = mdays[month - 1];
        if (month == 2 && (year % 4) == 0) maxd = 29;
        if (day > maxd) {
            day = 1;
            month++;
            if (month > 12) { month = 1; year++; }
        }
    }

    set_rtc(sec, min, hour, day, month, year);
    print_rtc("Updated DS3231 RTC");
}

