/* Host test of the dongle's hopping: the real doorman/dongle-fw/src/link.c built on the PC (stub/nrf.h), its
 * hop step (hop_cycle_start: the mask taken at a cycle start, the 2 s adaptive round, a new home from cmd 0x36)
 * driven directly with made-up per-channel loss. Nothing here runs the radio.
 *   1. No home, and an explicit 0x36 0xFFFF: the mask equals master's rule round for round (ref_eval below is
 *      master's channels_eval as of f4269bb, copied, with 0x0035's clean-quarter baseline), over thousands of
 *      random rounds.
 *   2. Homes 0x00FF and 0xFF00: every mask and every channel hopped on is inside the home; never fewer than
 *      HOME_MIN on; a new home starts with all its channels on.
 *   3. Fixed cases: floors inside a home, a home mostly hit by Wi-Fi, refused homes, back to all 16 (at least 8
 *      on, time-outs carried over, and one read the wrong way round after 2^31 ms treated as over).
 *   4. Repeater mode (cmd 0x31, AUTO_IDLE_MS): on by default, off and on again, off clears a repeater role set by
 *      hand; a dongle that had a device of its own lately never becomes a repeater on its own.
 *   5. Dongle sync: the leader takes the slot, count and reserve its last beacon gave the followers.
 *      A follower that misses a changed period can find the leader again before the sync timeout.
 *   6. Saved repeater target filters JOINs, and returning to normal restores automatic selection.
 *   7. Follower rank: keep hearing lower siblings, split a contested turn, and recover after a sibling leaves.
 *   8. An in-step group recovers when all its previously absent repeaters return.
 *   hop_test            exit status 0 when every check passed */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nrf.h"

/* Allow radio_off's timer wait to finish when a test starts the stub receiver. */
static int run_radio_clock;
static void (*radio_step)(void);
static NRF_TIMER_Type *test_timer3(void)
{
  if (run_radio_clock) {
    stub_timer3.CC[0]++;
    if (radio_step) radio_step();
  }
  return &stub_timer3;
}
#undef NRF_TIMER3
#define NRF_TIMER3 test_timer3()
#include "../dongle-fw/src/link.c"

volatile uint32_t ms_ticks;
NRF_RADIO_Type stub_radio;
NRF_TIMER_Type stub_timer1, stub_timer2, stub_timer3;
NRF_PPI_Type stub_ppi;
NRF_CLOCK_Type stub_clock;
NRF_FICR_Type stub_ficr;
NRF_NVMC_Type stub_nvmc;

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; if (fails <= 20) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

static uint32_t rs = 0x9E3779B9u;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
/* popc: link.c's own (included above) */

/* ---- master's rule (f4269bb link.c, channels_typical_loss / channels_eval), on its own state ---- */
static struct { uint16_t polls, lost; uint32_t off_until_ms; uint8_t loss_pct, strikes; } rc[DML_NHOP];
static uint16_t ref_mask = 0xFFFF, ref_next = 0xFFFF;
static uint32_t ref_eval_ms;
static uint8_t ref_typical(uint16_t m)
{
  uint8_t v[DML_NHOP]; int n = 0;
  for (int k = 0; k < DML_NHOP; k++)
    if ((m >> k) & 1 && rc[k].polls >= 20) {
      uint8_t x = rc[k].loss_pct; int i = n++;
      while (i > 0 && v[i - 1] > x) { v[i] = v[i - 1]; i--; }
      v[i] = x;
    }
  return n ? v[n / 2] : 0;
}
static void ref_eval(void)
{
  if (ms_ticks - ref_eval_ms < 2000) return;
  ref_eval_ms = ms_ticks;
  uint16_t m = ref_mask;
  int on = 0;
  for (int k = 0; k < DML_NHOP; k++) {
    rc[k].loss_pct = rc[k].polls ? (uint8_t)(100u * rc[k].lost / rc[k].polls) : 0;
    if ((m >> k) & 1) {
      on++;
      if (rc[k].polls >= 20 && rc[k].loss_pct <= 2 + ref_typical(m) && rc[k].strikes && ms_ticks - rc[k].off_until_ms > 120000)
        rc[k].strikes--;
    }
  }
  unsigned typical = ref_typical(m);
  {                                                          /* 0x0035: the clean quarter when clearly better */
    uint8_t v[DML_NHOP]; int n = 0;
    for (int k = 0; k < DML_NHOP; k++)
      if ((m >> k) & 1 && rc[k].polls >= 20) { uint8_t x = rc[k].loss_pct; int i = n++; while (i > 0 && v[i - 1] > x) { v[i] = v[i - 1]; i--; } v[i] = x; }
    const unsigned clean = n ? v[(n - 1) / 4] : 0;
    if (typical > clean + CH_BAD_PCT) typical = clean;
  }
  const unsigned bad = CH_BAD_PCT + typical;
  const int everywhere = typical >= CH_EVERYWHERE_PCT;
  for (;;) {
    int worst = -1;
    for (int k = 0; k < DML_NHOP; k++)
      if ((m >> k) & 1 && rc[k].polls >= 20 && rc[k].loss_pct > bad &&
          (worst < 0 || rc[k].loss_pct > rc[worst].loss_pct)) worst = k;
    if (worst < 0 || everywhere || on <= CH_MIN_ON) break;
    m &= (uint16_t)~(1u << worst); on--;
    uint32_t off = 30000u << (rc[worst].strikes < 4 ? rc[worst].strikes : 4);
    if (off > 300000u) off = 300000u;
    rc[worst].off_until_ms = ms_ticks + off;
    if (rc[worst].strikes < 8) rc[worst].strikes++;
  }
  int back = -1;
  for (int k = 0; k < DML_NHOP; k++)
    if (!((m >> k) & 1) && (int32_t)(ms_ticks - rc[k].off_until_ms) >= 0 &&
        (back < 0 || (int32_t)(rc[k].off_until_ms - rc[back].off_until_ms) < 0)) back = k;
  if (back >= 0 || on == 0) { if (back < 0) back = 0; m |= (uint16_t)(1u << back); rc[back].off_until_ms = ms_ticks; }
  for (int k = 0; k < DML_NHOP; k++) { rc[k].polls = 0; rc[k].lost = 0; }
  ref_next = m;
}

/* ---- driving link.c ---- */
static void reset_all(uint32_t ms)
{
  memset(chs, 0, sizeof chs); memset(rc, 0, sizeof rc);
  mask = next_mask = 0xFFFF; home = 0xFFFF; home_set = 0; ch_eval_ms = 0; cycle = 0;
  ch_cfg.bad = CH_BAD_PCT; ch_cfg.min_on = 0; ch_cfg.everywhere = CH_EVERYWHERE_PCT; ch_cfg.flags = 0;
  ref_mask = ref_next = 0xFFFF; ref_eval_ms = 0;
  ms_ticks = ms;
}
static int cmd_tuning(uint8_t bad, uint8_t min_on, uint8_t everywhere, uint8_t flags, uint8_t out[7])
{
  uint8_t in[64] = { 0x30, 1, bad, min_on, everywhere, flags }, d[61] = { 0 }, st = 0;
  CHECK(link_cmd(in, d, &st) == 1, "0x30 not handled");
  if (out) memcpy(out, d, 7);
  return st;
}
static int cmd_home(uint16_t h, uint16_t *home_out, uint16_t *mask_out)
{
  uint8_t in[64] = { 0x36, 1, (uint8_t)h, (uint8_t)(h >> 8) }, d[61] = { 0 }, st = 0;
  CHECK(link_cmd(in, d, &st) == 1, "0x36 not handled");
  if (home_out) *home_out = (uint16_t)(d[0] | d[1] << 8);
  if (mask_out) *mask_out = (uint16_t)(d[2] | d[3] << 8);
  return st;
}
/* One round's statistics on the channels in use (what the dongle counts over 2 s), the same for both. */
static void make_round(uint16_t polls[DML_NHOP], uint16_t lost[DML_NHOP])
{
  const uint32_t kind = rnd() % 100;
  int lo = 0, hi = -1;
  if (kind >= 50 && kind < 70) { lo = (int)(rnd() % 12); hi = lo + 3 + (int)(rnd() % 7); }   /* a Wi-Fi block */
  for (int k = 0; k < DML_NHOP; k++) {
    unsigned pct;
    if (kind < 50) pct = rnd() % 6 + (rnd() % 100 < 25 ? 15 + rnd() % 45 : 0);   /* clean, a few bad */
    else if (kind < 70) pct = (k >= lo && k <= hi) ? 20 + rnd() % 30 : rnd() % 5;
    else if (kind < 85) pct = 18 + rnd() % 25;                                     /* the link full: loss everywhere */
    else pct = rnd() % 101;
    polls[k] = (uint16_t)(rnd() % 100 < 10 ? rnd() % 20 : 20 + rnd() % 230);
    lost[k] = (uint16_t)(polls[k] * pct / 100);
  }
}
/* One 2 s round: the time moves on (sometimes minutes, so time-outs end), both rules judge the same loss. */
static void round_both(int with_ref)
{
  uint16_t p[DML_NHOP], l[DML_NHOP];
  make_round(p, l);
  ms_ticks += rnd() % 100 < 3 ? 60000 + rnd() % 300000 : 2000 + rnd() % 400;
  for (int k = 0; k < DML_NHOP; k++) {
    const int fw_on = (next_mask >> k) & 1, ref_on = (ref_next >> k) & 1;
    chs[k].polls = fw_on ? p[k] : 0; chs[k].lost = fw_on ? l[k] : 0;
    if (with_ref) { rc[k].polls = ref_on ? p[k] : 0; rc[k].lost = ref_on ? l[k] : 0; }
  }
  hop_cycle_start();                                       /* this cycle: mask taken, the round judged */
  if (with_ref) { ref_mask = ref_next; ref_eval(); }
}
/* Cycles between rounds: every channel hopped on is in the mask (and in the home). */
static void cycles(int n, uint16_t within)
{
  for (int i = 0; i < n; i++) {
    hop_cycle_start();
    int ok = 0;
    for (int k = 0; k < DML_NHOP; k++) if (((mask & within) >> k) & 1 && dml_hop_ch[k] == cur_ch) ok = 1;
    CHECK(ok, "cycle %u: channel %u outside mask %04x / home %04x", cycle, cur_ch, mask, within);
  }
}

