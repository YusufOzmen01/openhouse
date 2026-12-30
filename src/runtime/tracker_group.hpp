#pragma once

#include "lh/session.hpp"

namespace lh::runtime {

// The host sees physical A in Shadow even while the candidate is on B.
// Keep the mode boundary independent of that simulated display history.
class ModeGlide {
 public:
  bool Apply(DeviceUpdate& output, double now, bool fused);

 private:
  friend class TrackerGroup;
  Pose displayed_;
  std::array<double, 3> velocity_{}, gyro_{};
  double lastPoll_ = -1;
  bool fused_ = false, active_ = false;
};

// World-space IMU poses in, primary IMU pose out. State belongs to one ordered
// pair for one session. No device, clock, logging or settings dependencies.
class TrackerGroup {
 public:
  struct Status {
    bool confirmed = false, learned = false, relearning = false, calibratedNow = false, shifted = false, conflict = false;
    double offset = 0, distance = -1, degrees = -1;
    // The physical carrier is exclusive, even while closing a display error.
    double primary = 0, secondary = 0;
    // Waiting uses B only during confirmed primary reacquisition. A forced release
    // pulses once, even when closing the display error takes many polls.
    bool returning = false, waiting = false, returnTimedOut = false;
    const char* Carrier() const { return secondary ? "second" : primary ? "primary" : "lost"; }
  };

  // now is the host poll time. The returned pose is dated at its carrier
  // sample so that the host can apply its own prediction exactly once.
  DeviceUpdate Present(const DeviceUpdate& primary, const DeviceUpdate& secondary, double now,
                       bool hidesInvalid, bool settled = true);
  // A host may still be holding a physical sample from before Fused.
  void SetHeldPose(const Pose& pose) {
    if (!held_) return;
    // A valid hold (including the hide grace period) interrupts hidden time.
    published_ = lastSample_ = pose;
    hiddenSince_ = -1;
  }
  void EnterFused(const ModeGlide& host);
  void Relearn();
  // Unlike an explicit relearn, changed geometry revokes B immediately.
  void InvalidateCalibration();
  const Pose& SecondaryFromPrimary() const { return secondaryFromPrimary_; }
  void CheckSecondary(const DeviceUpdate& secondary, double now);
  bool Stopped() const { return stopped_; }
  const Status& State() const { return state_; }
  // No estimate is kept, so the next learn needs both members to turn
  // together. A relearn or changed geometry keeps the estimate.
  bool NeedsFirstLearn() const { return !state_.learned && !reconfirming_; }

 private:
  Status state_;
  Pose secondaryFromPrimary_, lastTarget_, published_, lastSample_;
  std::array<double, 3> velocity_{}, gyro_{};
  bool reconfirming_ = false;
  bool stopped_ = false, visible_ = false, held_ = false, pending_ = false;
  double lastDate_ = -1;
  double lastPoll_ = -1, freshSince_ = -1, coastSince_ = -1, hiddenSince_ = -1;
  double returnedAt_ = -1, agreeSince_ = -1;
  // Last three independent both-fresh observations in B's frame.
  std::array<Pose, 3> evidence_{};
  size_t samples_ = 0;
  double dateA_ = -1, dateB_ = -1;
  uint64_t revision_ = 0, secondaryEpoch_ = 0, secondaryUpdates_ = 0;
  bool paired_ = false;
  Pose pairedB_;
  std::array<double, 3> pairedVelocity_{}, pairedGyro_{};
  Pose anchor_, candidate_;
  double stableSince_ = -1;
  unsigned observations_ = 0;
  // Both members' world orientations when the stable window began, and how
  // far each has turned from it since.
  Pose turnFromA_, turnFromB_;
  double turnA_ = 0, turnB_ = 0;
  void Observe(const Pose& relative, const Pose& a, const Pose& b, double now, double dt);
};

}  // namespace lh::runtime
