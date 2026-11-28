#include <avr/io.h>
#include <avr/pgmspace.h>
#include <Arduino.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "ff.h"
#include "ftp.h"
#include "w5500.h"
#include "misc.h"

// ---------------------------------------------------------
// VARIABLES
// ---------------------------------------------------------
// FatFs is deliberately used only from the menu, while the Z80 is stopped.
// The existing 512-byte sector buffer is reused for FTP file data.
extern FATFS filesysSD;
extern byte bufferSD[512];
extern byte inTheMenu;
extern bool eth_ok;
extern NetConfig netcfg;

// ---------------------------------------------------------
// DEFINES
// ---------------------------------------------------------
#define FTP_BUF_2K          W5500_BUFFER_SIZE_2K
#define FTP_DATA_MASK       0x07FF
#define FTP_CONTROL_MASK    0x07FF
#define FTP_LINE_SIZE       128
#define FTP_REPLY_SIZE      128
#define FTP_PATH_SIZE       96
#define FTP_COMMAND_BUDGET  96
#define FTP_DATA_TIMEOUT    30000UL
#define FTP_DATA_CAPACITY   2048

enum FtpTransfer : uint8_t { FTP_XFER_NONE, FTP_XFER_RETR, FTP_XFER_STOR,
                             FTP_XFER_LIST, FTP_XFER_NLST, FTP_XFER_MLSD };

// ---------------------------------------------------------
// LOCAL FUNCTIONS
// ---------------------------------------------------------
static bool ftpRunning;
static bool ftpControlConnected;
static bool ftpLoggedIn;
static bool ftpUserSeen;
static bool ftpPassiveReady;
static bool ftpFileOpen;
static bool ftpDirOpen;
static bool ftpIgnoreLF;
static bool ftpLineOverflow;
static bool ftpFinishing;
static uint8_t ftpTransfer;
static uint16_t ftpDataRD;
static uint16_t ftpPendingLen;
static uint16_t ftpPendingPos;
static uint32_t ftpDataActivity;
static uint32_t ftpRestOffset;
static char ftpLine[FTP_LINE_SIZE];
static char ftpCwd[FTP_PATH_SIZE] = {'/'};
static char ftpPath[FTP_PATH_SIZE];
static char ftpRenameFrom[FTP_PATH_SIZE];
static char ftpCommand[FTP_LINE_SIZE];
static char ftpReplyBuf[FTP_REPLY_SIZE];
static DIR ftpDir;
static FILINFO ftpInfo;
static FIL ftpFile;

// ---------------------------------------------------------
// SEND RAW DATA BUFFER OVER A W5500 TCP SOCKET
//
// Returns:
//   true  = Data written to TX ring buffer and SEND issued
//   false = Socket disconnected, buffer too small, or timeout
// ---------------------------------------------------------
static bool ftp_send(uint8_t sn, uint16_t mask, const uint8_t *data, uint16_t len)
{
  if (len > (uint16_t)(mask + 1)) return false;                 // Exceeds 2K ring buffer capacity
  uint32_t start = millis();
  while (wizRead16(Sn_TX_FSR, S_REG(sn)) < len) {               // Wait for free space in TX buffer
    if (w5500_socket_state(sn) != SOCK_ESTABLISHED || millis() - start > 500)
      return false;
  }

  uint16_t wr = wizRead16(Sn_TX_WR, S_REG(sn));
  uint16_t first = len;
  uint16_t offset = wr & mask;
  uint16_t capacity = mask + 1;
  if (offset + len > capacity) first = capacity - offset;       // Handle ring buffer wrap-around
  if (first) wizBurstWrite(offset, S_TXB(sn), data, first);
  if (len > first) wizBurstWrite(0, S_TXB(sn), data + first, len - first);
  wizWrite16(Sn_TX_WR, S_REG(sn), wr + len);                    // Update write pointer
  wizWrite(Sn_CR, S_REG(sn), CR_SEND);                          // Trigger packet transmission
  return w5500_wait_command(sn, 100);
}

// ---------------------------------------------------------
// SEND FIXED REPLY STRING FROM PROGMEM ON CONTROL SOCKET
//
// Returns:
//   true  = Reply sent successfully
//   false = Control socket not connected or send error
// ---------------------------------------------------------
static bool ftp_reply_P(PGM_P message)
{
  if (!ftpControlConnected) return false;
  strncpy_P(ftpReplyBuf, message, sizeof(ftpReplyBuf) - 1);
  ftpReplyBuf[sizeof(ftpReplyBuf) - 1] = '\0';
  uint16_t len = (uint16_t)strlen(ftpReplyBuf);
  return ftp_send(FTP_CONTROL_SOCKET, FTP_CONTROL_MASK,
                  (const uint8_t *)ftpReplyBuf, len);
}