static void test_master_equal(int explicit_ffff, int rounds)
{
  reset_all(1000);
  if (explicit_ffff) {
    uint16_t h = 0;
    CHECK(cmd_home(0xFFFF, &h, 0) == 0 && h == 0xFFFF, "0x36 0xFFFF refused");
    CHECK(!home_set, "0x36 0xFFFF on a dongle on all 16 should change nothing");
  }
  int diverged = 0;
  for (int r = 0; r < rounds && !diverged; r++) {
    round_both(1);
    if (mask != ref_mask || next_mask != ref_next) diverged = 1;
    CHECK(mask == ref_mask && next_mask == ref_next, "%s round %d: mask %04x next %04x, master %04x next %04x",
          explicit_ffff ? "0xFFFF" : "no home", r, mask, next_mask, ref_mask, ref_next);
    CHECK(popc(next_mask) >= CH_MIN_ON, "all 16: fewer than %d on (%04x)", CH_MIN_ON, next_mask);
    cycles(3, 0xFFFF);
  }
}

static void test_home_random(uint16_t h, int rounds)
{
  reset_all(5000);
  for (int r = 0; r < 50; r++) round_both(0);              /* some history on all 16 first */
  uint16_t hh = 0, mm = 0;
  CHECK(cmd_home(h, &hh, &mm) == 0 && hh == h, "home %04x refused", h);
  hop_cycle_start();                                       /* taken at the next cycle start */
  CHECK(next_mask == h, "home %04x: the new home starts with all its channels on, next mask %04x", h, next_mask);
  hop_cycle_start();
  CHECK(mask == h, "home %04x: mask %04x one cycle later", h, mask);
  int minon = 16;
  for (int r = 0; r < rounds; r++) {
    round_both(0);
    CHECK((next_mask & (uint16_t)~h) == 0 && next_mask, "home %04x round %d: next mask %04x leaves it", h, r, next_mask);
    if (popc(next_mask) < minon) minon = popc(next_mask);
    CHECK(popc(next_mask) >= HOME_MIN, "home %04x round %d: %d on", h, r, popc(next_mask));
    cycles(3, h);
  }
  printf("  home %04x: %d rounds, fewest on %d\n", h, rounds, minon);
}

/* fixed loss on the channels in use, then one round and the cycle start that takes its result */
static void fixed_round(const uint8_t pct[DML_NHOP])
{
  ms_ticks += 2000;
  for (int k = 0; k < DML_NHOP; k++) {
    const int on = (next_mask >> k) & 1;
    chs[k].polls = on ? 200 : 0; chs[k].lost = on ? (uint16_t)(200 * pct[k] / 100) : 0;
  }
  hop_cycle_start();
  hop_cycle_start();
}

static void test_fixed(void)
{
  uint8_t clean[DML_NHOP], two[DML_NHOP], wifi[DML_NHOP];
  for (int k = 0; k < DML_NHOP; k++) { clean[k] = 2; two[k] = 2; wifi[k] = 2; }
  two[1] = 40; two[5] = 35;
  for (int k = 0; k <= 6; k++) wifi[k] = 35;                /* 7 of 0x00FF's 8 lossy, as Wi-Fi 1 + 6 hits that home */

  /* refused / read-only */
  reset_all(1000);
  CHECK(cmd_home(0x0007, 0, 0) == 2 && home == 0xFFFF && !home_set, "3 channels must be refused, nothing changed");
  CHECK(cmd_home(0x0000, 0, 0) == 0 && home == 0xFFFF && !home_set, "0 only reads");
  uint16_t hh, mm;
  CHECK(cmd_home(0x00FF, &hh, &mm) == 0 && hh == 0x00FF && home_set, "0x00FF taken");
  CHECK(cmd_home(0x00FF, 0, 0) == 0 && home == 0x00FF, "the same home again: nothing");
  hop_cycle_start(); hop_cycle_start();
  CHECK(mask == 0x00FF, "home 0x00FF: mask %04x", mask);

  /* inside a home: clean keeps all 8; two bad ones go */
  for (int i = 0; i < 3; i++) fixed_round(clean);
  CHECK(mask == 0x00FF, "home, clean: mask %04x", mask);
  fixed_round(two);
  CHECK(mask == (0x00FF & ~0x0022), "home, two bad (bits 1, 5): mask %04x", mask);

  /* half of the home bad: judged on the lower median (the upper one is a bad channel), all four go */
  uint8_t half[DML_NHOP], mild[DML_NHOP];
  for (int k = 0; k < DML_NHOP; k++) { half[k] = 2; mild[k] = 10; }
  half[0] = 30; half[2] = 35; half[4] = 40; half[6] = 45;
  mild[3] = 19; mild[7] = 19;                               /* bad (over 10 + 8), not twice the typical */
  reset_all(1000);
  cmd_home(0x00FF, 0, 0); hop_cycle_start(); hop_cycle_start();
  fixed_round(half);
  CHECK(mask == 0x00AA, "home, 4 of 8 bad: mask %04x (the four bad ones dropped)", mask);
  /* above HOME_KEEP every bad channel goes, clearly bad or not */
  reset_all(1000);
  cmd_home(0x00FF, 0, 0); hop_cycle_start(); hop_cycle_start();
  fixed_round(mild);
  CHECK(mask == 0x0077, "home, typical 10 %%, two at 19 %%: mask %04x (both dropped above keep)", mask);

  /* a home mostly hit (7 of 8 lossy): the typical channel is a lossy one, nothing is dropped (the doc says so) */
  reset_all(1000);
  cmd_home(0x00FF, 0, 0); hop_cycle_start(); hop_cycle_start();
  for (int i = 0; i < 5; i++) fixed_round(wifi);
  CHECK(mask == 0x00FF, "home 0x00FF with 7 of 8 hit: mask %04x (stays on all 8; documented limit)", mask);

  /* all 16 with those 7 lossy: master's rule drops the 7 (7 of 16 is under half; Wi-Fi 1 + 6 hits 8 of 16,
     and then master drops nothing) */
  reset_all(1000);
  for (int i = 0; i < 5; i++) fixed_round(wifi);
  CHECK(mask == 0xFF80, "all 16, 7 hit: mask %04x (the 7 dropped, the 9 clean ones kept)", mask);

  /* back to all 16: at least 8 on; a fresh time-out carries over */
  reset_all(1000);
  cmd_home(0x00FF, 0, 0); hop_cycle_start(); hop_cycle_start();
  for (int i = 0; i < 3; i++) fixed_round(two);           /* bits 1 and 5 timed out (30 s+) */
  cmd_home(0xFFFF, 0, 0); hop_cycle_start(); hop_cycle_start();
  CHECK(popc(mask) >= CH_MIN_ON && !(mask & 0x0022), "back to 16 at once: mask %04x (1 and 5 still timed out)", mask);

  /* back to all 16 after a home held for more than 2^31 ms: time-outs from before read as over */
  reset_all(1000);
  chs[12].off_until_ms = ms_ticks + 30000;                  /* struck on all 16, then a home without it */
  cmd_home(0x00FF, 0, 0); hop_cycle_start(); hop_cycle_start();
  ms_ticks += 0x80000000u + 60000u;                         /* 24.8 days and a minute on */
  chs[3].off_until_ms = ms_ticks + 30000;                   /* and one struck just now, inside the home */
  cmd_home(0xFFFF, 0, 0); hop_cycle_start(); hop_cycle_start();
  CHECK(mask == 0xFFF7, "after 2^31 ms: old time-outs (12) and never-struck channels read as over, the fresh one (3) "
        "stays: mask %04x", mask);
}

