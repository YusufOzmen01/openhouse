#pragma once
#include <algorithm>
#include <openvr_driver.h>
#include "lh/session.hpp"

namespace lh::openvr {

struct ControllerInputs {
  enum Input {
    SystemClick, SystemTouch, AClick, ATouch, BClick, BTouch, TriggerClick, TriggerTouch, TriggerValue,
    GripTouch, GripValue, GripForce, StickClick, StickTouch, StickX, StickY, PadTouch, PadX, PadY, PadForce,
    FingerIndex, FingerMiddle, FingerRing, FingerPinky, PadClick, GripClick, MenuClick, InputCount
  };

  vr::VRInputComponentHandle_t handles_[InputCount] = {};
  bool isBool_[InputCount] = {};
  const char* paths_[InputCount] = {};
  int failLogged_[InputCount] = {};
  double last_[InputCount] = {};
  bool sent_[InputCount] = {};

  template <class B, class S1, class S2>
  void CreateIndexInputs(B& b, S1& s1, S2& s2) {
    b(SystemClick, "/input/system/click");
    b(SystemTouch, "/input/system/touch");
    b(AClick, "/input/a/click");
    b(ATouch, "/input/a/touch");
    b(BClick, "/input/b/click");
    b(BTouch, "/input/b/touch");
    b(TriggerClick, "/input/trigger/click");
    b(TriggerTouch, "/input/trigger/touch");
    s1(TriggerValue, "/input/trigger/value");
    b(GripTouch, "/input/grip/touch");
    s1(GripValue, "/input/grip/value");
    s1(GripForce, "/input/grip/force");
    b(StickClick, "/input/thumbstick/click");
    b(StickTouch, "/input/thumbstick/touch");
    s2(StickX, "/input/thumbstick/x");
    s2(StickY, "/input/thumbstick/y");
    b(PadTouch, "/input/trackpad/touch");
    s2(PadX, "/input/trackpad/x");
    s2(PadY, "/input/trackpad/y");
    s1(PadForce, "/input/trackpad/force");
    s1(FingerIndex, "/input/finger/index");
    s1(FingerMiddle, "/input/finger/middle");
    s1(FingerRing, "/input/finger/ring");
    s1(FingerPinky, "/input/finger/pinky");
  }

  // The skeleton can remap curls; actions retain raw values except explicit touch overrides.
  template<class InputApi, class Skeleton>
  void SendInputs(const ControllerInput& s, InputApi* in, double offset, const std::string& serial,
                  void (*log)(const std::string&), Skeleton sendSkeleton) {
    using namespace vr;
    // Squeeze: the Index reports finger proximity (middle/ring/pinky) and grip force.
    const double curl = (s.fingerMiddle + s.fingerRing + s.fingerPinky) / 3.0;
    const double grip = std::max(curl, s.gripForce);
    const double values[InputCount] = {
        double(s.systemClick), double(s.systemTouch), double(s.aClick), double(s.aTouch), double(s.bClick),
        double(s.bTouch), double(s.triggerClick), double(s.triggerTouch), s.trigger, double(curl > 0.7),
        grip, s.gripForce, double(s.thumbstickClick), double(s.thumbstickTouch), s.thumbstickX, s.thumbstickY,
        double(s.trackpadTouch), s.trackpadX, s.trackpadY, s.trackpadForce, s.fingerIndex, s.fingerMiddle,
        s.fingerRing, s.fingerPinky, double(s.trackpadClick), double(s.gripClick), double(s.menuClick)};
    sendSkeleton(s);
    for (int i = 0; i < InputCount; ++i) {
      if (handles_[i] == k_ulInvalidInputComponentHandle || (sent_[i] && values[i] == last_[i])) continue;
      const EVRInputError e = isBool_[i] ? in->UpdateBooleanComponent(handles_[i], values[i] != 0, offset)
                                         : in->UpdateScalarComponent(handles_[i], float(values[i]), offset);
      if (e != VRInputError_None && failLogged_[i] < 5) {
        ++failLogged_[i];
        log(serial + ": updating " + (paths_[i] ? paths_[i] : "?") + " (handle " + std::to_string(handles_[i]) +
            ") value " + std::to_string(values[i]) + " offset " + std::to_string(offset) + " -> error " +
            std::to_string(int(e)));
      }
      last_[i] = values[i];
      sent_[i] = true;
    }
  }
};

}  // namespace lh::openvr
