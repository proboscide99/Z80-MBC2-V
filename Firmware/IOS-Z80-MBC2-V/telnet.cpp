#include <avr/io.h>
#include <Arduino.h>
#include "telnet.h"
#include "w5500.h"
#include <avr/wdt.h>
#include "misc.h"

#define   DEBUG             1                             // Debug: 0 = Off, 1 = Light, 2+ = Exhaustive

// ---------------------------------------------------------
// PROXY state machine (real caller's IP detection)
// ---------------------------------------------------------
#define PROXYSTATE_IDLE     0
#define PROXYSTATE_PARSING  1
#define PROXYSTATE_PROXIED  2

const char PROXY_MAGIC[] = "PROXY TCP";

// ---------------------------------------------------------
//  LOCAL FUNCTIONS
// ---------------------------------------------------------
static uint8_t telnet_read_rx_byte(TelnetSession *, uint16_t);
static bool telnet_rx_push(TelnetSession *, uint8_t);
static void telnet_negotiate_character_mode(TelnetSession *);
static void telnet_write_char(TelnetSession *, uint8_t);
static void telnet_tx_pop(TelnetSession *);
static bool telnet_write_block(TelnetSession *, const uint8_t *, uint16_t);
static void systemResetSafe(void);
static void telnet_debug_regs(TelnetSession *);
static bool parse_ip_string(char*, uint8_t*);

// ---------------------------------------------------------
// VARIABLES
// ---------------------------------------------------------
TelnetSession telnet_sessions[MAX_TELNET_SESSIONS];

extern byte telnetSpecialCmds;
extern byte inTheMenu;
extern bool eth_ok;
extern NetConfig netcfg;

// ---------------------------------------------------------
//  INIT TELNET STRUCT
// ---------------------------------------------------------
void telnet_struct_init(void)
{
  for (uint8_t i = 0; i < MAX_TELNET_SESSIONS; i++) {
    TelnetSession *s = &telnet_sessions[i];

    s->sn = i;
    s->port = 2300+i;
    s->last_state       = SOCK_CLOSED;
    s->telnet_cmd_state = 0;
    s->telnet_flags     = 0;
    s->iac_state        = 0;
    s->last_iac_cmd     = 0;
    s->is_telnet        = false;
    s->send_banner      = true;
    s->send_iac         = false;                                                // don't send IAC by default
    s->send_mini_iac    = false;
    s->last_rx_time     = millis();
    s->timeout_val      = (i == 0) ? (ZOMBIE_TIMEOUT << 2) : ZOMBIE_TIMEOUT;    // timeout quadruplo per il socket 0

    s->rx_head = s->rx_tail = 0;
    s->tx_head = s->tx_tail = 0;

    s->proxy_state = PROXYSTATE_IDLE;
  }
}


// -------------------------------------------------------------
// Inizializzazione registri W5500 specifici per i socket telnet
// -------------------------------------------------------------
void telnet_regs_init(void)
{
  for (uint8_t i = 0; i < MAX_TELNET_SESSIONS; i++)
  {
    // Buffer: 4KB RX, 4KB TX
    wizWrite(Sn_RXBUF_SIZE, S_REG(i), TELNET_W5500_BUF_SIZE);
    wizWrite(Sn_TXBUF_SIZE, S_REG(i), TELNET_W5500_BUF_SIZE);
  }
}


// ---------------------------------------------------------
//  TCP TELNET SOCKET LISTEN
//
//  Returns:
//   0 = OK
//  -1 = Hardware error (SPI timeout reading Sn_CR register)
//  -2 = socket not in 'SOCK_INIT' state
//  -3 = socket not in 'SOCK_LISTEN' state
// ---------------------------------------------------------
int8_t telnet_socket_listen(TelnetSession *s)
{
//  telnet_debug_regs(s);                                                       // debug
//  SERIAL_PRINTF("rx_head %u, rx_tail %u\r\n", s->rx_head, s->rx_tail);        // debug

  s->rx_tail = s->rx_head;                                                      // discards any byte that could be in the circular buffer
                                                                                // if client suddenly drops the connection to "WAIT CLOSE"
/*
  uint16_t rx_wr = wizRead16(Sn_RX_WR, S_REG(s->sn));                           // alignment of RD/WR W5500 pointers is NOT needed
  wizWrite16(Sn_RX_RD, S_REG(s->sn), rx_wr);                                    // as it already does that when the socket is opened
  wizWrite(Sn_CR, S_REG(s->sn), CR_RECV);
  if (!w5500_wait_command(s->sn, 100))
  {
    SERIAL_PRINTF("[W5500] RECV timeout during flush on socket %u\r\n", s->sn);
//    return -4;
  }
*/

  int8_t result = w5500_tcp_listen(s->sn, s->port, 0x0C, 100);
  if (result == -1) {
    SERIAL_PRINTF("[W5500] Socket command timeout on socket %u\r\n", s->sn);
    return -1;
  }
  if (result == -2) {
    SERIAL_PRINTF("[W5500] SOCK_INIT error on socket %u\r\n", s->sn);
    return -2;
  }
  if (result == -3) {
    SERIAL_PRINTF("[W5500] SOCK_LISTEN error on socket %u\r\n", s->sn);
    return -3;
  }
  return 0;
}