// ---------------------------------------------------------
// SEND FORMATTED REPLY STRING FROM PROGMEM ON CONTROL SOCKET
//
// Returns:
//   true  = Reply sent successfully
//   false = Control socket not connected or send error
// ---------------------------------------------------------
static bool ftp_replyf_P(PGM_P fmt, ...)
{
  if (!ftpControlConnected) return false;
  va_list args;
  va_start(args, fmt);
  vsnprintf_P(ftpReplyBuf, sizeof(ftpReplyBuf), fmt, args);
  va_end(args);
  return ftp_send(FTP_CONTROL_SOCKET, FTP_CONTROL_MASK,
                  (const uint8_t *)ftpReplyBuf, strlen(ftpReplyBuf));
}

#define ftp_reply(s)       ftp_reply_P(PSTR(s))
#define ftp_replyf(fmt, ...) ftp_replyf_P(PSTR(fmt), ##__VA_ARGS__)
#define FTP_IS_CMD(s)      (strcmp_P(ftpCommand, PSTR(s)) == 0)

// ---------------------------------------------------------
// APPEND AND NORMALIZE PATH COMPONENTS INTO ftpPath
// Handles "." and ".." directory traversal safely.
//
// Returns:
//   true  = Path parsed and appended without overflow
//   false = Component or total path exceeds buffer limits
// ---------------------------------------------------------
static bool ftp_path_feed(const char *src)
{
  char component[32];
  while (*src) {
    while (*src == '/') src++;                                  // Skip redundant slashes
    if (!*src) break;

    uint8_t n = 0;
    while (*src && *src != '/') {
      if (n >= sizeof(component) - 1) return false;
      component[n++] = *src++;
    }
    component[n] = '\0';

    if (!strcmp_P(component, PSTR("."))) continue;              // Ignore current dir "."
    if (!strcmp_P(component, PSTR(".."))) {                     // Step up on parent dir ".."
      if (strcmp_P(ftpPath, PSTR("/"))) {
        char *last = strrchr(ftpPath, '/');
        if (last == ftpPath) ftpPath[1] = '\0';
        else if (last) *last = '\0';
      }
      continue;
    }

    uint8_t used = (uint8_t)strlen(ftpPath);
    uint8_t needed = n + (used > 1 ? 1 : 0);
    if (used + needed >= sizeof(ftpPath)) return false;         // Prevent ftpPath buffer overflow
    if (used > 1) ftpPath[used++] = '/';
    memcpy(ftpPath + used, component, n + 1);
  }
  return true;
}

// ---------------------------------------------------------
// RESOLVE RELATIVE OR ABSOLUTE FTP ARGUMENT INTO ftpPath
//
// Returns:
//   true  = Valid normalized path stored in ftpPath
//   false = Path invalid or too long
// ---------------------------------------------------------
static bool ftp_resolve_path(const char *arg)
{
  ftpPath[0] = '/';
  ftpPath[1] = '\0';
  if (!arg || !*arg) return ftp_path_feed(ftpCwd);              // Empty arg resolves to CWD
  if (*arg != '/' && !ftp_path_feed(ftpCwd)) return false;      // Relative path starts from CWD
  return ftp_path_feed(arg);
}

// ---------------------------------------------------------
// RESET PASSIVE DATA SOCKET STATE
// ---------------------------------------------------------
static void ftp_reset_data_state(void)
{
  ftpPassiveReady = false;
  ftpDataRD = 0;
}

// CLOSE DATA SOCKET AND RESET PASSIVE STATE
static void ftp_close_data(void)
{
  w5500_close_socket(FTP_DATA_SOCKET, 100);
  ftp_reset_data_state();
}

// ---------------------------------------------------------
// GRACEFULLY DISCONNECT AND CLOSE DATA SOCKET
// ---------------------------------------------------------
static void ftp_disconnect_data(void)
{
  uint8_t result = w5500_disconnect_socket(FTP_DATA_SOCKET, 100, 1000);
  if (result) {
    Serial.print(F("[FTP] Data socket disconnect status: 0x"));
    Serial.println(result, HEX);
  }
  ftp_reset_data_state();
}

// ---------------------------------------------------------
// CLOSE ANY OPEN FATFS FILE/DIR HANDLES AND RESET TRANSFER
// ---------------------------------------------------------
static void ftp_close_transfer_objects(void)
{
  if (ftpFileOpen) {
    f_close(&ftpFile);
    ftpFileOpen = false;
  }
  if (ftpDirOpen) {
    f_closedir(&ftpDir);
    ftpDirOpen = false;
  }
  ftpPendingLen = ftpPendingPos = 0;
  ftpTransfer = FTP_XFER_NONE;
  ftpFinishing = false;
}

// ---------------------------------------------------------
// ABORT ACTIVE TRANSFER, CLOSE DATA SOCKET AND NOTIFY CLIENT
// ---------------------------------------------------------
static void ftp_abort_transfer_P(uint16_t replyCode, PGM_P text)
{
  ftp_close_transfer_objects();
  ftp_close_data();
  ftp_replyf_P(PSTR("%u %S\r\n"), replyCode, text);
}

#define ftp_abort_transfer(code, text) ftp_abort_transfer_P((code), PSTR(text))

