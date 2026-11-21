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

uint8_t spiTransfer(uint8_t data)
{
  SPDR = data;
  while (!(SPSR & (1 << SPIF)));
  return SPDR;
}
