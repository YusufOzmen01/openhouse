/* openhouse radio firmware. Default: the Vive Tracker 1.0's nRF51822 (replaces HTC's radio app at 0x400).
 * DML_IDX: Valve's nRF52 radio module (Index controller and relatives), same updater protocol.
 *
 * SAFETY: this image is installed by HTC's 1 KB bootloader and can only be replaced through its own
 * updater (frames Y/Z/[/!/0x20 below, same protocol and replies as HTC's app). So:
 *   - no interrupts at all (everything is polled): nothing depends on how the bootloader forwards IRQs;
 *   - the SPI slave and the updater are serviced first in every loop iteration;
 *   - the radio link starts 1 s after boot and is skipped entirely in safe mode (3 quick resets in a
 *     row, or the LPC asks for it with frame 'O' 'S'), so a link bug can't lock the updater out;
 *   - a watchdog (8 s) resets any hang; it is fed right before every deliberate reset so the
 *     bootloader always gets the full period to install an image.
 * SPI slave setup copied from HTC's app (FUN_00002de4): SPIS1, SCK P0.0, MISO P0.1, MOSI P0.2,
 * CSN P0.3, mode 0, MSB first, DEF 0xFE ("busy"), ORC 0x00, END->ACQUIRE short. */
#include <stdint.h>
#include <string.h>
#include "nrf.h"
#include "doorman_link.h"
#include <stddef.h>
#include "ohauth.h"                                         /* link keys: ai/doorman/link-keys.md */
static void addr_check(void);
#ifdef DML_FAKE
#pragma GCC diagnostic ignored "-Wunused-function"         /* the test device has no main MCU: its SPI side goes unused */
#endif
#define DMC_YIELD() addr_check()                           /* the codec checks for POLLs between fields */
#include "doorman_codec.h"
#ifdef DML_IDX
#include "doorman_flood.h"
#include "doorman_lh2p.h"                                  /* batches: the nRF52 radios have the RAM for it */
#define DLG_YIELD() addr_check()
#include "doorman_lh2gen.h"                                /* test load: a synthetic LH2 device (air op 'G') */
#define DML_JF_MINE (DML_JF_CHECK | DML_JF_BATCH | DML_JF_BATCH32)
#else
#define DML_JF_MINE DML_JF_CHECK
#endif

#define STAGE_BASE   0x10000u
/* The link key (ohauth.h) is kept twice, in pages nothing else writes: the top of the app area (radio*.ld end below
   it) and the top of staging (STAGE_MAX ends below it). Whatever a stock bootloader's install erases, one is left. */
#ifdef DML_IDX
#define STAGE_MAX    0xE000u           /* 0x10000-0x1DFFF; 0x1E000 the key; 0x1F000-0x1FFFF holds Valve's record page */
#define KEY_PAGE_A   0xF000u
#define KEY_PAGE_B   0x1E000u
#else
#define STAGE_MAX    0xF400u           /* 0x10000-0x1F3FF; 0x1F400 the key */
#define KEY_PAGE_A   0xF800u
#define KEY_PAGE_B   0x1F400u
#endif
#ifdef DML_IDX
/* Valve nRF52 radio (Index controller, Vive Tracker 2018, Vive Pro controller, Tundra tracker), app at
 * 0x1000. Header in the Cortex-M4's reserved vector slots: +0x1C length, +0x20 marker, +0x24 version.
 * SPIS1: MOSI P0.13, MISO P0.12, SCK P0.14, CSN P0.11. P0.20 = "reply waiting" line to the main MCU. */
#define HDR_LEN      0x1Cu
#define HDR_MARK     0x20u
#define ATTN_PIN     20
#else
#define HDR_LEN      0x10u
#define HDR_MARK     0x14u
#endif
#ifdef DML_IDX
#define S_TXPTR   NRF_SPIS1->TXD.PTR
#define S_MAXTX   NRF_SPIS1->TXD.MAXCNT
#define S_AMTTX   NRF_SPIS1->TXD.AMOUNT
#define S_RXPTR   NRF_SPIS1->RXD.PTR
#define S_MAXRX   NRF_SPIS1->RXD.MAXCNT
#define S_AMTRX   NRF_SPIS1->RXD.AMOUNT
#else
#define S_TXPTR   NRF_SPIS1->TXDPTR
#define S_MAXTX   NRF_SPIS1->MAXTX
#define S_AMTTX   NRF_SPIS1->AMOUNTTX
#define S_RXPTR   NRF_SPIS1->RXDPTR
#define S_MAXRX   NRF_SPIS1->MAXRX
#define S_AMTRX   NRF_SPIS1->AMOUNTRX
#endif
#define MARK_INSTALL 0x01051974u
#define MARK_BOOT    0xF001BA11u

/* ---------------- time (TIMER0 free-running at 1 MHz, polled) ---------------- */
static void timer_init(void)
{
  NRF_TIMER0->MODE = 0; NRF_TIMER0->BITMODE = 3; NRF_TIMER0->PRESCALER = 4;   /* 16 MHz / 16 */
  NRF_TIMER0->TASKS_CLEAR = 1; NRF_TIMER0->TASKS_START = 1;
}
static uint32_t now_us(void) { NRF_TIMER0->TASKS_CAPTURE[0] = 1; return NRF_TIMER0->CC[0]; }
/* Testing switches from the dongle (air 'q', DML_TST_*): RAM only, so a restart is back to normal. au_held: its link
   key set aside by DML_TST_KEYS_OFF (kept in flash and RAM, taken back when the switch goes off). */
static uint8_t tst_flags, au_held;
static void radio_pcnf0(void)
{
#ifdef DML_IDX
  /* 16-bit preamble: ~4 points less loss at the edge of range; receivers take both lengths (any dongle). Off
     by default (DML_TST_LONG_PRE) */
  if (tst_flags & DML_TST_LONG_PRE) {
    NRF_RADIO->PCNF0 = (8 << RADIO_PCNF0_LFLEN_Pos) | (RADIO_PCNF0_PLEN_16bit << RADIO_PCNF0_PLEN_Pos);
    return;
  }
#endif
  NRF_RADIO->PCNF0 = 8 << RADIO_PCNF0_LFLEN_Pos;
}

/* ---------------- watchdog / boot counter ---------------- */
typedef struct { uint32_t magic, quick_boots, sum; } boot_rec_t;
static boot_rec_t boot_rec __attribute__((section(".noinit")));
#define BOOT_MAGIC 0x4F48524Fu
static int safe_mode;
#ifdef DML_IDX
static uint8_t crash_boot;             /* this boot came from a watchdog or lockup reset: no DC/DC (DML_TST_DCDC) */
#endif
#if defined(DML_IDX) && !defined(DML_FAKE)
/* The device's hardware id, from its main MCU's firmware version report (feature 0x05, [41] with the id at [0]):
   0 until it answered (board_tick asks; a host's own read of it counts too). */
static uint32_t board_hwid;
/* Boards known to have the DC/DC converter's inductors (DCC -> DEC4), from board photos: the Index controller
   (0x11xx..09; iFixit's main board: L3 15 nH + L4 10 uH) and the VIVE Tracker 3.0 (0x84020109). Other boards with
   this image (VIVE Tracker 2018, VIVE Pro controller, Tundra, Shiftall, gloves, headsets' trackers) aren't known
   to have them, and without them the chip can stop for good. */
static int board_dcdc(uint32_t h) { return ((h >> 24) == 0x11u && (h & 0xFFu) == 0x09u) || h == 0x84020109u; }
#endif
/* The testing switches this radio takes. DC/DC (REG1 instead of the LDO) only on a board known to have the
   inductors (board_dcdc), and never after a crash. */
static uint8_t tst_mask(void)
{
#if defined(DML_IDX) && !defined(DML_FAKE)
  if (!crash_boot && board_dcdc(board_hwid)) return DML_TST_RADIO;
#endif
  return DML_TST_RADIO & ~DML_TST_DCDC;
}
static void dcdc_apply(void)           /* RAM only: any reset, a brownout too, starts on the LDO again (main) */
{
#if defined(DML_IDX) && !defined(DML_FAKE)
  NRF_POWER->DCDCEN = (tst_flags & DML_TST_DCDC) ? 1u : 0u;
#endif
}

static void wdt_feed(void) { NRF_WDT->RR[0] = 0x6E524635u; }
static void wdt_start(void)
{
  if (NRF_WDT->RUNSTATUS) { wdt_feed(); return; }
  NRF_WDT->CONFIG = 1;                 /* keep running while the CPU sleeps, pause on debug halt */
  NRF_WDT->CRV = 8 * 32768;
  NRF_WDT->RREN = 1;
  NRF_WDT->TASKS_START = 1;
}
static void reset_now(void)
{
  wdt_feed();
  NVIC_SystemReset();
}
static uint32_t boot_resetreas;        /* RESETREAS at this boot (boot_count clears it) */
static void boot_count(void)
{
  if (boot_rec.magic != BOOT_MAGIC || boot_rec.sum != (boot_rec.magic ^ boot_rec.quick_boots)) boot_rec.quick_boots = 0;
  if (NRF_POWER->RESETREAS & POWER_RESETREAS_RESETPIN_Msk) boot_rec.quick_boots = 0;
#ifdef DML_IDX
  /* Index family: safe mode keeps the link off, and the link is the only way to update this radio, so
     only crashes count (watchdog, lockup). Requested resets (the main MCU's \RESET, the bootloader's
     install restart, our own) are normal: an update alone makes two in a row. */
  if (!(NRF_POWER->RESETREAS & (POWER_RESETREAS_DOG_Msk | POWER_RESETREAS_LOCKUP_Msk))) boot_rec.quick_boots = 0;
  crash_boot = (NRF_POWER->RESETREAS & (POWER_RESETREAS_DOG_Msk | POWER_RESETREAS_LOCKUP_Msk)) != 0;
#endif
  boot_rec.quick_boots++;
  boot_rec.magic = BOOT_MAGIC; boot_rec.sum = boot_rec.magic ^ boot_rec.quick_boots;
  boot_resetreas = NRF_POWER->RESETREAS;
  NRF_POWER->RESETREAS = 0xFFFFFFFF;
  if (boot_rec.quick_boots >= 3) safe_mode = 1;
}
static void boot_stable(void) { boot_rec.quick_boots = 0; boot_rec.sum = boot_rec.magic ^ 0; }

#ifdef DML_DIAG   /* dev only: make TARGET=idx DIAG=1 */
/* survives resets (not power-off): what the main MCU sent around the last boots, read with air 'X' */
static struct { uint32_t magic; uint16_t boots, ny, nz, nc; uint8_t cst, rr, nop, scrub; uint16_t zbad, ack_q, ack_out, ybad; uint32_t zmax_us; } dg __attribute__((section(".noinit")));

/* SPI transfer trace, armed by the first SPI 'Y': [dt 100us u16][nrx][ntx][rx0][rx1][tx0][tx1][tx2][st] */
#define TR_N 96
static struct { uint32_t magic, n, t_last; uint8_t e[TR_N][10]; } tr __attribute__((section(".noinit")));
#define DG(x) do { x; } while (0)
#else
#define DG(x) do { } while (0)
#endif

/* ---------------- flash (staging bank only) ---------------- */
static void nvmc_wait(void) { while (!NRF_NVMC->READY) {} }
static void flash_erase_page(uint32_t a)
{
  if (a < STAGE_BASE || a >= STAGE_BASE + STAGE_MAX) return;   /* never outside the staging bank */
  NRF_NVMC->CONFIG = 2; nvmc_wait();
  NRF_NVMC->ERASEPAGE = a; nvmc_wait();
  NRF_NVMC->CONFIG = 0; nvmc_wait();
}
static void flash_write(uint32_t a, const uint32_t *w, uint32_t n)
{
  if (a < STAGE_BASE || a + 4 * n > STAGE_BASE + STAGE_MAX) return;
  NRF_NVMC->CONFIG = 1; nvmc_wait();
  for (uint32_t i = 0; i < n; i++) { ((volatile uint32_t *)a)[i] = w[i]; nvmc_wait(); }
  NRF_NVMC->CONFIG = 0; nvmc_wait();
}

/* ---------------- updater: HTC's protocol, byte for byte ---------------- */
static uint8_t stg_open;
static uint8_t stg_air;                /* staging opened over the radio link: keep the link up */
static uint32_t stg_off;
static uint8_t stg_air_sig[16];        /* the signature the radio link's last '[' committed, */
static uint8_t stg_air_done;           /* valid until staging opens again: a resend of it is answered 0 again */

static int page_blank(uint32_t a)
{
  uint32_t page = NRF_FICR->CODEPAGESIZE;
  for (uint32_t i = 0; i < page; i += 4) if (*(volatile uint32_t *)(a + i) != 0xFFFFFFFFu) return 0;
  return 1;
}
#ifdef DML_IDX
/* A 4 KB nRF52 page erase stalls the CPU for up to ~90 ms, and Valve's main firmware gives each staging
 * step ~120 ms (reply line + read included): erasing on the first block of a page made every USB
 * radio update fail at block 0. So staging is cleared ahead of time, a page per idle pass from 10 s
 * after boot, and blocks only write. A committed image that isn't installed yet is left alone. */
#define APP_BASE 0x1000u
static uint32_t scrub_page = STAGE_BASE;
static int staged_is_pending(void)
{
  uint32_t mark = *(volatile uint32_t *)(STAGE_BASE + HDR_MARK);
  if (mark != MARK_INSTALL && mark != MARK_BOOT) return 0;
  uint32_t len = *(volatile uint32_t *)(STAGE_BASE + HDR_LEN);
  if (len == 0 || len > STAGE_MAX) return 0;
  for (uint32_t i = 0; i < len; i += 4)                    /* same as what runs = already installed */
    if (i != HDR_MARK && *(volatile uint32_t *)(STAGE_BASE + i) != *(volatile uint32_t *)(APP_BASE + i)) return 1;
  return 0;
}
static void staging_scrub(void)
{
  if (stg_open || scrub_page >= STAGE_BASE + STAGE_MAX) return;
  if (scrub_page == STAGE_BASE && staged_is_pending()) { scrub_page = STAGE_BASE + STAGE_MAX; DG(dg.scrub = 0xEE); return; }
  if (!page_blank(scrub_page)) flash_erase_page(scrub_page);
  scrub_page += NRF_FICR->CODEPAGESIZE;
}
#endif
static int stage_write(const uint8_t *d, uint32_t n)       /* HTC FUN_000021c8 */
{
  uint32_t page = NRF_FICR->CODEPAGESIZE;
  if (!stg_open || stg_off > STAGE_MAX || n > 64 || (n & 3) || (stg_off & 3)) { stg_off += n; return 0; }
  if (stg_off + n > STAGE_MAX) return 0;
  uint32_t in_page = stg_off & (page - 1);
  if (in_page == 0) { if (!page_blank(STAGE_BASE + stg_off)) flash_erase_page(STAGE_BASE + stg_off); }
  else if (in_page + n > page && !page_blank(STAGE_BASE + stg_off - in_page + page))
    flash_erase_page(STAGE_BASE + stg_off - in_page + page);
  uint32_t w[16];
  memcpy(w, d, n);
  flash_write(STAGE_BASE + stg_off, w, n / 4);
  stg_off += n;
  return 1;
}
static void signature(uint32_t s[4])                       /* HTC FUN_000020cc */
{
  uint32_t len = *(volatile uint32_t *)(STAGE_BASE + HDR_LEN);
  uint32_t end = (len + STAGE_BASE + 15) & ~15u;
  uint32_t s0 = 0, s1 = 0, s2 = 0, s3 = 0;
  if (len > STAGE_MAX) end = STAGE_BASE;
  for (const volatile uint32_t *p = (const uint32_t *)STAGE_BASE; (uint32_t)p < end; p += 4) {
    uint32_t top = s1 << 31;
    uint32_t n1 = (s1 >> 1) ^ (s2 << 31) ^ p[1];
    uint32_t n2 = p[2] ^ ((s2 >> 1) | (s3 << 31));
    uint32_t t = s0 ^ (p[3] >> 31);
    uint32_t n3 = ((p[3] & 0x7FFFFFFFu) ^ (s3 >> 1)) | (((t ^ (s0 >> 2) ^ (s0 >> 27) ^ (s0 >> 29)) & 1u) << 31);
    s0 = ((s0 >> 1) | top) ^ p[0];
    s1 = n1; s2 = n2; s3 = n3;
  }
  s[0] = s0; s[1] = s1; s[2] = s2; s[3] = s3;
}
static int stage_commit(const uint8_t *sig, uint32_t marker)
{
  if (!stg_open) return 0;
  stg_open = 0;
  uint32_t s[4];
  signature(s);
  if (memcmp(s, sig, 16) != 0) return 0;
  flash_write(STAGE_BASE + HDR_MARK, &marker, 1);
  return 1;
}

/* ---------------- SPI slave link to the LPC ---------------- */
/* Every transaction clocks one LPC frame in and our pending reply out: [len incl. itself][bytes].
 * 0x00 = nothing pending; while we hold the semaphore the master reads DEF = 0xFE and retries. */
static uint8_t spi_rx[80];
static uint8_t spi_tx[80];
#define RQ_BYTES 1024                  /* replies to the LPC (events + downlink frames), [len][frame] */
static uint8_t rq[RQ_BYTES];
static uint16_t rq_head, rq_tail;      /* byte ring */
static uint8_t tx_loaded, tx_used;     /* reply in spi_tx: bytes to clock / ring bytes (0 = none) */

static uint8_t lead0;                  /* Index: 'l' 1 = every reply starts with a 0x00 byte */
#ifdef DML_IDX
/* The main MCU (Valve's Index firmware) sets up the radio once, when it starts: '\RESET', 'X', 'l' 1, 'f', 'c', 0x81,
   and on our 0x82 01 its 0x83 pin setup (the pairing buttons are wired to the radio). It never notices the radio
   restarting alone (air 'R', a watchdog or lockup): it stayed in 'l' 1 mode, dropped the first byte of every
   reply and read the op as the length, so no feature read was answered (a config read, the board check), and
   the 0x83 setup never came again, until the device was turned off. So: lead0 is kept across those restarts,
   and the radio says 0x82 01 by itself after one, which makes the main MCU send its 0x83 setup again. Its own
   '\RESET' ends its 'l' 1 mode and it runs the setup itself: then lead0 starts at 0, with nothing said. */
#define LEAD_MAGIC 0x4C454100u         /* | 1: 'l' 1 | 2: after the main MCU's '\RESET' (quiet) */
static uint32_t lead_keep __attribute__((section(".noinit")));
static void reply2(uint8_t op, uint8_t v);
static void lead_restore(void)
{
  const uint32_t soft = POWER_RESETREAS_SREQ_Msk | POWER_RESETREAS_DOG_Msk | POWER_RESETREAS_LOCKUP_Msk;
  if ((boot_resetreas & soft) && !(boot_resetreas & POWER_RESETREAS_RESETPIN_Msk) && (lead_keep & ~3u) == LEAD_MAGIC) {
    lead0 = (uint8_t)(lead_keep & 1u);
    if (!(lead_keep & 2u)) reply2(0x82, 0x01);             /* (queued after lead0: framed as it expects) */
  } else lead_keep = 0;
}
#endif
static uint16_t rq_used(void) { return (uint16_t)((rq_tail - rq_head) & (RQ_BYTES - 1)); }
static int reply_push(const uint8_t *f, uint8_t n)          /* f = op + payload */
{
  if (n == 0 || n > 63 || rq_used() + n + 1 >= RQ_BYTES) return 0;
  rq[rq_tail] = (uint8_t)(n | (lead0 ? 0x80 : 0));         /* bit 7: send a 0x00 first (Index 'l' mode) */
  rq_tail = (rq_tail + 1) & (RQ_BYTES - 1);
  for (int i = 0; i < n; i++) { rq[rq_tail] = f[i]; rq_tail = (rq_tail + 1) & (RQ_BYTES - 1); }
  return 1;
}
static void reply2(uint8_t op, uint8_t v) { uint8_t b[2] = { op, v }; reply_push(b, 2); }

