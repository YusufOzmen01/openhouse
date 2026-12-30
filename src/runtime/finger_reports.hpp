#pragma once
#include "lh/session.hpp"
#include "lh/types.hpp"

namespace lh::runtime {

// Private to the statically linked runtime and driver. Arrival time is in HostNow's clock.
struct FingerReport {
  uint64_t sequence;
  double time;
  std::array<double, 4> proximity;
  double trigger, grip;
  bool click, triggerTouch, a, b, stick, pad, system, triggerUnknown;
};

// Wireless trigger changes can arrive separately from A1 while public inputs are disabled.
struct FingerTrigger {
  uint8_t travel = 0;
  bool click = false;
  bool travelUnknown = true, clickUnknown = true;
};

struct FingerBatch {
  std::array<FingerReport, 64> reports;
  size_t count = 0;
  bool overflow = false;

  void Push(const ControllerInput& s, FingerTrigger trigger, uint64_t sequence, double time) {
    if (count == reports.size()) { overflow = true; return; }
    reports[count++] = {sequence, time, {s.fingerIndex, s.fingerMiddle, s.fingerRing, s.fingerPinky},
                        trigger.travel / 255.0, s.gripForce, trigger.click, s.triggerTouch, s.aTouch, s.bTouch,
                        s.thumbstickTouch, s.trackpadTouch, s.systemTouch, trigger.travelUnknown || trigger.clickUnknown};
  }
};

struct FingerConnection {
  uint64_t epoch = 0;
  bool attached = false, ready = false, identityUnconfirmed = false;
  bool operator==(const FingerConnection&) const = default;

  // A button and a later A1 can share one IMU timestamp, so the action cache can lag.
  const ControllerInput& SkeletonInput(const DeviceUpdate& update, const ControllerInput& cached, bool experimental) const {
    return experimental && ready && update.input ? *update.input : cached;
  }
};

struct FingerSource {
  // Parallel to Updates(), under the same lock so readiness always describes that input.
  virtual std::vector<DeviceUpdate> UpdatesWithFingers(std::vector<FingerConnection>* connections) const = 0;
  virtual FingerConnection Fingers(const std::string& serial) const = 0;
  virtual bool SelectFingers(const std::string& serial, uint64_t epoch) = 0;
  virtual bool TakeFingers(const std::string& serial, FingerBatch& out) = 0;
};

}  // namespace lh::runtime
