#pragma once

#include "lh/session.hpp"

namespace lh::openvr {

inline bool PoseSampleChanged(const DevicePose& sample, double publishedTime, const Pose& published) {
  return sample.hostTime != publishedTime ||
         (sample.valid && sample.recoveryGlideSeconds > 0 &&
          (sample.worldFromImu.position != published.position ||
           sample.worldFromImu.orientation != published.orientation));
}

}  // namespace lh::openvr