// ---------------------------------------------------------
//  SOCKET POLLING AND TELNET PARSER
// ---------------------------------------------------------
void telnet_handler(void)
{
  if (!eth_ok)
    return;

  // ---------------------------------------------------------
  //  SPI ARBITRATION: avoid conflicts with SD card
  // ---------------------------------------------------------
  if (!w5500_spi_bus_available())
  {
#if DEBUG > 1
    Serial.println(F("[W5500] SS_ conflict !!!"));
#endif
    return;
  }

  for (uint8_t i = 0; i < MAX_TELNET_SESSIONS; i++)
  {
    TelnetSession *s = &telnet_sessions[i];

    // ---------------------------------------------------------
    //  TX FIFO → send bytes if queued and client connected
    // ---------------------------------------------------------
    if (s->last_state == SOCK_ESTABLISHED && s->tx_head != s->tx_tail)
      telnet_tx_pop(s);

    // ---------------------------------------------------------
    //  EDGE DETECTION: new connection established / disconnect
    // ---------------------------------------------------------
    uint8_t st = wizRead(Sn_SR, S_REG(s->sn));

    if (st == SOCK_ESTABLISHED && s->last_state != SOCK_ESTABLISHED)
    {
      wizBurstRead(Sn_DIPR, S_REG(s->sn), s->remoteIP, 4);                        // stores the remote IP address

#if DEBUG > 0
      SERIAL_PRINTF("[TELNET] Socket %u connected to: %u.%u.%u.%u\r\n", 
                s->sn, s->remoteIP[0], s->remoteIP[1], 
                s->remoteIP[2], s->remoteIP[3]);
#endif
      // Proxy IP detection: is the client's IP equal to the configured PROXY IP?
      if (s->remoteIP[0] == netcfg.trusted_proxy[0] && s->remoteIP[1] == netcfg.trusted_proxy[1] && 
          s->remoteIP[2] == netcfg.trusted_proxy[2] && s->remoteIP[3] == netcfg.trusted_proxy[3]) 
      {
        // YES: we need to check for a 'PROXY Protocol V1 string' carrying the real client's IP
#if DEBUG > 0
        Serial.print(F("[PARSER] Proxy IP, parsing: "));
#endif        
        s->proxy_state = PROXYSTATE_PARSING;
        s->proxy_ptr = 0;
        s->proxy_space_count = 0;
      }
      else
        s->proxy_state = PROXYSTATE_IDLE;

      s->last_rx_time = millis();
      s->send_banner = true;                                                      // banner will be sent
      s->iac_state = 0;
      s->last_iac_cmd = 0;
      s->is_telnet = false;                                                       // by default, not a telnet client (raw client)
      s->telnet_flags &= ~(TFLAG_DISCONNECT | TFLAG_LAST_CR);                                       // clears any stale DISCONNECT REQUEST flag

      if (!(s->telnet_flags & TFLAG_FORCE_NEGO_C_M))                              // if IAC negotiation is not forced by 'TFLAG_FORCE_NEGO_C_M' flag:
      {
        s->send_iac = false;                                                      // we won't send the FULL IAC negotiation
        s->send_mini_iac = true;                                                  // will send mini IAC (to probe telnet clients)
      }
      else
      {
        s->send_iac = true;                                                       // IAC forced by 'TFLAG_FORCE_NEGO_C_M' flag
        s->send_mini_iac = false;
      }

      if (s->telnet_flags & TFLAG_PURGETXONCONN)                                  // if option enabled,
      {                                                                           // purges the TX FIFO
//        SERIAL_PRINTF("head %u, tail %u purged\r\n", s->tx_head, s->tx_tail);
        s->tx_tail = s->tx_head;
      }
    }

    if (st != SOCK_ESTABLISHED && s->last_state == SOCK_ESTABLISHED)
    {
#if DEBUG > 0
      Serial.print(F("[TELNET] Disconnected socket "));
      Serial.println(s->sn);
#endif

      s->telnet_flags &= ~(TFLAG_RAW_MODE | TFLAG_DISCONNECT | TFLAG_LAST_CR);                    // terminates RAW mode and deactivates DISCONNECT REQUEST flag
      if (s->sn == 0)
        s->telnet_flags &= ~TFLAG_CON_BRIDGE;                                     // on socket 0, also terminates IOS bridging to disable remote console
    }

    s->last_state = st;

    // ---------------------------------------------------------
    // PROXY PARSING TIMEOUT
    // ---------------------------------------------------------
    if (s->proxy_state == PROXYSTATE_PARSING)
    {
      if ((millis() - s->last_rx_time) > 1000)
      {
#if DEBUG > 0
        Serial.println(F("--->timeout"));
#endif        
        s->proxy_state = PROXYSTATE_IDLE;
      }
    }

    // ---------------------------------------------------------
    //  AUTO-RECOVERY: socket state handling
    // ---------------------------------------------------------

    // CLOSED → LISTEN
    if (st == SOCK_CLOSED)
    {
#if DEBUG > 0
      Serial.print(F("[TELNET] CLOSED → LISTEN on socket "));
      Serial.println(s->sn);
#endif
      s->last_rx_time = millis();
      telnet_socket_listen(s);
      return;
    }

    // CLOSE_WAIT → close and reopen
    if (st == SOCK_CLOSE_WAIT)
    {
#if DEBUG > 0
      Serial.print(F("[TELNET] CLOSE_WAIT → CLOSE on socket "));
      Serial.println(s->sn);
#endif
//      wizWrite(Sn_CR, S_REG(s->sn), 0x10);  // CLOSE (gia' fatto in telnet_socket_listen())
//      while (wizRead(Sn_CR, S_REG(s->sn)));
      s->last_rx_time = millis();
      telnet_socket_listen(s);
      continue;
    }

    // closing
    if (st == SOCK_CLOSING || st == SOCK_TIME_WAIT || st == SOCK_FIN_WAIT || st == SOCK_CLOSE_WAIT)
      continue;

    // ZOMBIE TIMEOUT / disconnect request
    if (st == SOCK_ESTABLISHED)
    {
      if ((millis() - s->last_rx_time) > s->timeout_val ||                        // se tempo idle scaduto
          (s->telnet_flags & TFLAG_DISCONNECT))                                   // o disconnect richiesto dall'esterno...
      {
#if DEBUG > 0
        if (s->telnet_flags & TFLAG_DISCONNECT)
          Serial.print(F("[TELNET] Hangup request: → resetting socket "));
        else
          Serial.print(F("[TELNET] Zombie timeout: → resetting socket "));
        Serial.println(s->sn);
#endif
        telnet_disconnect(s);
        s->last_rx_time = millis();
        telnet_socket_listen(s);
        continue;
      }
    }
    else
    {
//      s->send_banner = true;
      continue;
    }

    // ---------------------------------------------------------
    //  SEND character_mode negotiation IACs to telnet clients
    // ---------------------------------------------------------
    if (s->send_iac && (s->proxy_state != PROXYSTATE_PARSING))
    {
#if DEBUG > 0
      Serial.print(F("[TELNET] Sending IAC on socket "));
      Serial.println(s->sn);
#endif
      telnet_negotiate_character_mode(s);                                         // client: immediate mode (don't wait for CR to send characters), no local echo
      s->send_iac = false;
    }

    // ---------------------------------------------------------
    //  SEND IAC DO SUPPRESS-GO-AHEAD (mini IAC)
    // ---------------------------------------------------------
    if (s->send_mini_iac && (s->proxy_state != PROXYSTATE_PARSING))
    {
#if DEBUG > 0
      Serial.print(F("[TELNET] Sending mini IAC on socket "));
      Serial.println(s->sn);
#endif
      telnet_write_char(s, 0xFF);                                               // Sends IAC DO SUPPRESS-GO-AHEAD (0xFF 0xFD 0x03)
      telnet_write_char(s, 0xFD);                                               // to see if a telnet client responds
      telnet_write_char(s, 0x03);
      s->send_mini_iac = false;
    }

    // ---------------------------------------------------------
    //  SEND BANNER ONCE (socket 0: only if BRIDGE is active)
    // ---------------------------------------------------------
    if ((s->send_banner && (s->sn > 0 || (s->telnet_flags & TFLAG_CON_BRIDGE))) &&
        (s->proxy_state != PROXYSTATE_PARSING))
    {
      static const char banner_top[] = "\r\n"
        "*****************************************\r\n"
        "*         Welcome to Z80_MBC2-V         *\r\n";

      static const char banner_running[] =
        "*                                       *\r\n"
        "*  If you get no prompt, the processor  *\r\n"
        "* might not be listening on this socket *\r\n";

      static const char banner_halted[] =
        "*             Z80 is Halted             *\r\n";

      static const char banner_bottom[] =
        "*                                       *\r\n"
        "*    https://www.probosci.de/Z80mbc     *\r\n"
        "*****************************************\r\n\r\n";

#if DEBUG > 0
      Serial.print(F("[TELNET] Sending banner on socket "));
      Serial.println(s->sn);
#endif

      delay(500);
      telnet_write_block(s, (const uint8_t*)banner_top, strlen(banner_top));
      if (inTheMenu != 0)
        telnet_write_block(s, (const uint8_t*)banner_halted, strlen(banner_halted));
      else
        telnet_write_block(s, (const uint8_t*)banner_running, strlen(banner_running));
      telnet_write_block(s, (const uint8_t*)banner_bottom, strlen(banner_bottom));

      if (s->sn == 0)
        telnet_write_block(s, (const uint8_t*)TELNET_SPECIAL_CMDS, strlen(TELNET_SPECIAL_CMDS));

      s->send_banner = false;
    }

    // ---------------------------------------------------------
    //  RX HANDLER (BYTES RECEIVED FROM TELNET CLIENT)
    // ---------------------------------------------------------
    uint16_t rx = wizRead16(Sn_RX_RSR, S_REG(s->sn));
    if (rx == 0)
      continue;

    s->last_rx_time = millis();

    uint16_t rd = wizRead16(Sn_RX_RD, S_REG(s->sn));

#if DEBUG > 1
    telnet_debug_regs(s);
#endif

    uint8_t safety = 255;
    bool pushok = true;
    while (rx-- && safety-- && pushok)
    {
      uint8_t b = telnet_read_rx_byte(s, rd);

#if DEBUG > 1
      SERIAL_PRINTF("TELNET RX: %02X  iac=%d  istelnet=%d  cmd=%d  flags=%d, socket=%d\r\n",
          b, s->iac_state, s->is_telnet, s->telnet_cmd_state, s->telnet_flags, s->sn);
#endif

      // ----------------------------------------------------------------
      // PROXY PARSER:
      //
      // If the source IP matched the configured "Trusted Proxy",
      // we may receive a PROXY Protocol V1 string with the real caller's
      // IP address.
      //
      // The string from the proxy will be like:
      // PROXY TCP6 95.255.175.42:52880-184 192.168.0.60 0 2301
      //
      // If a valid string is parsed, the IP will replace the content
      // of 'remoteIP' and 'proxy_state' will be == 'PROXYSTATE_PROXIED'.
      // ----------------------------------------------------------------
      if (s->proxy_state == PROXYSTATE_PARSING)                                 // source IP matched the configured "Trusted Proxy IP"
      {
#if DEBUG > 0
        if (b >=32 && b < 128)
          SERIAL_PRINTF("%c", b);                                               // prints the character being parsed
#endif
        if (s->proxy_ptr < strlen(PROXY_MAGIC) && s->proxy_space_count == 0)
        {
          if (b == PROXY_MAGIC[s->proxy_ptr])                                   // if character matches with the magic string,
          {
            s->proxy_ptr++;                                                     // advance pointer for next character
          }
          else                                                                  // mismatch: change state to IDLE so this character will be processed
          {                                                                     // by the next stages (IAC parser, etc)
            s->proxy_state = PROXYSTATE_IDLE;
#if DEBUG > 0
            Serial.println(F("--->mismatch"));
#endif
          }
        }
        else if (s->proxy_space_count == 0)                                     // looks for next space
        {
          if (b == ' ')
          {
#if DEBUG > 0
            Serial.print(F("[space]"));
#endif
            s->proxy_space_count++;
            s->proxy_ptr = 0;
          }
        }
        else if (s->proxy_space_count == 1)                                     // IP capture phase
        {
          if (b == '.' || (b >= '0' && b <= '9'))
          {
            if (s->proxy_ptr < PROXYIPBUF_LEN)
            {
              s->proxy_ip_buf[s->proxy_ptr++] = b;
            }
          }
          else if (b != ' ' || s->proxy_ptr > 0)
          {
#if DEBUG > 0
            Serial.print(F("[IP_END]"));
#endif
            s->proxy_ip_buf[s->proxy_ptr] = '\0';
            s->proxy_space_count = 2;                                           // last phase
          }
        }

        if (s->proxy_space_count == 2)
        {
          if (b == '\n')
          {
            s->proxy_state = PROXYSTATE_IDLE;                                   // assumes IP not parsed

            if (s->proxy_ptr > 6)                                               // minimum "x.x.x.x"
            {
              uint8_t ipbuf[4];
              if (parse_ip_string(s->proxy_ip_buf, ipbuf))
              {
                s->proxy_state = PROXYSTATE_PROXIED;                            // IP parsed!
                s->remoteIP[0] = ipbuf[0]; s->remoteIP[1] = ipbuf[1]; s->remoteIP[2] = ipbuf[2]; s->remoteIP[3] = ipbuf[3];
              }
            }

#if DEBUG > 0
            if (s->proxy_state == PROXYSTATE_PROXIED)
              SERIAL_PRINTF("\r\n[PARSER] Proxied IP: %u.%u.%u.%u\r\n", s->remoteIP[0], s->remoteIP[1], s->remoteIP[2], s->remoteIP[3]);
            else
              Serial.println(F("\r\n[PARSER] Invalid IP string"));
#endif
            rd++;
            wizWrite16(Sn_RX_RD, S_REG(s->sn), rd);
            wizWrite(Sn_CR, S_REG(s->sn), CR_RECV);
            continue;
          }
        }

        if (s->proxy_state == PROXYSTATE_PARSING)
        {
          rd++;
          wizWrite16(Sn_RX_RD, S_REG(s->sn), rd);
          wizWrite(Sn_CR, S_REG(s->sn), CR_RECV);
          continue;
        }
      }

      // ----------------------------------------------------------------
      //  RAW MODE: quasi complete parser bypass
      //
      //  RAW mode (also) prevents special commands from being handled.
      //  The RAW mode is always terminated when a client disconnects.
      // ----------------------------------------------------------------
      if (s->telnet_flags & TFLAG_RAW_MODE)
      {
        bool push_this_byte = true;

#if DEBUG > 2
        SERIAL_PRINTF("[RAW] %02X\r\n", b);
#endif
        // Se abbiamo rilevato che il client parla Telnet, dobbiamo gestire l'unescaping dello 0xFF (FF FF -> FF)
        if (s->is_telnet) 
        {
          if (s->iac_state == 1)
          {
            s->iac_state = 0;
            
            // Se b NON e' FF, e' un comando IAC arrivato a tradimento (lo scartiamo).
            if (b != 0xFF)                                                      // se non e' un altro 0xFF, e' un comando IAC (lo blocca)
              push_this_byte = false;                                           // altrimenti lascia passare 0xFF (uno su due)
          }
          else if (b == 0xFF) {
            s->iac_state = 1;                                                   // trovato primo FF, aspetta il prossimo
            push_this_byte = false;                                             // scarta questo byte
          }
        }

        if (push_this_byte) {
          pushok = telnet_rx_push(s, b);
        }

        if (pushok)                                                             // avanzamento puntatori vincolato a 'pushok' TRUE:
        {                                                                       // se il byte doveva essere scartato, il flag e' TRUE per default e quindi verra' scartato;
          rd++;                                                                 // se invece abbiamo appena chiamato 'telnet_rx_push()' per salvarlo, il flag e' TRUE solo
          wizWrite16(Sn_RX_RD, S_REG(s->sn), rd);                               // se nel buffer c'era posto.
          wizWrite(Sn_CR, S_REG(s->sn), CR_RECV);                               // In caso contrario, il puntatore rimane intonso e il byte verra' riletto al prossimo giro
        }                                                                       // con il buffer che sara' (si spera) in grado di accoglierlo.
        continue;
      }
/*
      if (s->telnet_flags & TFLAG_RAW_MODE)
      {
#if DEBUG > 2
        SERIAL_PRINTF("[RAW] %02X\r\n", b);
#endif

        pushok = telnet_rx_push(s, b);

        if (pushok)
        {
          rd++;
          wizWrite(Sn_RX_RD,   S_REG(s->sn), rd >> 8);
          wizWrite(Sn_RX_RD+1, S_REG(s->sn), rd & 0xFF);
          wizWrite(Sn_CR, S_REG(s->sn), CR_RECV);
        }
        continue;
      }
*/
      // ---------------------------------------------------------
      //  IAC PARSER (cooked mode only, RAW mode disabled)
      // ---------------------------------------------------------
      bool consume_only = false;
      
      switch (s->iac_state)
      {
        case 0:
          if (b == 0xFF)                                                      // if client sends 0xFF while RAW mode is disabled, it is a telnet client
          {
            s->iac_state = 1;
            s->last_iac_cmd = 0;

            if (!s->is_telnet)                                                // once,
            {
              if (!(s->telnet_flags & TFLAG_FORCE_NEGO_C_M))                  // if IAC not already sent by default,
                s->send_iac = true;                                           // send it
#if DEBUG > 0
              Serial.println(F("client is_telnet\r\n"));
#endif
            }
            s->is_telnet = true;                                              // this is a telnet client
            consume_only = true;
          }
        break;

        case 1:
          if (b == 0xFA) s->iac_state = 2;
          else if (b == 0xF0) s->iac_state = 0;
          else {
            s->last_iac_cmd = b;                                              // stores the command (if 'DO', b will be 0xFD)
            s->iac_state = 3;
          }
          consume_only = true;
        break;

        case 2:
          if (b == 0xFF) s->iac_state = 1;
          consume_only = true;
        break;

        case 3:
          if (s->last_iac_cmd == 0xFD && b == 0x01)                           // if previous command was 'DO' (0xFD) and the option is 'ECHO' (0x01),
          {                                                                   // reply "server do echo" (IAC WILL ECHO)
            telnet_write_char(s, 0xFF);                                       // IAC
            telnet_write_char(s, 0xFB);                                       // WILL
            telnet_write_char(s, 0x01);                                       // ECHO
#if DEBUG > 0
            Serial.println(F("[TELNET] Replied 'IAC WILL ECHO' to 'IAC DO ECHO' request\r\n"));
#endif
          }
          s->iac_state = 0;
          consume_only = true;
        break;
      }

      if (consume_only)
      {
#if DEBUG > 1
        Serial.println(F("[TELNET] Consumed IAC byte"));
#endif
        rd++;
        wizWrite16(Sn_RX_RD, S_REG(s->sn), rd);
        wizWrite(Sn_CR, S_REG(s->sn), CR_RECV);
        continue;
      }

      // ---------------------------------------------------------
      //  NORMALIZATION RULES (cooked mode only)
      // ---------------------------------------------------------

      // DEL → BS
      if (b == 0x7F)
      {
#if DEBUG > 1
        Serial.println(F("[TELNET] DEL→BS"));
#endif
        b = 0x08;
      }

      // ---------------------------------------------------------
      //  CR/LF handling
      // ---------------------------------------------------------
      if (s->telnet_flags & TFLAG_LAST_CR)
      {
        s->telnet_flags &= ~TFLAG_LAST_CR;

        if (b == 0x0A || b == 0x00)
        {
#if DEBUG > 1
          Serial.println(F("[TELNET] Consuming LF/NUL after CR"));
#endif
          rd++;
          wizWrite16(Sn_RX_RD, S_REG(s->sn), rd);
          wizWrite(Sn_CR, S_REG(s->sn), CR_RECV);
          continue;
        }
      }

      if (b == 0x0D)
      {
#if DEBUG > 1
        Serial.println(F("[TELNET] CR detected"));
#endif
        s->telnet_flags |= TFLAG_LAST_CR;
        pushok = telnet_rx_push(s, 0x0D);

        if (pushok)
        {
          rd++;
          wizWrite16(Sn_RX_RD, S_REG(s->sn), rd);
          wizWrite(Sn_CR, S_REG(s->sn), CR_RECV);
        }
        continue;
      }

      // ---------------------------------------------------------
      //  SPECIAL COMMANDS ([pwd]X) (only for socket 0)
      // ---------------------------------------------------------
      if (s->telnet_cmd_state < strlen(netcfg.sock0_password))
      {
        if (b == netcfg.sock0_password[s->telnet_cmd_state] && s->sn == 0)
        {
          ++s->telnet_cmd_state;
        }
        else
          s->telnet_cmd_state = 0;
      }
      else
      {
        s->telnet_cmd_state = 0;

#if DEBUG > 0
        SERIAL_PRINTF("[TELNET] Special command: %c\r\n", b);
#endif

        if (b == 'E')
        {
          w5500_init();
          continue;     // era 'break' (?)
        }
        // jumps to main menu
        else if (b == 'M' && (s->telnet_flags & TFLAG_CON_BRIDGE))
        {
          if (inTheMenu == 0)
            telnetSpecialCmds = CMD_MAIN_MENU;
        }
        // Z80 hard reset
        else if (b == 'Z' && (s->telnet_flags & TFLAG_CON_BRIDGE))
          telnetSpecialCmds = CMD_Z80_RESET;
        // enable tick interrupt
        else if (b == 'I' && (s->telnet_flags & TFLAG_CON_BRIDGE))
          telnetSpecialCmds = CMD_ENABLE_TICK_INT;
        // disable tick interrupt
        else if (b == 'D' && (s->telnet_flags & TFLAG_CON_BRIDGE))
          telnetSpecialCmds = CMD_DISABLE_TICK_INT;
        // complete system reset
        else if (b == 'R' && (s->telnet_flags & TFLAG_CON_BRIDGE))
        {
          systemResetSafe();
        }
        // telnet bridge toggle
        else if (b == 'B')
        {
          s->telnet_flags ^= TFLAG_CON_BRIDGE;

          SERIAL_PRINTF("[TELNET] IOS Bridge socket %u ", s->sn);
          if (s->telnet_flags & TFLAG_CON_BRIDGE)
          {
            Serial.println(F("Activated"));
            telnet_sessions[0].rx_head = telnet_sessions[0].rx_tail;          // clears any previously received character
          }
          else
            Serial.println(F("Deactivated"));
        }
//        else
//          pushok = telnet_rx_push(s, b);

        rd++;
        wizWrite16(Sn_RX_RD, S_REG(s->sn), rd);
        wizWrite(Sn_CR, S_REG(s->sn), CR_RECV);
        continue;
      }

      // ---------------------------------------------------------
      //  NORMAL CHARACTER (cooked mode)
      // ---------------------------------------------------------
      if (s->telnet_cmd_state == 0 || (s->telnet_flags & TFLAG_CON_BRIDGE))     // don't push characters to fifo if special command in progress
        pushok = telnet_rx_push(s, b);                                          // with bridging not (yet) active

      if (pushok)
      {
        rd++;
        wizWrite16(Sn_RX_RD, S_REG(s->sn), rd);
        wizWrite(Sn_CR, S_REG(s->sn), CR_RECV);
      }
    }
    if (safety == 0)
      SERIAL_PRINTF("Safety counter RX loop Exit socket %u\r\n", s->sn);

    if (!pushok)
      SERIAL_PRINTF("FIFO Full RX loop Exit socket %u\r\n", s->sn);
  }
}


