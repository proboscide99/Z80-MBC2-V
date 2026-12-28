#include <avr/io.h>
#include <Arduino.h>
#include "w5500.h"
#include <avr/wdt.h>

#define   DEBUG             1                             // Debug: 0 = Off, 1 = Light, 2+ = Exhaustive

// ---------------------------------------------------------
//  LOCAL FUNCTIONS
// ---------------------------------------------------------
static uint8_t spiTransfer(uint8_t);

// ---------------------------------------------------------
// VARIABLES
// ---------------------------------------------------------
bool eth_ok = false;
NetConfig netcfg;

// ---------------------------------------------------------
//  W5500 chip check
//  Sets 'eth_ok' true if success.
//
//  NOTE: The caller should set MOSI/SCK as outputs
//        before calling this function.
//
// ---------------------------------------------------------
void w5500_check(void)
{
  eth_ok = false;

  // SPI enable, master, mode 0, F_CPU/2 (may be overridden by sd-card init)
  SPCR = (1 << SPE) | (1 << MSTR);
  SPSR = (1 << SPI2X);

  // Reset chip
  wizWrite(MR, 0x00, 0x80);
  delay(100);

  uint8_t ver = wizRead(0x0039, 0x00);                                          // read VERSIONR (0x0039, block 0)

  if (ver != 0x04)
  {
    Serial.print(F("[ERR] W5500 not found! VERSIONR = "));
    Serial.println(ver, HEX);
    return;
  }

  eth_ok = true;
}


// ---------------------------------------------------------
//  W5500 SOFTWARE RESET
// ---------------------------------------------------------
bool w5500_software_reset()
{
#if DEBUG > 0
  Serial.println(F("[W5500] W5500 reset"));
#endif

  // Reset chip
  wizWrite(MR, 0x00, 0x80);

  uint32_t t0 = millis();
  bool success = false;
  while (millis() - t0 < 500)                                                   // Timeout di 500ms
  {
    if ((wizRead(MR, 0x00) & 0x80) == 0x00)
    {
      success = true;
      break;
    }
  }
  delay(20);

  if (!success)
  {
    Serial.println(F("[W5500] W5500 reset ERROR"));
  }
  else
  {
    // MAC
    wizBurstWrite(SHAR0, 0x00, netcfg.mac, 6);

    // IP
    wizBurstWrite(SIPR0, 0x00, netcfg.ip, 4);

    // Subnet
    wizBurstWrite(SUBR0, 0x00, netcfg.netmask, 4);

    // Gateway
    wizBurstWrite(GAR0, 0x00, netcfg.gateway, 4);

    // Timeout (RTR) (*100us per cui 2000 = 200ms)
    wizWrite16(RTR0, 0x00, netcfg.tcpTimeout); 

    // Retries (RCR)
    wizWrite(RCR, 0x00, netcfg.retries);

#if DEBUG > 0
    Serial.println(F("[W5500] W5500 reset OK"));
#endif
  }

  return success;
}


// ---------------------------------------------------------
//  SPI LOW LEVEL
// ---------------------------------------------------------
uint8_t wizRead(uint16_t addr, uint8_t block_shifted)
{
  ETH_SELECT();
  spiTransfer(addr >> 8);
  spiTransfer(addr & 0xFF);
//  spiTransfer((block << 3) | 0x00);
  spiTransfer(block_shifted | 0x00);
  uint8_t data = spiTransfer(0x00);
  ETH_DESELECT();
  return data;
}

uint16_t wizRead16(uint16_t addr, uint8_t block_shifted)
{
  ETH_SELECT();
  spiTransfer(addr >> 8);
  spiTransfer(addr & 0xFF);
//  spiTransfer((block << 3) | 0x00);
  spiTransfer(block_shifted);
  uint16_t data = (uint16_t)spiTransfer(0x00) << 8;                             // MSB
  data |= spiTransfer(0x00);                                                    // LSB
  ETH_DESELECT();
  return data;
}

void wizBurstRead(uint16_t addr, uint8_t block_shifted, uint8_t *buf, uint16_t len)
{
  ETH_SELECT();
  spiTransfer(addr >> 8);
  spiTransfer(addr & 0xFF);
  spiTransfer(block_shifted);

  for (uint16_t i = 0; i < len; i++)
    buf[i] = spiTransfer(0x00);

  ETH_DESELECT();
}

void wizWrite(uint16_t addr, uint8_t block_shifted, uint8_t data)
{
  ETH_SELECT();
  spiTransfer(addr >> 8);
  spiTransfer(addr & 0xFF);
//  spiTransfer((block << 3) | 0x04);
  spiTransfer(block_shifted | 0x04);
  spiTransfer(data);
  ETH_DESELECT();
}

void wizWrite16(uint16_t addr, uint8_t block_shifted, uint16_t data)
{
  ETH_SELECT();
  spiTransfer(addr >> 8);
  spiTransfer(addr & 0xFF);
//  spiTransfer((block << 3) | 0x04);
  spiTransfer(block_shifted | 0x04);
  spiTransfer(data >> 8);                                                       // MSB
  spiTransfer(data & 0xFF);                                                     // LSB
  ETH_DESELECT();
}

