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
  bool ignoreStickTouch = false, ignorePadTouch = false;
  float gripForceMin = 0, gripForceMax = 1, stickDeadzone = -1;
  std::array<int, 4> startPct{}, fullPct{100, 100, 100, 100};
  int gripTouchPct = 70;
  bool operator==(const IndexWorkarounds&) const = default;
  using Profiles = std::map<std::string, IndexWorkarounds>;

  nlohmann::json ToJson() const {
    return {{"startPct", startPct}, {"fullPct", fullPct}, {"gripTouchPct", gripTouchPct},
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
      c.startPct[i] = std::min(95, percent("startPct", i, 0));
      c.fullPct[i] = std::max(c.startPct[i] + 5, percent("fullPct", i, 100));
    }
    c.gripTouchPct = int(std::round(number("gripTouchPct", 70, 0, 99)));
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

  void RepairTouches(ControllerInput& in) const {
    const bool pulled = in.triggerClick || in.trigger > .05;
    if (ignoreTriggerTouch) in.triggerTouch = pulled;
    if (triggerTouchOnly) in.fingerIndex = (in.triggerTouch || pulled) ? 1.0 : 0.0;
    if (ignoreStickTouch) in.thumbstickTouch = in.thumbstickClick;
    if (ignorePadTouch) {
      in.trackpadTouch = in.trackpadClick;
      if (!in.trackpadTouch) in.trackpadX = in.trackpadY = in.trackpadForce = 0;
    }
  }
  void Apply(ControllerInput& in) const {
    // Scale once per report, before the binary trigger override and skeleton cache.
    double* fingers[] = {&in.fingerIndex, &in.fingerMiddle, &in.fingerRing, &in.fingerPinky};
    for (int i = 0; i < 4; ++i) {
      if (startPct[i] == 0 && fullPct[i] == 100) continue;
      const double low = startPct[i] / 100., high = fullPct[i] / 100.;
      *fingers[i] = std::clamp((*fingers[i] - low) / (high - low), 0., 1.);
    }
    RepairTouches(in);
    if (gripForceMin != 0 || gripForceMax != 1)
      in.gripForce = std::clamp((in.gripForce - gripForceMin) / (gripForceMax - gripForceMin), 0., 1.);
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