// ---------------------------------------------------------
// Converts string to IP
// ---------------------------------------------------------
bool parse_ip_string(char* str, uint8_t* ip_array)
{
  char* ptr = str;
  for (uint8_t i = 0; i < 4; i++)
  {
    ip_array[i] = (uint8_t)atoi(ptr);
    ptr = strchr(ptr, '.');

    if (i < 3)
    {
      if (!ptr)
        return false;
      ptr++;
    }
  }
//  SERIAL_PRINTF("parse string %s: %u.%u.%u.%u ", str, ip_array[0], ip_array[1], ip_array[2], ip_array[3]);
  return true;
}


// ---------------------------------------------------------
//  Negotiate no local echo, no go-ahead, no line buffering
//  on client. They are handled on server.
//
//  Also specifies binary transfers, preventing teraTerm
//  from adding a 0x00 after any 0x0D (teraTerm's fault)
//
//  This function is called:
//  - On any new connection if 'TFLAG_FORCE_NEGO_C_M' is set
//  - On new connections if the client is a telnet client
// ---------------------------------------------------------
static void telnet_negotiate_character_mode(TelnetSession *s)
{
//
//  IAC WILL BINARY TRANSMISSION
//
  telnet_write_char(s, 0xFF);                                                   // IAC
  telnet_write_char(s, 0xFB);                                                   // WILL
  telnet_write_char(s, 0x00);                                                   // BINARY TRANSMISSION
//
//  IAC DO BINARY TRANSMISSION
//
  telnet_write_char(s, 0xFF);                                                   // IAC
  telnet_write_char(s, 0xFD);                                                   // DO
  telnet_write_char(s, 0x00);                                                   // BINARY TRANSMISSION
//
//  IAC WILL ECHO  →  "The server will do echo"
//
  telnet_write_char(s, 0xFF);                                                   // IAC
  telnet_write_char(s, 0xFB);                                                   // WILL
  telnet_write_char(s, 0x01);                                                   // ECHO
//
//  IAC DO ECHO
//
  telnet_write_char(s, 0xFF);                                                   // IAC
  telnet_write_char(s, 0xFD);                                                   // DO
  telnet_write_char(s, 0x01);                                                   // ECHO
//
//  IAC WILL SUPPRESS-GOAHEAD
//
  telnet_write_char(s, 0xFF);                                                   // IAC
  telnet_write_char(s, 0xFB);                                                   // WILL
  telnet_write_char(s, 0x03);                                                   // SUPPRESS-GA (0x03)
//
//  IAC DO SUPPRESS-GOAHEAD
//
  telnet_write_char(s, 0xFF);                                                   // IAC
  telnet_write_char(s, 0xFD);                                                   // DO
  telnet_write_char(s, 0x03);                                                   // SUPPRESS-GA (0x03)
}


