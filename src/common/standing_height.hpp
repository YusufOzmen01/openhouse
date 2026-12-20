#pragma once

#include <algorithm>

namespace lh {

// The headset's eye height once it has been upright (within 10 degrees) and still (within 3 cm) for 2 s: Add returns
// the middle of that run on every call while it lasts, else 0. An up component of 0 (no pose, a failed gate) ends the
// run, so a still stretch can't carry across a gap.
class StandingHeight {
 public:
  double Add(double t, double eyeY, double upY) {
    if (upY < 0.98481) { running_ = false; return 0; }  // cos 10 deg: looking up raises the eyes about 1.3 cm
    if (!running_ || std::max(hi_, eyeY) - std::min(lo_, eyeY) >= 0.03) running_ = true, since_ = t, lo_ = hi_ = eyeY;
    lo_ = std::min(lo_, eyeY), hi_ = std::max(hi_, eyeY);
    return t - since_ >= 2 ? (lo_ + hi_) / 2 : 0;
  }

 private:
  bool running_ = false;
  double since_ = 0, lo_ = 0, hi_ = 0;
};

}  // namespace lh
