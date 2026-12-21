/* SW3 phase monitor. All times are 1 MHz TIMER3 ticks, modulo 2^32.
   A capture register holds only the newest edge. Never interpret a missed
   edge as a request to lengthen the RF schedule. */
#pragma once
#include <stdint.h>

enum { WS_OFF = 0, WS_HYBRID = 6 };
typedef struct {
  uint32_t last, interval, samples, rejected, trims;
  int32_t error;
  uint8_t have, good;
} wire_state;

static inline int wire_allowed(unsigned id, unsigned mode)
{
  return (mode == WS_OFF || mode == WS_HYBRID) && (id == 1 || id == 3 || id == 4);
}

/* Active-low P0.02, P0.04, P0.06. Both samples must agree on a known
   SW3 radio ID. Other bits on the port can change during sampling. */
static inline unsigned wire_strap_id(uint32_t first, uint32_t last)
{
  if ((first ^ last) & 0x54u) return 0;
  uint32_t low = ~last;
  unsigned id = ((low >> 2) & 1u) | ((low >> 3) & 2u) | ((low >> 4) & 4u);
  return wire_allowed(id, WS_HYBRID) ? id : 0;
}

static inline void wire_expire(wire_state *s, uint32_t now, uint32_t period)
{
  if (s->have && now - s->last > 3 * period) {
    s->have = s->good = 0;
    s->interval = 0;
    s->error = 0;
  }
}

/* A known offset lets even a late planning pass arm the compare. It is
   shorter than the first poll, and the leader services every JOIN tail. */
#define WS_DELAY_US 240u

static inline int wire_source_ok(unsigned id, uint32_t own, uint32_t leader)
{
  return leader && ((id == 1) == (own == leader));
}

/* The last edge is normally from the preceding cycle. The period just
   completed can differ from the one the leader announced for this cycle.
   Project using that old period, never the possibly doubled capture delta. */
static inline int32_t wire_phase(uint32_t start, uint32_t edge, uint32_t previous, uint32_t period)
{
  int32_t p = (int32_t)period;
  int32_t m = (int32_t)(start - (edge - WS_DELAY_US + previous)) % p;
  if (m < -p / 2) m += p;
  if (m >= p / 2) m -= p;
  return m;
}

#define WS_SAVE 0xa5u
#define WS_MAGIC 0x33575348u
#define WS_FAIL_MS 1200u
static inline int wire_group_ok(unsigned id, uint32_t own, uint32_t master, uint32_t backup)
{
  return wire_allowed(id, WS_HYBRID) && master && backup && master != backup &&
         wire_source_ok(id, own, master) && ((id == 3) == (own == backup));
}

static inline int wire_agrees(int32_t phase, int32_t rf, uint32_t period)
{
  int32_t d = (phase - rf) % (int32_t)period;
  if (d < 0) d = -d;
  return d <= 48 || (uint32_t)d + 48 >= period;
}

/* Hybrid only. A 1 MHz capture can alternate between adjacent ticks.
   Keep the clock running unchanged inside the band. Outside it, move
   halfway back (round towards centre). */
#define WS_BAND_US 2u
static inline int32_t wire_hybrid_trim(int32_t error)
{
  if (error >= -(int32_t)WS_BAND_US && error <= (int32_t)WS_BAND_US) return 0;
  return (error < 0 ? 1 - error : -1 - error) / 2;
}
