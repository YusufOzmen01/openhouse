#include <assert.h>
#include "../dongle-fw/src/wired_sync.h"

int main(void)
{
  for (unsigned i = 0; i < 8; ++i) {
    const int valid = i == 1 || i == 3 || i == 4;
    uint32_t pins = ~(((i & 1u) << 2) | ((i & 2u) << 3) | ((i & 4u) << 4));
    assert(wire_strap_id(pins, pins ^ ~0x54u) == (valid ? i : 0));
    for (unsigned bit = 2; bit <= 6; bit += 2)
      assert(!wire_strap_id(pins ^ (1u << bit), pins));
    assert(wire_allowed(i, WS_OFF) == valid);
    assert(wire_allowed(i, WS_HYBRID) == valid);
    for (unsigned mode = 1; mode < WS_HYBRID; ++mode) assert(!wire_allowed(i, mode));
    assert(!wire_allowed(i, 7));
  }
  assert(wire_source_ok(1, 42, 42) && wire_source_ok(3, 1, 42));
  assert(!wire_source_ok(1, 1, 42) && !wire_source_ok(4, 42, 42));
  assert(!wire_source_ok(3, 42, 0));
  for (int e = -900; e <= 900; ++e) {
    uint32_t edge = 0u - 500u + WS_DELAY_US;
    assert(wire_phase(1500u + e, edge, 2000, 1900) == e);
    assert(wire_phase(3500u + e, edge, 2000, 2000) == e);
  }
  assert(wire_group_ok(1, 17, 17, 3));
  assert(wire_group_ok(3, 3, 17, 3));
  assert(wire_group_ok(4, 4, 17, 3));
  assert(!wire_group_ok(4, 3, 17, 3));
  assert(!wire_group_ok(3, 3, 3, 3));
  assert(!wire_group_ok(2, 2, 17, 3));
  assert(!wire_group_ok(1, 17, 17, 0));
  assert(wire_agrees(-5, 1992, 2000));
  assert(wire_agrees(8, -40, 2000));
  assert(!wire_agrees(8, -41, 2000));
  for (int e = -64; e <= 64; ++e) {
    int c = wire_hybrid_trim(e);
    assert(!c == (e >= -2 && e <= 2));
    assert(c == -wire_hybrid_trim(-e));
    assert(!c || (e*c < 0 && (e+c)*(e+c) < e*e));
  }
  for (int sign = -1; sign <= 1; sign += 2) {
    int phase = sign * 64, changes = 0;
    for (int i = 0; i < 20000; ++i) {
      int c = wire_hybrid_trim(phase + (i & 1));
      phase += c;
      if (c) changes++;
      if (i % 100 == 0) phase += sign;
      if (i > 10) assert(phase >= -4 && phase <= 4);
    }
    assert(changes < 120);
  }
  wire_state s = {.last = 0u - 100u, .have = 1, .good = 3};
  wire_expire(&s, 5900u, 2000u);
  assert(s.have);
  wire_expire(&s, 5901u, 2000u);
  assert(!s.have && !s.good);
}