static void spis_init(void)
{
#ifdef DML_IDX
  /* stock boot levels (FUN_00004fe4/4fb4/4fa4), then the SPI pins and the reply line */
  for (int i = 0; i <= 2; i++) { NRF_P0->PIN_CNF[i] = 3; NRF_P0->OUTSET = 1u << i; }
  for (int i = 4; i <= 6; i++) { NRF_P0->PIN_CNF[i] = 3; NRF_P0->OUTCLR = 1u << i; }
  NRF_P0->PIN_CNF[3] = 0;
  NRF_P0->PIN_CNF[ATTN_PIN] = 3; NRF_P0->OUTCLR = 1u << ATTN_PIN;
  NRF_P0->PIN_CNF[11] = 0; NRF_P0->PIN_CNF[12] = 0; NRF_P0->PIN_CNF[13] = 0; NRF_P0->PIN_CNF[14] = 0;
  NRF_SPIS1->PSEL.CSN = 11; NRF_SPIS1->PSEL.SCK = 14; NRF_SPIS1->PSEL.MISO = 13; NRF_SPIS1->PSEL.MOSI = 12;   /* Valve 0x9420: 0x50C (MISO) = 13, 0x510 (MOSI) = 12 */
#else
  NRF_GPIO->PIN_CNF[1] = 0; NRF_GPIO->PIN_CNF[3] = 0; NRF_GPIO->PIN_CNF[2] = 0; NRF_GPIO->PIN_CNF[0] = 0;
  NRF_SPIS1->PSELCSN = 3; NRF_SPIS1->PSELSCK = 0; NRF_SPIS1->PSELMOSI = 2; NRF_SPIS1->PSELMISO = 1;
#endif
  S_MAXRX = 0; S_MAXTX = 0;
  NRF_SPIS1->CONFIG = 0;               /* MSB first, CPHA 0, CPOL 0 */
  NRF_SPIS1->DEF = 0xFE;
  NRF_SPIS1->ORC = 0x00;
  NRF_SPIS1->EVENTS_END = 0; NRF_SPIS1->EVENTS_ACQUIRED = 0;
  NRF_SPIS1->SHORTS = SPIS_SHORTS_END_ACQUIRE_Msk;
  NRF_SPIS1->INTENCLR = 0xFFFFFFFF;
  NRF_SPIS1->ENABLE = 2;
  NRF_SPIS1->TASKS_ACQUIRE = 1;        /* first ACQUIRED: load buffers */
}

static void load_reply_and_release(void)
{
  tx_loaded = 0; tx_used = 0;
  if (rq_used()) {
    uint8_t h = rq[rq_head], n = h & 0x7F, o = 0;
    if (h & 0x80) spi_tx[o++] = 0;
    spi_tx[o] = (uint8_t)(n + 1);
    for (int i = 0; i < n; i++) spi_tx[o + 1 + i] = rq[(rq_head + 1 + i) & (RQ_BYTES - 1)];
    tx_loaded = (uint8_t)(o + n + 1);                       /* bytes the master must clock */
    tx_used = (uint8_t)(n + 1);                             /* ring bytes this reply takes */
  } else {
    spi_tx[0] = 0;
  }
  S_TXPTR = (uint32_t)spi_tx; S_MAXTX = tx_loaded ? tx_loaded : 1;
  S_RXPTR = (uint32_t)spi_rx; S_MAXRX = sizeof spi_rx;
  NRF_SPIS1->TASKS_RELEASE = 1;
#ifdef DML_IDX
  if (tx_loaded) NRF_P0->OUTSET = 1u << ATTN_PIN; else NRF_P0->OUTCLR = 1u << ATTN_PIN;
#endif
}

static void link_from_lpc(const uint8_t *f, uint8_t n);   /* below */
static void addr_check(void);
static int link_safe_request, link_sleep;
#ifndef DML_IDX
static uint8_t standby;
#endif
/* survives resets (not power-off): what the main MCU sent around the last boots, read with air 'X' */
#ifdef DML_DIAG
static void dg_boot(void)
{
  if (dg.magic != 0x44474E31u) { memset(&dg, 0, sizeof dg); dg.magic = 0x44474E31u; tr.magic = 0; }
  dg.boots++; dg.rr = (uint8_t)NRF_POWER->RESETREAS; dg.nop = 0;
}
#endif
static uint32_t lpc_frames, lpc_bad;

/* Staging replies: the HTC LPC wants the command echoed ('Y' 0, 'Z' 0, '[' 0); Valve's main firmware
   (Index, LWU radio update FUN_004213b8) counts '!' (0x21) + status replies, one per step, and gives
   up ("LWU: radio err") when one doesn't come within 120 ms. */
/* Staging replies echo the command ('Y' 0, 'Z' st, '[' st), like the HTC LPC wants and like Valve's
   own nRF52 radio does ('Y' reply = const 59 00 @0x9406). Valve's main fw counts 0x59/0x5a/0x5b/0x21
   as acks (FUN_004158a4 -> 0x4159ee) and gives each step ~120 ms (FUN_004213b8). */

#ifdef DML_IDX
/* GPIO service, like Valve's radio: some of the device's buttons (on the Index, the ones it
   pairs with) are wired to the nRF, not the main MCU. The main MCU sets those pins up with 0x83
   requests ([0x83][op][4 B][pin][arg][u16 debounce ms]) and asks to be told about edges; each
   edge comes back as 84 14 00 00 00 00 [pin] [1 low / 2 high]. Without it the main MCU never
   sees those buttons, so its pairing combination never fires. */
#define GW_MAX 6
static struct { uint8_t used, pin, mode, last; uint16_t deb_ms; uint8_t pend; uint32_t since; } gw[GW_MAX];
static int gpio_ours(uint8_t pin) { return pin > 31 || (pin >= 11 && pin <= 14) || pin == ATTN_PIN; }
static void gpio_edge(uint8_t pin, uint8_t level)
{
  uint8_t ev[8] = { 0x84, 0x14, 0, 0, 0, 0, pin, (uint8_t)(level ? 2 : 1) };
  reply_push(ev, 8);
}
static void gpio_watch_poll(void)
{
  for (int i = 0; i < GW_MAX; i++) {
    if (!gw[i].used) continue;
    uint8_t lv = (uint8_t)((NRF_P0->IN >> gw[i].pin) & 1);
    if (lv == gw[i].last) { gw[i].pend = 0; continue; }
    if (!gw[i].pend || lv != (gw[i].pend & 1)) { gw[i].pend = (uint8_t)(2 | lv); gw[i].since = now_us(); }
    if (now_us() - gw[i].since < (uint32_t)gw[i].deb_ms * 1000u) continue;
    gw[i].last = lv; gw[i].pend = 0;
    if (gw[i].mode == 3 || (gw[i].mode == 1 && lv) || (gw[i].mode == 2 && !lv)) gpio_edge(gw[i].pin, lv);
  }
}
/* Analog service, in the same 0x83 requests (Valve's sub-ops 1e/1f/21/28): the Index's thumbstick axes
   and trackpad force sensor are wired to the nRF's analog inputs, and the main MCU has the radio
   sample them. Without it the stick stays centred and force reads nothing, on USB too.
     1e: [res 0-3][oversample 0-8]                     -> 80 st
     1f:                                               -> 84 20 00 00 00 00 [res][oversample]
     21: channel: [ain+][ain-] (0-7 AINn, 8 VDD, 9 none) [res+][res-][gain][ref][tacq]
         [excite pin][active level][settle us u32][use excite]           -> 80 st (3: no free channel)
     28: [u32 mask, bit k = ain+ k]: sample those once, in channel order -> 80 st, then
         84 29 00 00 00 00 [n] n x [ain+][ain-][s16]
   Before each sample the excite pin is driven to its level for the settle time, then released. */
#define ADC_CH 4
static struct { uint8_t used, p, n, pin, level, excite, want; uint32_t config, settle_us; } adc[ADC_CH];
static uint8_t adc_cur = 0xFF, adc_state, adc_rep[7 + 4 * ADC_CH];   /* state 0 idle, 1 settling, 2 converting */
static uint32_t adc_t;
static volatile int16_t adc_sample;
static const uint8_t adc_pin[8] = { 2, 3, 4, 5, 28, 29, 30, 31 };
static uint8_t adc_psel(uint8_t code) { return code < 9 ? (uint8_t)(code + 1) : 0; }   /* 1-8 AIN0-7, 9 VDD */
static void adc_excite(int i, int on)
{
  if (!adc[i].excite || !adc[i].pin || adc[i].pin > 31) return;
  if ((adc[i].level != 0) == (on != 0)) NRF_P0->OUTSET = 1u << adc[i].pin; else NRF_P0->OUTCLR = 1u << adc[i].pin;
}
static void adc_next(void)
{
  int i = adc_cur == 0xFF ? 0 : adc_cur + 1;
  while (i < ADC_CH && !(adc[i].used && adc[i].want)) i++;
  if (i >= ADC_CH) {                                       /* all done: one report */
    adc_cur = 0xFF; adc_state = 0;
    NRF_SAADC->ENABLE = 0;
    adc_rep[0] = 0x84; adc_rep[1] = 0x29; memset(adc_rep + 2, 0, 4);
    reply_push(adc_rep, (uint8_t)(7 + 4 * adc_rep[6]));
    adc_rep[6] = 0;
    return;
  }
  adc_cur = (uint8_t)i; adc[i].want = 0;
  NRF_SAADC->ENABLE = 1;
  NRF_SAADC->CH[0].PSELP = adc_psel(adc[i].p);
  NRF_SAADC->CH[0].PSELN = adc_psel(adc[i].n);
  NRF_SAADC->CH[0].CONFIG = adc[i].config;
  NRF_SAADC->RESULT.PTR = (uint32_t)&adc_sample; NRF_SAADC->RESULT.MAXCNT = 1;
  NRF_SAADC->EVENTS_STARTED = 0; NRF_SAADC->EVENTS_END = 0;
  NRF_SAADC->TASKS_START = 1;
  for (uint32_t t = now_us(); !NRF_SAADC->EVENTS_STARTED && now_us() - t < 100;) {}
  if (adc[i].excite && adc[i].settle_us >= 16) { adc_excite(i, 1); adc_t = now_us(); adc_state = 1; }   /* like stock: < 1 RTC tick, none */
  else { NRF_SAADC->TASKS_SAMPLE = 1; adc_state = 2; }
}
static void adc_poll(void)
{
  if (adc_state == 1 && now_us() - adc_t >= adc[adc_cur].settle_us) { NRF_SAADC->TASKS_SAMPLE = 1; adc_state = 2; }
  if (adc_state != 2 || !NRF_SAADC->EVENTS_END) return;
  NRF_SAADC->EVENTS_END = 0;
  adc_excite(adc_cur, 0);
  uint8_t *e = adc_rep + 7 + 4 * adc_rep[6]++;
  e[0] = adc[adc_cur].p; e[1] = adc[adc_cur].n; e[2] = (uint8_t)adc_sample; e[3] = (uint8_t)((uint16_t)adc_sample >> 8);
  adc_next();
}
static void adc_stop(void)
{
  if (adc_state) { adc_excite(adc_cur, 0); NRF_SAADC->TASKS_STOP = 1; NRF_SAADC->ENABLE = 0; }
  adc_state = 0; adc_cur = 0xFF; adc_rep[6] = 0;
  for (int i = 0; i < ADC_CH; i++) adc[i].want = 0;
}
static void adc_request(const uint8_t *f, uint8_t n)
{
  switch (f[1]) {
  case 0x1e: {
    if (n < 8) { reply2(0x80, 2); return; }
    adc_stop();
    NRF_SAADC->RESOLUTION = f[6] <= 3 ? f[6] : 0;
    NRF_SAADC->OVERSAMPLE = f[7] <= 8 ? f[7] : 0;
    reply2(0x80, 0); return;
  }
  case 0x1f: {
    uint8_t b[8] = { 0x84, 0x20, 0, 0, 0, 0, (uint8_t)(NRF_SAADC->RESOLUTION & 7), (uint8_t)(NRF_SAADC->OVERSAMPLE & 0xF) };
    reply_push(b, 8); return;
  }
  case 0x21: {
    if (n < 20 || (f[6] > 8 && f[7] > 8)) { reply2(0x80, 2); return; }
    uint8_t p = f[6] > 8 ? 9 : f[6], m = f[7] > 8 ? 9 : f[7];
    int k = -1;
    for (int i = 0; i < ADC_CH && k < 0; i++) if (adc[i].used && adc[i].p == p && adc[i].n == m) k = i;
    for (int i = 0; i < ADC_CH && k < 0; i++) if (!adc[i].used) k = i;
    if (k < 0) { reply2(0x80, 3); return; }
    if (adc_state) adc_stop();
    uint32_t c = (uint32_t)(f[8] & 3) | (uint32_t)(f[9] & 3) << 4 | (uint32_t)(f[10] <= 7 ? f[10] : 5) << 8 |
                 (uint32_t)(f[11] == 1) << 12 | (uint32_t)(f[12] <= 5 ? f[12] : 0) << 16 |
                 (uint32_t)(p != 9 && m != 9) << 20 | (uint32_t)((NRF_SAADC->OVERSAMPLE & 0xF) != 0) << 24;
    adc[k].used = 1; adc[k].p = p; adc[k].n = m; adc[k].config = c;
    adc[k].pin = f[13]; adc[k].level = f[14]; adc[k].excite = f[19];
    adc[k].settle_us = (uint32_t)f[15] | (uint32_t)f[16] << 8 | (uint32_t)f[17] << 16 | (uint32_t)f[18] << 24;
    if (p < 8) NRF_P0->PIN_CNF[adc_pin[p]] = 0;            /* as stock: a plain input (boot drives some) */
    if (m < 8) NRF_P0->PIN_CNF[adc_pin[m]] = 0;
    reply2(0x80, 0); return;
  }
  case 0x28: {
    reply2(0x80, n < 10 ? 2 : 0);
    if (n < 10) return;
    if (adc_state) {                                       /* a new request cuts the last one short */
      adc_stop();
      uint8_t b[39] = { 0x84, 0x29 }; reply_push(b, sizeof b);
    }
    uint32_t mask = (uint32_t)f[6] | (uint32_t)f[7] << 8 | (uint32_t)f[8] << 16 | (uint32_t)f[9] << 24;
    for (int i = 0; i < ADC_CH; i++) adc[i].want = adc[i].used && adc[i].p < 9 && (mask >> adc[i].p & 1);
    adc_cur = 0xFF; adc_rep[6] = 0;
    adc_next();
    return;
  }
  }
}

static void gpio_request(const uint8_t *f, uint8_t n)
{
  if (n >= 2 && (f[1] == 0x1e || f[1] == 0x1f || f[1] == 0x21 || f[1] == 0x28)) { adc_request(f, n); return; }
  if (n < 6) { reply2(0x80, 0x04); return; }
  const uint8_t op = f[1], pin = f[6], arg = n > 7 ? f[7] : 0;
  uint8_t st = 2;
  if (gpio_ours(pin)) { reply2(0x80, 2); return; }
  volatile uint32_t *cnf = &NRF_P0->PIN_CNF[pin];
  switch (op) {
  case 0x00:                                               /* direction */
    if (n < 8) break;
    st = 0;
    if (arg == 0) *cnf |= 2; else if (arg == 1) *cnf = 0x303; else if (arg == 2) *cnf = 0; else st = 2;
    break;
  case 0x01: {                                             /* get direction */
    uint8_t v = (*cnf & 1) ? 1 : ((*cnf & 2) ? 0 : 2);
    uint8_t b[8] = { 0x84, 2, 0, 0, 0, 0, pin, v }; reply_push(b, 8); return;
  }
  case 0x03:                                               /* pull: 1 up, 2 down */
    if (n < 8) break;
    *cnf = (*cnf & ~0xCu) | ((uint32_t)(arg == 1 ? 3 : arg == 2 ? 1 : 0) << 2); st = 0; break;
  case 0x04: {
    uint32_t pl = (*cnf & 0xF) >> 2;
    uint8_t b[8] = { 0x84, 5, 0, 0, 0, 0, pin, (uint8_t)(pl == 1 ? 2 : pl == 3 ? 1 : 0) }; reply_push(b, 8); return;
  }
  case 0x06:                                               /* drive strength, same code */
    if (n < 8 || arg > 7) break;
    *cnf = (*cnf & ~0x700u) | ((uint32_t)arg << 8); st = 0; break;
  case 0x07: {
    uint8_t b[8] = { 0x84, 8, 0, 0, 0, 0, pin, (uint8_t)((*cnf >> 8) & 7) }; reply_push(b, 8); return;
  }
  case 0x09:                                               /* output level */
    if (n < 8 || pin == 0) break;
    if (arg == 0) { NRF_P0->OUTCLR = 1u << pin; st = 0; } else if (arg == 1) { NRF_P0->OUTSET = 1u << pin; st = 0; }
    break;
  case 0x0a: {                                             /* read level */
    uint8_t b[8] = { 0x84, 0x0b, 0, 0, 0, 0, pin, (uint8_t)((NRF_P0->IN >> pin) & 1) }; reply_push(b, 8); return;
  }
  case 0x0c: {                                             /* watch: arg 1 falling, 2 rising, 3 both, 0 off */
    if (n < 10) break;
    int k = -1;
    for (int i = 0; i < GW_MAX; i++) if (gw[i].used && gw[i].pin == pin) k = i;
    if (k >= 0) gw[k].used = 0;
    if (arg == 0) { st = 0; break; }
    if ((*cnf & 3) != 0) break;                            /* must be a connected input */
    if (k < 0) for (int i = 0; i < GW_MAX; i++) if (!gw[i].used) { k = i; break; }
    if (k < 0) break;
    gw[k].pin = pin; gw[k].mode = arg == 1 ? 2 : arg == 2 ? 1 : 3;   /* mode: 1 reports high, 2 low */
    gw[k].deb_ms = (uint16_t)(f[8] | f[9] << 8); gw[k].last = 0xFF; gw[k].pend = 0; gw[k].used = 1;
    st = 0;
    reply2(0x80, st);
    gpio_watch_poll();                                     /* like stock: report the level right away */
    return;
  }
  case 0x0d: {
    int k = -1;
    for (int i = 0; i < GW_MAX; i++) if (gw[i].used && gw[i].pin == pin) k = i;
    uint8_t m = k < 0 ? 0 : gw[k].mode == 1 ? 2 : gw[k].mode == 2 ? 1 : 3;
    uint16_t d = k < 0 ? 0xFFFF : gw[k].deb_ms;
    uint8_t b[10] = { 0x84, 0x0e, 0, 0, 0, 0, pin, m, (uint8_t)d, (uint8_t)(d >> 8) }; reply_push(b, 10); return;
  }
  default: break;
  }
  reply2(0x80, st);
}
#endif

/* The last frames from the main MCU besides the IMU/light stream and filler: [op][b1][b2][count]
   (a repeat of the newest op is counted). Air 'X' reports them: what a main firmware sends that this
   radio may not know, such as a host command relayed to the radio. */
#define OPS_N 6
static uint8_t ops_log[OPS_N][4], ops_head;
static void ops_note(const uint8_t *f, uint32_t n)
{
  if (f[0] == 'p' || f[0] == 'q' || f[0] == 0x00 || f[0] == 0xFF) return;
  uint8_t *last = ops_log[(ops_head + OPS_N - 1) % OPS_N];
  if (last[3] && last[0] == f[0]) { if (last[3] < 255) last[3]++; return; }
  uint8_t *e = ops_log[ops_head]; ops_head = (uint8_t)((ops_head + 1) % OPS_N);
  e[0] = f[0]; e[1] = n > 1 ? f[1] : 0; e[2] = n > 2 ? f[2] : 0; e[3] = 1;
}