static void test_tuning(void)
{
  /* read-only & validation */
  reset_all(1000);
  uint8_t out[7] = { 0 };
  CHECK(cmd_tuning(0, 0, 0, 0, out) == 0 && out[0] == CH_BAD_PCT && out[1] == 0 && out[2] == CH_EVERYWHERE_PCT && out[3] == 0,
        "0x30 read defaults: %u %u %u %u", out[0], out[1], out[2], out[3]);
  CHECK(cmd_tuning(1, 0, 0, 0, 0) == 2 && ch_cfg.bad == CH_BAD_PCT, "bad_pct 1 rejected");
  CHECK(cmd_tuning(26, 0, 0, 0, 0) == 2 && ch_cfg.bad == CH_BAD_PCT, "bad_pct 26 rejected");
  CHECK(cmd_tuning(0, 2, 0, 0, 0) == 2 && ch_cfg.min_on == 0, "min_on 2 rejected");
  CHECK(cmd_tuning(0, 17, 0, 0, 0) == 2 && ch_cfg.min_on == 0, "min_on 17 rejected");
  CHECK(cmd_tuning(0, 0, 9, 0, 0) == 2 && ch_cfg.everywhere == CH_EVERYWHERE_PCT, "everywhere 9 rejected");
  CHECK(cmd_tuning(0, 0, 51, 0, 0) == 2 && ch_cfg.everywhere == CH_EVERYWHERE_PCT, "everywhere 51 rejected");
  CHECK(cmd_tuning(0, 0, 0, 0x01, 0) == 2 && ch_cfg.flags == 0, "flags without write bit 0x80 rejected");
  CHECK(cmd_tuning(0, 0, 0, 0x84, 0) == 2 && ch_cfg.flags == 0, "unknown flag bit rejected");

  /* tighter bad_pct catches a moderately noisy channel (7% vs 2%) that default 8% ignores */
  uint8_t mod[DML_NHOP];
  for (int k = 0; k < DML_NHOP; k++) mod[k] = 2;
  mod[3] = 7;
  reset_all(1000);
  fixed_round(mod);
  CHECK(mask == 0xFFFF, "default 8%% ignores 7%% vs 2%%: mask %04x", mask);
  CHECK(cmd_tuning(4, 0, 0, 0, out) == 0 && out[0] == 4, "set bad_pct=4");
  fixed_round(mod);
  CHECK(mask == (0xFFFF & ~(1u << 3)), "bad_pct=4 drops 7%% channel: mask %04x", mask);

  /* over half the band hit by Wi-Fi (10 of 16 at 10%, 6 clean at 1%): median drops nothing,
     lower-quartile + min_on=5 narrows cleanly to the 6 clean channels (and raising min_on brings channels back) */
  uint8_t wide[DML_NHOP], occl[DML_NHOP];
  for (int k = 0; k < DML_NHOP; k++) { wide[k] = k < 10 ? 10 : 1; occl[k] = 25; }
  reset_all(1000);
  fixed_round(wide);
  CHECK(mask == 0xFF00, "10/16 dirty: judged against the clean quarter, dirty ones dropped to the floor of 8: mask %04x", mask);
  CHECK(cmd_tuning(5, 5, 20, 0x80 | CH_F_QUARTILE, out) == 0 && out[1] == 5 && out[3] == CH_F_QUARTILE, "set quartile+min5");
  fixed_round(wide);
  CHECK(mask == 0xFC00, "quartile+min5 drops all 10 dirty channels, keeps 6 clean: mask %04x", mask);
  /* raising min_on to 10 restores 4 channels on the next round */
  CHECK(cmd_tuning(0, 10, 0, 0, 0) == 0, "raise min_on=10");
  fixed_round(wide);
  CHECK(popc(mask) >= 10, "raising min_on=10 restores at least 10 channels: %d (%04x)", popc(mask), mask);

  /* full-band occlusion (all 16 at 25%) still hits everywhere cutoff even with quartile flag */
  reset_all(1000);
  CHECK(cmd_tuning(4, 5, 20, 0x80 | CH_F_QUARTILE, 0) == 0, "quartile+everywhere=20");
  fixed_round(occl);
  CHECK(mask == 0xFFFF, "all-band 25%% loss hits everywhere cutoff: mask %04x", mask);

  /* lock flag disables adaptive dropping and immediately restores all channels in home */
  reset_all(1000);
  cmd_home(0xFFF0, 0, 0); hop_cycle_start(); hop_cycle_start();
  fixed_round(wide);   /* bits 4..9 are 10%, bits 10..15 are 1% -> default home drops dirty channels */
  CHECK(popc(mask) < 12, "before lock, bad channels dropped: mask %04x", mask);
  CHECK(cmd_tuning(0, 0, 0, 0x80 | CH_F_LOCK, 0) == 0, "enable lock");
  hop_cycle_start(); hop_cycle_start();
  CHECK(mask == 0xFFF0, "lock restores entire home at once: mask %04x", mask);
  fixed_round(wide);
  CHECK(mask == 0xFFF0, "lock keeps entire home on despite loss: mask %04x", mask);

  /* reset all back to defaults */
  CHECK(cmd_tuning(0xFF, 0xFF, 0xFF, 0xFF, out) == 0 && out[0] == CH_BAD_PCT && out[1] == 0 &&
        out[2] == CH_EVERYWHERE_PCT && out[3] == 0, "0xFF resets all tuning fields");
}

static int cmd_repeater_mode(uint8_t v, uint8_t *enabled)
{
  uint8_t in[64] = { 0x31, 1, v }, d[61] = { 0 }, st = 0;
  CHECK(link_cmd(in, d, &st) == 1, "0x31 not handled");
  if (enabled) *enabled = d[0];
  return st;
}
static void test_repeater_mode(void)
{
  memset(&pairs.r, 0, sizeof pairs.r); pairs.r.rmagic = ROLE_MAGIC;
  pairing_until_ms = 0; own_dev_ms = 0; auto_listen_ms = 0; auto_rep = 0; pairs_dirty = 0;
  uint8_t en = 9;
  CHECK(cmd_repeater_mode(0xFF, &en) == 0 && en == 1, "repeater mode on by default: %u", en);
  CHECK(cmd_repeater_mode(2, 0) == 2, "0x31 value 2 refused");
  /* with nothing connected for a while: it may listen (become a repeater on its own) */
  ms_ticks = 100000;
  CHECK(auto_may_listen(0), "idle dongle may become a repeater");
  /* nothing paired: right after start-up too */
  const uint16_t used = pairs.used; pairs.used = 0; own_dev_ms = 0; ms_ticks = 1000; auto_listen_ms = 0;
  CHECK(auto_may_listen(0), "nothing paired: listens at once after start-up");
  pairs.used = 1; auto_listen_ms = 0;
  CHECK(!auto_may_listen(0), "paired: waits AUTO_IDLE_MS after start-up");
  ms_ticks = 100000;
  /* the hysteresis: a device of its own seen, then gone: not for AUTO_IDLE_MS */
  auto_may_listen(1);
  ms_ticks += 2000;
  CHECK(!auto_may_listen(0), "a device 2 s ago: stays a dongle");
  ms_ticks += AUTO_IDLE_MS - 2000 - 1;
  CHECK(!auto_may_listen(0), "just under AUTO_IDLE_MS: stays a dongle");
  ms_ticks += 2;
  CHECK(auto_may_listen(0), "past AUTO_IDLE_MS: may listen again");
  /* off: never, and an automatic repeater turns back into a dongle; kept for the flash */
  auto_rep = 1;
  CHECK(cmd_repeater_mode(0, &en) == 0 && en == 0, "disable");
  CHECK(!auto_rep && (pairs.r.flags & ROLE_F_NO_AUTO) && pairs_dirty, "disabled: auto repeater off, saved");
  ms_ticks += 100000;
  CHECK(!auto_may_listen(0), "disabled: never listens");
  pairs.used = used;
  /* a repeater set by hand: off clears it too */
  CHECK(cmd_repeater_mode(1, &en) == 0 && en == 1 && !(pairs.r.flags & ROLE_F_NO_AUTO), "enable");
  pairs.r.role = 1;
  CHECK(cmd_repeater_mode(0, 0) == 0 && pairs.r.role == 0, "disable clears a hand-set repeater role");
  /* 0x3F reports it at d[12] */
  uint8_t in[64] = { 0x3F, 1, 0xFF }, d[61] = { 0 }, st = 0;
  link_cmd(in, d, &st);
  CHECK(st == 0 && d[12] == 0, "0x3F d[12] says disabled: %u", d[12]);
  cmd_repeater_mode(1, 0);
  memset(d, 0, sizeof d); link_cmd(in, d, &st);
  CHECK(d[12] == 1, "0x3F d[12] says enabled: %u", d[12]);
}

static void repeater_join(uint32_t base, uint8_t len, uint8_t loss, uint32_t named)
{
  uint8_t *b = sr_buf[sr_cur], *p = b + 1;
  memset(b, 0, 1 + DML_JOIN_LEN_X);
  b[0] = len; p[0] = DML_JOIN;
  memcpy(p + 1, &base, 4);
  p[21] = loss; p[22] = 0x40;
  if (named) { p[23] = 0x80; memcpy(p + 24, &named, 4); }
  stub_radio.CRCSTATUS = 1;
  stub_radio.RSSISAMPLE = 45;
  stub_radio.EVENTS_END = 1;
  RADIO_IRQHandler();
}

