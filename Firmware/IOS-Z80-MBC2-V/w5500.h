#ifndef W5500_H
#define W5500_H

#include <stdint.h>

#define NETCFG_MAGIC            42
#define NETCFG_SOCK0_PWDLEN     20

// ---------------------------------------------------------
//  DEFINIZIONI HARDWARE
// ---------------------------------------------------------
#define ETH_CS_                 11        // PD3 pin 17   ETH SPI CHIP SELECT (active low)
#define ETH_CS_PORT             PORTD     // ETH_CS_ port register
#define ETH_CS_PIN              3

#define ETH_SELECT()            (ETH_CS_PORT &= ~(1 << ETH_CS_PIN))
#define ETH_DESELECT()          (ETH_CS_PORT |=  (1 << ETH_CS_PIN))

#define SS_                     4         // PB4 pin 5    SD SPI CHIP SELECT (active low)
#define SS_PORT                 PORTB     // SS_ port register
#define SS_PINPORT              PINB      // SS_ physical electrical pin state register
#define SS_PIN                  4

// ---------------------------------------------------------
//  W5500 COMMON REGISTERS
// ---------------------------------------------------------
#define MR                  0x0000
#define GAR0                0x0001
#define SUBR0               0x0005
#define SHAR0               0x0009
#define SIPR0               0x000F
#define RTR0                0x0019                        // Retry Time-value Register (MSB)
#define RCR                 0x001B                        // Retry Count Register
// ---------------------------------------------------------
//  SOCKET REGISTERS
// ---------------------------------------------------------
#define Sn_MR               0x0000
#define Sn_CR               0x0001
#define Sn_SR               0x0003
#define Sn_PORT             0x0004
#define Sn_DIPR             0x000C

#define Sn_RXBUF_SIZE       0x001E
#define Sn_TXBUF_SIZE       0x001F

#define Sn_TX_FSR           0x0020
#define Sn_TX_RD            0x0022
#define Sn_TX_WR            0x0024

#define Sn_RX_RSR           0x0026
#define Sn_RX_RD            0x0028
#define Sn_RX_WR            0x002A

#define Sn_KPALVTR          0x002F

// ---------------------------------------------------------
//  BUFFER SIZE DEFS AND MASKS
//  2 SOCKET: MAX 8KB;
//  4 SOCKET: MAX 4KB;
//  8 SOCKET: MAX 2KB.
// ---------------------------------------------------------
#define S_TXBUF_MASK       0x0FFF                         // 4KB
#define S_RXBUF_MASK       0x0FFF                         // 4KB
#define BUF_SIZE_4K         0x04

// ---------------------------------------------------------
//  BLOCK SELECT PER SOCKET n
// ---------------------------------------------------------
//#define S_REG(sn)   (((uint8_t)(sn) << 2) + 1)
//#define S_TXB(sn)   (((uint8_t)(sn) << 2) + 2)
//#define S_RXB(sn)   (((uint8_t)(sn) << 2) + 3)

#define S_REG(sn)   ((((uint8_t)(sn) << 2) + 1) << 3)
#define S_TXB(sn)   ((((uint8_t)(sn) << 2) + 2) << 3)
#define S_RXB(sn)   ((((uint8_t)(sn) << 2) + 3) << 3)
/*
  00000 Selects Common Register.
  00001 Selects Socket 0 Register
  00010 Selects Socket 0 TX Buffer
  00011 Selects Socket 0 RX Buffer
  00100 Reserved
  00101 Selects Socket 1 Register
  00110 Selects Socket 1 TX Buffer
  00111 Selects Socket 1 RX Buffer
  01000 Reserved
  [...]
  11101 Selects Socket 7 Register
  11110 Selects Socket 7 TX Buffer
  11111 Selects Socket 7 RX Buffer

  Prima della trasmissione del byte, questi valori vengono shiftati << 3, portando a questi indirizzi finali sul byte SPI:

  Socket 0: Registers=0x08, TX=0x10, RX=0x18
  Socket 1: Registers=0x28, TX=0x30, RX=0x38
  Socket 2: Registers=0x48, TX=0x50, RX=0x58
  Socket 3: Registers=0x68, TX=0x70, RX=0x78
  Socket 4: Registers=0x88, TX=0x90, RX=0x98
  Socket 5: Registers=0xA8, TX=0xB0, RX=0xB8
  Socket 6: Registers=0xC8, TX=0xD0, RX=0xD8
  Socket 7: Registers=0xE8, TX=0xF0, RX=0xF8

  Pertanto definiamo le costanti gia' shiftate << 3 nella formula, cosi' risparmiamo di farlo fare al processore.
*/

// ---------------------------------------------------------
// Socket Status Register values (Sn_SR)
// ---------------------------------------------------------
#define SOCK_CLOSED         0x00
#define SOCK_INIT           0x13
#define SOCK_LISTEN         0x14
#define SOCK_SYNSENT        0x15
#define SOCK_SYNRECV        0x16
#define SOCK_ESTABLISHED    0x17
#define SOCK_FIN_WAIT       0x18
#define SOCK_CLOSING        0x1A
#define SOCK_TIME_WAIT      0x1B
#define SOCK_CLOSE_WAIT     0x1C
#define SOCK_LAST_ACK       0x1D
#define SOCK_UDP            0x22
#define SOCK_IPRAW          0x32
#define SOCK_MACRAW         0x42
#define SOCK_PPPOE          0x5F

// ---------------------------------------------------------
// Socket Command Register values (Sn_CR)
// ---------------------------------------------------------
#define CR_OPEN             0x01
#define CR_LISTEN           0x02
#define CR_DISCON           0x08
#define CR_CLOSE            0x10
#define CR_SEND             0x20
#define CR_RECV             0x40

// ---------------------------------------------------------
// Socket Mode Register values (Sn_MR)
// ---------------------------------------------------------
#define MR_TCP              0x01

// ---------------------------------------------------------
// STRUCTURES
// ---------------------------------------------------------

struct NetConfig {                        // check EE available space (EEPROM_NETCFG_ADDR) (90 bytes) when adding members
    uint8_t mac[6];
    uint8_t ip[4];
    uint8_t netmask[4];
    uint8_t gateway[4];
    uint8_t trusted_proxy[4];
    uint8_t dns1[4];
    uint8_t dns2[4];
    uint16_t tcpTimeout;
    uint8_t retries;
    char sock0_password[NETCFG_SOCK0_PWDLEN + 1];
    uint8_t magic;
};

// ---------------------------------------------------------
//  PUBLIC FUNCTION PROTOTYPES
// ---------------------------------------------------------
void w5500_check(void);
void w5500_init(void);
bool w5500_software_reset(void);
uint8_t wizRead(uint16_t, uint8_t);
uint16_t wizRead16(uint16_t, uint8_t);
void wizBurstRead(uint16_t, uint8_t, uint8_t *, uint16_t);
void wizWrite(uint16_t, uint8_t block, uint8_t);
void wizWrite16(uint16_t, uint8_t block, uint16_t);
void wizBurstWrite(uint16_t, uint8_t, const uint8_t *, uint16_t);


#endif