// ---------------------------------------------------------
// PREPARE DATA SOCKET IN PASSIVE LISTENING MODE
//
// Returns:
//   true  = Data socket listening on FTP_PASSIVE_PORT
//   false = Transfer already busy or socket error
// ---------------------------------------------------------
static bool ftp_prepare_passive(void)
{
  if (ftpTransfer != FTP_XFER_NONE) return false;
  ftp_close_data();
  if (w5500_tcp_listen(FTP_DATA_SOCKET, FTP_PASSIVE_PORT, 0, 100) != 0) return false;
  ftpPassiveReady = true;
  return true;
}

// ---------------------------------------------------------
// CHECK IF CLIENT CONNECTED TO DATA SOCKET
//
// Returns:
//   true  = Data socket is in SOCK_ESTABLISHED state
//   false = Not connected yet
// ---------------------------------------------------------
static bool ftp_data_connected(void)
{
  return w5500_socket_state(FTP_DATA_SOCKET) == SOCK_ESTABLISHED;
}

// ---------------------------------------------------------
// FLUSH PENDING CHUNK FROM bufferSD TO DATA SOCKET
//
// Returns:
//   true  = Chunk sent (or nothing pending)
//   false = W5500 busy or TX buffer full
// ---------------------------------------------------------
static bool ftp_data_send_pending(void)
{
  if (!ftpPendingLen) return true;
  if (wizRead(Sn_CR, S_REG(FTP_DATA_SOCKET)) != 0) return false;
  uint16_t count = ftpPendingLen - ftpPendingPos;
  if (wizRead16(Sn_TX_FSR, S_REG(FTP_DATA_SOCKET)) < count) return false;

  uint16_t wr = wizRead16(Sn_TX_WR, S_REG(FTP_DATA_SOCKET));
  uint16_t offset = wr & FTP_DATA_MASK;
  uint16_t capacity = FTP_DATA_MASK + 1;
  uint16_t first = count;
  if (offset + count > capacity) first = capacity - offset;     // Handle ring buffer wrap-around
  if (first) wizBurstWrite(offset, S_TXB(FTP_DATA_SOCKET), bufferSD + ftpPendingPos, first);
  if (count > first)
    wizBurstWrite(0, S_TXB(FTP_DATA_SOCKET), bufferSD + ftpPendingPos + first, count - first);
  wizWrite16(Sn_TX_WR, S_REG(FTP_DATA_SOCKET), wr + count);
  wizWrite(Sn_CR, S_REG(FTP_DATA_SOCKET), CR_SEND);
  ftpPendingPos += count;
  ftpPendingLen = ftpPendingPos = 0;
  ftpDataActivity = millis();                                   // Reset inactivity timer
  return true;
}

// ---------------------------------------------------------
// MARK OUTGOING TRANSFER AS FINISHED AND CLOSE FATFS HANDLES
// ---------------------------------------------------------
static void ftp_transfer_complete(void)
{
  if (ftpFileOpen) { f_close(&ftpFile); ftpFileOpen = false; }
  if (ftpDirOpen) { f_closedir(&ftpDir); ftpDirOpen = false; }
  ftpPendingLen = ftpPendingPos = 0;
  ftpFinishing = true;
}

// ---------------------------------------------------------
// WAIT FOR TX BUFFER DRAIN, DISCONNECT DATA AND SEND 226
// ---------------------------------------------------------
static void ftp_finish_after_send(void)
{
  if (wizRead16(Sn_TX_FSR, S_REG(FTP_DATA_SOCKET)) < FTP_DATA_CAPACITY) return;
  ftp_disconnect_data();
  ftpTransfer = FTP_XFER_NONE;
  ftpFinishing = false;
  ftp_reply("226 Transfer complete\r\n");
}