static void handle_lpc_frame(const uint8_t *f, uint32_t n)
{
  uint8_t op = f[0];
  ops_note(f, n);
  DG(if (op == 'Y') dg.ny++; else if (op == 'Z') dg.nz++);
  switch (op) {
  case 0x00: case 0xFF: return;                            /* filler: only clocks our reply out */
  case 'X': {
    uint8_t b[5] = { 'X' }; uint32_t v = DML_VERSION; memcpy(b + 1, &v, 4); reply_push(b, 5); return;
  }
  case 'c': {
    uint8_t b[9] = { 'c' }; memcpy(b + 1, (const void *)NRF_FICR->DEVICEID, 8); reply_push(b, 9); return;
  }
  case 'Y':                                                /* drop pending replies: during staging only
                                                              2-byte updater replies are ever pending, so
                                                              they never stretch a Z frame with fill */
    if (tx_loaded) { rq_head = (rq_head + tx_used) & (RQ_BYTES - 1); tx_loaded = 0; }
    rq_head = rq_tail;
    stg_open = 1; stg_air = 0; stg_off = 0; stg_air_done = 0; reply2('Y', 0); return;
  case 'Z': reply2('Z', stage_write(f + 1, n - 1) ? 0 : 1); return;
  /* (never data staged over the air: that commits only through air_update's checks) */
  case '[': reply2('[', (n == 17 && !stg_air && stage_commit(f + 1, MARK_INSTALL)) ? 0 : 1); return;
  case '!': reply2('!', (n == 17 && !stg_air && stage_commit(f + 1, MARK_BOOT)) ? 0 : 1); return;
  case 0x20: {                                             /* HTC: reboot into the bootloader to install */
    if (stg_open) { reply2(0x20, 1); return; }
    if (*(volatile uint32_t *)(STAGE_BASE + HDR_LEN) != 0xFFFFFFFFu &&
        *(volatile uint32_t *)(STAGE_BASE + HDR_MARK) == MARK_BOOT) {
      NRF_POWER->GPREGRET = 0x71;
      reset_now();
    }
    reply2(0x20, 2); return;
  }
  case '\\':
#ifdef DML_IDX
    if (n >= 6 && memcmp(f, "\\RESET", 6) == 0) lead_keep = LEAD_MAGIC | 2u;   /* its own: out of 'l' 1, it sets up again */
#endif
    if (n >= 6 && memcmp(f, "\\RESET", 6) == 0) reset_now();
    return;
#ifndef DML_IDX
  case 'z': standby = n >= 2 && f[1] == 1 && !stg_open; return;   /* its answer to our 'z': it goes to standby */
#endif
  case 'O':                                                /* ours: 'O' 'S' = stay in safe mode */
    if (n >= 2 && f[1] == 'S') link_safe_request = 1;
    reply2('O', (uint8_t)(safe_mode | link_safe_request << 1));
    return;
#ifdef DML_IDX
  case 'l': reply2('l', n >= 2 ? f[1] : 0); lead0 = n >= 2 && f[1] != 0; lead_keep = LEAD_MAGIC | lead0; return;   /* reply, then switch */
  case 0x81: reply2(0x82, 0x01); return;                   /* stock constant (0x9434) */
  case 'u': reply2('u', 0x03); return;                     /* stock constant (radio 1632527453, 0x8ae8): Shiftall's
                                                              FlipVR and EOZ gloves' (Tundra-based) main firmware ask
                                                              it and stream nothing until it's answered (Valve's never
                                                              asks). From 3 on the gloves send their input as 't' [kind]
                                                              [report] */
  case 0x83: gpio_request(f, (uint8_t)n); return;
  case 0xA0: case 'o': case 'W': case '^': case 'a': case 'b': case 'e': case 'k': case '_': case '`':
  case '"': case 0x90: case 'f': case 'd': case 'm':
    return;                                                /* Valve link key / pairing store / test mode */
#endif
  default:
    link_from_lpc(f, (uint8_t)n);                          /* p/q/s/r/Q/n/V/P/t data, S/R/T link control */
    return;
  }
}

static uint8_t dbg_rx[12], dbg_nrx, dbg_ntx;   /* last SPI frame from the main MCU (air 'X' diagnostics) */
static void spis_poll(void)
{
  if (!NRF_SPIS1->EVENTS_ACQUIRED) return;
  NRF_SPIS1->EVENTS_ACQUIRED = 0;
  if (NRF_SPIS1->EVENTS_END) {
    NRF_SPIS1->EVENTS_END = 0;
    uint32_t nrx = S_AMTRX, ntx = S_AMTTX;
#ifdef DML_IDX
    NRF_P0->OUTCLR = 1u << ATTN_PIN;
#endif
    if (tx_loaded && ntx >= tx_loaded) {                   /* the master clocked our whole reply */
      rq_head = (rq_head + tx_used) & (RQ_BYTES - 1);
      tx_loaded = 0;
    }
    addr_check();
#ifdef DML_DIAG
    /* dev: log every unusual transfer (not the 0x70/0x71/0x83 data stream, or one where we sent more
       than a byte), kept across resets until full: what the main MCU does around power-off */
    if (tr.magic != 0x54524332u) { tr.magic = 0x54524332u; tr.n = 0; tr.t_last = now_us(); }
    const uint8_t c = nrx > 0 ? spi_rx[0] : 0xff;
    const int unusual = (c != 0x70 && c != 0x71 && c != 0x83 && c != 0x6e && c != 0xff) || ntx > 1;
    if (unusual && tr.n < TR_N) {
      uint32_t t = now_us(), dt = (t - tr.t_last) / 100; tr.t_last = t;
      uint8_t *e = tr.e[tr.n++];
      e[0] = (uint8_t)dt; e[1] = (uint8_t)(dt > 0xFFFF ? 0xFF : dt >> 8);
      e[2] = (uint8_t)nrx; e[3] = (uint8_t)ntx; e[4] = spi_rx[0]; e[5] = spi_rx[1];
      e[6] = spi_tx[0]; e[7] = spi_tx[1]; e[8] = spi_tx[2]; e[9] = (uint8_t)NRF_SPIS1->STATUS;
      NRF_SPIS1->STATUS = 3;
    }
#endif
    if (nrx > 0) { memcpy(dbg_rx, spi_rx, 12); dbg_nrx = (uint8_t)nrx; dbg_ntx = (uint8_t)ntx; lpc_frames++; handle_lpc_frame(spi_rx, nrx); } else lpc_bad++;
    addr_check();
  }
  load_reply_and_release();
  addr_check();
}

/* A reply queued while the bus is idle: take the semaphore and load it now, so the reply line (ATTN)
   rises at once, like stock (the tail of its queue function, 0x868c: ACQUIRE when SEMSTAT is free,
   load, RELEASE). Without it a reply waited for the main MCU's next transfer. That is soon while the
   main MCU streams, but a 3.0 tracker in pairing mode sends nothing and waits for the reply line: its
   0x52 sat unread, so its pairing never completed (LED blinking blue until its pairing timed out). */
static void spis_kick(void)
{
#ifdef DML_IDX                     /* only the nRF52 side has the reply line; the Tracker 1.0 is unchanged */
  /* SEMSTAT 0: free. Taken by a transfer, or by us (acquire pending), it isn't: no second kick. */
  if (tx_loaded || !rq_used() || NRF_SPIS1->SEMSTAT != 0) return;
  NRF_SPIS1->TASKS_ACQUIRE = 1;   /* spis_poll() takes the ACQUIRED (no END): loads the reply, releases */
#endif
}

/* ---------------- radio link v1 (tracker side, see common/doorman_link.h) ---------------- */
#define UQ_BYTES 1024                  /* uplink frames from the LPC, [len][frame] */
#define UQ_CAP 384                     /* at most this much queued: ~25 ms at 15 kB/s (uplink_push) */
#ifndef LIGHT_MAX_AGE_US
#define LIGHT_MAX_AGE_US 25000u        /* batches: light waits behind at most this much, or 3 cycles (batch_push) */
#endif
#ifndef UQ_ANSWERS
#define UQ_ANSWERS 4                   /* batches: queued up to this many answers' worth (batch_push) */
#endif
/* Low latency (air 'Q', set by the dongle): how much backlog the queue keeps when answers are being lost.
   Off (0) keeps everything above (a lost answer is resent and all queued behind it waits); on (1) keeps less and
   drops new frames sooner instead, so what does arrive is newer. The resends themselves stay on at every level: a frame
   already coded can't be dropped without the codec ends losing step. */
static uint8_t lat_level;
static const uint16_t lat_uq_cap[2] = { UQ_CAP, 112 };      /* plain path: bytes queued */
#ifdef DML_IDX
static const uint8_t lat_answers[2] = { UQ_ANSWERS, 1 };      /* batches: answers' worth queued */
static const uint8_t lat_light_x2[2] = { 6, 3 };              /* light: cycles x2 the head may wait */
static const uint16_t lat_light_min_ms[2] = { LIGHT_MAX_AGE_US / 1000u, 8 };   /* ms, and at least this */
static const uint8_t lat_imu_x2[2] = { 0, 6 };               /* IMU: same, 0 never dropped by age */
static const uint16_t lat_imu_min_ms[2] = { 0, 20 };
#endif
/* A device's link key and its session (ohauth.h): once per slot in a test device (DML_MULTI). */
typedef struct {
  uint8_t key[16], keyed;              /* the link key */
  uint8_t pend[16], pend_ok;           /* from an exchange: kept once a tagged POLL shows the dongle has it too */
  uint8_t nonce[8]; uint32_t last_ctr; /* this session's (new at every join), the last tagged POLL's counter */
  uint8_t commit_due, n_due, rejected;
  uint32_t rej_us, pair_join_us; uint8_t pair_joined;
  uint32_t key_base;                   /* the network base of the dongle the key is from: the only one it joins */
  uint32_t join_us; uint8_t proven;    /* this session: when it joined; the dongle showed it has the key (a tag) */
  uint8_t confirmed, confirm_due;      /* its dongle saved the key (its tagged 'k'), in flash: only then is it locked */
} auth_t;
#ifdef DML_MULTI
/* Test device answering for several slots (DML_MULTI): everything a device keeps for its link, once per slot.
   The code below reads it through D, the slot being served; the radio and the hop schedule are shared (they
   are the dongle's, the same for every slot). */
#define DML_NINST 4
#define BQ_N 32
#define PQ_BYTES 256                           /* as below */
#define TQ 8
typedef struct {
  uint8_t m_uq[UQ_BYTES]; uint16_t m_uq_head, m_uq_tail; uint32_t m_uq_drops;
  dmc_state_t m_codec; dmp_state_t m_lh2p; uint8_t m_batching, m_bat_open, m_bat[DML_MAXLEN]; dmb_t m_bt;
  uint32_t m_bat_t0, m_bq_t[BQ_N]; uint8_t m_bq_head, m_bq_n; uint32_t m_age_drops;
  uint8_t m_pq[PQ_BYTES]; uint16_t m_pq_head, m_pq_tail; uint32_t m_pq_drops;
  uint8_t m_tq_tag[TQ], m_tq_head, m_tq_n; uint32_t m_tq_t[TQ];
  uint8_t m_pb[3][2 + DML_MAXLEN], m_ob[3], m_on, m_send_i, m_next_seq, m_armed, m_sent_max, m_jreq[2 + DML_JREQ_LEN], m_last_dseq;
  uint8_t m_link_up, m_joined, m_my_slot; uint32_t m_net_base, m_last_poll_us, m_left_us;
  uint8_t m_poll_rssi, m_poll_missed, m_poll_crc_err, m_poll_ok, m_poll_ack, m_max_resp, m_poll_sack;
  uint8_t m_pair_mode; uint32_t m_pair_since, m_drops_at;
  uint8_t m_load_kbps; uint32_t m_load_at, m_load_budget;
  dlg_t m_gen; uint8_t m_gen_bases, m_gen_density; uint32_t m_gen_t0;
  uint32_t lp_t; uint8_t lp_c, lp_have;     /* its last poll: when, which cycle (the hop rule) */
  uint16_t dg_uq_max, dg_open_max, dg_lim; uint32_t dg_builds, dg_early;   /* diagnostics (USB 0x08) */
  auth_t m_au;
} inst_t;
static inst_t inst[DML_NINST];
static inst_t *D = &inst[0];
static uint8_t ninst = 1;                  /* slots served (USB 0x07) */
static uint8_t multi_hop, isr_inst;        /* radio set to the joined slots' addresses; the one that matched */
static volatile uint8_t rx_live;           /* armed by arm_rx: a DISABLED after it is an exchange, not radio_stop's */
static uint32_t loop_max_us, mev_lost;
static uint32_t hop_n, hop_busy_tx, hop_busy_heard, hop_cyc[4];   /* test-device diagnostics (USB 0x01) */
typedef struct { uint8_t kind, a, b, c; uint32_t t; } dlog_t;      /* kind 1 poll [cycle, ch, k], 2 hop [j, from, to] */
static dlog_t dlog[16]; static uint8_t dlog_n;
static void dlog_add(uint8_t kind, uint8_t a, uint8_t b, uint8_t c) { dlog_t *e = &dlog[dlog_n++ & 15]; e->kind = kind; e->a = a; e->b = b; e->c = c; e->t = now_us(); }
static void multi_join_pick(void)          /* D = the next slot (round robin) that isn't joined, if any */
{
  static uint8_t rr;
  for (int i = 1; i <= ninst; i++) {
    const uint8_t k = (uint8_t)((rr + i) % ninst);
    if (!inst[k].m_joined) { D = &inst[k]; rr = k; return; }
  }
}
static void multi_after_join(void);
static void multi_restart(void);
#define uq (D->m_uq)
#define uq_head (D->m_uq_head)
#define uq_tail (D->m_uq_tail)
#define uq_drops (D->m_uq_drops)
#define codec (D->m_codec)
#define lh2p (D->m_lh2p)
#define batching (D->m_batching)
#define bat_open (D->m_bat_open)
#define bat_t0 (D->m_bat_t0)
#define bq_t (D->m_bq_t)
#define bq_head (D->m_bq_head)
#define bq_n (D->m_bq_n)
#define age_drops (D->m_age_drops)
#define bat (D->m_bat)
#define bt (D->m_bt)
#define pq (D->m_pq)
#define pq_head (D->m_pq_head)
#define pq_tail (D->m_pq_tail)
#define pq_drops (D->m_pq_drops)
#define tq_tag (D->m_tq_tag)
#define tq_head (D->m_tq_head)
#define tq_n (D->m_tq_n)
#define tq_t (D->m_tq_t)
#define pb (D->m_pb)
#define ob (D->m_ob)
#define on (D->m_on)
#define send_i (D->m_send_i)
#define next_seq (D->m_next_seq)
#define armed (D->m_armed)
#define sent_max (D->m_sent_max)
#define jreq (D->m_jreq)
#define last_dseq (D->m_last_dseq)
#define link_up (D->m_link_up)
#define joined (D->m_joined)
#define my_slot (D->m_my_slot)
#define net_base (D->m_net_base)
#define left_us (D->m_left_us)
#define last_poll_us (D->m_last_poll_us)
#define poll_rssi (D->m_poll_rssi)
#define poll_missed (D->m_poll_missed)
#define poll_crc_err (D->m_poll_crc_err)
#define poll_ok (D->m_poll_ok)
#define poll_ack (D->m_poll_ack)
#define poll_sack (D->m_poll_sack)
#define max_resp (D->m_max_resp)
#define pair_mode (D->m_pair_mode)
#define pair_since (D->m_pair_since)
#define drops_at (D->m_drops_at)
#define load_kbps (D->m_load_kbps)
#define load_at (D->m_load_at)
#define load_budget (D->m_load_budget)
#define gen (D->m_gen)
#define gen_bases (D->m_gen_bases)
#define gen_density (D->m_gen_density)
#define gen_t0 (D->m_gen_t0)
#define AU (&D->m_au)
#else
static auth_t au_one;
#define AU (&au_one)
#endif
#ifndef DML_MULTI
static uint8_t uq[UQ_BYTES];
static uint16_t uq_head, uq_tail;
static uint32_t uq_drops;
static dmc_state_t codec;              /* air codec state, reset on every join */
#endif
#ifdef DML_IDX
/* Batches (JOIN DML_JF_BATCH): the frames queued for one answer, coded together into the open batch as
   they come; the answer being built closes it. Sized to the answer the dongle last announced. */
#ifndef DML_MULTI
static dmp_state_t lh2p;
static uint8_t batching, bat_open;
static uint8_t bat[DML_MAXLEN];
static dmb_t bt;
#define BQ_N 32
static uint32_t bat_t0, bq_t[BQ_N];   /* when each queued batch's first frame came (bat_t0: the open one's) */
static uint8_t bq_head, bq_n;
static uint32_t age_drops;
#endif
#endif
static uint16_t uq_used(void) { return (uint16_t)((uq_tail - uq_head) & (UQ_BYTES - 1)); }
/* Replies to the host ('P' feature replies, 'H' identity) queue apart and go out first. In the shared
   queue they waited behind ~1 KB of IMU/light when the link was busy (six devices on one dongle), or
   were dropped when it was full: a config read over the radio is a stream of 0x11 replies, and one
   late or lost reply broke the whole read. They don't touch the air codec (only 'p'/'q' do), so
   sending them ahead keeps both ends in step. */
#define PQ_BYTES 256
#ifndef DML_MULTI
static uint8_t pq[PQ_BYTES];
static uint16_t pq_head, pq_tail;
static uint32_t pq_drops;
#endif
static uint16_t pq_used(void) { return (uint16_t)((pq_tail - pq_head) & (PQ_BYTES - 1)); }
/* Tagged feature reads waiting for the main MCU's answer (it answers in order). An entry older than
   500 ms is forgotten: a request it never answered must not shift every later tag. */
#define TQ 8
#ifndef DML_MULTI
static uint8_t tq_tag[TQ], tq_head, tq_n;
static uint32_t tq_t[TQ];
#endif
#if defined(DML_IDX) && !defined(DML_FAKE)
static uint8_t tq_rid[TQ];             /* the report each one asked for */
static uint8_t tq_own[TQ];             /* 1: the radio's own read (board_tick), its answer isn't sent on */
#endif

static uint8_t pkt_rx[2 + DML_MAXLEN];
#ifndef DML_MULTI
static uint8_t pb[3][2 + DML_MAXLEN];  /* RESP buffers: [len][payload] */
static uint8_t ob[3], on;              /* outstanding (sent, unacked) buffers, oldest first */
static uint8_t send_i;                 /* next ob[] entry to (re)send */
static uint8_t next_seq;
static uint8_t armed;                  /* buffer the next auto-TX sends */
static uint8_t sent_max;               /* seq of the last RESP that has actually gone out */
static uint8_t jreq[2 + DML_JREQ_LEN];
static uint8_t last_dseq = 1;
#endif

#ifndef DML_MULTI
static uint8_t link_up, link_enabled, joined, my_slot;
static uint32_t net_base, left_us;
#else
static uint8_t link_enabled;
#endif
static uint16_t mask = 0xFFFF;
static uint8_t cur_ch;
#ifndef DML_MULTI
static uint32_t last_poll_us;
static uint8_t poll_rssi, poll_missed, poll_crc_err, last_cycle, have_cycle;
static uint8_t got_addr, heard, poll_ok, poll_ack, answer_join;   /* got_addr: answer pointer set */
static uint8_t poll_sack;                                 /* the dongle holds our answer after the one it acks (1), and the next (2) */
#else
static uint8_t last_cycle, have_cycle;
static uint8_t got_addr, heard, answer_join;
#endif
/* At ADDRESS, point the radio at the prepared answer before the hardware turnaround
   (END -> DISABLED -> TXEN, ~200 us later) starts the TX. No interrupts (HTC's bootloader owns the
   vector table), so addr_check() is also called from inside the main loop's longer steps. */
static uint32_t ans_ptr, isr_t;
static uint8_t isr_heard;
/* Link timing (air 'T'): how late ADDRESS was seen (the hardware captures its time through PPI
   channel 26 into TIMER0 CC[1]), answers lost to that, and the codec's cost. Running totals. */