static void test_repeater_target(void)
{
  const uint32_t pinned = 0x11131517, other = 0x21232527;
  net_base = 0x31333537;
  ms_ticks = 100000;
  run_radio_clock = 1;
  pairs.r.role = 1; pairs.r.sat_id = 1; pairs.r.main_base = pinned;
  sv_begin();
  CHECK(!sv_auto && sv_search && sv_mbase == pinned && sv_id == 1, "saved repeater starts by looking for its main and id");
  repeater_join(other, DML_JOIN_LEN_X, 75, net_base);
  CHECK(sv_search && sv_mbase == pinned, "pinned repeater ignores a busier main even if named");
  repeater_join(pinned, DML_JOIN_LEN, 0, 0);
  CHECK(!sv_search && sv_mbase == pinned, "pinned repeater accepts the older 21-byte JOIN from its main");

  stub_radio.EVENTS_DISABLED = 1;
  RADIO_IRQHandler();
  ms_ticks += 1001;
  sat_poll();
  CHECK(sv_search && sv_mbase == pinned, "after signal loss the repeater searches for the same main");

  /* The existing return-to-normal / mode-off paths can leave main_base in a role-0 saved page. */
  CHECK(cmd_repeater_mode(0, NULL) == 0 && pairs.r.role == 0, "turning repeater mode off clears the manual role");
  CHECK(cmd_repeater_mode(1, NULL) == 0, "turn automatic mode back on");
  pairs.r.main_base = pinned;  /* simulate an existing role-0 page containing the old pin */
  memset(sv_mains, 0, sizeof sv_mains);
  ms_ticks += AUTO_ALONE_MS + 1;
  CHECK(auto_may_listen(0), "back to normal may start automatic repeater mode");
  auto_rep = 1;
  sv_begin();
  CHECK(sv_auto && sv_search && !sv_mbase, "automatic start ignores a stale pin in a role-0 page");
  repeater_join(pinned, DML_JOIN_LEN_X, 5, 0);
  repeater_join(other, DML_JOIN_LEN_X, 75, 0);
  ms_ticks += 1001;
  sat_poll();
  CHECK(sv_want == other, "automatic repeater chooses the other main when it needs more help");
  repeater_join(other, DML_JOIN_LEN_X, 75, net_base);
  CHECK(!sv_search && sv_mbase == other && sv_id == 0, "automatic repeater takes the id assigned by its new main");

  auto_rep = 0; pairs.r.role = 1; pairs.r.main_base = 0;
  sv_begin();
  CHECK(sv_auto && sv_search && !sv_mbase, "dedicated repeater with base zero may still choose a main automatically");
  memset(&pairs.r, 0, sizeof pairs.r); pairs_dirty = 0;
  run_radio_clock = 0;
}

static void test_sync_cycle(void)
{
  uint8_t beacon[DML_JOIN_LEN_S] = { DML_JOIN };
  ms_ticks = 1000; link_on = 1; net_base = 1;
  sy_peer[0].base = 2; sy_peer[0].ms = ms_ticks;
  sy_need_slot = 799; sy_need_r8 = 0;
  sy_decide(5, 0);
  CHECK(sy_mode == SY_LEAD && sy_rank == 0 && sy_period() == 4700, "first leader cycle uses current needs");

  sy_cnt = SYNC_EVERY - 1;
  sy_decide(5, 0);
  sy_cnt = 0;                                               /* the count-0 JOIN, without running the radio */
  memcpy(beacon + 1, &net_base, 4);
  beacon[30] = DML_SYNC_F_LEAD;
  beacon[31] = sy_next_slot8; beacon[32] = sy_next_n; beacon[35] = sy_next_r8;
  sy_need_slot = 847; sy_need_r8 = 16;
  for (unsigned i = 0; i < SYNC_EVERY; i++) {
    sy_decide(6, 1);
    CHECK(sy_slot8 == beacon[31] && sy_n == beacon[32] && sy_r8 == beacon[35],
          "cycle %u after JOIN: got %u/%u/%u, announced %u/%u/%u", i + 1,
          sy_slot8, sy_n, sy_r8, beacon[31], beacon[32], beacon[35]);
    sy_cnt = (uint8_t)((sy_cnt + 1u) % SYNC_EVERY);
  }
  CHECK(sy_next_slot8 == 106 && sy_next_n == 6 && sy_next_r8 == 16, "the next JOIN advertises the new needs");
  sy_decide(6, 1);
  CHECK(sy_slot8 == 106 && sy_n == 6 && sy_r8 == 16 && sy_period() == 5916, "take the next JOIN's tuple");

  net_base = 3;
  sy_heard(beacon, sizeof beacon, 10000);
  sy_decide(8, 1);
  CHECK(sy_mode == SY_FOLLOW && sy_rank == 2 && sy_slot8 == 100 && sy_n == 5 && !sy_r8 && sy_period() == 4700,
        "rank-2 follower takes the beacon's tuple regardless of its own needs");
}

static uint32_t sync_missed_period(uint8_t slot8, uint8_t slots, uint8_t from, uint8_t to, unsigned *scans)
{
  const uint32_t last_tail = 1000000;
  const uint32_t root = 1;
  uint8_t beacon[DML_JOIN_LEN_S] = { DML_JOIN };
  memcpy(beacon + 1, &root, sizeof root);
  beacon[30] = DML_SYNC_F_LEAD;
  beacon[31] = slot8;
  beacon[32] = slots;
  beacon[35] = from;
  memset(sy_peer, 0, sizeof sy_peer);
  net_base = 2; sy_mode = SY_ALONE; sy_disc_ms = 0; sy_lost = 0;
  ms_ticks = last_tail / 1000u;
  sy_heard(beacon, sizeof beacon, last_tail + TX_ADDR_US);
  const uint32_t old_period = sy_period();

  /* Skip the announcing JOIN one old interval later, then send on the new grid. */
  beacon[35] = to;
  const uint32_t new_period = (uint32_t)slots * slot8 * 8u + to * 8u + 700u;
  uint32_t next_tail = last_tail + SYNC_EVERY * (old_period + new_period);
  const uint32_t frame_us = TX_ADDR_US + 4u * (3u + sizeof beacon);
  uint32_t acquired_us = 0;
  *scans = 0;
  for (unsigned cycle_no = 1; ; cycle_no++) {
    const uint32_t now = last_tail + 700u + (cycle_no - 1u) * old_period;
    const uint32_t tail = now + old_period - 700u;
    ms_ticks = now / 1000u;
    uint32_t start = 0, end = 0;
    if (sy_discover_due(slots)) {
      sy_disc_ms = ms_ticks;
      (*scans)++;
      start = now;
      end = now + sy_discover_us();
    } else if (cycle_no % SYNC_EVERY == 0) {
      start = tail - 200u; end = tail + 600u;
    }
    if (end) {
      while (next_tail < start) next_tail += SYNC_EVERY * new_period;
      if (next_tail + frame_us < end) {
        acquired_us = next_tail - last_tail;
        ms_ticks = next_tail / 1000u;
        sy_heard(beacon, sizeof beacon, next_tail + TX_ADDR_US);
      }
    }
    sy_decide(slots, 1);
    if (acquired_us || sy_mode != SY_FOLLOW) break;
  }
  return !sy_lost && sy_mode == SY_FOLLOW && sy_period() == new_period ? acquired_us : 0;
}