// ---------------------------------------------------------
// NON-BLOCKING DATA TRANSFER STATE MACHINE STEP
// Handles STOR (upload), RETR (download) and LIST/NLST/MLSD.
// ---------------------------------------------------------
static void ftp_transfer_step(void)
{
  if (ftpTransfer == FTP_XFER_NONE) return;

  uint8_t state = w5500_socket_state(FTP_DATA_SOCKET);
  if (millis() - ftpDataActivity > FTP_DATA_TIMEOUT) {          // Check 30s inactivity timeout
    uint16_t code = (state == SOCK_LISTEN) ? 425 : 426;
    ftp_abort_transfer_P(code, (code == 425)
      ? PSTR("Data connection timed out")
      : PSTR("Data transfer timed out"));
    return;
  }
  if (ftpFinishing) {
    ftp_finish_after_send();
    return;
  }
  if (state == SOCK_CLOSE_WAIT || state == SOCK_CLOSED) {       // Client closed data connection
    if (ftpTransfer == FTP_XFER_STOR && wizRead16(Sn_RX_RSR, S_REG(FTP_DATA_SOCKET)) == 0) {
      FRESULT res = ftpFileOpen ? f_close(&ftpFile) : FR_OK;    // Finalize uploaded file
      ftpFileOpen = false;
      ftp_disconnect_data();
      ftpTransfer = FTP_XFER_NONE;
      if (res == FR_OK) ftp_reply("226 Transfer complete\r\n");
      else ftp_reply("451 File close error\r\n");
      return;
    }
    if (ftpTransfer != FTP_XFER_STOR && !ftpPendingLen) {
      ftp_abort_transfer(426, "Data connection closed unexpectedly");
      return;
    }
  }
  if (!ftp_data_connected() && !(ftpTransfer == FTP_XFER_STOR &&
      (state == SOCK_CLOSE_WAIT || state == SOCK_CLOSED))) return;

  // --- STOR: Receive data from W5500 and write to SD ---
  if (ftpTransfer == FTP_XFER_STOR) {
    uint16_t available = wizRead16(Sn_RX_RSR, S_REG(FTP_DATA_SOCKET));
    if (!available) return;
    uint16_t count = available > sizeof(bufferSD) ? sizeof(bufferSD) : available;
    ftpDataRD = wizRead16(Sn_RX_RD, S_REG(FTP_DATA_SOCKET));
    uint16_t offset = ftpDataRD & FTP_DATA_MASK;
    uint16_t first = count;
    if (offset + count > FTP_DATA_MASK + 1) first = FTP_DATA_MASK + 1 - offset;
    if (first) wizBurstRead(offset, S_RXB(FTP_DATA_SOCKET), bufferSD, first);
    if (count > first) wizBurstRead(0, S_RXB(FTP_DATA_SOCKET), bufferSD + first, count - first);
    wizWrite16(Sn_RX_RD, S_REG(FTP_DATA_SOCKET), ftpDataRD + count);
    wizWrite(Sn_CR, S_REG(FTP_DATA_SOCKET), CR_RECV);
    if (!w5500_wait_command(FTP_DATA_SOCKET, 100)) {
      ftp_abort_transfer(451, "Data receive error");
      return;
    }
    UINT written = 0;
    FRESULT res = f_write(&ftpFile, bufferSD, count, &written);
    if (res != FR_OK || written != count) ftp_abort_transfer(451, "File write error");
    else ftpDataActivity = millis();
    return;
  }

  if (ftpPendingLen) {                                          // Flush any unsent TX chunk first
    ftp_data_send_pending();
    return;
  }
  if (wizRead(Sn_CR, S_REG(FTP_DATA_SOCKET)) != 0) return;

  // --- RETR: Read chunk from SD and send to W5500 ---
  if (ftpTransfer == FTP_XFER_RETR) {
    UINT read = 0;
    FRESULT res = f_read(&ftpFile, bufferSD, sizeof(bufferSD), &read);
    if (res != FR_OK) {
      ftp_abort_transfer(451, "File read error");
      return;
    }
    if (!read) {                                                // EOF reached
      ftp_transfer_complete();
      return;
    }
    ftpPendingLen = read;
    ftp_data_send_pending();
    return;
  }

  // --- LIST / NLST / MLSD: Read next directory entry ---
  if (ftpTransfer == FTP_XFER_LIST || ftpTransfer == FTP_XFER_NLST || ftpTransfer == FTP_XFER_MLSD) {
    FRESULT res = f_readdir(&ftpDir, &ftpInfo);
    if (res != FR_OK) {
      ftp_abort_transfer(451, "Directory read error");
      return;
    }
    if (!ftpInfo.fname[0]) {                                    // End of directory reached
      ftp_transfer_complete();
      return;
    }

    // Unpack FatFS bit-packed date and time fields
    uint16_t year  = 1980 + ((ftpInfo.fdate >> 9) & 0x7F);
    uint8_t  month = (ftpInfo.fdate >> 5) & 0x0F;
    uint8_t  day   = ftpInfo.fdate & 0x1F;
    uint8_t  hour  = (ftpInfo.ftime >> 11) & 0x1F;
    uint8_t  min   = (ftpInfo.ftime >> 5) & 0x3F;
    uint8_t  sec   = (ftpInfo.ftime & 0x1F) * 2;

    if (ftpTransfer == FTP_XFER_NLST) {
      snprintf_P(ftpLine, sizeof(ftpLine), PSTR("%s\r\n"), ftpInfo.fname);
    } else if (ftpTransfer == FTP_XFER_MLSD) {
      // Fallback to Jan 1 if date is unset (00-00-1980) for RFC 3659 compliance
      uint8_t m = (month >= 1 && month <= 12) ? month : 1;
      uint8_t d = (day >= 1 && day <= 31) ? day : 1;
      snprintf_P(ftpLine, sizeof(ftpLine),
                 PSTR("type=%S;size=%lu;modify=%04u%02u%02u%02u%02u%02u; %s\r\n"),
                 (ftpInfo.fattrib & AM_DIR) ? PSTR("dir") : PSTR("file"),
                 (unsigned long)ftpInfo.fsize,
                 (unsigned)year, (unsigned)m, (unsigned)d,
                 (unsigned)hour, (unsigned)min, (unsigned)sec,
                 ftpInfo.fname);
    } else {
      static const char months_P[] PROGMEM = "JanFebMarAprMayJunJulAugSepOctNovDec";
      char monStr[4] = "Jan";
      if (month >= 1 && month <= 12) {
        memcpy_P(monStr, months_P + (month - 1) * 3, 3);
      }
      uint8_t d = (day >= 1 && day <= 31) ? day : 1;
      char kind = (ftpInfo.fattrib & AM_DIR) ? 'd' : '-';
      snprintf_P(ftpLine, sizeof(ftpLine), PSTR("%crw-r--r-- 1 ftp ftp %lu %s %2u %02u:%02u %s\r\n"),
                 kind, (unsigned long)ftpInfo.fsize, monStr,
                 (unsigned)d, (unsigned)hour, (unsigned)min, ftpInfo.fname);
    }
    ftpPendingLen = strlen(ftpLine);
    memcpy(bufferSD, ftpLine, ftpPendingLen);
    ftp_data_send_pending();
  }
}