static struct { uint32_t addr_n, late100, late200, no_answer, enc_n, enc_us; uint16_t lat_max, enc_max;
                 uint32_t ok_n, arm_late, deaf_sum; uint16_t deaf_max, deaf_pad; uint32_t topups; } lt;
/* ok_n: exchanges done; deaf: from the poll's ADDRESS until listening again for the next one (the main loop sees
   the answer went out, keeps the acks, builds the next answer, arms); arm_late: armed too close to the next poll
   (under the ~150 us receiver ramp before it was due). */   /* drops: batch / plain path, last one's queue, open batch, frame */
#ifdef DML_MULTI
static void addr_check_now(void);
static void addr_check(void)
{
  if (multi_hop) return;                                     /* RADIO_IRQHandler takes ADDRESS */
  addr_check_now();
}
static void addr_check_now(void)
#else
static void addr_check(void)
#endif
{
  if (!NRF_RADIO->EVENTS_ADDRESS) return;
  NRF_RADIO->EVENTS_ADDRESS = 0;
#ifdef DML_MULTI
  if (multi_hop) {                                           /* whose address it was: that slot answers */
    isr_inst = (uint8_t)NRF_RADIO->RXMATCH;
    if (ans_ptr && isr_inst < ninst) { inst_t *x = &inst[isr_inst]; ans_ptr = (uint32_t)x->m_pb[x->m_armed]; NRF_RADIO->TXADDRESS = isr_inst; }
  }
#endif
  if (ans_ptr) NRF_RADIO->PACKETPTR = ans_ptr;
  isr_t = NRF_TIMER0->CC[1];                                 /* the ADDRESS time itself (PPI) */
  isr_heard = 1;
  uint32_t lat = now_us() - isr_t;
  lt.addr_n++;
  if (lat > 100) lt.late100++;
  if (lat > 200) lt.late200++;
  if (lat > lt.lat_max) lt.lat_max = (uint16_t)(lat > 0xFFFF ? 0xFFFF : lat);
}
static uint32_t period_us = 2000, t_addr, t_last_poll;    /* cycle period (from POLLs), poll timing */
#ifndef DML_MULTI
/* Late answers. Built right after an exchange, an answer waited the whole cycle for the next poll, and data
   that came meanwhile waited for the answer after it: up to two cycles old, and cycles grow with the devices on
   the dongle. Instead the radio listens without an answer and builds it LATE_LEAD_US before the poll is due,
   from the shortest gap between its polls lately (poll_gap_min: follows a shorter cycle at once, a longer one
   slowly, so it's early rather than late). A poll that still comes first gets no answer (as a lost exchange:
   the dongle polls again) and the answer is armed at once. */
#define LATE_LEAD_US 300u                                  /* the least lead; it grows by 100 us for each poll */
#define LATE_LEAD_MAX 3000u                                /* that came before the answer was armed (the nRF51's */
static uint32_t poll_gap_min, late_at, late_lead = LATE_LEAD_US;   /* slower radio and build need more), */
                                                           /* and shrinks 1 us an exchange while none do */
/* Off on the HTC radios (nRF51): with it on they lost 4-5 points more of their answers (early polls were only
   about one of those, so the slower radio re-arming mid-cycle costs the rest), against ~0.5 on the Index
   family. Air 'A' switches it either way. */
#ifdef DML_IDX
static uint8_t late_armed, late_off;
#else
static uint8_t late_armed, late_off = 1;
#endif
#endif
#ifndef DML_MULTI
static uint8_t max_resp = DML_MAXLEN;
#endif
/* Power saving. Left on from an answer to the next poll, the receiver drew more than the rest of the radio: with
   rx_sleep it's off once an answer has gone out and TIMER0 starts it again (PPI, to the microsecond: the loop was
   too late for anything shorter) rx_wake_us before the next poll is due (poll_gap_min, as late answers). The CPU
   sleeps too while the receiver is off (cpu_sleep 3: idle_wait); with the receiver on, its sleeping cost polls.
   Measured on an Index controller at a 2.1 ms cycle: 141.6 -> 131.4 mA, loss unchanged (Valve's radio: 128.5 mA).
   A short cycle (one device alone on a dongle, ~0.7 ms) leaves no room to sleep: as before. Air 'W' changes these
   and the answers' power (tx_dbm: +4 -> -8 dBm saved 2 mA for twice the loss), RAM only. Index family only: the
   nRF51 radios were never measured. */
static uint16_t rx_wake_us = 400;   /* air 'W' [4]: x10 us */
#define RX_WAKE_US rx_wake_us
/* On from 0x6A00003C: 0x6A000039's sleep lost 30-55 % of the answers with several dongles in step (the stale
   wake time fixed in handle_poll()); 0x6A00003B ran 2 h with four in step and ten radios, no drops. The nRF51
   build was never measured asleep: off there until air 'W' turns it on. */
#ifdef NRF51
static uint8_t rx_sleep, cpu_sleep;
#else
static uint8_t rx_sleep = 1, cpu_sleep = 3;
#endif
static int8_t tx_dbm = 4;
#ifndef DML_MULTI
static uint32_t rx_wake_at, rx_sleeps, rx_sleep_us;
static uint32_t rx_defer_at;                               /* arm_rx: start the receiver then (TIMER0 CC[3] -> RXEN, PPI 0) */
#endif
static uint32_t rng = 0x12345678u;
enum { R_RX, R_TX } rstate;

static void uplink_push(const uint8_t *f, uint8_t n);
static void go_unjoined(void);
/* Pairing, like stock: the main MCU starts it ('T', from its pairing buttons or the host's pair
   command) and ends it ('R', or its own timeout). While pairing, the radio leaves its dongle, says
   so in its join requests, and only joins a dongle that has pairing open, so the dongle it was on
   can't take it back; a dongle only takes a device it doesn't know when it asks to pair. */
#ifndef DML_MULTI
static uint8_t pair_mode;
static uint32_t pair_since;
#endif
static void pair_start(void)
{
#ifdef DML_MULTI
  inst_t *const me = D;                                    /* go_unjoined moves D to the slot the radio asks for next */
#endif
  pair_mode = 1; pair_since = now_us();
  if (link_enabled && (joined || link_up)) go_unjoined();  /* reports 0x53: the LED shows pairing */
  else if (link_up) { link_up = 0; uint8_t ev[1] = { 0x53 }; reply_push(ev, 1); }
#ifdef DML_MULTI
  me->m_jreq[10] = DML_JF_PAIR | DML_JF_MINE;
#else
  jreq[10] = DML_JF_PAIR | DML_JF_MINE;
#endif
}
static void pair_end(void) { pair_mode = 0; jreq[10] = DML_JF_MINE; }
/* Paired as a spare (DML_SPARE): when its link-up went to the main MCU; the power-off follows 300 ms later. */
static uint32_t spare_off_us;
static void spare_off_poll(void)
{
  if (!spare_off_us || now_us() - spare_off_us < 300000u) return;
  static const uint8_t off[7] = { 'P', 0x9f, 4, 'o', 'f', 'f', '!' };   /* as a host turns any device off */
  if (reply_push(off, sizeof off)) spare_off_us = 0;
}
#ifdef DML_IDX
/* Holding the system button turns the device off. Valve's main firmware leaves that to the
   radio side: it only reports the button (bit 0x2000 of the 0x6e input frame's first word), and
   stock turns it off after ~4 s, with or without a host. We hand the main MCU the same power-off
   command a host sends ('P' 9f 04 "off!"), once per hold. */
static uint32_t sys_since;
static uint8_t sys_held, sys_off_sent;
/* Only System on its own counts, pairing or not: System + B is the pairing gesture (held from
   power-on), and a combination never turns the device off. Other buttons in the first word:
   trigger click (bit 0), A (2), B (12), stick click (18). */
#define SYS_OTHER_BUTTONS ((1u << 0) | (1u << 2) | (1u << 12) | (1u << 18))
static void sys_button(const uint8_t *f, uint8_t n)
{
  if (n < 5) return;
  uint32_t b; memcpy(&b, f + 1, 4);
  if (!(b & 0x2000u)) { sys_held = 0; sys_off_sent = 0; return; }
  if (b & SYS_OTHER_BUTTONS) { sys_held = 0; return; }   /* a combination: start over when it's alone again */
  if (!sys_held) { sys_held = 1; sys_since = now_us(); }
}
static void sys_button_poll(void)
{
  if (!sys_held || sys_off_sent || now_us() - sys_since < 4000000u) return;
  static const uint8_t off[7] = { 'P', 0x9f, 4, 'o', 'f', 'f', '!' };
  if (reply_push(off, sizeof off)) sys_off_sent = 1;
}
#endif
#if defined(DML_IDX) && !defined(DML_FAKE)
static void air_reply(const uint8_t *b, uint8_t n);
static uint8_t board_tell;             /* the dongle asked before the board was known: send it an unasked 'q' */
/* A firmware version answer (['P'][report from byte 1]): its build time at [1] and hardware id at [41]. */
static void board_seen(const uint8_t *f)
{
  uint32_t build, h;
  memcpy(&build, f + 1, 4); memcpy(&h, f + 41, 4);
  if (!build || !h || (h & 0xFFu) > 11u || board_hwid) return;   /* as the driver checks it (a sensor type <= 11) */
  board_hwid = h;
  board_tell = board_dcdc(h) && !crash_boot;               /* it takes DC/DC now: tell the dongle (board_tick) */
}
/* The main MCU answers reads in order: the oldest waiting one is the radio's own (board_tick)? Then it's ours. */
static void tq_expire(void)            /* a read the main MCU never answered must not hold the queue */
{
  while (tq_n && now_us() - tq_t[tq_head] > 500000u) { tq_head = (uint8_t)((tq_head + 1) % TQ); tq_n--; }
}
static int board_answer(const uint8_t *f, uint8_t n)
{
  tq_expire();
  if (!tq_n || !tq_own[tq_head]) return 0;
  tq_head = (uint8_t)((tq_head + 1) % TQ); tq_n--;
  if (n >= 45) board_seen(f);
  return 1;
}
/* Until the main MCU said what device this is, ask it (feature 0x05) every second for the first 5 minutes (after a
   radio-only restart it can leave reads unanswered for a while), then every 10 s; only with no host read waiting,
   as the answers carry no id and come in order. Then, once joined, tell the dongle: an unasked 'q' sent before the
   join would be dropped with the uplink queue when the link starts. */
static void board_tick(void)
{
  static uint32_t at, tries;
  if (board_tell && link_up) {
    uint8_t x[8] = { DML_AIR_UPD, 'q', tst_flags, tst_mask() };
    memcpy(x + 4, &board_hwid, 4);
    air_reply(x, 8); board_tell = 0;
  }
  if (board_hwid || !lpc_frames) return;
  tq_expire();
  if (tq_n) return;
  const uint32_t t = now_us();
  if (at && t - at < (tries < 300 ? 1000000u : 10000000u)) return;
  at = t | 1u; tries++;
  uint8_t get[2] = { 'P', 0x05 };
  if (!reply_push(get, 2)) return;
  tq_tag[tq_head] = 0; tq_t[tq_head] = t; tq_rid[tq_head] = 0x05; tq_own[tq_head] = 1; tq_n = 1;
}
#endif
static void link_from_lpc(const uint8_t *f, uint8_t n)
{
#ifdef DML_IDX
  if (f[0] == 0x6e) sys_button(f, n);
  if (f[0] == 'S') {                                       /* main MCU sleeps: radio off until 'R'/'T' */
    /* Valve's radio answers every 'S' with 0x53 (link down), connected or not, and the main
       firmware waits for it before it powers the device off: without it, holding the system
       button never turned the controller off. */
    link_sleep = 1; link_up = 0;
    uint8_t ev[1] = { 0x53 }; reply_push(ev, 1);
    return;
  }
  if (f[0] == 'T') { link_sleep = 0; pair_start(); return; }
  if (f[0] == 'R') { link_sleep = 0; pair_end(); return; }
#else
  if (f[0] == 'T') { pair_start(); return; }               /* HTC link control: T pair, R connect */
  /* 'R' doesn't end pairing: a Vive wand's main firmware sends it all the time ('R' 0 unlinked, 'R' 0xFF
     linked), right after the 'T' of a host's "pair" too, which ended every pairing at once. Pairing ends
     when it joins a dongle that has pairing open, or after 35 s. */
  if (f[0] == 'R') return;
  if (f[0] == 'S') return;
#endif
#if defined(DML_IDX) && !defined(DML_FAKE)
  if (f[0] == 'P' && board_answer(f, n)) return;           /* the radio's own read: linked or not, never sent on */
#endif
  if (!link_up) return;                                    /* like HTC: data only while connected */
#if defined(DML_IDX) && !defined(DML_FAKE)
  static dmf_t flood;
  static uint8_t lit[57];
  if (dmc_is_lh1(f, n)) {                                  /* light, without a sensor gone bad (doorman_flood.h) */
    n = (uint8_t)dmf_filter(&flood, f, n, lit, now_us());
    if (!n) return;
    f = lit;
  }
#endif
  uplink_push(f, n);
}
#ifdef DML_IDX
static void batch_close(void)
{
  if (!bat_open) return;
  bat_open = 0;
  const int m = dmb_end(&bt, codec.check);
  if (m <= 0) return;                                      /* (the CRC's byte is kept: can't happen) */
  if (bq_n < BQ_N) { bq_t[(bq_head + bq_n) % BQ_N] = bat_t0; bq_n++; }
  uq[uq_tail] = (uint8_t)m; uq_tail = (uq_tail + 1) & (UQ_BYTES - 1);
  for (int i = 0; i < m; i++) { uq[uq_tail] = bat[i]; uq_tail = (uq_tail + 1) & (UQ_BYTES - 1); }
}
static void batch_open(void)
{
  int cap = max_resp - DML_RESP_HDR - 1;                   /* one answer: its header and this one's length byte */
  if (cap < DMB_MAXF + 8) cap = DMB_MAXF + 8;              /* the longest raw frame always fits */
  dmb_begin_w(&bt, bat, cap, batching == 2);               /* 2: wide batches (JOIN DML_JF_BATCH32) */
  bat_open = 1;
}
static void batch_push(const uint8_t *f, uint8_t n)
{
  /* dropped before the coders see it, as without batches; the open batch counts as queued */
  const int open = bat_open ? 2 + (bt.w.pos + 7) / 8 + 1 : 0;
  /* Room for UQ_ANSWERS answers' worth: a burst of light (several bases' sweeps in one cycle), or a few answers
     lost in a row, drains over the next cycles instead of being dropped. One answer carries one batch, so two (what
     this was) dropped frames at 10 devices on 4 LH2 bases with no loss at all. Costs latency only while it drains. */
  int lim = lat_answers[lat_level] * max_resp + 8;
  if (lim < lat_uq_cap[lat_level]) lim = lat_uq_cap[lat_level];
  if (lim > UQ_BYTES - 80) lim = UQ_BYTES - 80;
#ifdef DML_MULTI
  if (uq_used() > D->dg_uq_max) D->dg_uq_max = uq_used();
  if (open > D->dg_open_max) D->dg_open_max = (uint16_t)open;
  D->dg_lim = (uint16_t)lim;
#endif
  /* Over the limit, light goes first: an IMU sample may use the whole queue. When a device can't send everything
     (a burst on a full link, answers lost in a row), it loses some hits, not the IMU that carries its tracking
     through. (Replies have their own queue.) */
  if (f[0] == 'p') lim = lat_level ? lim * 2 : UQ_BYTES - 80;   /* (low latency: twice the light's room) */
  if (lim > UQ_BYTES - 80) lim = UQ_BYTES - 80;
  if (n > DMB_MAXF || uq_used() + open + n + 4 >= lim) { uq_drops++; return; }
  /* Light is dropped once what waits ahead of it is older than LIGHT_MAX_AGE: with answers being lost, a
     backlog otherwise made every frame behind it (IMU too) that much later at the PC, and a hit that old does
     little for tracking. A good link never gets there, so it loses nothing. The IMU still always goes. */
  const uint32_t tn = now_us();
  const uint32_t oldest = bq_n ? bq_t[bq_head] : bat_open ? bat_t0 : tn;
  if (f[0] != 'p') {
    /* three cycles: a clean link's head batch is up to a cycle or two old when it goes (it waits for its
       slot, then for an answer with room), so less dropped light with nothing lost */
    uint32_t max_age = lat_light_x2[lat_level] * period_us / 2u;
    if (max_age < lat_light_min_ms[lat_level] * 1000u) max_age = lat_light_min_ms[lat_level] * 1000u;
    if (tn - oldest > max_age || bq_n >= BQ_N) { age_drops++; uq_drops++; return; }
  } else if (lat_level) {                                  /* low latency: the IMU too, past a longer age */
    uint32_t max_age = lat_imu_x2[lat_level] * period_us / 2u;
    if (max_age < lat_imu_min_ms[lat_level] * 1000u) max_age = lat_imu_min_ms[lat_level] * 1000u;
    if (tn - oldest > max_age) { age_drops++; uq_drops++; return; }
  }
  addr_check();
  uint32_t te = now_us();
  /* closed early when this frame probably won't fit: coded frames rarely take more than 3/4 of raw */
  if (bat_open && (!dmb_room(&bt) || bt.w.cap * 8 - bt.w.pos < (n * 3 / 4 + 4) * 8)) {
#ifdef DML_MULTI
    D->dg_early++;
#endif
    batch_close();
  }
  if (!bat_open) { batch_open(); bat_t0 = tn; }
  if (!dmb_add(&bt, &codec, &lh2p, f, n)) {                /* didn't fit after all: the next batch, raw */
    batch_close(); batch_open(); bat_t0 = tn;
    dmb_add_raw(&bt, f, n);
  }
  te = now_us() - te; lt.enc_n++; lt.enc_us += te; if (te > lt.enc_max) lt.enc_max = (uint16_t)(te > 0xFFFF ? 0xFFFF : te);
  addr_check();
}
#endif
#ifndef DML_MULTI
/* Latency counters (air 'I', cleared by each read): 500 us buckets, the last open-ended. gap: between IMU
   samples from the main MCU (Tracker 1.0: between data frames, its main MCU's IMU frames being most of them);
   age: the newest sample an answer carries, when the answer has gone out (and its sum, for the mean); wait:
   from building that answer to it going out. runs: POLLs missed in a row (1, 2, 3-5, 6+): runs mean it lost
   the hopping, single ones interference. */
static uint32_t imu_last, age_sum, age_n;
static uint32_t pb_imu_t[3], pb_built_t[3];
static uint16_t h_gap[8], h_age[8], h_wait[8], h_run[4];
static void hist(uint16_t *h, uint32_t us) { uint32_t b = us / 500u; h[b > 7 ? 7 : b]++; }
#endif
static void uplink_push(const uint8_t *f, uint8_t n)
{
#ifndef DML_MULTI
#ifdef DML_IDX
  if (n == 18 && f[0] == 'p')
#else
  if (n && f[0] != 'D')
#endif
  { const uint32_t t = now_us(); if (imu_last) hist(h_gap, t - imu_last); imu_last = t; }
#endif
  static uint8_t tagged[80];                               /* answers are up to 64 B, 65 tagged */
  if (n && f[0] == 'P' && n < sizeof tagged) {             /* answer to a tagged read: give it its tag */
    while (tq_n && now_us() - tq_t[tq_head] > 500000u) { tq_head = (uint8_t)((tq_head + 1) % TQ); tq_n--; }
#if defined(DML_IDX) && !defined(DML_FAKE)
    if (tq_n && tq_rid[tq_head] == 0x05 && n >= 45) board_seen(f);   /* a host's read of it tells us too */
#endif
    if (tq_n) {
      tagged[0] = DML_TAGGED_REPLY; tagged[1] = tq_tag[tq_head];
      memcpy(tagged + 2, f + 1, n - 1u);
      tq_head = (uint8_t)((tq_head + 1) % TQ); tq_n--;
      f = tagged; n = (uint8_t)(n + 1);
    }
  }
  if (n && (f[0] == 'P' || f[0] == 'H' || f[0] == 'D' || f[0] == DML_TAGGED_REPLY)) {
    if (pq_used() + n + 1 >= PQ_BYTES) { pq_drops++; return; }
    pq[pq_tail] = n; pq_tail = (pq_tail + 1) & (PQ_BYTES - 1);
    for (int i = 0; i < n; i++) { pq[pq_tail] = f[i]; pq_tail = (pq_tail + 1) & (PQ_BYTES - 1); }
    return;
  }
  /* Held to UQ_CAP, not the whole queue: a full 1 KB took ~66 ms to drain at the ~15 kB/s one slot
     carries, so while the link was behind every IMU sample reached the PC that late. Dropped here, before
     the codec sees it, so both codec ends stay in step. */
#ifdef DML_IDX
  if (batching) { batch_push(f, n); return; }
#endif
  if (uq_used() + n + 1 >= lat_uq_cap[lat_level]) { uq_drops++; return; }
  static uint8_t enc[80];
  addr_check();
  uint32_t te = now_us();
  int m = dmc_encode(&codec, f, n, enc);
  te = now_us() - te; lt.enc_n++; lt.enc_us += te; if (te > lt.enc_max) lt.enc_max = (uint16_t)(te > 0xFFFF ? 0xFFFF : te);
  addr_check();
  if (m) { f = enc; n = (uint8_t)m; }
  uq[uq_tail] = n; uq_tail = (uq_tail + 1) & (UQ_BYTES - 1);
  for (int i = 0; i < n; i++) { uq[uq_tail] = f[i]; uq_tail = (uq_tail + 1) & (UQ_BYTES - 1); }
}