static void test_sync_missed_period(void)
{
  unsigned scans;
  const uint32_t legacy = sync_missed_period(250, 5, 100, 150, &scans);
  CHECK(legacy && legacy <= 600000u && scans == 1,
        "single missed period change: recovered at %u us with %u scan(s)", legacy, scans);
  printf("  missed period change: reacquired after %u us with %u scan(s)\n", legacy, scans);
  sy_r8 = 100;
  CHECK(sy_period() == 11500u, "last heard period is 11500 us");
  CHECK(sy_discover_us() == 96200u, "recovery covers the stale interval plus period growth and RX guard");

  for (unsigned falling = 0; falling < 2; falling++) {
    const uint8_t from = falling ? 144 : 0, to = falling ? 0 : 144;
    unsigned grids = 0, recovered = 0, max_scans = 0;
    uint32_t worst = 0;
    for (uint8_t slots = 1; slots <= DML_SLOTS; slots++) {
      for (unsigned slot8 = 32; slot8 <= 255; slot8++) {
        if (slots * slot8 * 8u + 1152u + 700u > PERIOD_MAX_US) break;
        const uint32_t delay = sync_missed_period((uint8_t)slot8, slots, from, to, &scans);
        CHECK(delay && delay < SYNC_LOST_MS * 1000u,
              "dropped reserve JOIN %u -> %u us on %u x %u us grid: %u us, %u scan(s)",
              from * 8u, to * 8u, slots, slot8 * 8u, delay, scans);
        grids++;
        if (delay) recovered++;
        if (delay > worst) worst = delay;
        if (scans > max_scans) max_scans = scans;
      }
    }
    printf("  dropped reserve JOIN %u -> %u us: %u/%u grids reacquired, worst %u us, up to %u scan(s)\n",
           from * 8u, to * 8u, recovered, grids, worst, max_scans);
  }

  /* A fresh beacon suppresses a scan, and in a continuing drought an attempt is rate-limited. */
  sy_mode = SY_FOLLOW;
  sy_root_ms = 5000; sy_disc_ms = 5000;
  ms_ticks = 5092;
  CHECK(!sy_discover_due(5), "isolated missed beacon stays on the ordinary grid");
  ms_ticks = 5500;
  CHECK(sy_discover_due(5), "500 ms without a beacon starts a recovery scan");
  sy_disc_ms = ms_ticks;
  ms_ticks = 5999;
  CHECK(!sy_discover_due(5), "a recovery scan waits 500 ms before retry");
  ms_ticks = 6000;
  CHECK(sy_discover_due(5) && !sy_discover_due(0), "retry only with active devices");
  sy_r8 = 255;
  CHECK(sy_discover_us() == 103000u, "recovery is capped at the largest legal beacon interval plus RX guard");
  sy_mode = SY_ALONE;
  CHECK(sy_discover_us() == 22000u, "ordinary discovery still listens for 22 ms");
  sy_mode = SY_FOLLOW;
  sy_off = 1;
  CHECK(!sy_discover_due(5), "sync off suppresses recovery");
  sy_off = 0;
  ms_ticks = 7001;
  CHECK(!sy_discover_due(5), "expired follower proceeds to normal loss handling");
  sy_mode = SY_LEAD;
  CHECK(!sy_discover_due(5), "leader does not scan");
}

static void rank_hear(uint32_t base, uint8_t flags)
{
  uint8_t beacon[DML_JOIN_LEN_S] = { DML_JOIN };
  memcpy(beacon + 1, &base, sizeof base);
  beacon[30] = flags;
  if (flags & DML_SYNC_F_LEAD) { beacon[31] = 103; beacon[32] = 3; }
  sy_heard(beacon, sizeof beacon, 10000);
}

/* The lower-base follower also arrives at rank 1, with a fresh probe schedule. */
static void rank_contest(uint32_t lower)
{
  uint8_t lower_left = 0, lower_shift = 0;
  const uint32_t higher = net_base;
  for (unsigned turn = 0; turn < 140 && sy_rank == 1; turn++) {
    sy_cnt = 2;
    const uint8_t higher_left = sy_probe_left, higher_shift = sy_probe_shift;
    net_base = lower; sy_probe_left = lower_left; sy_probe_shift = lower_shift;
    int lower_tx, lower_rx;
    sy_schedule(&lower_tx, &lower_rx);
    lower_left = sy_probe_left; lower_shift = sy_probe_shift;
    net_base = higher; sy_probe_left = higher_left; sy_probe_shift = higher_shift;
    int tx, rx;
    sy_schedule(&tx, &rx);
    if (rx == SY_RX_SIBLING && lower_tx) {
      sy_sibling_rx = 1;
      rank_hear(lower, DML_SYNC_F_FOLLOW);
      sy_sibling_rx = 0;
    }
    ms_ticks += 32;
    rank_hear(sy_root, DML_SYNC_F_LEAD);
    sy_decide(3, 0);
  }
  CHECK(sy_rank == 2, "the higher base yields even when the initial probe phases match");
}

static void test_sync_follower_rank(void)
{
  const uint32_t root = 0x01010101u, lower = 0x01010105u, higher = 0x41010105u;
  memset(sy_peer, 0, sizeof sy_peer);
  ms_ticks = 1000; link_on = 1; sy_off = 0; sy_mode = SY_ALONE; net_base = higher;
  sy_probe_left = sy_probe_shift = sy_sibling_rx = 0;
  const uint32_t losses = sy_lost;
  rank_hear(root, DML_SYNC_F_LEAD);
  int tx, rx;
  for (unsigned turn = 0, last_tx = 0; turn < 64; turn++) {
    /* With two mains the follower still takes timing only from cycle 0 and
       advertises often enough to keep its entry at the leader. */
    for (sy_cnt = 0; sy_cnt < SYNC_EVERY; sy_cnt++) {
      sy_decide(3, 0);
      sy_schedule(&tx, &rx);
      if (sy_cnt == 0) {
        CHECK(!tx && rx == SY_RX_SYNC, "two mains: receive every leader beacon");
        rank_hear(root, DML_SYNC_F_LEAD);
      } else if (sy_cnt == 2) {
        CHECK(tx ? rx == SY_RX_NONE : rx == SY_RX_SIBLING, "two mains: only probe in own slot");
        CHECK(turn - last_tx <= 2, "two mains: no consecutive skipped JOINs");
        if (tx) last_tx = turn;
      } else CHECK(!tx && rx == SY_RX_NONE, "two mains: no other beacon or receive window");
    }
    ms_ticks += 32;
  }
  CHECK(sy_rank == 1 && sy_lost == losses, "two mains: keep rank and timing");
  sy_sibling_rx = 1;
  rank_hear(lower, 0);
  rank_hear(1, DML_SYNC_F_LEAD);
  sy_sibling_rx = 0;
  sy_decide(3, 0);
  CHECK(sy_rank == 1 && sy_root == root, "sibling windows ignore unrelated JOINs");
  sy_probe_left = sy_probe_shift = 0;
  rank_contest(lower);

  sy_cnt = 2; sy_schedule(&tx, &rx);
  CHECK(!tx && rx == SY_RX_SIBLING, "rank 2 listens in the lower follower's turn");
  for (unsigned turn = 0; turn < 250; turn++) {
    ms_ticks += 32;
    rank_hear(root, DML_SYNC_F_LEAD);
    sy_sibling_rx = 1;
    rank_hear(lower, DML_SYNC_F_FOLLOW);
    sy_sibling_rx = 0;
    sy_decide(3, 0);
  }
  CHECK(sy_rank == 2, "the lower slot's JOINs refresh rank through a cache lifetime");

  const uint32_t last_lower = ms_ticks;
  while (ms_ticks - last_lower < 10000u) {
    ms_ticks += 40;
    rank_hear(root, DML_SYNC_F_LEAD);
    sy_decide(3, 0);
  }
  CHECK(sy_rank == 1 && sy_mode == SY_FOLLOW, "ten seconds without a sibling frees its rank");
  rank_contest(lower);
  CHECK(sy_mode == SY_FOLLOW && sy_lost == losses, "returning sibling does not cost leader timing");
}

/* Run the main scheduler against a clocked radio. The last tracker loses every even reply. The test
   supplies POLLs/RESPs heard by the repeater and lets the real sv_need() build its replies. */
static uint8_t air_repeaters, air_slots, air_reply[1 + DML_MAXLEN];
static uint8_t air_cap[DML_SAT_MAX], air_dense, air_delivered;
static uint32_t air_launch, air_join, air_outside, air_reply_addr, air_reply_end;
static uint32_t air_needs[DML_SAT_MAX], air_need_end;
static uint8_t air_sibling[1 + DML_JOIN_LEN_S];
static uint32_t air_sibling_tx, air_sibling_rx;
static void air_need(const uint8_t *p, int len, uint32_t start, uint32_t end)
{
  air_needs[p[1]]++;
  air_need_end = end;
  air_cap[p[1]] = p[12];
  if (sy_in && (int32_t)(end - (t_c + sat_len - SAT_JOIN_US)) > 0) air_outside++;
  if (!(air_repeaters & (1u << p[1]))) return;

  const NRF_RADIO_Type radio = stub_radio;
  const NRF_TIMER_Type timer = stub_timer3;
  const NRF_PPI_Type ppi = stub_ppi;
  radio_step = NULL;
  const uint16_t want = (uint16_t)(p[10] | p[11] << 8);
  int k = DML_NEED_HDR;
  for (int i = 0; i < DML_SLOTS; i++) {
    kept_t *e = &kept[i][0];
    e->valid = 0;
    const int wanted = (want >> i) & 1;
    const uint8_t seq = wanted ? p[k++] : 0;
    if (!air_dense && (!wanted || i != air_slots - 1 || (cycle & 1u))) continue;
    const uint8_t reply[1 + DML_RESP_HDR + 8] = {
      (uint8_t)(DML_RESP_HDR + (air_dense ? 8 : 0)), DML_RESP, (uint8_t)i, seq, 0, 0, 0
    };
    memcpy(e->b, reply, sizeof reply);
    e->valid = 1; e->cyc = cycle; e->ms = ms_ticks; e->rssi = 45;
  }
  sv_id = p[1]; sv_cyc = cycle;
  if (sv_need(p, len, 45, start + TX_ADDR_US)) {
    memcpy(air_reply, sr_tx, sr_tx[0] + 1u);
    air_reply_addr = end + DML_SREP_TURN_US + TX_ADDR_US;
    air_reply_end = end + DML_SREP_TURN_US + HX_RAMP_US + 4u * (9u + air_reply[0]);
    if (sy_in && (int32_t)(air_reply_end - (t_c + sat_len - SAT_JOIN_US)) > 0) air_outside++;
  }
  stub_radio = radio;
  stub_timer3 = timer;
  stub_ppi = ppi;
}

