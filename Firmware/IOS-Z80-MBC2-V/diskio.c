/*-----------------------------------------------------------------------*/
/* Low level disk I/O module for ATmega1284P (Z80-MBC2-V)                */
/* Self-contained timeouts (no external 10ms timer required)             */
/*-----------------------------------------------------------------------*/

#include <avr/io.h>
#include <util/delay.h>
#include "ff.h"
#include "diskio.h"

/* Pin definitions for ATmega1284P hardware SPI (PORTB) */
/* PB4 = SS (SD CS), PB5 = MOSI, PB6 = MISO, PB7 = SCK  */
/* NOTE: PB0..PB3 are used by Z80 control signals -> use bitwise ops ONLY! */

#define CS_LOW()    (PORTB &= ~_BV(PB4))
#define CS_HIGH()   (PORTB |=  _BV(PB4))

// SPI clock speed settings (F_CPU = 20 MHz)
#define FCLK_SLOW() { SPCR = _BV(SPE) | _BV(MSTR) | _BV(SPR1) | _BV(SPR0); SPSR &= ~_BV(SPI2X); } // Slow 156kHz
#define FCLK_FAST() { SPCR = _BV(SPE) | _BV(MSTR); SPSR |= _BV(SPI2X); }                          // Fast 10MHz
//#define FCLK_FAST() { SPCR = _BV(SPE) | _BV(MSTR); SPSR &= ~_BV(SPI2X); }                         // Fast 5MHz



/* MMC/SD command definitions */
#define CMD0    (0)         /* GO_IDLE_STATE */
#define CMD1    (1)         /* SEND_OP_COND (MMC) */
#define ACMD41  (0x80+41)   /* SEND_OP_COND (SDC) */
#define CMD8    (8)         /* SEND_IF_COND */
#define CMD9    (9)         /* SEND_CSD */
#define CMD10   (10)        /* SEND_CID */
#define CMD12   (12)        /* STOP_TRANSMISSION */
#define ACMD13  (0x80+13)   /* SD_STATUS (SDC) */
#define CMD16   (16)        /* SET_BLOCKLEN */
#define CMD17   (17)        /* READ_SINGLE_BLOCK */
#define CMD18   (18)        /* READ_MULTIPLE_BLOCK */
#define CMD23   (23)        /* SET_BLOCK_COUNT (MMC) */
#define ACMD23  (0x80+23)   /* SET_WR_BLK_ERASE_COUNT (SDC) */
#define CMD24   (24)        /* WRITE_BLOCK */
#define CMD25   (25)        /* WRITE_MULTIPLE_BLOCK */
#define CMD55   (55)        /* APP_CMD */
#define CMD58   (58)        /* READ_OCR */

/* Card type flags */
#define CT_MMC      0x01
#define CT_SD1      0x02
#define CT_SD2      0x04
#define CT_SDC      (CT_SD1|CT_SD2)
#define CT_BLOCK    0x08

static volatile DSTATUS Stat = STA_NOINIT;
static BYTE CardType;

/*-----------------------------------------------------------------------*/
/* SPI low-level helpers                                                 */
/*-----------------------------------------------------------------------*/

static void power_on(void)
{
    CS_HIGH();
    DDRB |= _BV(PB4) | _BV(PB5) | _BV(PB7); /* SS, MOSI, SCK as outputs */
    DDRB &= ~_BV(PB6);                      /* MISO as input */
    PORTB |= _BV(PB6);                      /* MISO pull-up */
    FCLK_SLOW();
}

static BYTE xchg_spi(BYTE dat)
{
    SPDR = dat;
    loop_until_bit_is_set(SPSR, SPIF);
    return SPDR;
}

static void rcvr_spi_multi(BYTE *buff, UINT btr)
{
    do {
        SPDR = 0xFF;
        loop_until_bit_is_set(SPSR, SPIF);
        *buff++ = SPDR;
        SPDR = 0xFF;
        loop_until_bit_is_set(SPSR, SPIF);
        *buff++ = SPDR;
    } while (btr -= 2);
}