// ---------------------------------------------------------
//  RETURNS TRUE if a CLIENT is connected.
//
//  Returns FALSE if a proxy string parsing is in progress,
//  because the reported client's IP may change when parsing
//  completes.
// ---------------------------------------------------------
bool telnetClientConnected(uint8_t idx)
{
  if (!eth_ok)
    return false;

  if (idx < MAX_TELNET_SESSIONS)
    return ((telnet_sessions[idx].last_state == SOCK_ESTABLISHED || telnet_sessions[idx].last_state == SOCK_CLOSE_WAIT) &&
        telnet_sessions[idx].proxy_state != PROXYSTATE_PARSING);
  else
    return false;
}


// ---------------------------------------------------------
//  PUSH BYTE FROM CLIENT INTO LOCAL FIFO RX BUFFER
// ---------------------------------------------------------
static bool telnet_rx_push(TelnetSession *s, uint8_t b)
{
  uint16_t next = (s->rx_head + 1) % TELNET_RX_BUF_SIZE;

  if (next != s->rx_tail)
  {
    s->rx_buf[s->rx_head] = b;
    s->rx_head = next;
#if DEBUG > 1
    SERIAL_PRINTF("push_rx, socket %u, head %u, tail %u\r\n", s->sn, s->rx_head, s->rx_tail);
#endif
    return(true);
  }
#if DEBUG > 1
  SERIAL_PRINTF("push_rx FAILED socket %u, head %u, tail %u\r\n", s->sn, s->rx_head, s->rx_tail);
#endif
  return(false);
}


