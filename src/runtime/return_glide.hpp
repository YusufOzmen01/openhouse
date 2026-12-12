#pragma once

#include <algorithm>

#include <Eigen/Core>

namespace lh::runtime {

struct ReturnGlide {
  Eigen::Vector3d from;
  double start, duration;

  // Minimum jerk: position, slope and curvature join smoothly at both ends.
  double Weight(double now) const {
    const double u = std::clamp((now - start) / duration, 0.0, 1.0);
    return u * u * u * (10 + u * (-15 + 6 * u));
  }
  bool Ended(double now) const { return now >= start + duration; }
};

}  // namespace lh::runtime
