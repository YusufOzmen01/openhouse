/* A light sensor gone bad sends thousands of 1-3 us pulses a second, 5-25 us apart (seen on Tundra trackers). They
 * filled the tracker's queue, so its IMU came late and real light was dropped, and the hits that did arrive kept it
 * losing tracking. The radio leaves such a sensor out before the queue and the codec: 'q' frames (doorman_codec.h)
 * go on with the other sensors' records, and nothing changes on the air.
 *
 * Counted per sensor: pulses within 100 us of its previous one. A good sensor has few (a sweep and a sync are ms
 * apart; bursts of reflections end within a window). A sensor is left out after DMF_TRIP of them in each of two
 * windows in a row, unless several others have as many: then it's the light, not a sensor. It's back after
 * DMF_CALM windows without. */
#pragma once
#include <stdint.h>
#include <string.h>

#define DMF_WINDOW_US 250000u
#define DMF_TRIP      200          /* close pulses in a window */
#define DMF_CALM_MAX  10           /* a window with at most this many is calm */
#define DMF_CALM      40           /* calm windows until it's back: 10 s */
#define DMF_CLOSE     300u         /* 100 us, in 16 ticks of 48 MHz */

typedef struct {
  uint32_t start;                  /* us, the window's */
  uint32_t out, over;              /* sensors left out; over the limit in the last window */
  uint16_t last[32];               /* last pulse, in 16 ticks (wraps every 22 ms: a chance hit is ~1 %) */
  uint8_t n[32];                   /* close pulses in this window (to 255) */
  uint8_t calm;                    /* calm windows in a row, of every sensor left out */
} dmf_t;

static inline void dmf_window(dmf_t *s, uint32_t now)
{
  uint32_t over = 0, busy = 0;
  if (now - s->start < 2 * DMF_WINDOW_US) {                /* (longer: no light since, it counts as calm) */
    for (int i = 0; i < 32; i++) {
      if (s->n[i] > DMF_CALM_MAX) busy |= 1u << i;
      if (s->n[i] < DMF_TRIP || (s->out >> i & 1)) continue;
      int others = 0;
      for (int k = 0; k < 32 && others <= 2; k++) others += k != i && !(s->out >> k & 1) && s->n[k] >= s->n[i] / 4;
      if (others <= 2) over |= 1u << i;
    }
  }
  s->out |= over & s->over;
  s->over = over;
  if (!s->out || (busy & s->out)) s->calm = 0;
  else if (++s->calm >= DMF_CALM) { s->out = 0; s->calm = 0; }
  memset(s->n, 0, sizeof s->n);
  s->start = now;
}

/* A 'q' frame from the main MCU: out[] gets it without the bad sensors' records (out may be f). Its new length, 0:
   nothing left. now: us. */
static inline int dmf_filter(dmf_t *s, const uint8_t *f, int n, uint8_t *out, uint32_t now)
{
  if (now - s->start >= DMF_WINDOW_US) dmf_window(s, now);
  int m = 1;
  out[0] = f[0];
  for (int i = 1; i + 8 <= n; i += 8) {
    const uint8_t *e = f + i;
    const uint8_t k = e[0];
    if (k < 32) {                                          /* (0xFF: a sync record, kept) */
      const uint16_t t = (uint16_t)((uint32_t)e[4] >> 4 | (uint32_t)e[5] << 4 | (uint32_t)e[6] << 12);
      if ((uint16_t)(t - s->last[k] + DMF_CLOSE) <= 2 * DMF_CLOSE && s->n[k] < 255) s->n[k]++;
      s->last[k] = t;
      if (s->out >> k & 1) continue;
    }
    if (out + m != e) memmove(out + m, e, 8);
    m += 8;
  }
  return m > 1 ? m : 0;
}