// ---------------------------------------------------------
//  PUSH BYTE TO BE TRANSMITTED INTO LOCAL FIFO TX BUFFER
// ---------------------------------------------------------
void telnet_tx_push(uint8_t idx, uint8_t b)
{
  if (!eth_ok)
    return;

  if (idx >= MAX_TELNET_SESSIONS)
  {
    SERIAL_PRINTF("[TELNET] push_tx attempted on invalid socket %u\r\n", idx);
    return;
  }

  uint16_t next = (telnet_sessions[idx].tx_head + 1) % TELNET_TX_BUF_SIZE;

  // Se il buffer e' pieno e siamo in RAW mode, dobbiamo flusharlo sul wiznet altrimenti il trasferimento binario andra' in errore.
  //
  // NOTA: questa condizione si e' verificata solo togliendo il controllo di flush immediato con > 100 bytes nel buffer, spostando
  // il tick ethernet su 100ms invece di 10ms, impostando buffer a 512 bytes e trasmettendo XMODEM 1K. Vale a dire che e' estremamente
  // improbabile che questa protezione scatti in condizioni normali (tick 10ms e flush con > 100 bytes) anche se il buffer e' 512 bytes.
  // Dalle prove effettuate, il trasferimento 1K andava sempre a buon fine anche senza questa protezione e con buffer a 512 bytes.
  if (next == telnet_sessions[idx].tx_tail && (telnet_sessions[idx].telnet_flags & TFLAG_RAW_MODE))
  {
    if (w5500_spi_bus_available() && telnetClientConnected(idx))
    {
      TelnetSession *s = &telnet_sessions[idx];

      uint32_t t0 = millis();
      while (next == s->tx_tail && (millis() - t0) < 2000)
      {
//        Serial.println("\nPopping!\n");
        telnet_tx_pop(s);
      }
    }
    else
      SERIAL_PRINTF("[TELNET] tx_buf FULL on socket %u but flush not possible!\r\n", idx);
  }

  // Se il buffer e' (ancora) pieno, avanza anche la tail (e scarta il byte piu' vecchio come nella versione precedente): ok in modalita' testo)
  if (next == telnet_sessions[idx].tx_tail)
    telnet_sessions[idx].tx_tail = (telnet_sessions[idx].tx_tail + 1) % TELNET_TX_BUF_SIZE;

  telnet_sessions[idx].tx_buf[telnet_sessions[idx].tx_head] = b;
  telnet_sessions[idx].tx_head = next;

#if DEBUG > 1
  SERIAL_PRINTF("push_tx socket %u: head %u, tail %u\r\n", telnet_sessions[idx].sn, telnet_sessions[idx].tx_head, telnet_sessions[idx].tx_tail);
#endif
}