static void repeater_air(void)
{
  const uint32_t now = stub_timer3.CC[0];
  if (stub_radio.TASKS_DISABLE) {
    stub_radio.TASKS_DISABLE = 0;
    stub_radio.EVENTS_DISABLED = 1;
  }
  if (stub_radio.TASKS_TXEN) {
    stub_radio.TASKS_TXEN = 0;
    if (stub_radio.PACKETPTR == (uint32_t)(uintptr_t)pkt_tx) air_join = now;
    else stub_timer3.CC[CC_LAUNCH] = now;
  }
  if (air_join) {
    if (now == air_join + TX_ADDR_US) {
      stub_timer3.CC[CC_ADDR] = now;
      stub_radio.EVENTS_ADDRESS = 1;
    }
    if (now == air_join + HX_RAMP_US + 4u * (9u + pkt_tx[0])) {
      stub_radio.EVENTS_DISABLED = 1;
      air_join = 0;
    }
  }
  if (air_sibling_tx && stub_radio.PACKETPTR == (uint32_t)(uintptr_t)pkt_rx &&
      stub_radio.FREQUENCY == DML_JOIN_CHANNEL && stub_radio.SHORTS == RADIO_SHORTS_READY_START_Msk) {
    if (stub_radio.TASKS_RXEN) {
      stub_radio.TASKS_RXEN = 0;
      air_sibling_rx = now;
    }
    const uint32_t addr = air_sibling_tx + TX_ADDR_US;
    if (air_sibling_rx && air_sibling_rx <= air_sibling_tx && now == addr + 4u * (3u + air_sibling[0])) {
      memcpy(pkt_rx, air_sibling, sizeof air_sibling);
      stub_timer3.CC[CC_ADDR] = addr;
      stub_radio.CRCSTATUS = stub_radio.EVENTS_END = 1;
      air_sibling_tx = 0;
    }
  }
  if (stub_radio.PACKETPTR != (uint32_t)(uintptr_t)hx_buf || stub_radio.EVENTS_CRCOK ||
      stub_radio.SHORTS != (RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk |
                            RADIO_SHORTS_ADDRESS_RSSISTART_Msk)) return;
  const uint8_t *p = hx_buf + 1;
  if (p[0] != DML_POLL && p[0] != DML_NEED) return;
  const uint32_t start = stub_timer3.CC[CC_LAUNCH];
  const uint32_t end = start + HX_RAMP_US + 4u * (9u + hx_buf[0]);
  if ((air_launch == start && air_delivered) || (int32_t)(now - end) < 0) return;
  stub_timer3.CC[CC_TXRDY] = start + HX_RAMP_US;
  stub_radio.EVENTS_TXREADY = 1;
  if (air_launch != start) {
    air_launch = start;
    air_delivered = 0; air_reply_end = 0;
    if (p[0] == DML_NEED) { air_need(p, hx_buf[0], start, end); radio_step = repeater_air; }
    else if (p[1] != air_slots - 1 || (p[3] & 1u)) {
      const uint8_t seq = (uint8_t)(((p[2] + 1u) & DML_F_SEQ_MASK) | (p[2] & DML_F_DSEQ));
      const uint8_t reply[] = { DML_RESP_HDR, DML_RESP, p[1], seq, 0, 0, 0 };
      memcpy(air_reply, reply, sizeof reply);
      air_reply_addr = end + 175u;
      air_reply_end = air_reply_addr + 4u * (3u + DML_RESP_HDR);
    }
  }
  if (!air_reply_end || (int32_t)(now - air_reply_addr) < 0) return;
  stub_radio.EVENTS_RXREADY = 1;
  stub_radio.EVENTS_ADDRESS = 1;
  stub_timer3.CC[CC_ADDR] = air_reply_addr;
  if ((int32_t)(now - air_reply_end) < 0) return;
  memcpy(hx_buf, air_reply, air_reply[0] + 1u);
  air_delivered = 1; stub_radio.EVENTS_CRCOK = 1;
}

static void repeater_main(uint8_t pinned, uint8_t present, int slots)
{
  const uint32_t start = 100000;
  reset_all(start);
  memset(sy_peer, 0, sizeof sy_peer);
  memset(sats, 0, sizeof sats); memset(rly, 0, sizeof rly); memset(loss16, 0, sizeof loss16);
  memset(sl, 0, sizeof sl); memset(&pairs, 0, sizeof pairs); memset(&sizing, 0, sizeof sizing);
  memset(ru_fast, 0, sizeof ru_fast); memset(ru_slow, 0, sizeof ru_slow);
  memset(ru_polls, 0, sizeof ru_polls); memset(ru_lost, 0, sizeof ru_lost); memset(ru_taken, 0, sizeof ru_taken);
  memset(ex_hist, 0, sizeof ex_hist); memset(kept, 0, sizeof kept);
  memset(&stub_radio, 0, sizeof stub_radio); memset(&stub_timer3, 0, sizeof stub_timer3);
  ru_ms = sizing_ms = last_join_ms = start;
  ru_on = ru_win_s = ru_backoff_s = ru_win_lost = ru_win_taken = 0;
  sy_off = sy_cnt = sy_n = sy_slot8 = sy_r8 = sy_next_r8 = sy_anchor_new = sy_sibling_rx = 0;
  sy_mode = SY_ALONE; net_base = 1; link_on = 1;
  sat_r = sat_next_ok = sat_auto = rc_state = rr_len = join_cyc = 0;
  sv_started = 1; sv_search = sv_coast_run = sv_auto = rq_new = rq_any = rq_out_len = 0;
  ex_budget = ex_cycles = ex_hn = 0; tmode_req = 3; test_drop_pct = test_skip = ghost = 0;
  pairs.r.sat_mask = sat_on = pinned; pairs.r.flags = ROLE_F_NO_AUTO; pairs_dirty = role_run = 0;
  for (int i = 0; i < slots; i++) {
    pairs.used |= 1u << i;
    pairs.radio[i] = 0x6A000026u;
    sl[i].active = 1; sl[i].last_resp_ms = start; sl[i].last_seq = 7;
  }
  t_c = stub_timer3.CC[0] = start * 1000u; cycle_len = 0;
  air_slots = (uint8_t)slots; air_repeaters = present;
  memset(air_needs, 0, sizeof air_needs);
  air_need_end = air_sibling_tx = air_sibling_rx = 0;
  memset(air_cap, 0, sizeof air_cap);
  air_dense = air_delivered = 0; air_join = air_launch = air_outside = 0;
  run_radio_clock = 1; radio_step = repeater_air;
}

/* A follower's JOIN gives the group six-slot test a 5.788 ms zero-reserve grid. */
static void repeater_peer(uint32_t base, uint8_t r8)
{
  uint8_t beacon[DML_JOIN_LEN_S] = { DML_JOIN };
  memcpy(beacon + 1, &base, sizeof base);
  beacon[28] = 106; beacon[29] = 6; beacon[30] = DML_SYNC_F_FOLLOW; beacon[34] = r8;
  sy_heard(beacon, sizeof beacon, t_c);
}

static void repeater_cycle(void)
{
  repeater_peer(2, 0);
  repeater_peer(3, 0);
  link_poll();
  ms_ticks = (t_c + cycle_len) / 1000u;
}

static void test_repeater_controls(uint8_t pinned)
{
  repeater_main(pinned, pinned, 6);
  const uint32_t start = ms_ticks;
  uint32_t relaying = 0, first_room = 0, first_relay = 0, trace = 2166136261u;
  uint32_t last_need[DML_SAT_MAX] = { 0 };
  uint8_t coast[DML_SAT_MAX] = { 0 };
  unsigned ix = 0, max_gap = 0; int searched = 0;
  while (ms_ticks - start < 12000u) {
    repeater_cycle();
    if (ru_on && !relaying) relaying = t_c / 1000u - start;
    if (sy_r8 && !first_room) first_room = t_c / 1000u - start;
    if (!first_relay && (sats[0].acc || sats[1].acc)) first_relay = t_c / 1000u - start;
    for (int sid = 0; sid < DML_SAT_MAX; sid++) {
      if (!ru_on || !((pinned >> sid) & 1) || air_needs[sid] != last_need[sid]) {
        coast[sid] = 0; last_need[sid] = air_needs[sid];
        continue;
      }
      /* Coast a cycle in the actual repeater state machine if this repeater missed its NEED. */
      const NRF_TIMER_Type timer = stub_timer3;
      const NRF_RADIO_Type radio = stub_radio;
      radio_step = NULL;
      sv_started = 1; sv_isr_ms = sv_heard_ms = ms_ticks; sp_phase = SP_RX;
      sv_search = 0; sv_coast_run = coast[sid]; sv_tcs = t_c; sv_period = cycle_len;
      stub_timer3.CC[0] = t_c + cycle_len - 59u;
      sat_poll();
      searched |= sv_search; coast[sid] = sv_coast_run;
      if (coast[sid] > max_gap) max_gap = coast[sid];
      stub_timer3 = timer; stub_radio = radio;
      radio_step = repeater_air;
    }
    trace = (trace ^ sy_need_r8) * 16777619u;
    trace = (trace ^ sy_r8) * 16777619u;
    trace = (trace ^ cycle_len) * 16777619u;
    trace = (trace ^ ru_on) * 16777619u;
    ix++;
  }
  printf("  control %s: %u cycles, relaying %u ms, reserve %u ms/%u us, first relay %u ms, trace %08x\n",
         pinned == 3 ? "two healthy" : pinned ? "healthy" : "none", ix, relaying, first_room, sy_r8 * 8u, first_relay, trace);
  CHECK(pinned ? ru_on && first_room && first_relay && !ru_backoff_s : !ru_on && !sy_r8 && !air_needs[0] && !air_needs[1],
        "%s control kept its expected relaying and reserve", pinned ? "healthy" : "no repeater");
  if (pinned) {
    printf("  healthy repeaters: at most %u cycles without a NEED while relaying starts or is on\n", max_gap);
    CHECK(max_gap < SV_COAST_MAX && !searched, "healthy repeater never returns to JOIN search while relaying");
  }
}