/* Once a second while connected: what this radio dropped, ['D'][queue drops u16][reply drops u16]
   (running totals, saturating). The dongle keeps the latest per slot (its cmd 0x28): without it, frames
   lost here couldn't be told from frames lost in the dongle. */
#ifndef DML_MULTI
static uint32_t drops_at;
#endif
static void drops_report(void)
{
  if (!link_up || now_us() - drops_at < 1000000u) return;
  drops_at = now_us();
  uint16_t u = uq_drops > 0xFFFF ? 0xFFFF : (uint16_t)uq_drops, q = pq_drops > 0xFFFF ? 0xFFFF : (uint16_t)pq_drops;
  uint8_t f[5] = { 'D', (uint8_t)u, (uint8_t)(u >> 8), (uint8_t)q, (uint8_t)(q >> 8) };
  uplink_push(f, sizeof f);
}

/* Test load (air op 'L' [kB/s]): filler 'Z' frames sent up as if the main MCU sent more, so a few
   devices load the radio cycle like many. 0 = off (the default; not kept across a reboot). The budget
   is kept in thousandths of a byte, so a loop pass shorter than 1000/kB/s us still counts. */
#ifndef DML_MULTI
static uint8_t load_kbps;
static uint32_t load_at, load_budget;
#endif
#ifdef DML_IDX
/* Test load (air op 'G' [bases 0-4][density]): the frames an LH2 tracker's main MCU would send in a room with
   that many Base Station 2.0s (doorman_lh2gen.h; density 2 ~ the captures, higher loads the link past them),
   light only: the device's own IMU stays (a test device makes IMU too). For link tests without LH2 hardware:
   run them without the driver. 0 bases = off; not kept across a reboot. */
#ifndef DML_MULTI
static dlg_t gen;
static uint8_t gen_bases, gen_density;
static uint32_t gen_t0;
#endif
static void gen_emit(const uint8_t *f, int n, void *ctx) { (void)ctx; uplink_push(f, (uint8_t)n); }
static void gen_start(uint8_t bases, uint8_t density)
{
  gen_bases = bases > DLG_MAXB ? DLG_MAXB : bases; gen_density = density;
  if (gen_bases) {
    dlg_init(&gen, NRF_FICR->DEVICEID[0], gen_bases, gen_density, 8); gen_t0 = now_us();
#ifndef DML_FAKE
    gen.imu = 0;                                           /* the device's own IMU: a second one would be no tracker's */
#endif
  }
}
static void gen_tick(void)
{
  if (!link_up || !gen_bases) return;
  dlg_run(&gen, (now_us() - gen_t0) * 48u, gen_emit, 0);   /* the device's 48 MHz clock */
}
#endif
#ifdef DML_FAKE
extern const uint32_t vectors[];
#include "fake/usb.c"                                      /* USB commands, DFU, loss injection */
#endif
static void load_tick(void)
{
  const uint32_t now = now_us(), dt = now - load_at;
  load_at = now;
  if (!link_up || !load_kbps || dt > 100000u) return;
  load_budget += (uint32_t)load_kbps * dt;                      /* kB/s x us = 1/1000 B */
  static uint8_t z[40] = { 'Z' };
  while (load_budget >= 1000u * sizeof z) { load_budget -= 1000u * sizeof z; z[1]++; uplink_push(z, sizeof z); }
}

static void set_addr(uint32_t base, uint8_t prefix)
{
#ifdef DML_MULTI
  if (prefix != DML_JOIN_PREFIX) {                           /* every joined slot: logical address k = slot k here */
    uint32_t p0 = 0, p1 = 0, rx = 0;
    for (int k = 0; k < ninst; k++) if (inst[k].m_joined) {
      const uint32_t b = (uint32_t)(DML_SLOT_PREFIX + inst[k].m_my_slot);
      if (k < 4) p0 |= b << (8 * k); else p1 |= b << (8 * (k - 4));
      rx |= 1u << k;
    }
    NRF_RADIO->BASE0 = base; NRF_RADIO->BASE1 = base; NRF_RADIO->PREFIX0 = p0; NRF_RADIO->PREFIX1 = p1;
    NRF_RADIO->TXADDRESS = 0; NRF_RADIO->RXADDRESSES = rx;
    multi_hop = 1;
    NRF_RADIO->INTENSET = RADIO_INTENSET_ADDRESS_Msk | RADIO_INTENSET_DISABLED_Msk | RADIO_INTENSET_READY_Msk;
    NVIC_SetPriority(RADIO_IRQn, 0); NVIC_ClearPendingIRQ(RADIO_IRQn); NVIC_EnableIRQ(RADIO_IRQn);
    return;
  }
  multi_hop = 0;
  NVIC_DisableIRQ(RADIO_IRQn); NRF_RADIO->INTENCLR = 0xFFFFFFFFu; NVIC_ClearPendingIRQ(RADIO_IRQn);
#endif
  NRF_RADIO->BASE0 = base; NRF_RADIO->PREFIX0 = prefix;
  NRF_RADIO->TXADDRESS = 0; NRF_RADIO->RXADDRESSES = 1;
}
static void radio_setup(void)
{
  NRF_CLOCK->EVENTS_HFCLKSTARTED = 0; NRF_CLOCK->TASKS_HFCLKSTART = 1;
  uint32_t t = now_us();
  while (!NRF_CLOCK->EVENTS_HFCLKSTARTED && now_us() - t < 5000) {}
  NRF_RADIO->POWER = 1;
  NRF_PPI->CHENSET = 1u << 26;                               /* pre-set: RADIO ADDRESS -> TIMER0 CAPTURE[1] */
  NRF_RADIO->MODE = RADIO_MODE_MODE_Nrf_2Mbit;
  NRF_RADIO->TXPOWER = (uint32_t)(int32_t)tx_dbm & 0xFFu;
  radio_pcnf0();
  NRF_RADIO->PCNF1 = (DML_MAXLEN << RADIO_PCNF1_MAXLEN_Pos) | (4 << RADIO_PCNF1_BALEN_Pos) |
                     (RADIO_PCNF1_ENDIAN_Big << RADIO_PCNF1_ENDIAN_Pos);
  NRF_RADIO->CRCCNF = 2; NRF_RADIO->CRCINIT = 0xFFFF; NRF_RADIO->CRCPOLY = 0x11021;
  NRF_RADIO->INTENCLR = 0xFFFFFFFF;
#ifdef DML_MULTI
  for (int k = 0; k < DML_NINST; k++) {                      /* slot 0 is the board's own id (its pairing stays) */
    memcpy(inst[k].m_jreq + 2, (const void *)NRF_FICR->DEVICEID, 8);
    inst[k].m_jreq[2 + 7] ^= (uint8_t)(k * 0x5D);
  }
#else
  memcpy(jreq + 2, (const void *)NRF_FICR->DEVICEID, 8);
#endif
  rng ^= NRF_FICR->DEVICEID[0];
}
static void radio_stop(void)
{
#ifdef DML_MULTI
  __disable_irq();
  rx_live = 0;
#endif
  ans_ptr = 0;
  NRF_PPI->CHENCLR = 1u;                                   /* a receiver start still waiting (rx_defer_at) */
  NRF_RADIO->SHORTS = 0;
  NRF_RADIO->EVENTS_DISABLED = 0; NRF_RADIO->TASKS_DISABLE = 1;
  uint32_t t = now_us(); while (!NRF_RADIO->EVENTS_DISABLED && now_us() - t < 200) {}
  NRF_RADIO->EVENTS_DISABLED = 0;
#ifdef DML_MULTI
  NRF_RADIO->EVENTS_ADDRESS = 0;
  NVIC_ClearPendingIRQ(RADIO_IRQn);
  __enable_irq();
#endif
}
/* listen; if auto_tx, the radio answers the next packet on its own with pb[armed] / jreq */
static void arm_rx(int auto_tx)
{
#ifdef DML_FAKE
  if (auto_tx && joined && (fk_drop = fk_decide()) != 0) auto_tx = 0;   /* this exchange is lost (injected) */
#endif
  NRF_RADIO->FREQUENCY = cur_ch;
  NRF_RADIO->PACKETPTR = (uint32_t)pkt_rx;
  NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk |
                      RADIO_SHORTS_ADDRESS_RSSISTART_Msk | (auto_tx ? RADIO_SHORTS_DISABLED_TXEN_Msk : 0);
  NRF_RADIO->EVENTS_DISABLED = 0; NRF_RADIO->EVENTS_ADDRESS = 0; NRF_RADIO->EVENTS_READY = 0;
  got_addr = 0; heard = 0; isr_heard = 0;
  ans_ptr = auto_tx ? (joined ? (uint32_t)pb[armed] : (uint32_t)jreq) : 0;
#ifndef DML_MULTI
  if (rx_defer_at) {
    const uint32_t at = rx_defer_at; rx_defer_at = 0;
    NRF_PPI->CH[0].EEP = (uint32_t)&NRF_TIMER0->EVENTS_COMPARE[3];
    NRF_PPI->CH[0].TEP = (uint32_t)&NRF_RADIO->TASKS_RXEN;
    NRF_TIMER0->EVENTS_COMPARE[3] = 0;
    NRF_TIMER0->CC[3] = at;
    NRF_PPI->CHENSET = 1u;
    if ((int32_t)(at - now_us()) < 10) { NRF_PPI->CHENCLR = 1u; NRF_RADIO->TASKS_RXEN = 1; }
  } else
#endif
  NRF_RADIO->TASKS_RXEN = 1;
  rstate = R_RX;
#ifdef DML_MULTI
  rx_live = 1;
#endif
}

/* ---------------- link keys (ohauth.h, ai/doorman/link-keys.md) ---------------- */
static void rng_bytes(uint8_t *out, uint32_t n)            /* the chip's RNG, bias corrected */
{
  NRF_RNG->CONFIG = 1; NRF_RNG->EVENTS_VALRDY = 0; NRF_RNG->TASKS_START = 1;
  for (uint32_t i = 0; i < n; i++) { while (!NRF_RNG->EVENTS_VALRDY) {} NRF_RNG->EVENTS_VALRDY = 0; out[i] = (uint8_t)NRF_RNG->VALUE; }
  NRF_RNG->TASKS_STOP = 1;
}
/* A session's nonce, made ahead in the main loop (the RNG takes ~1 ms; a join happens in the middle of an exchange). */
static uint8_t nonce_pool[8], nonce_pool_ok;
__attribute__((noipa)) static void auth_session(void)   /* noipa: auth_pentest.py calls these */
{
  if (!nonce_pool_ok) rng_bytes(nonce_pool, 8);
  memcpy(AU->nonce, nonce_pool, 8); nonce_pool_ok = 0;
  AU->last_ctr = 0; AU->n_due = 1; AU->rejected = 0;
  AU->proven = 0; AU->join_us = now_us();
}
/* A JOIN from base: one it may join? Any dongle that lists it, keyed or not: the key only guards what changes the
   device for good, so a dongle without it tracks the device as ever and just can't update it (several dongles in
   step, or a lost proof under loss, never cost a dropout). key_base is kept for the host to see. */
__attribute__((noipa)) static int join_mine(uint32_t base)   /* noipa: auth_pentest.py calls it */
{
  (void)base;
  return 1;
}
static int auth_keyable(void)
{
  return !AU->keyed || !AU->confirmed || (AU->pair_joined && now_us() - AU->pair_join_us < OHAUTH_PAIR_WINDOW_MS * 1000u);
}
#ifndef DML_FAKE
/* The key in flash: two copies (KEY_PAGE_A/B), the higher gen wins. Each page holds records one after another
   (KEY_SLOT bytes apart), the last whole one counting: a new key goes in the next blank slot, so the page is only
   erased once full (an erase holds the CPU, so the radio: tens of ms on the Tracker 1.0, ~85 ms on the Index
   family). Magic is written last, so a record with it is whole. "OHK2": records of the radios before 0x6A00003D /
   0x0A00002C ("OHKY", at the page's start) are left unused, so a key from the earlier keys-on builds that its dongle
   may since have lost never locks a device out of updates: every device takes a fresh one. */
#define KEY_MAGIC 0x324B484Fu                              /* "OHK2" */
#define KEY_SLOT  64u
/* confirm: left erased when written, then 0 (no erase) once its dongle confirmed the key; not in check. */
typedef struct { uint32_t gen; uint8_t key[16]; uint32_t base, check, magic, confirm; } key_rec_t;
static uint32_t key_check(const key_rec_t *k) { uint32_t w[4]; memcpy(w, k->key, 16); return 0x5AA5C33Cu ^ k->gen ^ w[0] ^ w[1] ^ w[2] ^ w[3] ^ k->base; }
static int key_whole(const key_rec_t *k) { return k->magic == KEY_MAGIC && k->check == key_check(k); }
static int slot_blank(uint32_t a) { for (uint32_t i = 0; i < KEY_SLOT; i += 4) if (*(volatile uint32_t *)(a + i) != 0xFFFFFFFFu) return 0; return 1; }
static const key_rec_t *key_last(uint32_t page)            /* the page's last whole record, or none */
{
  const key_rec_t *last = 0;
  for (uint32_t a = page; a < page + NRF_FICR->CODEPAGESIZE; a += KEY_SLOT)
    if (key_whole((const key_rec_t *)a)) last = (const key_rec_t *)a;
  return last;
}
static int key_valid(uint32_t page) { return key_last(page) != 0; }
static void key_write(uint32_t page, const key_rec_t *k)   /* only ever the two key pages */
{
  if (page != KEY_PAGE_A && page != KEY_PAGE_B) return;
  wdt_feed();
  /* the first blank slot past everything written (a torn record's slot isn't reused) */
  uint32_t at = page, end = page + NRF_FICR->CODEPAGESIZE;
  for (uint32_t a = page; a < end; a += KEY_SLOT) if (!slot_blank(a)) at = a + KEY_SLOT;
  if (at >= end) { NRF_NVMC->CONFIG = 2; nvmc_wait(); NRF_NVMC->ERASEPAGE = page; nvmc_wait(); at = page; }
  NRF_NVMC->CONFIG = 1; nvmc_wait();
  const uint32_t *w = (const uint32_t *)k;
  for (uint32_t i = 0; i < sizeof *k / 4; i++) { ((volatile uint32_t *)at)[i] = w[i]; nvmc_wait(); }   /* magic last */
  NRF_NVMC->CONFIG = 0; nvmc_wait();
}
static void key_confirm(void);
__attribute__((noipa)) static void key_load(void)          /* at boot: the newest copy, and both copies made whole */
{
#ifdef AU_NO_KX
  return;                                                  /* link keys off (doorman_link.h): a stored key is left unused */
#endif
  const key_rec_t *ka = key_last(KEY_PAGE_A), *kb = key_last(KEY_PAGE_B);
  if (!ka && !kb) return;
  const key_rec_t *k = ka && (!kb || ka->gen >= kb->gen) ? ka : kb;
  key_rec_t c = *k;
  memcpy(AU->key, c.key, 16); AU->keyed = 1; AU->key_base = c.base;
  AU->confirmed = (ka && ka->confirm == 0 && ka->gen == c.gen) || (kb && kb->confirm == 0 && kb->gen == c.gen);
  c.confirm = 0xFFFFFFFFu;                                 /* (written erased; confirmed below, one word) */
  if (!ka || memcmp(ka, &c, offsetof(key_rec_t, confirm))) key_write(KEY_PAGE_A, &c);
  if (!kb || memcmp(kb, &c, offsetof(key_rec_t, confirm))) key_write(KEY_PAGE_B, &c);
  if (AU->confirmed) key_confirm();
}
static void key_store(void)
{
  const key_rec_t *ka = key_last(KEY_PAGE_A), *kb = key_last(KEY_PAGE_B);
  uint32_t gen = 0;
  if (ka && ka->gen > gen) gen = ka->gen;
  if (kb && kb->gen > gen) gen = kb->gen;
  key_rec_t c; c.gen = gen + 1; memcpy(c.key, AU->key, 16); c.base = AU->key_base; c.check = key_check(&c); c.magic = KEY_MAGIC;
  c.confirm = 0xFFFFFFFFu; AU->confirmed = 0;
  key_write(KEY_PAGE_A, &c);
  key_write(KEY_PAGE_B, &c);
}
static void key_confirm(void)                              /* one word to 0 in each copy's last record: no erase */
{
  wdt_feed();
  NRF_NVMC->CONFIG = 1; nvmc_wait();
  const key_rec_t *ka = key_last(KEY_PAGE_A), *kb = key_last(KEY_PAGE_B);
  if (ka && ka->confirm) { ((volatile key_rec_t *)ka)->confirm = 0; nvmc_wait(); }
  if (kb && kb->confirm) { ((volatile key_rec_t *)kb)->confirm = 0; nvmc_wait(); }
  NRF_NVMC->CONFIG = 0; nvmc_wait();
}
#else
static void key_confirm(void) {}
static void key_store(void) {}                             /* a test device keeps its keys in RAM */
#endif
/* A downlink's tag (ohauth.h): 1 if the POLL's frames (from *start on) are to be taken. Unkeyed: anything (it's
   paired, its first exchange is yet to come). Keyed: a valid tag under the key, or under the key an exchange just
   gave (that confirms it), with a counter past the last; without a tag only 'n', and the exchange while it takes
   one. */