// ---------------------------------------------------------
//  POP AND TRANSMIT BYTES FROM LOCAL FIFO TX BUFFER
//  Handles IAC 0xFF escape if a telnet client
// ---------------------------------------------------------
static void telnet_tx_pop(TelnetSession *s)
{
  while (s->tx_head != s->tx_tail)
  {
    uint8_t chunk[129];
    uint16_t count = 0;
    uint16_t nextTail = s->tx_tail;
    uint16_t free = wizRead16(Sn_TX_FSR, S_REG(s->sn));

    if (free == 0)
      return;

    // raccogli un blocco contiguo
    while (nextTail != s->tx_head)
    {
      uint8_t b = s->tx_buf[nextTail];
      uint8_t needed = (b == 0xFF && s->is_telnet) ? 2 : 1;
      if (count + needed > sizeof(chunk) || count + needed > free)
        break;

      chunk[count++] = b;

      if (b == 0xFF && s->is_telnet)                                            // if it is a true telnet client and databyte is 0xFF,
        chunk[count++] = 0xFF;                                                  // adds one more 0xFF byte (IAC escape)

      nextTail = (nextTail + 1) % TELNET_TX_BUF_SIZE;
    }

    if (count == 0)
      return;

    // Advance the software FIFO only after the complete block fits in W5500 TX memory.
    if (!telnet_write_block(s, chunk, count))
      return;
    s->tx_tail = nextTail;
  }
}