// ---------------------------------------------------------
// ADVANCE POINTER PAST LEADING SPACES
//
// Returns:
//   Pointer to first non-space character
// ---------------------------------------------------------
static char *ftp_skip_spaces(char *s)
{
  while (*s == ' ') s++;
  return s;
}

// ---------------------------------------------------------
// PARSE AND EXECUTE COMPLETED FTP COMMAND IN ftpCommand
// ---------------------------------------------------------
static void ftp_command_received(void)
{
  char *arg = strchr(ftpCommand, ' ');
  if (arg) *arg++ = '\0'; else arg = ftpCommand + strlen(ftpCommand);
  arg = ftp_skip_spaces(arg);
  for (char *p = ftpCommand; *p; p++)
    if (*p >= 'a' && *p <= 'z') *p -= ('a' - 'A');              // Convert command verb to uppercase

  // During a data transfer, keep the SD state stable. ABOR and QUIT remain
  // available so the client can cancel the transfer or close the session.
  if (ftpTransfer != FTP_XFER_NONE && !FTP_IS_CMD("ABOR") &&
      !FTP_IS_CMD("QUIT") && !FTP_IS_CMD("NOOP")) {
    ftp_reply("450 Transfer in progress\r\n");
    return;
  }

  // --- Authentication & Session Control ---
  if (FTP_IS_CMD("USER")) {
    ftpLoggedIn = false;
    ftpUserSeen = (strcmp_P(arg, PSTR("Z80")) == 0);
    if (ftpUserSeen)
      ftp_reply("331 Password required\r\n");
    else
      ftp_reply("530 Login incorrect\r\n");
    return;
  }
  if (FTP_IS_CMD("PASS")) {
    if (ftpUserSeen && strcmp(arg, netcfg.ftp_password) == 0) {
      ftpLoggedIn = true;
      ftpRenameFrom[0] = '\0';
      ftp_reply("230 Login successful\r\n");
    } else {
      ftpLoggedIn = false;
      ftp_reply("530 Login incorrect\r\n");
      SERIAL_PRINTF("[FTP] Wrong pwd %s (%s)\r\n", arg, netcfg.ftp_password);
    }
    return;
  }
  if (FTP_IS_CMD("QUIT")) {
    ftp_reply("221 Goodbye\r\n");
    ftp_close_transfer_objects(); ftp_close_data(); w5500_close_socket(FTP_CONTROL_SOCKET, 100);
    ftpControlConnected = ftpLoggedIn = ftpUserSeen = false;
    return;
  }
  if (FTP_IS_CMD("SYST")) { ftp_reply("215 UNIX Type: L8\r\n"); return; }
  if (FTP_IS_CMD("FEAT")) { ftp_reply("211-Features\r\n PASV\r\n EPSV\r\n SIZE\r\n MLSD\r\n MFMT\r\n211 End\r\n"); return; }
  if (FTP_IS_CMD("NOOP")) { ftp_reply("200 OK\r\n"); return; }
  if (FTP_IS_CMD("TYPE")) { ftp_reply("200 Type set\r\n"); return; }
  if (FTP_IS_CMD("OPTS")) { ftp_reply("200 UTF8 option ignored; short filenames active\r\n"); return; }
  if (FTP_IS_CMD("ABOR")) {
    if (ftpTransfer != FTP_XFER_NONE) ftp_abort_transfer(226, "Transfer aborted");
    else ftp_reply("225 No transfer in progress\r\n");
    return;
  }
  if (!ftpLoggedIn) { ftp_reply("530 Please login with USER and PASS\r\n"); return; }

  // --- Directory Navigation ---
  if (FTP_IS_CMD("PWD") || FTP_IS_CMD("XPWD")) {
    ftp_replyf("257 \"%s\" is the current directory\r\n", ftpCwd); return;
  }
  bool cdup = FTP_IS_CMD("CDUP");
  if (cdup) { arg[0] = '.'; arg[1] = '.'; arg[2] = '\0'; }
  if (FTP_IS_CMD("CWD") || FTP_IS_CMD("XCWD") || cdup) {
    if (!ftp_resolve_path(arg)) { ftp_reply("550 Invalid path\r\n"); return; }
    DIR check;
    FRESULT res = f_opendir(&check, ftpPath);
    if (res != FR_OK) { ftp_reply("550 Directory unavailable\r\n"); return; }
    f_closedir(&check);
    strncpy(ftpCwd, ftpPath, sizeof(ftpCwd) - 1); ftpCwd[sizeof(ftpCwd) - 1] = '\0';
    ftp_replyf("250 Directory changed to %s\r\n", ftpCwd); return;
  }

  // --- Passive / Active Mode Setup ---
  if (FTP_IS_CMD("PASV") || FTP_IS_CMD("EPSV")) {
    if (!ftp_prepare_passive()) { ftp_reply("425 Cannot open passive listener\r\n"); return; }
    if (FTP_IS_CMD("EPSV"))
      ftp_replyf("229 Entering Extended Passive Mode (|||%u|)\r\n", (unsigned)FTP_PASSIVE_PORT);
    else
      ftp_replyf("227 Entering Passive Mode (%u,%u,%u,%u,%u,%u)\r\n",
        netcfg.ip[0], netcfg.ip[1], netcfg.ip[2], netcfg.ip[3],
        (unsigned)FTP_PASSIVE_PORT >> 8, (unsigned)FTP_PASSIVE_PORT & 0xFF);
    return;
  }
  if (FTP_IS_CMD("PORT") || FTP_IS_CMD("EPRT")) { ftp_reply("502 Active mode not supported\r\n"); return; }

  // --- File & Directory Management ---
  if (FTP_IS_CMD("MKD") || FTP_IS_CMD("XMKD")) {
    if (!ftp_resolve_path(arg)) { ftp_reply("550 Invalid path\r\n"); return; }
    FRESULT res = f_mkdir(ftpPath);
    if (res == FR_OK) ftp_replyf("257 \"%s\" created\r\n", ftpPath);
    else ftp_replyf("550 Create failed (%u)\r\n", (unsigned)res);
    return;
  }
  if (FTP_IS_CMD("RMD") || FTP_IS_CMD("XRMD") || FTP_IS_CMD("DELE")) {
    if (!ftp_resolve_path(arg)) { ftp_reply("550 Invalid path\r\n"); return; }
    FRESULT res = f_unlink(ftpPath);
    if (res == FR_OK) ftp_reply("250 Deleted\r\n");
    else ftp_replyf("550 Delete failed (%u)\r\n", (unsigned)res);
    return;
  }
  if (FTP_IS_CMD("RNFR")) {
    if (!ftp_resolve_path(arg)) { ftp_reply("550 Invalid path\r\n"); return; }
    FILINFO info;
    if (f_stat(ftpPath, &info) != FR_OK) {
      ftpRenameFrom[0] = '\0';
      ftp_reply("550 File or directory unavailable\r\n");
      return;
    }
    strncpy(ftpRenameFrom, ftpPath, sizeof(ftpRenameFrom) - 1);
    ftpRenameFrom[sizeof(ftpRenameFrom) - 1] = '\0';
    ftp_reply("350 Ready for RNTO\r\n");
    return;
  }
  if (FTP_IS_CMD("RNTO")) {
    if (!ftpRenameFrom[0]) { ftp_reply("503 Bad sequence of commands\r\n"); return; }
    if (!ftp_resolve_path(arg)) { ftpRenameFrom[0] = '\0'; ftp_reply("550 Invalid path\r\n"); return; }
    FRESULT res = f_rename(ftpRenameFrom, ftpPath);
    ftpRenameFrom[0] = '\0';
    if (res == FR_OK) ftp_reply("250 Rename successful\r\n");
    else ftp_replyf("550 Rename failed (%u)\r\n", (unsigned)res);
    return;
  }
  if (FTP_IS_CMD("SIZE")) {
    if (!ftp_resolve_path(arg)) { ftp_reply("550 Invalid path\r\n"); return; }
    FILINFO info; FRESULT res = f_stat(ftpPath, &info);
    if (res == FR_OK && !(info.fattrib & AM_DIR)) ftp_replyf("213 %lu\r\n", (unsigned long)info.fsize);
    else ftp_reply("550 File unavailable\r\n");
    return;
  }
  if (FTP_IS_CMD("MFMT")) {
    char *space = strchr(arg, ' ');
    if (!space || (space - arg) != 14) { ftp_reply("501 Syntax error in parameters\r\n"); return; }
    for (uint8_t i = 0; i < 14; i++) {
      if (arg[i] < '0' || arg[i] > '9') { ftp_reply("501 Invalid timestamp\r\n"); return; }
    }
    *space = '\0';
    char *pathArg = ftp_skip_spaces(space + 1);
    if (!ftp_resolve_path(pathArg)) { ftp_reply("550 Invalid path\r\n"); return; }

    uint16_t year = (arg[0] - '0') * 1000 + (arg[1] - '0') * 100 +
                    (arg[2] - '0') * 10   + (arg[3] - '0');
    uint8_t month = (arg[4] - '0') * 10   + (arg[5] - '0');
    uint8_t day   = (arg[6] - '0') * 10   + (arg[7] - '0');
    uint8_t hour  = (arg[8] - '0') * 10   + (arg[9] - '0');
    uint8_t min   = (arg[10] - '0') * 10  + (arg[11] - '0');
    uint8_t sec   = (arg[12] - '0') * 10  + (arg[13] - '0');

    if (year < 1980 || month < 1 || month > 12 || day < 1 || day > 31 ||
        hour > 23 || min > 59 || sec > 59) {
      ftp_reply("501 Invalid timestamp\r\n");
      return;
    }

    FILINFO fno;
    fno.fdate = ((WORD)(year - 1980) << 9) | ((WORD)month << 5) | (WORD)day;
    fno.ftime = ((WORD)hour << 11) | ((WORD)min << 5) | ((WORD)(sec / 2));

    if (f_utime(ftpPath, &fno) == FR_OK)
      ftp_replyf("213 Modify=%s; %s\r\n", arg, ftpPath);
    else
      ftp_reply("550 Cannot set modification time\r\n");
    return;
  }
  if (FTP_IS_CMD("REST")) {
    ftpRestOffset = strtoul(arg, NULL, 10); ftp_reply("350 Restart position accepted\r\n"); return;
  }

  // --- Data Transfer Initiation (Files & Directories) ---
  if (FTP_IS_CMD("RETR") || FTP_IS_CMD("STOR") || FTP_IS_CMD("APPE")) {
    if (!ftpPassiveReady) { ftp_reply("425 Use PASV or EPSV first\r\n"); return; }
    if (ftpTransfer != FTP_XFER_NONE) { ftp_reply("450 Transfer already active\r\n"); return; }
    if (!ftp_resolve_path(arg)) { ftp_reply("550 Invalid path\r\n"); return; }
    bool isRetr = FTP_IS_CMD("RETR");
    BYTE mode;
    if (isRetr) mode = FA_READ;
    else if (ftpCommand[0] == 'A') mode = FA_WRITE | FA_OPEN_ALWAYS;
    else mode = FA_WRITE | (ftpRestOffset ? FA_OPEN_EXISTING : FA_CREATE_ALWAYS);
    FRESULT res = f_open(&ftpFile, ftpPath, mode);
    if (res != FR_OK) { ftp_replyf("550 File open failed (%u)\r\n", (unsigned)res); return; }
    ftpFileOpen = true;
    if (!isRetr && ftpCommand[0] == 'A') {
      res = f_lseek(&ftpFile, f_size(&ftpFile));
    } else if (ftpRestOffset) {
      res = f_lseek(&ftpFile, ftpRestOffset);
    }
    if (res != FR_OK) { ftp_abort_transfer(550, "Seek failed"); return; }
    ftpRestOffset = 0;
    ftpTransfer = isRetr ? FTP_XFER_RETR : FTP_XFER_STOR;
    ftpDataActivity = millis();
    if (isRetr) ftp_reply("150 Opening data connection for file\r\n");
    else ftp_reply("150 Ready to receive file\r\n");
    return;
  }

  if (FTP_IS_CMD("LIST") || FTP_IS_CMD("NLST") || FTP_IS_CMD("MLSD")) {
    if (!ftpPassiveReady) { ftp_reply("425 Use PASV or EPSV first\r\n"); return; }
    if (ftpTransfer != FTP_XFER_NONE) { ftp_reply("450 Transfer already active\r\n"); return; }
    char *listArg = arg;
    if (*listArg == '-') { char *space = strchr(listArg, ' '); listArg = space ? ftp_skip_spaces(space) : arg + strlen(arg); }
    if (!ftp_resolve_path(listArg)) { ftp_reply("550 Invalid path\r\n"); return; }
    FRESULT res = f_opendir(&ftpDir, ftpPath);
    if (res != FR_OK) { ftp_reply("550 Directory unavailable\r\n"); return; }
    ftpDirOpen = true;
    ftpTransfer = FTP_IS_CMD("NLST") ? FTP_XFER_NLST :
                  (FTP_IS_CMD("MLSD") ? FTP_XFER_MLSD : FTP_XFER_LIST);
    ftpDataActivity = millis();
    ftp_reply("150 Opening data connection for directory list\r\n");
    return;
  }

  ftp_reply("502 Command not implemented\r\n");
}