static int down_auth(const uint8_t *p, int len, int *start)
{
  const int h = DML_POLL_HDR;
  if (len >= h + 1 + (int)OHAUTH_FRAME_LEN && p[h] == OHAUTH_FRAME_LEN && p[h + 1] == DML_AUTH) {
    const int fs = h + 1 + OHAUTH_FRAME_LEN;
    *start = fs;
    uint32_t ctr; memcpy(&ctr, p + h + 2, 4);
    uint8_t t[8];
    if (ctr > AU->last_ctr) {
      if (AU->keyed) {
        ohauth_poll_tag(AU->key, AU->nonce, ctr, my_slot, p + fs, (uint32_t)(len - fs), t);
        if (ohauth_eq8(t, p + h + 6)) { AU->last_ctr = ctr; AU->proven = 1; return 1; }
      }
      if (AU->pend_ok) {
        ohauth_poll_tag(AU->pend, AU->nonce, ctr, my_slot, p + fs, (uint32_t)(len - fs), t);
        if (ohauth_eq8(t, p + h + 6)) {                    /* the exchange's key works: it's ours now */
          memcpy(AU->key, AU->pend, 16); AU->keyed = 1; AU->pend_ok = 0; AU->last_ctr = ctr;
          AU->key_base = net_base; AU->proven = 1;         /* its dongle from now on */
          AU->commit_due = 1;
          return 1;
        }
      }
    }
    return !AU->keyed;
  }
  *start = h;
  if (!AU->keyed) return 1;
  /* Untagged: anything but what changes it for good (a radio update, the bootloader; the dongle's link.c
     au_prot_frame) and 'k'; a new key ('w') only while it takes one. No tag to check: cheap in the radio interrupt. */
  const int kx = auth_keyable();
  if (len <= h) return 0;                                  /* (none at all: it would still flip the downlink bit) */
  for (int i = h; i < len; ) {
    const uint8_t n = p[i];
    if (n == 0 || i + 1 + n > len) return 0;
    if (p[i + 1] == DML_AIR_UPD) {
      if (n < 2) return 0;
      const uint8_t op = p[i + 2];
      if (op == 'Y' || op == 'Z' || op == '[' || op == 'U' || op == 'k' || (op == 'w' && !kx)) return 0;
      if (op == 'q' && n >= 3 && (p[i + 3] & DML_TST_KEYS_OFF)) return 0;   /* its key off: only from its dongle */
    }
    i += 1 + n;
  }
  return 1;
}
static void auth_air(const uint8_t *f, uint8_t n)          /* the exchange's frames (air_update) */
{
  if (f[1] == 'n') AU->n_due = 1;
  else if (f[1] == 'k') { if (AU->keyed) AU->confirm_due = 1; }   /* (tagged: down_auth) its dongle saved the key */
#ifdef AU_NO_KX
  else if (f[1] == 'w') return;                            /* link keys off: none taken */
#endif
  else if (f[1] == 'w' && n == 18 && auth_keyable() && joined) {   /* the key, plainly: kept once a POLL tagged */
    memcpy(AU->pend, f + 2, 16); AU->pend_ok = 1;                    /* with it shows the dongle has it too */
  }
}
__attribute__((noipa)) static void auth_tick(void)
{
  /* not while joined: it takes ~5 ms on an nRF51, which missed the first POLL and lost the hops */
  if (!nonce_pool_ok && !joined) { rng_bytes(nonce_pool, 8); nonce_pool_ok = 1; }
  if (AU->commit_due) { AU->commit_due = 0; key_store(); AU->pair_joined = 0; AU->n_due = 1; }
  if (AU->confirm_due) { AU->confirm_due = 0; if (AU->keyed && !AU->confirmed) { key_confirm(); AU->confirmed = 1; } }
  if (AU->rejected && joined && now_us() - AU->rej_us > 1000000u) { AU->rej_us = now_us(); AU->n_due = 1; }
  if (AU->n_due && joined && link_up) {
    uint8_t r[OHAUTH_N_LEN + 8] = { DML_AIR_UPD, 'N' };
    memcpy(r + 2, AU->nonce, 8);
    r[10] = (uint8_t)((AU->keyed ? OHAUTH_F_KEYED : 0) | (auth_keyable() ? OHAUTH_F_KEYABLE : 0) |
                      (auth_keyable() ? OHAUTH_F_READY : 0) | (AU->rejected ? OHAUTH_F_REJECTED : 0));
    if (AU->keyed) ohauth_n_tag(AU->key, AU->nonce, r[10], r + 11);
    uplink_push(r, AU->keyed ? OHAUTH_N_LEN + 8 : OHAUTH_N_LEN);
    AU->n_due = 0; AU->rejected = 0;
  }
}

/* After losing its dongle it only takes that dongle back for a while (net_base stays its address): a device paired
   to two dongles would otherwise land on whichever answered first, and move on every dropout. */
#define LAST_DONGLE_US 5000000u
static void go_unjoined(void)
{
  if (joined) left_us = now_us();
  if (link_up) { uint8_t ev[1] = { 0x53 }; reply_push(ev, 1); }
  link_up = 0; joined = 0; on = 0; send_i = 0; uq_head = uq_tail; pq_head = pq_tail;
  AU->pend_ok = 0;                                         /* an exchange doesn't outlive its session */
#ifdef DML_IDX
  bq_n = 0;
#endif
#ifdef DML_IDX
  bat_open = 0;                                            /* the queue is gone, and the open batch with it */
#endif
#ifdef DML_MULTI
  jreq[0] = DML_JREQ_LEN; jreq[1] = DML_JREQ; jreq[10] = (uint8_t)((pair_mode ? DML_JF_PAIR : 0) | DML_JF_MINE);
  multi_join_pick();                                       /* the radio asks for the unjoined slots in turn */
#endif
  radio_stop();
  set_addr(DML_JOIN_BASE, DML_JOIN_PREFIX);
  cur_ch = DML_JOIN_CHANNEL;
  jreq[0] = DML_JREQ_LEN; jreq[1] = DML_JREQ; jreq[10] = (uint8_t)((pair_mode ? DML_JF_PAIR : 0) | DML_JF_MINE);
  answer_join = 0;
  arm_rx(0);
}
static void go_joined(uint32_t base, uint8_t slot, uint8_t check, uint8_t batch)
{
  radio_stop();
  joined = 1; my_slot = slot; net_base = base;
  dmc_reset(&codec); codec.check = check;
  lat_level = 0;                                           /* as ever until this dongle says otherwise (air 'Q') */
#ifdef DML_IDX
  dmp_reset(&lh2p); batching = batch; bat_open = 0;
#else
  (void)batch;
#endif
  uq_head = uq_tail; pq_head = pq_tail; tq_n = 0;
#ifdef DML_IDX
  bq_n = 0;
#endif
  on = 0; send_i = 0; next_seq = 0; last_dseq = 1; have_cycle = 0;
#ifndef DML_MULTI
  poll_gap_min = 0; late_armed = 0; late_lead = LATE_LEAD_US;
#endif
  sent_max = 7;                    /* nothing sent yet: the dongle acks 7 until it has our seq 0 */
  auth_session();                  /* a new nonce, said in 'N' */
  mask = 0xFFFF; cur_ch = dml_hop_ch[0]; period_us = 2000; max_resp = DML_MAXLEN;
  last_poll_us = now_us();
  set_addr(base, (uint8_t)(DML_SLOT_PREFIX + slot));
#ifdef DML_IDX
  if (!link_up) { link_up = 1; uint8_t ev[1] = { 0x52 }; reply_push(ev, 1); }
#else
  if (!link_up) { link_up = 1; uint8_t ev[6] = { 0x52, slot, 0, 0, 0, 0 }; reply_push(ev, 6); }
#endif
}

static uint8_t build_new(void)                             /* fill a free buffer from the uplink queue */
{
#ifdef DML_IDX
  /* What came since the last answer goes in this one, unless a closed batch is still waiting: then that one goes
     and the open batch keeps filling, up to a whole answer. Closing it every time sent one batch an answer (a
     batch can't be split), so after a burst the queue stayed a batch behind for good and the next burst
     overflowed it, with half-empty answers going out. */
  if (batching && !uq_used()) batch_close();
#endif
#ifdef DML_MULTI
  D->dg_builds++;
#endif
  uint8_t b = 0;
  while ((on > 0 && ob[0] == b) || (on > 1 && ob[1] == b)) b++;
  uint8_t *p = pb[b] + 1;
  int len = DML_RESP_HDR;
  while (pq_used()) {                                      /* replies first */
    uint8_t n = pq[pq_head];
    if (len + 1 + n > max_resp) break;
    p[len++] = n;
    for (int i = 0; i < n; i++) p[len++] = pq[(pq_head + 1 + i) & (PQ_BYTES - 1)];
    pq_head = (pq_head + 1 + n) & (PQ_BYTES - 1);
  }
  while (uq_used()) {
    uint8_t n = uq[uq_head];
    /* A batch closed for a bigger answer than the dongle now asks for (another device joined): sent alone,
       over the limit. The radio takes up to DML_MAXLEN; the limit only times the slots, so this delays the
       rest of one cycle a little. A rejoin instead dropped the device for a second. */
    const int fits = len + 1 + n <= max_resp || (len == DML_RESP_HDR && len + 1 + n <= DML_MAXLEN);
    if (!fits) break;
    p[len++] = n;
    for (int i = 0; i < n; i++) p[len++] = uq[(uq_head + 1 + i) & (UQ_BYTES - 1)];
    uq_head = (uq_head + 1 + n) & (UQ_BYTES - 1);
#ifdef DML_IDX
    if (batching && bq_n) { bq_head = (uint8_t)((bq_head + 1) % BQ_N); bq_n--; }
#endif
  }
  pb[b][0] = (uint8_t)len;
#ifndef DML_MULTI
  if (b < 3) { pb_imu_t[b] = imu_last; pb_built_t[b] = now_us(); }
#endif
  p[0] = DML_RESP; p[1] = my_slot; p[2] = (uint8_t)((next_seq & DML_F_SEQ_MASK) | (uq_used() ? DML_F_MORE : 0));
  next_seq = (next_seq + 1) & DML_F_SEQ_MASK;
  ob[on++] = b;
  return b;
}
#ifndef DML_MULTI
/* Topping up: frames that come while the radio listens go into the armed answer if it has never been on the air,
   up to the poll, without restarting the radio (late answers' restart cost polls). Safe without stopping it: the
   radio reads the length when its TX starts, ~130 us or more after the poll's ADDRESS, and this checks ADDRESS
   just before writing it. A buffer once on the air isn't touched (the dongle may hold it: a resend must match).
   With batches, the open batch is closed into it once, TOPUP_LEAD_US before the poll is due (closing one for every
   frame split them up). */
#define TOPUP_LEAD_US 250u
static uint8_t fresh_b = 0xFF;                             /* armed buffer never on the air yet */
static uint8_t topup_off;
static void top_up(void)
{
  const uint8_t b = fresh_b;
  if (topup_off || !(tst_flags & DML_TST_TOPUP) || b != armed || rstate != R_RX || heard || isr_heard || ans_ptr != (uint32_t)pb[b]) return;
  uint8_t *p = pb[b] + 1;
  int len = pb[b][0];
#ifdef DML_IDX
  if (batching) {
    if (!bat_open || uq_used() || !have_cycle || poll_gap_min <= TOPUP_LEAD_US) return;
    if ((int32_t)(now_us() - (t_last_poll + poll_gap_min - TOPUP_LEAD_US)) < 0) return;
    if (len + 1 + 2 + (bt.w.pos + 7) / 8 + 1 > max_resp) { fresh_b = 0xFF; return; }   /* no room: once a cycle */
    batch_close();
    fresh_b = 0xFF;                                        /* (then appended below, once) */
  }
#endif
  if (!uq_used()) return;
  const int len0 = len;
  uint16_t head = uq_head;
  int frames = 0;
  while ((uint16_t)((uq_tail - head) & (UQ_BYTES - 1))) {
    const uint8_t n = uq[head];
    if (len + 1 + n > max_resp) break;
    p[len++] = n;
    for (int i = 0; i < n; i++) p[len++] = uq[(head + 1 + i) & (UQ_BYTES - 1)];
    head = (uint16_t)((head + 1 + n) & (UQ_BYTES - 1));
    frames++;
  }
  if (len == len0) return;
  addr_check();
  if (isr_heard || NRF_RADIO->EVENTS_ADDRESS) return;      /* the poll came: leave it as it was */
  p[2] = (uint8_t)((p[2] & ~DML_F_MORE) | ((uint16_t)((uq_tail - head) & (UQ_BYTES - 1)) ? DML_F_MORE : 0));
  pb[b][0] = (uint8_t)len;
  uq_head = head;
#ifdef DML_IDX
  if (batching) while (frames-- && bq_n) { bq_head = (uint8_t)((bq_head + 1) % BQ_N); bq_n--; }
#endif
  (void)frames;
  pb_imu_t[b] = imu_last;
  lt.topups++;
}
#endif
static void arm_prepare(void)                              /* pick what the next auto-TX sends */
{
  uint8_t b;
  if (send_i < on) b = ob[send_i];
  else if (on < 2) {
    b = build_new(); send_i = (uint8_t)(on - 1);
#ifndef DML_MULTI
    fresh_b = b;
#endif
  }
  else { send_i = 0; b = ob[0]; }
  uint8_t *p = pb[b] + 1;
  p[2] = (uint8_t)((p[2] & (DML_F_SEQ_MASK | DML_F_MORE)) | (last_dseq ? DML_F_DSEQ : 0));
  p[3] = poll_rssi; p[4] = poll_missed; p[5] = poll_crc_err;
  armed = b;
}
static void arm_next(void)                                 /* ... then listen */
{
#ifndef DML_MULTI
  late_armed = 0;
#endif
  arm_prepare(); arm_rx(1);
}
/* After an exchange: a new answer is built late (see LATE_LEAD_US); a resend has nothing newer to take. */
static void arm_after_exchange(void)
{
#ifndef DML_MULTI
  if (late_lead > LATE_LEAD_US) late_lead--;
  if (!late_off && send_i >= on && on < 2 && have_cycle && poll_gap_min > late_lead + 200u) {
    late_at = t_last_poll + poll_gap_min - late_lead;
    if ((int32_t)(now_us() - late_at) < 0) { late_armed = 1; arm_rx(0); return; }
  }
#endif
  arm_next();
}
static void exchange_done(void)                            /* our RESP pb[armed] just went out */
{
#ifndef DML_MULTI
  if (armed < 3 && pb_imu_t[armed]) {
    const uint32_t t = now_us(), a = t - pb_imu_t[armed];
    hist(h_age, a); hist(h_wait, t - pb_built_t[armed]); age_sum += a; age_n++;
  }
#endif
  if (poll_ok) {                                           /* drop everything the poll acknowledged */
    while (on && ((poll_ack - (pb[ob[0]][3] & DML_F_SEQ_MASK)) & 7) < 4) {
      ob[0] = ob[1]; ob[1] = ob[2]; on--;
    }
    /* the dongle kept the one after the lost one (DML_F_SACK), and maybe the one after that (DML_F_SACK2): only
       the lost one goes again. Without the second, an answer sent while the lost one's resend was lost too came
       as a dup and went a third time. */
    for (int j = 1; j < on; ) {
      const uint8_t q = (uint8_t)((pb[ob[j]][3] - poll_ack) & DML_F_SEQ_MASK);
      if (((poll_sack & 1) && q == 2) || ((poll_sack & 2) && q == 3)) { for (int k = j; k + 1 < on; k++) ob[k] = ob[k + 1]; on--; }
      else j++;
    }
  }
  int pos = -1;
  for (int i = 0; i < on; i++) if (ob[i] == armed) pos = i;
  if (poll_ok && on && ob[0] != armed) send_i = 0;         /* an older one is still unacked: lost, go back */
  else send_i = (uint8_t)(pos + 1);
  sent_max = pb[armed][3] & DML_F_SEQ_MASK;                /* what this exchange actually sent */
}

/* Recovery updater over the radio link (works without the main MCU): a downlink frame starting
 * with DML_AIR_UPD is handled here and never reaches the main MCU. Same staging bank, signature and
 * install marker as the SPI updater, so any radio image (ours or Valve's) can be put back.
 *   F0 'X'          -> F0 'X' ver[4] open off[4]
 *   F0 'Y'          -> F0 'Y' 0          open staging (link stays up)
 *   F0 'Z' off[4] d -> F0 'Z' st off[4]  write d at off (must equal the next offset; resends are acked)
 *   F0 '[' sig[16]  -> F0 '[' st         check + commit (installs at the next reset); a resend of the '[' that
 *                                        committed (its answer lost on the way back) is answered 0 again
 *   F0 'R'          -> F0 'R' 0          reset ~300 ms later */
static uint32_t air_reset_at;
__attribute__((noipa)) static void air_reply(const uint8_t *b, uint8_t n) { uplink_push(b, n); }   /* noipa: auth_pentest.py watches it */