static void test_sync_absent_repeaters(void)
{
  repeater_main(1, 0, 6);
  const uint32_t start = ms_ticks, returned = start + 12000u;
  const uint32_t end = start + 38500u;
  satst_t followers[2] = { { .quiet = SAT_ABSENT_N }, { .quiet = SAT_ABSENT_N } };
  sats[0].quiet = SAT_ABSENT_N;                            /* start in the outage state */
  uint32_t demand = 0, room = 0, got[3] = { 0 }, backoff = 0;
  int zero_at_return = 0;
  while (ms_ticks < end) {
    if (!air_repeaters && ms_ticks >= returned) {
      zero_at_return = !ru_on && !sy_r8;
      air_repeaters = 1;
    }
    const uint32_t now = ms_ticks;
    repeater_cycle();
    if (ru_backoff_s && !backoff) backoff = now - start;
    if (air_repeaters && ru_on && !demand) demand = now - start;
    if (demand && sy_r8 && !room) room = now - start;
    if (sats[0].sreps && !got[0]) got[0] = now - start;
    if (ru_on) {
      const uint32_t after = stub_timer3.CC[0], slots_end = t_c + sy_n * slot_us;
      const satst_t leader = sats[0];
      const uint8_t leader_cycle = cycle;
      for (int i = 0; i < 2; i++) {
        sats[0] = followers[i];
        stub_timer3.CC[0] = slots_end - 30u;
        air_launch = 0;
        cycle = (uint8_t)(leader_cycle + 5u * (i + 1u));
        need_round(i == 0 ? 1 : 0, 3, slots_end, slots_end);
        followers[i] = sats[0];
        if (sats[0].sreps && !got[i + 1]) got[i + 1] = now - start;
      }
      cycle = leader_cycle;
      sats[0] = leader;
      stub_timer3.CC[0] = after;
    }
  }
  const uint32_t last = got[0] > got[1] ? got[0] : got[1];
  const uint32_t all = last > got[2] ? last : got[2];
  printf("  outage: backoff %u ms, return %u ms, demand %u ms, reserve %u ms, first SREPs %u/%u/%u ms\n",
         backoff, returned - start, demand, room, got[0], got[1], got[2]);
  CHECK(zero_at_return && backoff >= RU_USELESS_S * 1000u && demand > returned - start,
        "real useless/backoff logic returns to zero before the repeaters return");
  CHECK(room && room - demand <= 2u * SYNC_EVERY * PERIOD_MAX_US / 1000u,
        "reserve rises from zero within two JOIN intervals (%u to %u ms)", demand, room);
  CHECK(got[0] && got[1] && got[2] && all - room < 3000 && ru_on && !ru_backoff_s,
        "all three repeaters recover and relaying survives the next useless window: %u/%u/%u SREPs",
        sats[0].sreps, followers[0].sreps, followers[1].sreps);
  CHECK(!air_outside, "absent probes leave the JOIN window clear (%u overlaps)", air_outside);
}

/* Exercise a full 10-sequence NEED with only repeater 1 back, at the end of the late-POLL budget. */
static void test_repeater_probe_room(void)
{
  repeater_main(3, 0, DML_SLOTS);
  sats[0].quiet = sats[1].quiet = SAT_ABSENT_N;
  const uint32_t start = ms_ticks;
  while (ms_ticks - start < 1500u) repeater_cycle();
  const uint32_t slots_end = t_c + sy_n * slot_us;
  const uint16_t wanted = (uint16_t)((1u << DML_SLOTS) - 1u);
  air_dense = 1; air_repeaters = 2; air_outside = 0;
  cycle = SAT_ABSENT_EVERY / 2;
  stub_timer3.CC[0] = slots_end + 560u + 36u;             /* late POLL, then late on the CPU */
  need_round(wanted, wanted, slots_end + 560u, slots_end);
  CHECK(sat_absent(0) && !sat_absent(1) && air_cap[1] >= 31 && air_reply[0] >= 31 && !air_outside,
        "late 10-slot probe fits a 31-byte SREP from repeater 1 (cap %u, %u replies, %u overlaps)",
        air_cap[1], sats[1].sreps, air_outside);
  printf("  late 10-slot probe: %u us reserve, cap %u, %u SREPs\n", sy_r8 * 8u, air_cap[1], sats[1].sreps);

  /* With no reserve even the empty NEED would have to use the JOIN window. */
  sat_on = 1;
  sat_len = slots_end - t_c + SAT_JOIN_US;
  cycle = 0; stub_timer3.CC[0] = slots_end; air_outside = 0;
  need_round(0, wanted, slots_end, slots_end);
  CHECK(!air_outside, "a zero-reserve absent probe cannot transmit into JOIN (%u overlaps)", air_outside);
}

/* A dense late probe uses some of the early listen window. The lower sibling still starts at JOIN. */
static void test_repeater_probe_sibling(void)
{
  repeater_main(1, 1, DML_SLOTS);
  sats[0].quiet = SAT_ABSENT_N;
  const uint32_t root = 1, lower = 2;
  net_base = 3;
  rank_hear(root, DML_SYNC_F_LEAD);
  rank_hear(lower, DML_SYNC_F_FOLLOW);
  const uint32_t anchor = sy_anchor;
  ms_ticks++;
  sy_slot8 = 106; sy_n = DML_SLOTS; sy_r8 = 144; sy_cnt = 2; sy_in = 1;
  period_us = sat_len = sy_period();
  sy_decide(DML_SLOTS, 1);
  int tx, rx;
  sy_schedule(&tx, &rx);
  const uint32_t slots_end = t_c + sy_n * sy_slot8 * 8u;
  const uint32_t join = t_c + period_us - SAT_JOIN_US;
  const uint16_t wanted = (uint16_t)((1u << DML_SLOTS) - 1u);
  air_dense = 1;
  stub_timer3.CC[0] = slots_end + 596u;
  need_round(wanted, wanted, slots_end + 560u, slots_end);

  memset(air_sibling, 0, sizeof air_sibling);
  air_sibling[0] = DML_JOIN_LEN_S; air_sibling[1] = DML_JOIN; air_sibling[31] = DML_SYNC_F_FOLLOW;
  memcpy(air_sibling + 2, &lower, sizeof lower);
  air_sibling_tx = join;
  sy_window(tx, rx);
  const long margin = (long)(int32_t)(join - air_sibling_rx);
  printf("  sibling JOIN on probe cycle: SREP ends %u us before JOIN, RX starts %ld us before JOIN\n",
         join - air_reply_end, margin);
  CHECK(sats[0].sreps == 1 && !air_outside && rx == SY_RX_SIBLING && margin > 0 && margin < 200 &&
        sy_peer[1].base == lower && sy_peer[1].ms == ms_ticks && sy_rank == 2 && sy_anchor == anchor,
        "a late dense probe leaves time for a sibling JOIN and rank refresh");
}

/* Repeater 1 supplies the reserve and still has a NEED after the returning repeater's dense probe. */
static void test_repeater_mixed_probe(unsigned late, int fits)
{
  repeater_main(3, 3, DML_SLOTS);
  sats[0].quiet = SAT_ABSENT_N;
  max_resp = 100;                                            /* one healthy ID requests 864 us in step */
  const uint32_t reserve = (sat_reserve() + SAT_JOIN_US - SAT_TAIL_US + 7u) & ~7u;
  const uint32_t slots_end = t_c + 848u * DML_SLOTS;
  const uint16_t wanted = (uint16_t)((1u << DML_SLOTS) - 1u);
  sy_in = 1; sat_len = slots_end - t_c + reserve + SAT_JOIN_US;
  air_dense = 1; cycle = 0;
  stub_timer3.CC[0] = slots_end + 80u;
  need_round(wanted, wanted, slots_end + late, slots_end);
  printf("  mixed probe at +%u us: %u us reserve, ID 0 cap %u, %u SREPs, NEEDs %u/%u, %u overlaps\n",
         late, reserve, air_cap[0], sats[0].sreps, air_needs[0], air_needs[1], air_outside);
  CHECK(reserve == 864u && air_needs[0] == 1 && air_needs[1] == 1 && !sat_absent(1) && !air_outside,
        "mixed round schedules both NEEDs with the healthy repeater's reserve");
  CHECK(fits ? air_cap[0] == 31 && sats[0].sreps == 1 && !sat_absent(0) : air_cap[0] == 0 && sat_absent(0),
        "mixed 10-slot probe %s at +%u us", fits ? "recovers" : "waits for room", late);
}

