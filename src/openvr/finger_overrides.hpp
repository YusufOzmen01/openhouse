#pragma once
#include <cmath>
#include "lh/session.hpp"

namespace lh::openvr {

// Sensor rescue controls adapted from godzillabyte's Openhouse PR #297.
// They do not change controller firmware, raw input decoding or physical polling.
// Only explicit opt-in overrides affect the experimental hand/action path.
struct FingerOverrides {
  bool triggerTouchOnly = false;
  bool ignoreTriggerTouch = false;
  bool ignoreStickTouch = false;
  bool ignorePadTouch = false;
  float stickDeadzone = -1.f; // -1: inherit SteamVR; otherwise thumb pose only
  bool operator==(const FingerOverrides&) const = default;

  bool Valid() const {
    return std::isfinite(stickDeadzone) && (stickDeadzone == -1.f ||
           (stickDeadzone >= .05f && stickDeadzone <= .95f));
  }
  bool Default() const { return *this == FingerOverrides{}; }
  void ApplyTouches(ControllerInput& in) const {
    if (ignoreTriggerTouch) in.triggerTouch = in.triggerClick || in.trigger > .05;
    if (ignoreStickTouch) in.thumbstickTouch = in.thumbstickClick;
    if (ignorePadTouch) in.trackpadTouch = in.trackpadClick;
    // Keep analog trigger, grip/trackpad force, axes, clicks and all raw finger
    // actions intact. Binary index is applied to the skeletal curl only.
  }
};

} // namespace lh::openvr
