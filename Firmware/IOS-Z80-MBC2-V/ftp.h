#ifndef FTP_H
#define FTP_H

#include <stdint.h>

// -----------------------------------------------------------------------------------
// DEFINES
//
// FTP control/data use W5500 sockets 4 and 5 (the fifth and sixth hardware sockets).
// -----------------------------------------------------------------------------------
#define FTP_CONTROL_SOCKET  4
#define FTP_DATA_SOCKET     5
#define FTP_CONTROL_PORT    21
#define FTP_PASSIVE_PORT    2021

#define FTP_W5500_BUF_SIZE  W5500_BUFFER_SIZE_2K
#define FTP_DATA_MASK       0x07FF
#define FTP_CONTROL_MASK    0x07FF

#define FTP_LINE_SIZE       128
#define FTP_REPLY_SIZE      128
#define FTP_PATH_SIZE       96
#define FTP_COMMAND_BUDGET  96
#define FTP_DATA_TIMEOUT    30000UL
#define FTP_DATA_CAPACITY   2048


// ---------------------------------------------------------
//  PUBLIC FUNCTION PROTOTYPES
// ---------------------------------------------------------
void FTP_init(void);
void FTP_handler(void);
void FTP_stop(void);

#endif
