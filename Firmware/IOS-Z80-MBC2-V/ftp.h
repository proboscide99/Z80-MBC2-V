#ifndef FTP_H
#define FTP_H

#include <stdint.h>

// -----------------------------------------------------------------------------------
// FTP control/data use W5500 sockets 4 and 5 (the fifth and sixth hardware sockets).
// Socket numbers 0..3 are reserved for Telnet.
// -----------------------------------------------------------------------------------
#define FTP_CONTROL_SOCKET  4
#define FTP_DATA_SOCKET     5
#define FTP_CONTROL_PORT    21
#define FTP_PASSIVE_PORT    2021

// ---------------------------------------------------------
//  PUBLIC FUNCTION PROTOTYPES
// ---------------------------------------------------------
void FTP_init(void);
void FTP_handler(void);
void FTP_stop(void);

#endif