static void xmit_spi_multi(const BYTE *buff, UINT btw)
{
    do {
        SPDR = *buff++;
        loop_until_bit_is_set(SPSR, SPIF);
        SPDR = *buff++;
        loop_until_bit_is_set(SPSR, SPIF);
    } while (btw -= 2);
}

static int wait_ready(UINT wt_ms)
{
    BYTE d;
    uint32_t loops = (uint32_t)wt_ms * 100; /* 10us per loop */
    do {
        d = xchg_spi(0xFF);
        if (d == 0xFF) return 1;
        _delay_us(10);
    } while (--loops);
    return 0;
}

static void deselect(void)
{
    CS_HIGH();
    xchg_spi(0xFF); /* Dummy clock to force DO hi-z */
}

static int select(void)
{
    CS_LOW();
    xchg_spi(0xFF); /* Dummy clock */
    if (wait_ready(500)) return 1;
    deselect();
    return 0;
}

static int rcvr_datablock(BYTE *buff, UINT btr)
{
    BYTE token;
    uint16_t loops = 20000; /* 200ms timeout (10us per loop) */
    do {
        token = xchg_spi(0xFF);
        if (token != 0xFF) break;
        _delay_us(10);
    } while (--loops);

    if (token != 0xFE) return 0;

    rcvr_spi_multi(buff, btr);
    xchg_spi(0xFF); /* Discard CRC */
    xchg_spi(0xFF);
    return 1;
}

static int xmit_datablock(const BYTE *buff, BYTE token)
{
    BYTE resp;
    if (!wait_ready(500)) return 0;

    xchg_spi(token);
    if (token != 0xFD) {
        xmit_spi_multi(buff, 512);
        xchg_spi(0xFF); /* Dummy CRC */
        xchg_spi(0xFF);
        resp = xchg_spi(0xFF);
        if ((resp & 0x1F) != 0x05) return 0;
    }
    return 1;
}

static BYTE send_cmd(BYTE cmd, DWORD arg)
{
    BYTE n, res;

    if (cmd & 0x80) { /* ACMD<n> is the command sequence of CMD55-CMD<n> */
        cmd &= 0x7F;
        res = send_cmd(CMD55, 0);
        if (res > 1) return res;
    }

    if (cmd != CMD12) {
        deselect();
        if (cmd == CMD0) {
            /* Do NOT call wait_ready() before CMD0: uninitialized cards may hold DO low! */
            CS_LOW();
            xchg_spi(0xFF);
        } else {
            if (!select()) return 0xFF;
        }
    }

    xchg_spi(0x40 | cmd);
    xchg_spi((BYTE)(arg >> 24));
    xchg_spi((BYTE)(arg >> 16));
    xchg_spi((BYTE)(arg >> 8));
    xchg_spi((BYTE)arg);

    n = 0x01;
    if (cmd == CMD0) n = 0x95;
    if (cmd == CMD8) n = 0x87;
    xchg_spi(n);

    if (cmd == CMD12) xchg_spi(0xFF);

    n = 10;
    do {
        res = xchg_spi(0xFF);
    } while ((res & 0x80) && --n);

    return res;
}

/*-----------------------------------------------------------------------*/
/* Public FatFs Disk I/O Functions                                       */
/*-----------------------------------------------------------------------*/

DSTATUS disk_status(BYTE pdrv)
{
    if (pdrv) return STA_NOINIT;
    return Stat;
}

#define OCR_LEN 4
#define CSD_LEN 16

