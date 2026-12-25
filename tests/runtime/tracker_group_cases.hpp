#pragma once

// Shared inputs and independent, fixed-rate oracle for the filter and the
// DriverPose callback harnesses. C is a Tracking A at 80 ms light age, which
// no longer starts failover. D coasts at 240 ms. Gap is a 40 ms setup poll.
namespace occlusion {
enum Kind { F, C, D, X, R, U, T, Gap };
constexpr int kCells = 7 * 6;
constexpr const char* kRules[] = {"AAAAAA", "PPPPPP", "BPPPBP", "BLLLBL", "HHHHHA", "AAAAAA", "KHHHHA"};
constexpr bool Lit(int k) { return k == F || k == R || k == T || k == U; }

struct Expect {
  bool learned, secondary, waiting, timedOut;
};

// At 100 Hz poll 7 completes 60 ms, poll 301 completes three seconds.
// Only the test inputs advance the oracle, never the filter's status.
template <class Poll, class Reset>
bool Transition(int from, int to, bool disputed, Poll poll, Reset reset) {
  bool learned = false, leftLit = true, rightLit = true, onB = false;
  int returning = 0, steps = 0, pairs = 0;
  bool pairedTraining = false;
  auto tick = [&](int left, int right, bool training = false) {
    ++steps;
    leftLit = Lit(left);
    rightLit = Lit(right);
    const bool back = leftLit && onB;
    // A stale Tracking A cannot start failover, but a carrying B keeps
    // bridging it until A is fresh again, as in row D.
    const char rule = left == Gap ? 'P' : kRules[back ? T : left == C && onB ? D : left][right];
    if (back && rightLit) ++returning;
    else returning = 0;
    // The injected 160 mm step also breaks B continuity on entry.
    if (right == X || right == D || (pairedTraining && !training && disputed && rightLit)) pairs = 0;
    pairedTraining = training && leftLit && rightLit;
    if (leftLit && rightLit) pairs = disputed && !training ? 0 : pairs + 1;
    const bool wait = rule == 'K' && pairs >= 3 && returning <= 6;
    onB = learned && pairs >= 3 && (rule == 'B' || wait);
    poll(left, right, training, Expect{learned, onB, wait, false});
  };
  auto cell = [&](int id) {
    const int l = id / 6, r = id % 6;
    const bool need = l != U && r != U;
    // Rebuild eligibility before attempting an actual return from B.
    if (l == T && learned && pairs < 3)
      for (int i = 0; i < 3; ++i) tick(F, F, true);
    if (l == T && (r == U || r == R)) {
      // A fresh B cannot be both the continuing carrier and just
      // reconnected/unlearned. Exercise the boundary from a real wait.
      if (!learned) {
        for (int i = 0; i < 65; ++i) tick(F, F, true);
        learned = true;
      }
      tick(X, F, true);
      tick(T, F);
      if (r == R) tick(F, C);
    }
    if (learned && !need) {
      reset();
      learned = onB = false;
      pairs = 0;
      tick(U, U, true);
    }
    if (!learned && need) {
      for (int i = 0; i < 65; ++i) tick(F, F, true);
      learned = true;
    }
    if (l == T && r != U && r != R) {
      if (!onB) tick(X, F, true);
    } else {
      if (onB && (l == F || l == R)) tick(F, C);
      if ((l == R && leftLit) || (r == R && rightLit) ||
          (l == F && !leftLit) || (r == F && !rightLit))
        tick(l == R ? Gap : F, r == R ? C : F);
    }
    tick(l, r);
  };
  tick(U, U, true);
  cell(from);
  const int before = steps;
  cell(to);
  const bool direct = steps == before + 1;
  // Include the full glide even on immediate release on a 160 mm dispute.
  for (int i = 0; i < 315; ++i) tick(F, F, !learned);
  return direct;
}
}  // namespace occlusion