// ---------------------------------------------------------
// NON-BLOCKING CONTROL SOCKET STATE MACHINE STEP
// Manages client connection lifecycle and reads command lines.
// ---------------------------------------------------------
static void ftp_control_step(void)
{
  uint8_t state = w5500_socket_state(FTP_CONTROL_SOCKET);
  if (state == SOCK_LISTEN) return;
  if (state == SOCK_CLOSED && !ftpControlConnected) {
    w5500_tcp_listen(FTP_CONTROL_SOCKET, FTP_CONTROL_PORT, 0, 100); // Re-open listener after disconnect
    return;
  }
  if (state == SOCK_ESTABLISHED && !ftpControlConnected) {      // New client connected
    ftpControlConnected = true;
    ftpLoggedIn = false;
    ftpUserSeen = false;
    ftpCommand[0] = '\0';
    ftpLineOverflow = false;
    ftp_reply("220 Z80-MBC2-V FTP ready\r\n");
  }
  if (!ftpControlConnected) return;

  if (state == SOCK_CLOSE_WAIT || state == SOCK_CLOSED) {       // Client disconnected
    ftp_close_transfer_objects(); ftp_close_data(); w5500_close_socket(FTP_CONTROL_SOCKET, 100);
    ftpControlConnected = ftpLoggedIn = false;
    w5500_tcp_listen(FTP_CONTROL_SOCKET, FTP_CONTROL_PORT, 0, 100);
    return;
  }
  if (state != SOCK_ESTABLISHED) return;

  for (uint8_t n = 0; n < FTP_COMMAND_BUDGET; n++) {            // Read up to 96 bytes per loop pass
    uint16_t available = wizRead16(Sn_RX_RSR, S_REG(FTP_CONTROL_SOCKET));
    if (!available) break;
    uint16_t rd = wizRead16(Sn_RX_RD, S_REG(FTP_CONTROL_SOCKET));
    uint8_t ch = wizRead(rd & FTP_CONTROL_MASK, S_RXB(FTP_CONTROL_SOCKET));
    rd++;
    wizWrite16(Sn_RX_RD, S_REG(FTP_CONTROL_SOCKET), rd);
    wizWrite(Sn_CR, S_REG(FTP_CONTROL_SOCKET), CR_RECV);
    w5500_wait_command(FTP_CONTROL_SOCKET, 100);

    if (ftpIgnoreLF) {                                          // Skip '\n' immediately after '\r'
      ftpIgnoreLF = false;
      if (ch == '\n') continue;
    }
    if (ch == '\r' || ch == '\n') {                             // End of command line
      if (ch == '\r') ftpIgnoreLF = true;
      if (ftpLineOverflow) {
        ftpLineOverflow = false;
        ftpCommand[0] = '\0';
        ftp_reply("500 Command line too long\r\n");
      } else if (ftpCommand[0]) {
        ftp_command_received();
        ftpCommand[0] = '\0';
      }
      return;
    }
    uint8_t len = strlen(ftpCommand);
    if (len < sizeof(ftpCommand) - 1) {
      ftpCommand[len] = ch;
      ftpCommand[len + 1] = '\0';
    } else ftpLineOverflow = true;
  }
}

