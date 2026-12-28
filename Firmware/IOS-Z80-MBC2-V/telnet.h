#ifndef TELNET_H
#define TELNET_H

#include <stdint.h>
#include "w5500.h"

// ---------------------------------------------------------
//  DEFINES
// ---------------------------------------------------------
#define MAX_TELNET_SESSIONS  2                      // Max simultaneous Telnet sessions (socket indices 0..N-1). Maximum is 4.
                                                    // If modified, check if 'TELNET_W5500_BUF_SIZE','TELNET_TXBUF_MASK' and 'TELNET_RXBUF_MASK'
                                                    // needs to be reduced to 2K.
                                                    // Also see and update notes in w5500.h at *** BUFFER SIZES ***

#define TELNET_SPECIAL_CMDS   "\r\nCommands available with Z80 in RUN state\r\n" \
                                "(\"E\" and \"R\" always enabled):\r\n\r\n" \
                                "[pwd]M  Back to Main Menu\r\n" \
                                "[pwd]Z  Z80 Hard Reset\r\n" \
                                "[pwd]I  Enable Tick INT\r\n" \
                                "[pwd]D  Disable Tick INT\r\n" \
                                "[pwd]E  Ethernet Reinit\r\n" \
                                "[pwd]R  Board Hard Reset\r\n\r\n"

#define TELNET_TX_BUF_SIZE      512                 // software FIFO size for TX buffer
#define TELNET_RX_BUF_SIZE      1280                // software FIFO size for RX buffer (enough for an incoming XMODEM-1K packet)
#define ZOMBIE_TIMEOUT          2400000UL           // 40 minutes base timeout

#define PROXYIPBUF_LEN          15

#define CMD_IDLE                0
#define CMD_MAIN_MENU           1
#define CMD_Z80_RESET           2
#define CMD_ENABLE_TICK_INT     3
#define CMD_DISABLE_TICK_INT    4

// ------------------------------------------------------------
//  BUFFER SIZE DEFS AND MASKS if no other sockets are in use:
//  2 SOCKET: MAX 8KB
//  4 SOCKET: MAX 4KB;
//  8 SOCKET: MAX 2KB.
// ------------------------------------------------------------
#define TELNET_TXBUF_MASK       0x0FFF                          // 4KB mask
#define TELNET_RXBUF_MASK       0x0FFF                          // 4KB mask
#define TELNET_W5500_BUF_SIZE   W5500_BUFFER_SIZE_4K

// ---------------------------------------------------------
//  BITS IN 'telnet_flags'
// ---------------------------------------------------------
#define TFLAG_RAW_MODE          1                               // '1' = RAW mode active
#define TFLAG_CON_BRIDGE        2                               // '1' = socket 0   : data from/to telnet is treated by IOS as received/sent from/to serial (remote console)
                                                                //     = socket >= 1: data received / sent is also forwarded to socket 0 / serial
#define TFLAG_DISCONNECT        4                               // '1' = client will be dropped
#define TFLAG_PURGETXONCONN     8                               // '1' = TX ring buffer is cleared on new connection
#define TFLAG_FORCE_NEGO_C_M    0x10                            // '1' = calls 'telnet_negotiate_character_mode' on any new connection, regardless of telnet / non telnet client type
#define TFLAG_LAST_CR           0x20                            // '1' = previous received byte was CR (0x0D)

// ---------------------------------------------------------
// STRUCTURES
// ---------------------------------------------------------
// Struttura sessione TELNET (multi-socket)
typedef struct {
    uint8_t   sn;                                               // socket number (0..7)
    uint16_t  port;                                             // TCP port

    uint8_t   last_state;                                       // SOCK_*
    uint8_t   telnet_cmd_state;
    uint8_t   telnet_flags;
    uint8_t   iac_state;
    uint8_t   last_iac_cmd;
    uint8_t   is_telnet;
    uint8_t   send_banner;
    uint8_t   send_iac;
    uint8_t   send_mini_iac;

    // timeout
    uint32_t  last_rx_time;
    uint32_t  timeout_val;

    // FIFO RX/TX
    uint8_t   rx_buf[TELNET_RX_BUF_SIZE];
    uint16_t  rx_head;
    uint16_t  rx_tail;

    uint8_t   tx_buf[TELNET_TX_BUF_SIZE];
    uint16_t  tx_head;
    uint16_t  tx_tail;

    uint8_t   remoteIP[4];

    // proxy message parser state machine (real caller IP)
    uint8_t proxy_state;                                        // 0 = IDLE, 1 = PARSING, 2 = DONE
    uint8_t proxy_ptr;
    uint8_t proxy_space_count;
    char proxy_ip_buf[PROXYIPBUF_LEN + 1];
} TelnetSession;

// ---------------------------------------------------------
//  PUBLIC FUNCTION PROTOTYPES
// ---------------------------------------------------------
void telnet_handler(void);
void telnet_tx_push(uint8_t, uint8_t);
bool telnetClientConnected(uint8_t);
void telnet_disconnect(TelnetSession *);
void telnet_struct_init(void);
int8_t telnet_socket_listen(TelnetSession *);
void telnet_regs_init(void);

#endif
