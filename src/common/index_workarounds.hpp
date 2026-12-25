#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string>
#include <nlohmann/json.hpp>
#include "lh/session.hpp"

namespace lh {
// Input repairs only. Tracking profiles, smoothing and splay belong to the host.
struct IndexWorkarounds {
  bool triggerTouchOnly = false, ignoreTriggerTouch = false;
  bool preserveCurl = false, vrchatGestures = false;
  std::array<bool, 4> snap{};
  bool ignoreStickTouch = false, ignorePadTouch = false;
  float gripForceMin = 0, gripForceMax = 1, stickDeadzone = -1;
  std::array<int, 4> startPct{}, fullPct{100, 100, 100, 100};
  int gripTouchPct = 70, stickMinPct = 0, stickMaxPct = 100;
  bool operator==(const IndexWorkarounds&) const = default;
  using Profiles = std::map<std::string, IndexWorkarounds>;

  nlohmann::json ToJson() const {
    return {{"startPct", startPct}, {"fullPct", fullPct}, {"gripTouchPct", gripTouchPct},
            {"stickMinPct", stickMinPct}, {"stickMaxPct", stickMaxPct}, {"snap", snap},
            {"preserveCurl", preserveCurl}, {"vrchatGestures", vrchatGestures},
            {"triggerTouchOnly",triggerTouchOnly},{"ignoreTriggerTouch",ignoreTriggerTouch},
            {"ignoreStickTouch",ignoreStickTouch},{"ignorePadTouch",ignorePadTouch},
            {"gripForceMin",gripForceMin},{"gripForceMax",gripForceMax},{"stickDeadzone",stickDeadzone}};
  }
  static IndexWorkarounds FromJson(const nlohmann::json& j) {
    IndexWorkarounds c;
    if (!j.is_object() || (j.contains("enabled") && j["enabled"] == false)) return c;
    auto flag = [&](const char* key) { return j.contains(key) && j[key] == true; };
    auto number = [&](const char* key, float fallback, float low, float high) {
      if (!j.contains(key) || !j[key].is_number()) return fallback;
      const float v = j[key].get<float>();
      return std::isfinite(v) ? std::clamp(v,low,high) : fallback;
    };
    auto percent = [&](const char* key, int i, int fallback) {
      auto a = j.find(key);
      if (a == j.end() || !a->is_array() || a->size() != 4 || !(*a)[i].is_number()) return fallback;
      const double v = (*a)[i].get<double>();
      return std::isfinite(v) ? int(std::round(std::clamp(v, 0., 100.))) : fallback;
    };
    for (int i = 0; i < 4; ++i) {
      const int open = percent("startPct", i, 0);
      const int closed = percent("fullPct", i, 100);
      if (open != closed) {
        c.startPct[i] = open;
        c.fullPct[i] = closed;
      }
    }
    c.gripTouchPct = int(std::round(number("gripTouchPct", 70, 0, 99)));
    c.stickMaxPct = int(std::round(number("stickMaxPct", 100, 10, 100)));
    c.stickMinPct = int(std::round(number("stickMinPct", 0, 0, c.stickMaxPct - 1)));
    c.preserveCurl = flag("preserveCurl");
    c.vrchatGestures = flag("vrchatGestures");
    if (auto a = j.find("snap"); a != j.end() && a->is_array() && a->size() == 4)
      for (int i = 0; i < 4; ++i) c.snap[i] = (*a)[i] == true;
    c.triggerTouchOnly = flag("triggerTouchOnly");
    c.ignoreTriggerTouch = flag("ignoreTriggerTouch");
    c.ignoreStickTouch = flag("ignoreStickTouch");
    c.ignorePadTouch = flag("ignorePadTouch");
    c.gripForceMin = number("gripForceMin",0,0,.9f);
    c.gripForceMax = number("gripForceMax",1,c.gripForceMin+.05f,1);
    c.stickDeadzone = number("stickDeadzone",-1,-1,.95f);
    if (c.stickDeadzone < 0) c.stickDeadzone = -1;
    return c;
  }
  static Profiles ParseAll(const nlohmann::json& settings) {
    Profiles result;
    // Earlier preview builds kept repairs alongside tracking calibration.
    for (const char* key : {"fingerCalibration", "indexWorkarounds"}) {
      auto profiles = settings.find(key);
      if (profiles == settings.end() || !profiles->is_object()) continue;
      for (const auto& [id, value] : profiles->items()) {
        auto profile = FromJson(value);
        if (profile == IndexWorkarounds{}) result.erase(id);
        else result[id] = profile;
      }
    }
    return result;
  }

  bool IgnoreProximity(int i) const { return snap[i] || (i == 0 && triggerTouchOnly); }

