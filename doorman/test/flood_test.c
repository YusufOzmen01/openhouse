/* doorman_flood.h: a light sensor gone bad is left out of the 'q' frames, good ones never are. */
#include <stdio.h>
#include <stdlib.h>
#include "doorman_flood.h"

static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

static dmf_t s;
static long in[33], got[33];
static uint8_t fr[57]; static int fn = 1;
static void flush(double t)
{
  uint8_t o[57];
  if (fn == 1) return;
  const int m = dmf_filter(&s, fr, fn, o, (uint32_t)(uint64_t)(t * 1e6));
  CHECK(m == 0 || (m > 1 && (m - 1) % 8 == 0 && m <= fn && o[0] == 'q'), "length %d of %d", m, fn);
  for (int i = 1; i < m; i += 8) {
    got[o[i] < 32 ? o[i] : 32]++;
    CHECK(o[i + 1] == 0x5A && o[i + 2] == o[i], "record whole");
  }
  fn = 1;
}
static void rec(uint8_t k, double t)
{
  uint8_t *e = fr + fn;
  const uint32_t tk = (uint32_t)(uint64_t)(t * 48e6);
  e[0] = k; e[1] = 0x5A; e[2] = k; e[3] = 0; e[4] = (uint8_t)tk; e[5] = (uint8_t)(tk >> 8); e[6] = (uint8_t)(tk >> 16); e[7] = (uint8_t)(tk >> 24);
  fr[0] = 'q'; fn += 8; in[k < 32 ? k : 32]++;
  if (fn == 57) flush(t);
}
/* seconds of light: 120 Hz sweeps on sensors 1..good, each hit with a reflection 40 us later, and a sync record;
   sensors in `bad` send a pulse every 20 us of the first `duty` of each cycle. */
static double run(double t, double seconds, int good, uint32_t bad, double duty)
{
  const double end = t + seconds, cycle = 1 / 120.0;
  memset(in, 0, sizeof in); memset(got, 0, sizeof got);
  for (; t < end; t += cycle) {
    rec(0xFF, t);
    for (int k = 1; k <= good; k++) { rec((uint8_t)k, t + 0.002 + k * 1e-5); rec((uint8_t)k, t + 0.00204 + k * 1e-5); }
    for (int k = 0; k < 32; k++) if (bad >> k & 1) for (double u = 0; u < duty * cycle; u += 20e-6) rec((uint8_t)k, t + 0.003 + u);
    flush(t + cycle);
  }
  return t;
}

int main(void)
{
  double t = 89.0;   /* the tick count wraps on the way (89.5 s) */
  t = run(t, 20, 18, 0, 0);
  CHECK(s.out == 0, "a good tracker: out %08X", (unsigned)s.out);
  for (int k = 0; k <= 32; k++) CHECK(in[k] == got[k], "a good tracker: sensor %d %ld of %ld", k, got[k], in[k]);

  t = run(t, 1, 18, 1, 0.1);
  CHECK(s.out == 1, "sensor 0 floods: out %08X", (unsigned)s.out);
  t = run(t, 10, 18, 1, 0.1);
  CHECK(got[0] == 0, "none of its pulses go on: %ld", got[0]);
  for (int k = 1; k <= 32; k++) CHECK(in[k] == got[k], "the others do: sensor %d %ld of %ld", k, got[k], in[k]);

  t = run(t, 9, 18, 0, 0);
  CHECK(s.out == 1, "still out after 9 s");
  t = run(t, 2, 18, 0, 0);
  CHECK(s.out == 0, "back after 10 calm seconds");

  t = run(t, 0.2, 18, 1, 0.3); t = run(t, 5, 18, 0, 0);
  CHECK(s.out == 0, "a short burst isn't a bad sensor");

  t = run(t, 5, 18, 0xF0, 0.1);
  CHECK(s.out == 0, "four sensors at once: the light, not a sensor: out %08X", (unsigned)s.out);
  t = run(t, 5, 10, 0x80000001u, 0.1);
  CHECK(s.out == 0x80000001u, "two bad sensors: out %08X", (unsigned)s.out);

  t += 60;                                                  /* off for a minute */
  t = run(t, 11, 18, 0, 0);
  CHECK(s.out == 0, "back after a pause");
  printf("flood_test: %d checks, %d failed\n", checks, failed);
  return failed != 0;
}