// ---------------------------------------------------------
//  TX BLOCK (SENDS A CHUNK OF DATA OVER TELNET)
// ---------------------------------------------------------
static bool telnet_write_block(TelnetSession *s, const uint8_t *buf, uint16_t len)
{
#if DEBUG > 1
  SERIAL_PRINTF("[W5500] TX %u bytes socket %u\r\n", len, s->sn);
#endif

  // Check for available space
  uint16_t free = wizRead16(Sn_TX_FSR, S_REG(s->sn));                           // check available space in W5500 TX buffer

#if DEBUG > 1
  SERIAL_PRINTF("[W5500] S_TX_FSR[%u] %u\r\n", s->sn, free);
#endif
  if (free < len)
    return false;

  if (len == 0)
    return true;

  s->last_rx_time = millis();                                                   // aggiorna timeout

  // Read WR pointer
  uint16_t wr = wizRead16(Sn_TX_WR, S_REG(s->sn));

  // Burst write into TX buffer
  wizBurstWrite((wr & TELNET_TXBUF_MASK), S_TXB(s->sn), buf, len);

  // WR pointer update
  wr += len;
  wizWrite16(Sn_TX_WR, S_REG(s->sn), wr);

  // SEND
  wizWrite(Sn_CR, S_REG(s->sn), CR_SEND);
  if (!w5500_wait_command(s->sn, 100))
    SERIAL_PRINTF("[W5500] SEND timeout on socket %u\r\n", s->sn);
  return true;                                                                // TX pointer was advanced; W5500 owns the queued bytes
}