__attribute__((noipa)) static void air_update(const uint8_t *f, uint8_t n)   /* noipa: auth_pentest.py calls it */
{
  uint8_t r[12] = { DML_AIR_UPD, n > 1 ? f[1] : 0 };
  if (n < 2) return;
  switch (f[1]) {
  case 'n': case 'w': case 'k': auth_air(f, n); return;    /* link keys ('k': only carries a tag) */
  case 'X': {
    uint8_t x[60] = { DML_AIR_UPD, 'X' }; uint32_t v = DML_VERSION;
    memcpy(x + 2, &v, 4); x[6] = stg_open; memcpy(x + 7, &stg_off, 4);
    memcpy(x + 11, &lpc_frames, 4); memcpy(x + 15, &lpc_bad, 4);
    x[19] = (uint8_t)(safe_mode | link_safe_request << 1 | link_sleep << 2 | lead0 << 3);
    x[20] = dbg_nrx; x[21] = dbg_ntx; memcpy(x + 22, dbg_rx, 12);
    x[34] = (uint8_t)rq_used(); x[35] = (uint8_t)boot_rec.quick_boots;
#ifdef DML_DIAG
    memcpy(x + 36, &dg.boots, 8); x[44] = dg.cst; x[45] = dg.rr; x[46] = dg.scrub; memcpy(x + 47, &dg.zbad, 12);
    air_reply(x, 59); return;
#else
    for (int i = 0; i < OPS_N; i++) memcpy(x + 36 + 4 * i, ops_log[(ops_head + i) % OPS_N], 4);   /* oldest first */
    air_reply(x, 36 + 4 * OPS_N); return;
#endif
  }
  case 'q': {                                              /* testing switches: [DML_TST_* / 0xFF: just ask] -> them, which it takes */
    if (n > 2 && f[2] != 0xFF) {
      tst_flags = f[2] & tst_mask();
      dcdc_apply();
      radio_pcnf0();                                       /* (read when the radio next starts) */
      if ((tst_flags & DML_TST_KEYS_OFF) && AU->keyed) { AU->keyed = 0; au_held = 1; AU->n_due = 1; }   /* RAM only */
      else if (!(tst_flags & DML_TST_KEYS_OFF) && au_held) { AU->keyed = 1; AU->proven = 1; au_held = 0; AU->n_due = 1; }
    }
    uint8_t x[8] = { DML_AIR_UPD, 'q', tst_flags, tst_mask() };
#if defined(DML_IDX) && !defined(DML_FAKE)
    memcpy(x + 4, &board_hwid, 4);                         /* [4] the device's hardware id, 0: not known (yet) */
#endif
    air_reply(x, 8); return;
  }
  case 'Q': {                                              /* low latency: [0 off / 1 on / other: just ask] -> state */
    if (n > 2 && f[2] <= 1) lat_level = f[2];
    uint8_t x[3] = { DML_AIR_UPD, 'Q', lat_level };
    air_reply(x, 3); return;
  }
  case 'L': {                                              /* test load: [kB/s], 0 off */
    load_kbps = n > 2 ? f[2] : 0; load_budget = 0;
    uint8_t x[3] = { DML_AIR_UPD, 'L', load_kbps };
    air_reply(x, 3); return;
  }
#ifdef DML_IDX
  case 'G': {                                              /* synthetic LH2 load: [bases 0-4][density] */
    gen_start(n > 2 ? f[2] : 0, n > 3 ? f[3] : 2);
    uint8_t x[4] = { DML_AIR_UPD, 'G', gen_bases, gen_density };
    air_reply(x, 4); return;
  }
#endif
#ifndef DML_MULTI
  case 'I': {                                              /* gap[8] age[8] wait[8] runs[4] mean age us, u16 each */
    uint8_t x[60] = { DML_AIR_UPD, 'I' };
    memcpy(x + 2, h_gap, 16); memcpy(x + 18, h_age, 16); memcpy(x + 34, h_wait, 16); memcpy(x + 50, h_run, 8);
    const uint32_t m = age_n ? age_sum / age_n : 0;
    x[58] = (uint8_t)m; x[59] = (uint8_t)((m > 0xFFFF ? 0xFFFF : m) >> 8); if (m > 0xFFFF) x[58] = 0xFF;
    memset(h_gap, 0, 16); memset(h_age, 0, 16); memset(h_wait, 0, 16); memset(h_run, 0, 8); age_sum = age_n = 0;
    air_reply(x, 60); return;
  }
#endif
#ifndef DML_MULTI
  case 'A': {                                              /* late answers: [1 on / 0 off / other: just ask] -> on, lead us */
    if (n > 2 && f[2] <= 1) late_off = (uint8_t)!f[2];
    if (n > 2 && (f[2] == 2 || f[2] == 3)) topup_off = (uint8_t)(f[2] == 3);   /* topping up on (2) / off (3) */
    uint8_t x[6] = { DML_AIR_UPD, 'A', (uint8_t)!late_off };
    memcpy(x + 3, &late_lead, 2); x[5] = topup_off;
    air_reply(x, 6); return;
  }
#endif
  case 'W': {                                              /* power: [tx dBm, 0x7F keep][rx sleep 0/1][wake lead /10 us][cpu sleep 0-3]
                                                              [dcdc 0/1] */
    if (n > 2 && (uint8_t)f[2] != 0x7F) {
      const int8_t d = (int8_t)f[2];
      if (d == 4 || d == 3 || d == 0 || d == -4 || d == -8 || d == -12 || d == -16 || d == -20) {
        tx_dbm = d; NRF_RADIO->TXPOWER = (uint32_t)(int32_t)tx_dbm & 0xFFu;   /* (taken at the next TX ramp-up) */
      }
    }
    if (n > 3 && f[3] <= 1) rx_sleep = f[3];
    if (n > 4 && f[4] >= 5) rx_wake_us = (uint16_t)(f[4] * 10u);
    if (n > 5 && f[5] <= 3) { cpu_sleep = f[5]; if (cpu_sleep == 2) NRF_POWER->TASKS_CONSTLAT = 1; else NRF_POWER->TASKS_LOWPWR = 1; }
    if (n > 6 && f[6] <= 1 && (tst_mask() & DML_TST_DCDC)) {   /* [6] DC/DC, as the testing switch (the dongle's wins at a rejoin) */
      tst_flags = (uint8_t)(f[6] ? tst_flags | DML_TST_DCDC : tst_flags & ~DML_TST_DCDC);
      dcdc_apply();
    }
    uint8_t x[13] = { DML_AIR_UPD, 'W', (uint8_t)tx_dbm, rx_sleep };
#ifndef DML_MULTI
    memcpy(x + 4, &rx_sleeps, 4);                         /* [4] sleeps u32, [8] ms asleep u24, [11] cpu_sleep */
    { const uint32_t ms = rx_sleep_us / 1000u; memcpy(x + 8, &ms, 3); }
#endif
    x[11] = cpu_sleep;
#ifdef DML_IDX
    x[12] = (uint8_t)(NRF_POWER->DCDCEN & 1);
#endif
    air_reply(x, 13); return;
  }
  case 'T': {                                              /* link timing (lt) */
    uint8_t x[2 + sizeof lt] = { DML_AIR_UPD, 'T' };
    memcpy(x + 2, &lt, sizeof lt);
    air_reply(x, (uint8_t)(2 + sizeof lt)); return;
  }
#ifdef DML_DIAG
  case 'D': {                                              /* trace dump, 5 entries per request */
    uint8_t x[60] = { DML_AIR_UPD, 'D' }; uint8_t i0 = n > 2 ? f[2] : 0;
    x[2] = i0; x[3] = (uint8_t)(tr.magic == 0x54524332u ? tr.n : 0);
    for (int k = 0; k < 5 && i0 + k < TR_N; k++) memcpy(x + 4 + 10 * k, tr.e[i0 + k], 10);
    air_reply(x, 54); return;
  }
#endif
#ifdef DML_FAKE
  case 'K': {                                              /* injected loss: [%][mean burst][share losing the answer, %] */
    fk_set_loss(n > 2 ? f[2] : 0, n > 3 ? f[3] : 1, n > 4 ? f[4] : 100);
    uint8_t x[5] = { DML_AIR_UPD, 'K', fk_loss, fk_burst, fk_answer_pct };
    air_reply(x, 5); return;
  }
  case 'U': fk_after = 1; r[2] = 0; air_reply(r, 3); return;   /* UF2 bootloader */
  case 'Y': r[2] = 1; air_reply(r, 3); return;             /* a test device: its flash holds its own image there */
#else
  case 'Y':
    /* A new session cancels whatever was committed before: nothing written now can land in an image already checked. */
    if (!page_blank(STAGE_BASE)) flash_erase_page(STAGE_BASE);
    stg_open = 1; stg_air = 1; stg_off = 0; stg_air_done = 0; r[2] = 0; air_reply(r, 3); return;
#endif
  case 'Z': {
    uint32_t off; if (n < 6) return;
    memcpy(&off, f + 2, 4);
    if (!stg_open || !stg_air) r[2] = 2;
    else if (((n - 6) & 3) || n - 6 > 48) r[2] = 1;                  /* (stage_write would still move stg_off on) */
    else if (off + (n - 6) == stg_off) r[2] = 0;                     /* resend of the last block */
    else if (off != stg_off) r[2] = 3;
    /* The install marker is only ever written by '[' after its checks: data can't set it (every image has it blank). */
    else if (off <= HDR_MARK && HDR_MARK + 4 <= off + (n - 6) && (f[6 + HDR_MARK - off] & f[7 + HDR_MARK - off] &
                                                                  f[8 + HDR_MARK - off] & f[9 + HDR_MARK - off]) != 0xFF) r[2] = 4;
    else r[2] = stage_write(f + 6, n - 6) ? 0 : 1;
    memcpy(r + 3, &stg_off, 4); air_reply(r, 7); return;
  }
  case '[':
    if (n != 18) r[2] = 1;
    else if (stg_air && stage_commit(f + 2, MARK_INSTALL)) { memcpy(stg_air_sig, f + 2, 16); stg_air_done = 1; r[2] = 0; }
    else r[2] = (!stg_air && stg_air_done && memcmp(f + 2, stg_air_sig, 16) == 0 &&   /* the resend of one that */
                 *(volatile uint32_t *)(STAGE_BASE + HDR_MARK) == MARK_INSTALL) ? 0 : 1;   /* committed: still is */
    stg_air = 0; air_reply(r, 3); return;
#ifndef DML_IDX
  case 's': { const uint8_t z = 'z'; reply_push(&z, 1); return; }   /* standby: ask the main MCU, stock ignores it */
#endif
  case 'R': r[2] = 0; air_reply(r, 3); air_reset_at = now_us() + 300000u; if (!air_reset_at) air_reset_at = 1; return;
  }
}

__attribute__((noipa)) static void handle_poll(const uint8_t *p, int len)   /* noinline: radio_emu calls it */
{
  uint8_t cyc = p[3];
#ifndef DML_MULTI
  const uint8_t cycles = (uint8_t)(cyc - last_cycle);
  if (have_cycle && cycles >= 1 && cycles <= 8) {          /* the gap per cycle since the previous poll */
    /* Across missed polls too: a cycle that got shorter while the receiver slept has its first poll missed, and
       only ever measuring two polls in a row kept the old wake time, so every other poll was missed for good. */
    const uint32_t gap = (t_addr - t_last_poll) / cycles;
    if (!poll_gap_min || gap < poll_gap_min) poll_gap_min = gap;
    else poll_gap_min += 2;                                /* ~0.4 ms/s back up after a cycle got longer */
  }
#endif
  if (have_cycle) {
    const uint8_t miss = (uint8_t)(cyc - last_cycle - 1);
    poll_missed += miss;
#ifndef DML_MULTI
    if (miss) h_run[miss == 1 ? 0 : miss == 2 ? 1 : miss <= 5 ? 2 : 3]++;
#endif
  }
  last_cycle = cyc; have_cycle = 1;
  poll_rssi = (uint8_t)NRF_RADIO->RSSISAMPLE;
  poll_ack = p[2] & DML_F_SEQ_MASK;
  poll_sack = (uint8_t)(((p[2] & DML_F_SACK) ? 1 : 0) | ((p[2] & (DML_F_SACK | DML_F_SACK2)) == (DML_F_SACK | DML_F_SACK2) ? 2 : 0));
  /* The ack names the last RESP the dongle accepted, so it can only name a seq that has already
     gone out. An ack ahead of that had its bits corrupted while the CRC still passed; believing
     it drops buffers the dongle is still waiting for, and the exchange that would have delivered
     them is never sent again. Issue #130: the uplink then stalls until the device rejoins. */
  if ((uint8_t)((sent_max - poll_ack) & 7) > 3) poll_ok = 0;
  mask = (uint16_t)(p[4] | p[5] << 8);
  if (p[6]) period_us = p[6] * 50u;
  max_resp = p[7] >= DML_RESP_HDR + 2 && p[7] <= DML_MAXLEN ? p[7] : DML_MAXLEN;
  last_poll_us = now_us();
  t_last_poll = t_addr;
  int start = DML_POLL_HDR;
  if ((p[2] & DML_F_DOWN) && ((p[2] & DML_F_DSEQ) ? 1 : 0) != last_dseq && !down_auth(p, len, &start)) {
    AU->rejected = 1;                                      /* not taken (nor acked): the dongle can't send as it is */
  } else if ((p[2] & DML_F_DOWN) && ((p[2] & DML_F_DSEQ) ? 1 : 0) != last_dseq) {
    last_dseq = (p[2] & DML_F_DSEQ) ? 1 : 0;              /* new downlink frames: hand them to the LPC */
    for (int i = start; i + 1 <= len; ) {
      uint8_t n = p[i];
      if (n == 0 || i + 1 + n > len) break;
      if (p[i + 1] == DML_AIR_UPD) air_update(p + i + 1, n);
      else if (p[i + 1] == DML_TAGGED_GET && n == 3) {    /* ask the main MCU as ever, remember the tag */
        if (tq_n == TQ) { tq_head = (uint8_t)((tq_head + 1) % TQ); tq_n--; }
        uint8_t k = (uint8_t)((tq_head + tq_n) % TQ);
        tq_tag[k] = p[i + 2]; tq_t[k] = now_us(); tq_n++;
#if defined(DML_IDX) && !defined(DML_FAKE)
        tq_rid[k] = p[i + 3]; tq_own[k] = 0;
#endif
        uint8_t get[2] = { 'P', p[i + 3] };
        reply_push(get, 2);
      }
      else reply_push(p + i + 1, n);
      i += 1 + n;
    }
  }

#ifndef DML_MULTI
  cur_ch = dml_channel((uint8_t)(cyc + 1), mask);          /* where the next cycle will be */
#endif                                                     /* (several slots: others may still be polled this cycle) */
}

#ifdef DML_MULTI
static void multi_poll(void);
#endif
static void radio_poll(void)
{
  if (!link_enabled) return;
#ifdef DML_MULTI
  if (multi_hop) { multi_poll(); return; }
#endif
  addr_check();
  if (isr_heard && rstate == R_RX) {
    isr_heard = 0;
    t_addr = isr_t;
    heard = 1;
    got_addr = ans_ptr != 0;
#ifndef DML_MULTI
    fresh_b = 0xFF;
#endif
  }
  if (!NRF_RADIO->EVENTS_DISABLED) {
#ifndef DML_MULTI
    if (joined && !late_armed) top_up();
#endif
    uint32_t t = now_us();
#ifdef DML_MULTI
    for (int k = 0; k < ninst; k++)
      if (inst[k].m_joined && t - inst[k].m_last_poll_us > 1000000) { D = &inst[k]; go_unjoined(); return; }
    if (multi_hop) for (int k = 0; k < ninst; k++) if (inst[k].m_joined) { D = &inst[k]; break; }   /* hop on any joined slot's view */
#endif
    if (joined && t - last_poll_us > 1000000) go_unjoined();          /* dongle gone */
#ifndef DML_MULTI
    else if (joined && late_armed && rstate == R_RX && !heard && (int32_t)(t - late_at) >= 0) {
      radio_stop();                                        /* the poll is close: build the answer now */
      if (rx_sleep && (int32_t)(rx_wake_at - now_us()) > 10) rx_defer_at = rx_wake_at;   /* (still asleep: stays so) */
      arm_next(); rx_defer_at = 0;
    }
#endif
    else if (joined && have_cycle && rstate == R_RX && !heard) {
      /* missed polls: keep hopping on our own clock. The poll for cycle last+j is due at
         t_last_poll + j*P; be on its channel from half a period before until half after. */
      uint32_t j = (t - t_last_poll + period_us / 2) / period_us;
      if (j >= 1) {
        uint8_t ch = dml_channel((uint8_t)(last_cycle + j), mask);
        if (ch != cur_ch) { radio_stop(); cur_ch = ch; arm_next(); }   /* (a late answer is armed now too) */
      }
    }
    return;
  }
  NRF_RADIO->EVENTS_DISABLED = 0;
  if (rstate == R_RX) {
    const uint8_t *p = pkt_rx + 1;
    int len = pkt_rx[0];
    int crc = NRF_RADIO->CRCSTATUS;
#ifdef DML_MULTI
    if (multi_hop && isr_inst < ninst) D = &inst[isr_inst];
#endif
    if (joined) {
      /* TXEN already fired through the shortcut: stop it from firing again after the TX */
      NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk;
#ifdef DML_FAKE
      if (fk_drop) {                                       /* injected: the answer never went out, or the poll wasn't heard */
        const int answer_lost = fk_drop == 1; fk_drop = 0;
        if (answer_lost && heard) {                        /* taken as sent: go-back-N resends it, as for a real loss */
          poll_ok = crc && len >= DML_POLL_HDR && p[0] == DML_POLL && p[1] == my_slot;
          if (poll_ok) { handle_poll(p, len); exchange_done(); }
        }
        arm_next(); return;
      }
#endif
      if (!got_addr) {                                     /* never answer with the wrong buffer */
#ifndef DML_MULTI
        if (late_armed && late_lead < LATE_LEAD_MAX) late_lead += 100u;   /* the poll came before the answer */
#endif
        lt.no_answer++; radio_stop(); arm_next(); return;
      }
      poll_ok = crc && len >= DML_POLL_HDR && p[0] == DML_POLL && p[1] == my_slot;
      if (!crc) poll_crc_err++;
      if (poll_ok) handle_poll(p, len);
      rstate = R_TX;
      return;
    }
    /* unjoined: JOIN beacons */
    if (answer_join) {
      NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk;
      rstate = R_TX;                                       /* our JREQ is going out */
    }
    if (crc && len >= DML_JOIN_LEN && p[0] == DML_JOIN) {
      uint32_t base; memcpy(&base, p + 1, 4);
#ifdef DML_MULTI
      for (int k = 0; k < ninst; k++) if (!inst[k].m_joined && memcmp(p + 6, inst[k].m_jreq + 2, 8) == 0) { D = &inst[k]; break; }
#endif
      if (pair_mode && memcmp(p + 6, jreq + 2, 8) == 0 && p[14] == DML_SPARE && (p[5] & DML_JF_PAIR)) {
        /* Paired as a spare: no slot free. The main MCU leaves pairing only on a link-up (0x52), as when it joins,
           and ignores a power-off until then: told it's linked, then turned off a moment later (spare_off). */
        pair_end();
#ifdef DML_IDX
        uint8_t ev[1] = { 0x52 };
#else
        uint8_t ev[6] = { 0x52, 0, 0, 0, 0, 0 };
#endif
        reply_push(ev, sizeof ev);
        spare_off_us = now_us() | 1u;
      }
      const int other = net_base && base != net_base && !pair_mode && now_us() - left_us < LAST_DONGLE_US;
      /* With a key it joins only its own dongle (and stays only once that dongle proves it has the key: auth_tick),
         unless it's pairing; without one, any dongle that has it paired. */
      if (memcmp(p + 6, jreq + 2, 8) == 0 && p[14] < DML_SLOTS && (!pair_mode || (p[5] & DML_JF_PAIR)) && !other && join_mine(base)) {
        if (pair_mode) { AU->pair_joined = 1; AU->pair_join_us = now_us(); }   /* just paired: an exchange is taken */
        pair_end();                                         /* paired (or back on its dongle) */
        if (rstate == R_TX) { while (!NRF_RADIO->EVENTS_DISABLED) {} NRF_RADIO->EVENTS_DISABLED = 0; }
        go_joined(base, p[14], (p[5] & DML_JF_CHECK) ? 1 : 0,
                  (p[5] & DML_JF_BATCH) ? ((p[5] & DML_JF_BATCH32) ? 2 : 1) : 0);   /* an old dongle sets neither */
        mask = (uint16_t)(p[15] | p[16] << 8);                 /* follow the hops from the start */
        if (p[18]) period_us = p[18] * 50u;
        last_cycle = p[17]; have_cycle = 1;
        t_last_poll = t_addr - (uint32_t)(p[19] | p[20] << 8);
        cur_ch = dml_channel((uint8_t)(last_cycle + (now_us() - t_last_poll + period_us / 2) / period_us), mask);
        arm_next();
#ifdef DML_MULTI
        multi_after_join();
#endif
        return;
      }
      rng = rng * 1664525u + 1013904223u;
      answer_join = (rng >> 24) & 1;                       /* answer half the beacons: two new trackers
                                                              won't collide forever */
    }
#ifdef DML_MULTI
    if (rstate == R_RX) multi_join_pick();                 /* the next beacon asks for the next unjoined slot */
#endif
    if (rstate == R_RX) arm_rx(answer_join);
    return;
  }
  /* R_TX finished */
  if (joined) {
    exchange_done();
#ifndef DML_MULTI
    /* No later than the cycle the dongle announces (period/50 rounds down: early, never late): cycles that vary
       from one to the next average out in poll_gap_min and could leave it long. */
    const uint32_t gap = poll_gap_min < period_us ? poll_gap_min : period_us;
    if (rx_sleep && have_cycle && gap > RX_WAKE_US + 100u && (int32_t)(t_last_poll + gap - RX_WAKE_US - now_us()) > 60) {
      rx_defer_at = rx_wake_at = t_last_poll + gap - RX_WAKE_US;   /* the receiver stays off until then */
      rx_sleeps++; rx_sleep_us += rx_defer_at - now_us();
    }
#endif
    arm_after_exchange();
#ifndef DML_MULTI
    rx_defer_at = 0;
#endif
    const uint32_t deaf = now_us() - t_addr;
    lt.ok_n++; lt.deaf_sum += deaf;
    if (deaf > lt.deaf_max) lt.deaf_max = (uint16_t)(deaf > 0xFFFF ? 0xFFFF : deaf);
    if (deaf + 150u > period_us) lt.arm_late++;
  }
  else arm_rx(answer_join);
}

#ifdef DML_FAKE
/* A Pro Micro (nRF52840) as a test device for link load tests: this radio firmware with no main MCU behind
   it. It pairs like a device (pairing mode for 35 s on USB command 0x06, tools/testdev.py pair), sends the synthetic
   LH2 load from the start (4 bases, density 4: a Tundra Tracker's stream), and shows on its LED: blinking while
   connected, on while pairing. USB (fake/usb.c): info, DFU, settings, loss injection. */
#define FAKE_LED 15                                        /* P0.15, active high */
#ifdef DML_MULTI
/* A slot joined: if another still isn't, back to the join channel for it (the joined ones keep their state and
   wait; all of them join within the 1 s a device waits for polls); otherwise listen on every slot's address. */
/* Turnaround in the radio interrupt: one radio answers for several slots, and the dongle can poll two of them
   back to back, the second ~150 us after the first answer ends (a device of its own has a whole cycle). The
   interrupt only points ADDRESS at the polled slot's prepared answer, keeps the poll, and listens again at once;
   the link work for it (the poll's acks and downlink, exchange_done, the next answer) runs in the main loop as on
   a device, with a cycle to do it in. */