DSTATUS disk_initialize(BYTE pdrv)
{
    BYTE n, cmd, ty, ocr[OCR_LEN];
    uint16_t timeout;

    if (pdrv) return STA_NOINIT;
    power_on();

    for (n = 10; n; n--) xchg_spi(0xFF); /* 80 dummy clocks */

    ty = 0;
    if (send_cmd(CMD0, 0) == 1) {
        timeout = 1000; /* 1000ms init timeout */
        if (send_cmd(CMD8, 0x1AA) == 1) { /* SDv2 */
            for (n = 0; n < OCR_LEN; n++) *(ocr + n) = xchg_spi(0xFF);
            if (*(ocr + 2) == 0x01 && *(ocr + 3) == 0xAA) {
                while (timeout && send_cmd(ACMD41, 1UL << 30)) {
                    _delay_ms(1);
                    timeout--;
                }
                if (timeout && send_cmd(CMD58, 0) == 0) {
                    for (n = 0; n < OCR_LEN; n++) *(ocr + n) = xchg_spi(0xFF);
                    ty = (*ocr & 0x40) ? CT_SD2 | CT_BLOCK : CT_SD2;
                }
            }
        } else { /* SDv1 or MMCv3 */
            if (send_cmd(ACMD41, 0) <= 1) {
                ty = CT_SD1; cmd = ACMD41;
            } else {
                ty = CT_MMC; cmd = CMD1;
            }
            while (timeout && send_cmd(cmd, 0)) {
                _delay_ms(1);
                timeout--;
            }
            if (!timeout || send_cmd(CMD16, 512) != 0) ty = 0;
        }
    }
    CardType = ty;
    deselect();

    if (ty) {
        FCLK_FAST();
        Stat &= ~STA_NOINIT;
    } else {
        Stat = STA_NOINIT;
    }

    return Stat;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv || !count) return RES_PARERR;
    if (Stat & STA_NOINIT) return RES_NOTRDY;

    /* Ensure fast SPI clock in case W5500 changed SPCR/SPSR */
    FCLK_FAST();

    if (!(CardType & CT_BLOCK)) sector *= 512;

    if (count == 1) {
        if ((send_cmd(CMD17, sector) == 0) && rcvr_datablock(buff, 512)) {
            count = 0;
        }
    } else {
        if (send_cmd(CMD18, sector) == 0) {
            do {
                if (!rcvr_datablock(buff, 512)) break;
                buff += 512;
            } while (--count);
            send_cmd(CMD12, 0);
        }
    }
    deselect();

    return count ? RES_ERROR : RES_OK;
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv || !count) return RES_PARERR;
    if (Stat & STA_NOINIT) return RES_NOTRDY;

    /* Ensure fast SPI clock in case W5500 changed SPCR/SPSR */
    FCLK_FAST();

    if (!(CardType & CT_BLOCK)) sector *= 512;

    if (count == 1) {
        if ((send_cmd(CMD24, sector) == 0) && xmit_datablock(buff, 0xFE)) {
            count = 0;
        }
    } else {
        if (CardType & CT_SDC) send_cmd(ACMD23, count);
        if (send_cmd(CMD25, sector) == 0) {
            do {
                if (!xmit_datablock(buff, 0xFC)) break;
                buff += 512;
            } while (--count);
            if (!xmit_datablock(0, 0xFD)) count = 1;
        }
    }
    deselect();

    return count ? RES_ERROR : RES_OK;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    DRESULT res;
    BYTE n, csd[CSD_LEN];
    DWORD csize;

    if (pdrv) return RES_PARERR;
    if (Stat & STA_NOINIT) return RES_NOTRDY;

    FCLK_FAST();
    res = RES_ERROR;

    switch (cmd) {
        case CTRL_SYNC:
            if (select()) res = RES_OK;
            break;

        case GET_SECTOR_COUNT:
            if ((send_cmd(CMD9, 0) == 0) && rcvr_datablock(csd, 16)) {
                if ((*csd >> 6) == 1) { /* SDC ver 2.00 */
                    csize = *(csd + 9) + ((WORD)*(csd + 8) << 8) + ((DWORD)(*(csd + 7) & 63) << 16) + 1;
                    *(LBA_t*)buff = csize << 10;
                } else { /* SDC ver 1.XX or MMC */
                    n = (*(csd + 5) & 15) + ((*(csd + 10) & 128) >> 7) + ((*(csd + 9) & 3) << 1) + 2;
                    csize = (*(csd + 8) >> 6) + ((WORD)*(csd + 7) << 2) + ((WORD)(*(csd + 6) & 3) << 10) + 1;
                    *(LBA_t*)buff = csize << (n - 9);
                }
                res = RES_OK;
            }
            break;

        case GET_BLOCK_SIZE:
            *(DWORD*)buff = 128;
            res = RES_OK;
            break;

        default:
            res = RES_PARERR;
    }

    deselect();
    return res;
}