// ---------------------------------------------------------
//  TX BYTE (SENDS A SINGLE BYTE OVER TELNET)
// ---------------------------------------------------------
static void telnet_write_char(TelnetSession *s, uint8_t b)
{
#if DEBUG > 1
  SERIAL_PRINTF("[W5500] TX 0x%02X socket %u\r\n", b, s->sn);
#endif

  // Check for available space
  uint16_t free = wizRead16(Sn_TX_FSR, S_REG(s->sn));

  if (free == 0)
    return;                                                                     // buffer full

  s->last_rx_time = millis();                                                   // aggiorna timeout

  uint16_t wr = wizRead16(Sn_TX_WR, S_REG(s->sn));                              // WR pointer

  wizWrite((wr & TELNET_TXBUF_MASK), S_TXB(s->sn), b);                          // buffer write

  wr++;                                                                         // pointer update
  wizWrite16(Sn_TX_WR, S_REG(s->sn), wr);

  wizWrite(Sn_CR, S_REG(s->sn), CR_SEND);                                       // SEND
}


// ---------------------------------------------------------
//  READ TELNET RECEIVED BYTE from W5500
// ---------------------------------------------------------
static uint8_t telnet_read_rx_byte(TelnetSession *s, uint16_t rd)
{
  // calcolare indirizzo in base a s->sn
  uint16_t addr = (rd & TELNET_RXBUF_MASK);
  return wizRead(addr, S_RXB(s->sn));
}


// ---------------------------------------------------------
//  DISCONNECT TELNET SOCKET
// ---------------------------------------------------------
void telnet_disconnect(TelnetSession *s)
{
  SERIAL_PRINTF("[W5500] Disconnecting socket %u\r\n", s->sn);
  uint8_t result = w5500_disconnect_socket(s->sn, 100, 1000);
  if (result & W5500_DISCON_CMD_TIMEOUT)
    SERIAL_PRINTF("[W5500] CR_DISCON timeout on socket %u\r\n", s->sn);
  if (result & W5500_DISCON_STATE_TIMEOUT)
    SERIAL_PRINTF("[W5500] SOCK_CLOSED timeout on socket %u\r\n", s->sn);
  if (result & W5500_CLOSE_CMD_TIMEOUT)
    SERIAL_PRINTF("[W5500] CR_CLOSE timeout on socket %u\r\n", s->sn);
}


static void systemResetSafe(void)
{
    cli();  // disabilita tutti gli interrupt

    // --- Spegnimento periferiche critiche ---
    // UART0
    UCSR0B = 0;
    UCSR0C = 0;

    // UART1
    UCSR1B = 0;
    UCSR1C = 0;

    // SPI
    SPCR = 0;
    SPSR = 0;

    // TWI (I2C)
    TWCR = 0;

    // Timers
    TCCR0A = 0; TCCR0B = 0;
    TCCR1A = 0; TCCR1B = 0;
    TCCR2A = 0; TCCR2B = 0;
    TCCR3A = 0; TCCR3B = 0;

    // ADC
    ADCSRA = 0;

    // Disabilita tutte le uscite (opzionale ma utile)
    DDRB = DDRC = DDRD = 0;
    PORTB = PORTC = PORTD = 0;

    // --- Attiva watchdog per forzare reset ---
    wdt_enable(WDTO_15MS);

    // Attendi il reset
    while (1) {}
}

static void telnet_debug_regs(TelnetSession *s)
{
  uint16_t rxrsr = wizRead16(Sn_RX_RSR, S_REG(s->sn));
  uint16_t rxrd  = wizRead16(Sn_RX_RD,  S_REG(s->sn));
  uint16_t rxwr  = wizRead16(Sn_RX_WR,  S_REG(s->sn));

  SERIAL_PRINTF("[W5500] Socket %u, RX_RSR=%u  RX_RD=%u  RX_WR=%u\r\n", s->sn, rxrsr, rxrd, rxwr);
}