void wizBurstWrite(uint16_t addr, uint8_t block_shifted, const uint8_t *buf, uint16_t len)
{
  ETH_SELECT();

  // Indirizzo di partenza
  spiTransfer(addr >> 8);
  spiTransfer(addr & 0xFF);

  // Control byte: block + write + VDM (auto-increment)
  spiTransfer(block_shifted | 0x04);
//  spiTransfer((block << 3) | 0x04);

  // Scrittura sequenziale
  for (uint16_t i = 0; i < len; i++)
    spiTransfer(buf[i]);

  ETH_DESELECT();
}

// ---------------------------------------------------------
//  SHARED SOCKET HELPERS
// ---------------------------------------------------------
uint8_t w5500_socket_state(uint8_t sn)
{
  return wizRead(Sn_SR, S_REG(sn));
}

bool w5500_wait_command(uint8_t sn, uint16_t timeout_ms)
{
  uint32_t start = millis();
  while (wizRead(Sn_CR, S_REG(sn)) != 0) {
    if (millis() - start >= timeout_ms)
      return false;
  }
  return true;
}

bool w5500_close_socket(uint8_t sn, uint16_t timeout_ms)
{
  wizWrite(Sn_CR, S_REG(sn), CR_CLOSE);
  return w5500_wait_command(sn, timeout_ms);
}

uint8_t w5500_disconnect_socket(uint8_t sn, uint16_t command_timeout_ms,
                                uint16_t wait_closed_ms)
{
  uint8_t result = 0;

  // DISCON is unnecessary for an already closed socket. If issued, only wait
  // for the state transition after the command has completed successfully.
  if (w5500_socket_state(sn) != SOCK_CLOSED) {
    wizWrite(Sn_CR, S_REG(sn), CR_DISCON);
    if (!w5500_wait_command(sn, command_timeout_ms)) {
      result |= W5500_DISCON_CMD_TIMEOUT;
    } else {
      uint32_t start = millis();
      while (w5500_socket_state(sn) != SOCK_CLOSED) {
        if (millis() - start >= wait_closed_ms) {
          result |= W5500_DISCON_STATE_TIMEOUT;
          break;
        }
      }
    }
  }

  // Always issue CLOSE to force local cleanup, even after a graceful timeout.
  if (!w5500_close_socket(sn, command_timeout_ms))
    result |= W5500_CLOSE_CMD_TIMEOUT;

  return result;
}

int8_t w5500_tcp_listen(uint8_t sn, uint16_t port, uint8_t keepalive, uint16_t timeout_ms)
{
  if (!w5500_close_socket(sn, timeout_ms))
    return -1;

  wizWrite(Sn_MR, S_REG(sn), MR_TCP);
  wizWrite16(Sn_PORT, S_REG(sn), port);
  wizWrite(Sn_CR, S_REG(sn), CR_OPEN);
  if (!w5500_wait_command(sn, timeout_ms))
    return -1;
  if (w5500_socket_state(sn) != SOCK_INIT)
    return -2;

  wizWrite(Sn_KPALVTR, S_REG(sn), keepalive);                  // Zero explicitly disables keep-alive

  wizWrite(Sn_CR, S_REG(sn), CR_LISTEN);
  if (!w5500_wait_command(sn, timeout_ms))
    return -1;
  return w5500_socket_state(sn) == SOCK_LISTEN ? 0 : -3;
}

int8_t w5500_tcp_connect(uint8_t sn, uint16_t local_port, const uint8_t dest_ip[4], uint16_t dest_port, uint16_t timeout_ms)
{
  if (!w5500_close_socket(sn, timeout_ms))
    return -1;

  wizWrite(Sn_MR, S_REG(sn), MR_TCP);
  wizWrite16(Sn_PORT, S_REG(sn), local_port);
  wizWrite(Sn_CR, S_REG(sn), CR_OPEN);
  if (!w5500_wait_command(sn, timeout_ms))
    return -1;
  if (w5500_socket_state(sn) != SOCK_INIT)
    return -2;

  wizBurstWrite(Sn_DIPR, S_REG(sn), dest_ip, 4);
  wizWrite16(Sn_DIPR + 4, S_REG(sn), dest_port); // Sn_DPORT (0x0010)

  wizWrite(Sn_CR, S_REG(sn), CR_CONNECT);
  if (!w5500_wait_command(sn, timeout_ms))
    return -1;

  return 0;
}

// ---------------------------------------------------------
// RETURNS TRUE IF SPI BUS IS NOT BUSY ON SD-CARD
//
// This check was mandatory with petitFS because a transfer
// could have been broken down into multiple small accesses
// with CS kept active between them.
// ---------------------------------------------------------
bool w5500_spi_bus_available(void)
{
  // Match both the output latch and the physical pin
  return ((SS_PORT & SS_PINPORT) & (1 << SS_PIN)) != 0;
}

uint8_t spiTransfer(uint8_t data)
{
  SPDR = data;
  while (!(SPSR & (1 << SPIF)));
  return SPDR;
}