  void RepairTouches(ControllerInput& in) const {
    const bool pulled = in.triggerClick || in.trigger > .05;
    if (ignoreTriggerTouch) in.triggerTouch = pulled;
    if (IgnoreProximity(0)) in.fingerIndex = (in.triggerTouch || pulled) ? 1.0 : 0.0;
    if (ignoreStickTouch) in.thumbstickTouch = in.thumbstickClick;
    if (ignorePadTouch) {
      // Index bindings derive clicks from analog force, without a click bit.
      // Keep pressure and press location intact for the binding to threshold.
      in.trackpadTouch = in.trackpadClick || in.trackpadForce > 0;
      if (!in.trackpadTouch) in.trackpadX = in.trackpadY = 0;
    }
  }
  enum class Gesture { None, OpenHand, Fist, Point, ThumbsUp, Victory, HandGun, RockNRoll };

  // Index hand poses per https://docs.vrchat.com/docs/valve-index .
  // Use real thumb contact and trigger state. Never synthesize button presses.
  static Gesture MatchGesture(const ControllerInput& in, bool middle, bool ring, bool pinky) {
    const bool thumb = in.aTouch || in.bTouch || in.aClick || in.bClick ||
                       in.thumbstickTouch || in.thumbstickClick || in.trackpadTouch || in.trackpadClick ||
                       in.systemTouch || in.systemClick;
    const bool index = in.triggerTouch || in.triggerClick || in.trigger > .05;
    if (middle && ring && pinky) {
      if (index) return thumb ? Gesture::Fist : Gesture::ThumbsUp;
      return thumb ? Gesture::Point : Gesture::HandGun;
    }
    if (!index && thumb && ring && !middle && pinky) return Gesture::Victory;
    if (!index && thumb && ring && middle && !pinky) return Gesture::RockNRoll;
    if (!index && !thumb && !middle && !ring && !pinky) return Gesture::OpenHand;
    return Gesture::None;
  }

  Gesture Apply(ControllerInput& in) const {
    // Scale once per report, before the binary trigger override and skeleton cache.
    double* fingers[] = {&in.fingerIndex, &in.fingerMiddle, &in.fingerRing, &in.fingerPinky};
    bool down[4]{};
    for (int i = 0; i < 4; ++i) {
      const double raw = *fingers[i];
      if (IgnoreProximity(i)) {
        // Only the index has a contact bit. RepairTouches supplies it below.
        down[i] = raw >= .5;
        *fingers[i] = down[i] ? 1. : 0.;
        continue;
      }
      const double open = startPct[i] / 100., closed = fullPct[i] / 100.;
      const double position = open == closed ? raw : std::clamp((raw - open) / (closed - open), 0., 1.);
      down[i] = position >= .5;
      if (preserveCurl && position > 0 && position < 1)
        *fingers[i] = open > closed ? 1. - raw : raw;
      else *fingers[i] = position;
    }
    RepairTouches(in);
    const auto pose = vrchatGestures ? MatchGesture(in, down[1], down[2], down[3]) : Gesture::None;
    if (pose != Gesture::None) {
      down[0] = pose == Gesture::Fist || pose == Gesture::ThumbsUp;
      for (int i = 0; i < 4; ++i) *fingers[i] = down[i] ? 1. : 0.;
    }
    // Radial outer limit preserves direction. Leave stock axes untouched by default.
    if (stickMinPct > 0 || stickMaxPct < 100) {
      const double travel = std::hypot(in.thumbstickX, in.thumbstickY);
      const double low = stickMinPct / 100., high = stickMaxPct / 100.;
      const double scale = travel > low && high > low
          ? std::min(1., (travel - low) / (high - low)) / travel : 0.;
      in.thumbstickX *= scale;
      in.thumbstickY *= scale;
    }
    if (gripForceMin != 0 || gripForceMax != 1)
      in.gripForce = std::clamp((in.gripForce - gripForceMin) / (gripForceMax - gripForceMin), 0., 1.);
    return pose;
  }
};

// Physical layout of the 42 Cirque capacitive channels reported by the Index controller's
// `fingers debug_raw / debug_cal / debug_norm` console commands (routing inferred from stock
// application firmware v1693638519 tables 0x00440bb4 and 0x00440be8):
//   - Channels 0..31: 8-row (top/Middle -> bottom/Pinky) x 4-column wrap-around grip matrix.
//   - Channels 32..37: 6 trigger / index-finger proximity zones (cirque_1).
//   - Channels 38..41: unused / padding (-32573 rail in raw, 0 in norm).
struct CapsensePadLayout {
  static constexpr int kTotalChannels = 42;
  static constexpr int kActiveChannels = 38;
  static constexpr int kGripRows = 8;
  static constexpr int kGripCols = 4;
  static constexpr int kTriggerZones = 6;  // channels 32..37

  // Approximate routing. The two halves run in opposite directions and the
  // right grip is rotated 180 degrees relative to the left.
  static int GripChannel(bool rightHand, int row, int col) {
    row = std::clamp(row, 0, kGripRows - 1);
    col = std::clamp(col, 0, kGripCols - 1);
    if (rightHand) {
      row = kGripRows - 1 - row;
      col = kGripCols - 1 - col;
    }
    const int pair = 2 * (row % 4) + col / 2;
    if (row < 4)
      return col % 2 ? 16 + (9 + pair) % 16 : 24 - pair;
    return col % 2 ? 14 - pair : (15 + pair) % 16;
  }
};

}  // namespace lh