enum { MEV_ANSWERED = 1, MEV_UNANSWERED, MEV_SENT };
typedef struct { uint8_t kind, k, crc, drop; uint32_t t; uint8_t pkt[2 + DML_MAXLEN]; } mev_t;
#define MEV_N 8
static mev_t mev[MEV_N];
static volatile uint8_t mev_head, mev_tail;
static uint8_t tx_inst;
static mev_t *mev_push(uint8_t kind, uint8_t k)
{
  const uint8_t nt = (uint8_t)((mev_tail + 1) % MEV_N);
  if (nt == mev_head) { mev_lost++; return 0; }
  mev_t *e = &mev[mev_tail]; e->kind = kind; e->k = k;
  return e;
}
void RADIO_IRQHandler(void)
{
  /* Ramp-up time changed only once a ramp-up is over (changing it during one broke the transmit): while an answer
     goes out the next ramp-up (back to receive) is the fast one; while receiving, the normal one, so an answer
     turns around as a device's. */
  if (NRF_RADIO->EVENTS_READY) {
    NRF_RADIO->EVENTS_READY = 0;
    if (rstate == R_TX) NRF_RADIO->MODECNF0 = (NRF_RADIO->MODECNF0 & ~RADIO_MODECNF0_RU_Msk) | (RADIO_MODECNF0_RU_Fast << RADIO_MODECNF0_RU_Pos);
    else NRF_RADIO->MODECNF0 &= ~RADIO_MODECNF0_RU_Msk;
  }
  if (NRF_RADIO->EVENTS_ADDRESS) addr_check_now();
  if (!NRF_RADIO->EVENTS_DISABLED) return;
  NRF_RADIO->EVENTS_DISABLED = 0;
  if (!rx_live) return;                                      /* radio_stop's */
  if (rstate == R_RX) {
    const uint8_t k = isr_inst;
    const int answered = ans_ptr != 0 && isr_heard;          /* the auto-TX is going out now */
    mev_t *e = isr_heard && k < ninst ? mev_push(answered ? MEV_ANSWERED : MEV_UNANSWERED, k) : 0;
    if (e) {
      e->crc = (uint8_t)NRF_RADIO->CRCSTATUS; e->t = isr_t; e->drop = fk_drop;
      const int n = pkt_rx[0] <= DML_MAXLEN ? pkt_rx[0] : DML_MAXLEN;
      memcpy(e->pkt, pkt_rx, (size_t)n + 1);
      mev_tail = (uint8_t)((mev_tail + 1) % MEV_N);
    }
    fk_drop = 0;
    if (answered) {
      /* The answer's turnaround already started at the device's normal ramp-up (a real device's timing). Back to
         receive the moment it ends, by the hardware and with the 40 us ramp-up: the next poll can be for another of
         our slots ~150 us later, and the normal 140 us plus our interrupt missed it. */
      NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk | RADIO_SHORTS_DISABLED_RXEN_Msk;
      tx_inst = k; rstate = R_TX;
      return;
    }
  } else {                                                   /* an answer went out; receive is ramping up already */
    mev_t *e = mev_push(MEV_SENT, tx_inst);
    if (e) mev_tail = (uint8_t)((mev_tail + 1) % MEV_N);
    int auto_tx = 1;
    if (joined && (fk_drop = fk_decide()) != 0) auto_tx = 0;
    NRF_RADIO->PACKETPTR = (uint32_t)pkt_rx;                 /* before START, 40 us from now */
    NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk |
                        RADIO_SHORTS_ADDRESS_RSSISTART_Msk | (auto_tx ? RADIO_SHORTS_DISABLED_TXEN_Msk : 0);
    NRF_RADIO->EVENTS_ADDRESS = 0;
    got_addr = 0; heard = 0; isr_heard = 0;
    ans_ptr = auto_tx ? (joined ? (uint32_t)pb[armed] : (uint32_t)jreq) : 0;
    rstate = R_RX;
    return;
  }
  arm_rx(1);                                                 /* every slot's next poll */
}
static void multi_poll(void)
{
  while (mev_head != mev_tail) {
    mev_t *e = &mev[mev_head];
    D = &inst[e->k];
    if (e->kind == MEV_SENT) { exchange_done(); arm_prepare(); }
    else if (e->kind == MEV_ANSWERED || e->drop == 1) {      /* the poll was heard (an injected answer loss too) */
      const uint8_t *p = e->pkt + 1; const int len = e->pkt[0];
      t_addr = e->t;
      poll_ok = e->crc && len >= DML_POLL_HDR && p[0] == DML_POLL && p[1] == my_slot;
      if (!e->crc) poll_crc_err++;
      if (poll_ok) { handle_poll(p, len); dlog_add(1, p[3], cur_ch, e->k); D->lp_t = e->t; D->lp_c = p[3]; D->lp_have = 1; }
      if (e->kind == MEV_UNANSWERED) { if (poll_ok) exchange_done(); arm_prepare(); }   /* taken as sent and lost */
    }
    mev_head = (uint8_t)((mev_head + 1) % MEV_N);
  }
  const uint32_t t = now_us();
  for (int k = 0; k < ninst; k++)
    if (inst[k].m_joined && t - inst[k].m_last_poll_us > 1000000) { D = &inst[k]; go_unjoined(); return; }
  /* missed polls: keep hopping on the dongle's clock, as a device does */
  {
    const uint32_t j = (t - t_last_poll + period_us / 2) / period_us;
    if (have_cycle && j >= 1 && dml_channel((uint8_t)(last_cycle + j), mask) != cur_ch) {
      if (rstate != R_RX) hop_busy_tx++; else if (isr_heard) hop_busy_heard++;
    }
  }
  if (have_cycle && rstate == R_RX && !isr_heard) {
    /* the channel of the cycle due now (half a cycle after the last poll), against where the radio is tuned:
       a board's slots must lie within half a cycle of each other (next to each other in the dongle's order) */
    const uint32_t j = (t - t_last_poll + period_us / 2) / period_us;
    {
      const uint8_t ch = dml_channel((uint8_t)(last_cycle + j), mask);
      if (ch != NRF_RADIO->FREQUENCY) {
        __disable_irq();
        const int idle = rstate == R_RX && !isr_heard;
        __enable_irq();
        if (idle) { dlog_add(2, (uint8_t)j, cur_ch, ch); radio_stop(); cur_ch = ch; arm_rx(1); hop_n++; }
      }
    }
  }
}
static void multi_after_join(void)
{
  inst_t *const joined_now = D;
  for (int k = 0; k < ninst; k++)
    if (!inst[k].m_joined) {
      D = &inst[k];
      radio_stop(); set_addr(DML_JOIN_BASE, DML_JOIN_PREFIX); cur_ch = DML_JOIN_CHANNEL;
      answer_join = 0; arm_rx(0);
      return;
    }
  set_addr(joined_now->m_net_base, (uint8_t)(DML_SLOT_PREFIX + joined_now->m_my_slot));   /* all of them */
  for (int k = 0; k < ninst; k++) { D = &inst[k]; arm_prepare(); }
  D = joined_now; arm_rx(1);
}
/* Every slot leaves and joins again (the number of slots changed). */
static void multi_restart(void)
{
  for (int k = 0; k < DML_NINST; k++) {
    inst_t *x = &inst[k];
    x->m_joined = 0; x->m_link_up = 0; x->lp_have = 0; x->m_on = 0; x->m_send_i = 0; x->m_uq_head = x->m_uq_tail; x->m_pq_head = x->m_pq_tail; x->m_bat_open = 0; x->m_bq_n = 0;
    x->m_jreq[0] = DML_JREQ_LEN; x->m_jreq[1] = DML_JREQ; x->m_jreq[10] = (uint8_t)((x->m_pair_mode ? DML_JF_PAIR : 0) | DML_JF_MINE);
  }
  D = &inst[0];
  if (link_enabled) go_unjoined();
}
#endif
static void fake_init(void)
{
  SCB->VTOR = (uint32_t)vectors;                           /* our table, whatever the bootloader left */
  NRF_P0->PIN_CNF[FAKE_LED] = 1;
  fk_rng ^= NRF_FICR->DEVICEID[0];
  fk_usb_init();
#ifdef DML_MULTI
  for (int k = 0; k < DML_NINST; k++) {
    D = &inst[k];
    last_dseq = 1; max_resp = DML_MAXLEN;
    jreq[0] = DML_JREQ_LEN; jreq[1] = DML_JREQ; jreq[10] = DML_JF_MINE;
    gen_start(4, 4);
  }
  D = &inst[0];
#else
  gen_start(4, 4);                                         /* pairing only when asked (USB 0x06): a reflash keeps it on its dongle */
#endif
}
static void fake_poll(void)
{
  fk_usb_poll();
#ifdef DML_MULTI
  int up = 0, pairing = 0;
  for (int k = 0; k < ninst; k++) { up |= inst[k].m_link_up; pairing |= inst[k].m_pair_mode; }
#else
  const int up = link_up, pairing = pair_mode;
#endif
  const int led = pairing ? 1 : up ? (int)((now_us() >> 18) & 1) : 0;
  if (led) NRF_P0->OUTSET = 1u << FAKE_LED; else NRF_P0->OUTCLR = 1u << FAKE_LED;
}
#endif

/* ---------------- main ---------------- */
#if defined(DML_IDX) && !defined(DML_MULTI) && !defined(DML_FAKE)
/* CPU sleep (air 'W' [5]): the loop only polls events, so between them the CPU waits for one (WFE) instead
   of spinning. RADIO, SPIS1 and TIMER0 CC[2] set their interrupts pending (not enabled in the NVIC: no
   handlers) and SEVONPEND turns that into a wake; CC[2] wakes it at least every IDLE_MAX_US for everything
   the loop does on time alone (watchdog, timeouts, button and ADC polls, a sleeping receiver's wake).
   Called after radio_setup (and spis_init), which clear these INTENs. Whatever the bootloader left on goes:
   an NVIC enable would vector a pended IRQ to no handler, and a PPI channel (pre-set 27: RADIO END ->
   TIMER0 CAPTURE[2]) would move CC[2], so the WFE never ends (watchdog). */
#define IDLE_MAX_US 200u
static void idle_setup(void)
{
  NVIC->ICER[0] = NVIC->ICER[1] = 0xFFFFFFFFu;
  NRF_PPI->CHENCLR = ~(1u << 26);                          /* 26 is ours; 0 is off here (radio_stop) */
  NRF_TIMER0->INTENCLR = 0xFFFFFFFFu;
  NRF_RADIO->INTENSET = RADIO_INTENSET_ADDRESS_Msk | RADIO_INTENSET_DISABLED_Msk;
  NRF_SPIS1->INTENSET = SPIS_INTENSET_END_Msk | SPIS_INTENSET_ACQUIRED_Msk;
  NRF_TIMER0->INTENSET = TIMER_INTENSET_COMPARE2_Msk;
  SCB->SCR |= SCB_SCR_SEVONPEND_Msk;
}
static void idle_wait(void)
{
  if (!cpu_sleep) return;
  if (cpu_sleep == 3 && !(NRF_PPI->CHEN & 1u)) return;      /* 3: only while the receiver waits to start (rx_sleep) */
  NRF_TIMER0->EVENTS_COMPARE[2] = 0;
  const uint32_t t = now_us();
  uint32_t until = t + IDLE_MAX_US;                        /* the loop's next deadline, if sooner */
  if (late_armed && (int32_t)(late_at - until) < 0) until = late_at;
  if ((NRF_PPI->CHEN & 1u) && (int32_t)(rx_wake_at - until) < 0) until = rx_wake_at;
  if ((int32_t)(until - t) < 20) return;
  NRF_TIMER0->CC[2] = until - 10u;
  NVIC_ClearPendingIRQ(RADIO_IRQn); NVIC_ClearPendingIRQ(SPIM1_SPIS1_TWIM1_TWIS1_SPI1_TWI1_IRQn);
  NVIC_ClearPendingIRQ(TIMER0_IRQn);
  __SEV(); __WFE();                                        /* clear a stale event: the next WFE waits */
  if (NVIC_GetPendingIRQ(RADIO_IRQn) || NVIC_GetPendingIRQ(SPIM1_SPIS1_TWIM1_TWIS1_SPI1_TWI1_IRQn) ||
      NRF_TIMER0->EVENTS_COMPARE[2] ||
      NRF_RADIO->EVENTS_ADDRESS || NRF_RADIO->EVENTS_DISABLED || NRF_SPIS1->EVENTS_ACQUIRED || NRF_SPIS1->EVENTS_END)
    return;                                                /* (one came meanwhile: its wake was taken above) */
  __WFE();
  __NOP(); __NOP(); __NOP(); __NOP();                      /* nRF52832 anomaly 220: no RAM write right after a wake */
}
#else
static void idle_setup(void) {}
static void idle_wait(void) {}
#endif

#ifndef DML_IDX
/* ---------------- standby (Tracker 1.0) ---------------- */
/* Asked by the dongle (air 's') and agreed by the main MCU ('z' 1), both sleep. Every 2 s the radio listens for one
   JOIN of its own dongle and answers it with DML_JF_STANDBY. Woken by that JOIN, or by the main MCU (CSN low): it
   pulls MISO low to wake the main MCU and restarts. */
#define STBY_LISTEN_US 30000u
static int standby_listen(void)                            /* 1: wake up */
{
  int wake = 0;
  timer_init(); radio_setup();
  set_addr(DML_JOIN_BASE, DML_JOIN_PREFIX);
  cur_ch = DML_JOIN_CHANNEL;
  jreq[0] = DML_JREQ_LEN; jreq[1] = DML_JREQ; jreq[10] = DML_JF_MINE | DML_JF_STANDBY;
  const uint32_t t = now_us();
  arm_rx(1);
  while (now_us() - t < STBY_LISTEN_US) {
    addr_check();
    if (!NRF_RADIO->EVENTS_DISABLED) continue;
    NRF_RADIO->EVENTS_DISABLED = 0;
    NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk;
    const uint8_t *p = pkt_rx + 1;
    uint32_t base; memcpy(&base, p + 1, 4);
    const int mine = NRF_RADIO->CRCSTATUS && pkt_rx[0] >= DML_JOIN_LEN && p[0] == DML_JOIN && base == net_base;
    if (mine && (p[5] & DML_JF_STANDBY)) wake = ((p[6] | p[7] << 8) >> my_slot) & 1;
    const uint32_t tx = now_us();
    while (!NRF_RADIO->EVENTS_DISABLED && now_us() - tx < 1000u) {}   /* our answer */
    if (mine) break;
    arm_rx(1);
  }
  radio_stop();
  NRF_TIMER0->TASKS_STOP = 1; NRF_TIMER0->TASKS_SHUTDOWN = 1;
  NRF_CLOCK->TASKS_HFCLKSTOP = 1;
  return wake;
}
static __attribute__((noinline)) void standby_run(void)
{
  uint32_t t = now_us();
  while (now_us() - t < 50000u) {}                         /* the main MCU gets quiet */
  radio_stop();
  joined = 0;
  NRF_SPIS1->ENABLE = 0;
  for (int i = 0; i < 3; i++) NRF_GPIO->PIN_CNF[i] = 2;
  NRF_GPIO->PIN_CNF[3] = 3u << 2 | 3u << 16;               /* CSN: pull-up, sense low */
  NVIC->ICER[0] = 0xFFFFFFFFu;                             /* no handlers: pending interrupts only end the WFE */
  SCB->SCR |= SCB_SCR_SEVONPEND_Msk;
  NRF_GPIOTE->EVENTS_PORT = 0; NRF_GPIOTE->INTENSET = GPIOTE_INTENSET_PORT_Msk;
  NRF_CLOCK->TASKS_LFCLKSTART = 1;                         /* (the watchdog runs on it already) */
  NRF_RTC1->PRESCALER = 0; NRF_RTC1->CC[0] = 2u * 32768u; NRF_RTC1->INTENSET = RTC_INTENSET_COMPARE0_Msk;
  for (;;) {
    wdt_feed();
    if (standby_listen()) break;
    NRF_RTC1->EVENTS_COMPARE[0] = 0; NRF_RTC1->TASKS_CLEAR = 1; NRF_RTC1->TASKS_START = 1;
    NVIC_ClearPendingIRQ(RTC1_IRQn); NVIC_ClearPendingIRQ(GPIOTE_IRQn);
    while (!NRF_RTC1->EVENTS_COMPARE[0] && !NRF_GPIOTE->EVENTS_PORT) __WFE();
    NRF_RTC1->TASKS_STOP = 1;
    if (NRF_GPIOTE->EVENTS_PORT) break;
  }
  NRF_GPIO->OUTCLR = 1u << 1; NRF_GPIO->PIN_CNF[1] = 3;    /* MISO low */
  timer_init();
  t = now_us(); while (now_us() - t < 5000u) {}
  boot_stable();
  reset_now();
}
#endif

int main(void)
{
#ifdef DML_IDX
  NRF_NVMC->ICACHECNF = NVMC_ICACHECNF_CACHEEN_Msk;        /* off after reset: every fetch waited on flash (~3x slower codec) */
#ifndef DML_FAKE
  NRF_POWER->DCDCEN = 0;                                   /* the LDO, whatever came before (DML_TST_DCDC switches it) */
#endif
#endif
  DG(dg_boot());
  boot_count();
#ifdef DML_IDX
  lead_restore();
#endif
  wdt_start();
  timer_init();
#ifdef DML_FAKE
  fake_init();
#else
  spis_init();
  key_load();
#endif
  uint32_t t0 = now_us();
  uint8_t said_down = 0;
  for (;;) {
#ifdef DML_MULTI
    { static uint32_t at; const uint32_t t = now_us(); if (at && t - at > loop_max_us) loop_max_us = t - at; at = t; }
#endif
    wdt_feed();
#ifdef DML_FAKE
    fake_poll();
#else
    spis_poll();                                           /* updater lives here: always first */
    spis_kick();                                           /* a reply queued on an idle bus: raise ATTN now */
#endif
    if (!link_enabled && !safe_mode && !link_safe_request && !link_sleep && !(stg_open && !stg_air) && now_us() - t0 > 1000000) {
      radio_setup(); idle_setup(); link_enabled = 1; go_unjoined();
    }
    /* Link down said once after boot. The main MCU only learns it isn't linked from 0x53, and went on as if linked
       (LED green, never turning itself off) when turned on with no dongle around. It also fixes one that was linked
       when the radio restarted alone. Said once it has set up its 'l' mode, so the reply is framed right. */
    if (!said_down && link_enabled && !link_up) {
#ifdef DML_IDX
      const int ready = lead0 || now_us() - t0 > 3000000;
#else
      const int ready = lpc_frames > 0 || now_us() - t0 > 3000000;
#endif
      if (ready) { uint8_t ev[1] = { 0x53 }; said_down = reply_push(ev, 1) ? 1 : 0; }
    } else if (link_up) said_down = 1;
    if (link_enabled && ((stg_open && !stg_air) || link_safe_request || link_sleep)) { /* updating / safe / asleep */
      radio_stop(); link_enabled = 0; joined = 0;
      if (link_up) { link_up = 0; uint8_t ev[1] = { 0x53 }; reply_push(ev, 1); }
    }
    radio_poll();
#if defined(DML_IDX) && !defined(DML_FAKE)
    sys_button_poll();
    gpio_watch_poll();
    adc_poll();
    board_tick();
#endif
#ifdef DML_MULTI
    {
      inst_t *const keep = D;                              /* the slot an exchange may be in the middle of */
      for (int k = 0; k < ninst; k++) {
        D = &inst[k];
        if (pair_mode && now_us() - pair_since > 35000000u) pair_end();
        spare_off_poll();
        drops_report(); load_tick(); gen_tick();
        auth_tick();
      }
      D = keep;
    }
#else
    if (pair_mode && now_us() - pair_since > 35000000u) pair_end();   /* the main MCU gives up at 30 s */
    spare_off_poll();
    auth_tick();
    drops_report();
    load_tick();
#ifdef DML_IDX
    gen_tick();
#endif
#endif
    if (air_reset_at && (int32_t)(now_us() - air_reset_at) > 0) reset_now();
#ifndef DML_IDX
    if (standby) standby_run();
#endif
    if (boot_rec.quick_boots && now_us() - t0 > 5000000) boot_stable();
#if defined(DML_IDX) && !defined(DML_FAKE)
    if (now_us() - t0 > 10000000) staging_scrub();
#endif
    idle_wait();
  }
}