// ---------------------------------------------------------
// PUBLIC FUNCTIONS
// ---------------------------------------------------------

// ---------------------------------------------------------
// INITIALIZE FTP SERVER AND OPEN CONTROL LISTENER SOCKET
// ---------------------------------------------------------
void FTP_init(void)
{
  ftp_close_transfer_objects();
  ftp_close_data();
  w5500_close_socket(FTP_CONTROL_SOCKET, 100);
  ftpControlConnected = ftpLoggedIn = ftpUserSeen = ftpPassiveReady = false;
  ftpIgnoreLF = ftpLineOverflow = false;
  ftpCommand[0] = '\0';
  ftpCwd[0] = '/'; ftpCwd[1] = '\0';
  ftpRenameFrom[0] = '\0';
  ftpRestOffset = 0;
  ftpRunning = false;
  if (!eth_ok) return;

  wizWrite(Sn_RXBUF_SIZE, S_REG(FTP_CONTROL_SOCKET), FTP_BUF_2K); // Allocate 2K RX/TX buffers
  wizWrite(Sn_TXBUF_SIZE, S_REG(FTP_CONTROL_SOCKET), FTP_BUF_2K);
  wizWrite(Sn_RXBUF_SIZE, S_REG(FTP_DATA_SOCKET), FTP_BUF_2K);
  wizWrite(Sn_TXBUF_SIZE, S_REG(FTP_DATA_SOCKET), FTP_BUF_2K);

  ftpRunning = true;
  if (w5500_tcp_listen(FTP_CONTROL_SOCKET, FTP_CONTROL_PORT, 0, 100) != 0)
  {
    ftpRunning = false;
    Serial.println(F("[FTP] Failed to listen on control socket"));
  }
}

// ---------------------------------------------------------
// MAIN FTP POLLING HANDLER (CALLED FROM MENU LOOP)
// Runs only while Z80 is stopped (inTheMenu != 0).
// ---------------------------------------------------------
void FTP_handler(void)
{
  if (!ftpRunning || !eth_ok || !inTheMenu) return;
  if (!w5500_spi_bus_available()) return;                    // SD card still owns the shared SPI bus
  ftp_control_step();
  ftp_transfer_step();
}

// ---------------------------------------------------------
// STOP FTP SERVER AND CLOSE ALL SOCKETS AND FILES
// ---------------------------------------------------------
void FTP_stop(void)
{
  ftp_close_transfer_objects();
  ftp_close_data();
  w5500_close_socket(FTP_CONTROL_SOCKET, 100);
  ftpControlConnected = ftpLoggedIn = ftpUserSeen = false;
  ftpRunning = false;
}