/* With one short adaptive slot, a lost maximum-size answer can delay the NEED past its budget.
   A probe must have a chance on a different cycle even when the same tracker always loses on even cycles. */
static void test_repeater_probe_phase(void)
{
  repeater_main(1, 0, 1);
  sats[0].quiet = SAT_ABSENT_N;
  const uint32_t start = ms_ticks, back = start + 1500u;
  uint32_t recovered = 0;
  while (ms_ticks - start < 3000u) {
    const uint32_t now = ms_ticks;
    air_repeaters = now >= back;
    repeater_peer(2, 0);
    sy_peer[0].slot8 = 1; sy_peer[0].n = 1;
    ex_budget = 550;                                    /* a short measured slot, with a 250-byte answer limit */
    link_poll();
    ms_ticks = (t_c + cycle_len) / 1000u;
    if (sats[0].sreps && !recovered) recovered = now - back;
  }
  CHECK(recovered && recovered < 500u && !air_outside,
        "short adaptive slot: a phase with room for a probe recovers in under 500 ms (saw %u ms)", recovered);
  printf("  short-slot probe: %u ms after return, %u us slot, %u overlaps\n", recovered, slot_us, air_outside);
}

/* The command arrives after the leader has already announced its reserve for this cycle. */
static void test_repeater_late_command(void)
{
  repeater_main(1, 0, 1);
  sats[0].quiet = SAT_ABSENT_N;                              /* pinned but off phase on cycle 2 */
  cycle = 1;
  ex_budget = 624;                                          /* 744 us adaptive slot with a 250-byte cap */
  repeater_peer(2, 108);
  sy_peer[0].slot8 = 93; sy_peer[0].n = 1;
  sy_mode = SY_LEAD; sy_cnt = 1; sy_slot8 = 93; sy_n = 1; sy_r8 = 108;
  cycle_len = sy_period();
  stub_timer3.CC[0] = t_c + cycle_len - 100u;

  const uint8_t cmd[64] = { 0x43, 1, 1, 2, 0x01, 0x80 };
  uint8_t out[61] = { 0 }, status = 0;
  CHECK(link_cmd(cmd, out, &status) && !status && out[0] == 1 && !sats[1].quiet,
        "manager queues a command for disabled repeater 1 with fresh quiet state");
  link_poll();
  const uint32_t slots_end = t_c + slot_us;
  const uint32_t late = sl[0].poll_t + 4u * (9u + DML_POLL_HDR + sl[0].down_sent) +
                        400u + 4u * (9u + max_resp) - slots_end;
  CHECK(sy_in && sy_r8 * 8u == 864 && slot_us == 744 && max_resp == 250 && !sl[0].down_sent && late == 760,
        "late command fixture uses the announced 864 us reserve and a 760 us late-POLL guard (got %u us)", late);
  const long overrun = air_need_end ? (long)(int32_t)(air_need_end - sy_tail) : 0;
  printf("  late command to disabled ID 1: %u NEEDs, %ld us into JOIN\n", air_needs[1], overrun);
  CHECK(rc_state == 1 && !air_needs[0] && !air_needs[1] && !air_outside,
        "late command waits for the next cycle (%u NEEDs, %ld us into JOIN)", air_needs[1], overrun);
}

static void test_repeater_cold_command(void)
{
  repeater_main(1, 1, 6);
  repeater_cycle();
  const uint32_t start = ms_ticks;
  uint8_t cmd[64] = { 0x43, 1, 0, 2, 0x01, 0x80 }, out[61] = { 0 }, status = 0;
  CHECK(sy_mode == SY_LEAD && !sy_r8 && link_cmd(cmd, out, &status) && !status && out[0] == 1,
        "manager queues a repeater info query on a leader at reserve zero");
  const uint8_t seq = out[1];
  uint8_t info[64] = { 0x01, 0x80, 0, 'O', 'H', 'D', 'G' }, request[64];
  int length = 0;
  cmd[2] = 0xFF; cmd[3] = 0;
  do {
    repeater_cycle();
    if (link_remote_take(request) == 2 && request[0] == 0x01 && request[1] == 0x80)
      link_remote_reply(info, sizeof info);
    link_cmd(cmd, out, &status);
    if (out[0] == 2 && out[1] == seq) length = out[2];
  } while (!length && ms_ticks - start < 3000u);
  CHECK(length == sizeof info && !memcmp(out + 3, info, 58) && ms_ticks - start < 3000u,
        "manager gets the repeater info reply in under 3000 ms (%u ms, %d bytes)", ms_ticks - start, length);
  cmd[3] = 58;
  CHECK(link_cmd(cmd, out, &status) && !memcmp(out + 3, info + 58, 6), "manager can read the rest of that reply");
  printf("  cold manager info: %u ms, %d bytes\n", ms_ticks - start, length);
}

static void test_repeater_restart(void)
{
  repeater_main(1, 1, 6);
  const uint8_t healthy = (uint8_t)((sat_reserve() + SAT_JOIN_US - SAT_TAIL_US + 7u) / 8u);
  CHECK(!sy_r8, "restarted leader starts at zero reserve");
  repeater_peer(2, healthy);
  link_poll();
  CHECK(sy_mode == SY_LEAD && sy_r8 == healthy,
        "restarted leader takes its healthy follower's full reserve on the first cycle");

  /* The follower's local demand goes into its JOIN even if the leader still announces zero. */
  repeater_main(1, 0, 6);
  net_base = 2; sats[0].quiet = SAT_ABSENT_N;
  uint8_t lead[DML_JOIN_LEN_S] = { DML_JOIN, 1 };
  lead[28] = lead[31] = 106; lead[29] = lead[32] = 6; lead[30] = DML_SYNC_F_LEAD;
  const uint32_t start = ms_ticks;
  for (unsigned i = 0; ms_ticks - start < 1500u; i++) {
    if (i % SYNC_EVERY == 0) sy_heard(lead, sizeof lead, t_c + cycle_len - SAT_JOIN_US + TX_ADDR_US);
    link_poll();
    ms_ticks = (t_c + cycle_len) / 1000u;
  }
  uint8_t follow[DML_JOIN_LEN_S];
  memcpy(follow, pkt_tx + 1, sizeof follow);
  CHECK(sy_mode == SY_FOLLOW && !sy_r8 && follow[30] == DML_SYNC_F_FOLLOW && follow[34] > 0,
        "absent follower requests probe reserve even at shared zero (advertises %u us)", follow[34] * 8u);

  repeater_main(1, 0, 6);
  sy_heard(follow, sizeof follow, t_c);
  link_poll();
  CHECK(sy_mode == SY_LEAD && sy_r8 && sy_r8 == follow[34],
        "restarted leader takes the absent follower's entire probe reserve on its first cycle (got %u us)", sy_r8 * 8u);
  printf("  leader restart: first cycle reserve %u us (healthy), %u us (absent follower)\n",
         healthy * 8u, sy_r8 * 8u);
}

int main(void)
{
  test_master_equal(0, 20000);
  test_master_equal(1, 20000);
  printf("  all 16: 2 x 20000 rounds against master's rule\n");
  test_home_random(0x00FF, 5000);
  test_home_random(0xFF00, 5000);
  test_home_random(0x5555, 2000);
  test_home_random(0x7FFF, 2000);
  test_home_random(0x001F, 3000);   /* the three-dongle split: 5 + 5 + 6 */
  test_home_random(0x03E0, 3000);
  test_home_random(0xFC00, 3000);
  test_home_random(0x000F, 3000);   /* the four-dongle split: 4 each */
  test_home_random(0xF000, 3000);
  test_fixed();
  test_tuning();
  test_repeater_mode();
  test_repeater_target();
  test_sync_cycle();
  test_sync_missed_period();
  test_sync_follower_rank();
  test_repeater_controls(0);
  test_repeater_controls(1);
  test_repeater_controls(3);
  test_sync_absent_repeaters();
  test_repeater_probe_room();
  test_repeater_probe_sibling();
  test_repeater_mixed_probe(112, 1);
  test_repeater_mixed_probe(120, 0);
  test_repeater_probe_phase();
  test_repeater_late_command();
  test_repeater_cold_command();
  test_repeater_restart();
  radio_step = NULL; run_radio_clock = 0;
  printf("hop_test: %d checks, %d failed\n", checks, fails);
  return fails != 0;
}
