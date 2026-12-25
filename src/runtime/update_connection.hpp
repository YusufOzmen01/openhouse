#pragma once

#include "lh/session.hpp"

namespace lh::runtime {
// Keep the physical one-second timeout shared by groups-off and Shadow.
// Neither preinitialization nor an actual detach supplies a fallback.
inline void ApplyConnection(DeviceUpdate& u, bool preinit, bool attached, double silence) {
  u.connected = preinit || (attached && silence < 1.);
  u.deliveryStalled = attached && u.enabled && !u.connected;
  u.stalledPoseValid = u.deliveryStalled && u.pose.valid;
  if (!u.connected || !u.enabled || preinit) {
    u.pose.state = TrackingState::Disconnected;
    u.pose.valid = false;
    u.pose.result = TrackingResult::Uninitialized;
  }
}
}  // namespace lh::runtime
