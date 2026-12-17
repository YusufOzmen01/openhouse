// Personalized Index controller finger tracking calibration, grip tuning and 42-pad
// Cirque capacitive diagnostics (parsed from the controller's feature 0x21 console).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "common/finger_console.hpp"
#include "lh/session.hpp"

namespace lh {

// Stock WithoutController Schlick bias per finger (Index, Middle, Ring, Pinky) from
// driver_lighthouse CHandPoseLogic_IndexController (hand_skeleton.cpp).
inline constexpr std::array<float, 4> kDefaultFistBias = {0.50f, 0.25f, 0.30f, 0.30f};

struct FingerTuning {
  float min = 0.0f;       // open-hand resting floor (0..0.90) -> mapped to 0
  float max = 1.0f;       // full-curl ceiling (0.10..1.00) -> mapped to 1
  float curve = 0.50f;    // Schlick response bias (0.10..0.90; 0.50 = linear)
  float fistBias = 0.50f; // WithoutController fist curve bias (0.05..0.95)

  bool operator==(const FingerTuning&) const = default;
};

struct ControllerFingerCalibration {
  bool enabled = true;
  std::array<FingerTuning, 4> fingers = {{
      {0.0f, 1.0f, 0.50f, kDefaultFistBias[0]},
      {0.0f, 1.0f, 0.50f, kDefaultFistBias[1]},
      {0.0f, 1.0f, 0.50f, kDefaultFistBias[2]},
      {0.0f, 1.0f, 0.50f, kDefaultFistBias[3]},
  }};
  float smoothing = 250.0f;           // HandSkeleton spring omega (20..600 1/s, stock 250)
  float gripTouchThreshold = 0.70f;   // mean middle/ring/pinky curl for /input/grip/touch (stock 0.70)
  float gripForceMin = 0.0f;          // FSR squeeze deadzone floor (0..0.90)
  float gripForceMax = 1.0f;          // FSR squeeze full-scale ceiling (0.10..1.00)
  float stickDeadzone = -1.0f;        // < 0: follow SteamVR's thumbstick deadzone; >= 0: override (0..0.95)
  using Pose = std::array<double, 4>;
  using Poses = std::array<Pose, 4>;
  Pose resting{};
  Poses spill{};  // [moving finger][affected finger], in raw curl units
  float separation = 1.f;
  bool adaptive = false, locked = false;
  Pose floorShift{};
  Poses spillShift{};

  void ClearLearning() {
    floorShift = {};
    spillShift = {};
    locked = false;
  }

  double Floor(size_t i) const {
    const double base = fingers[i].min;
    return adaptive ? std::clamp(base + floorShift[i], 0.0, std::max(base, double(fingers[i].max) - 0.05)) : base;
  }

  bool LearnSeparation(const Pose& open, const Poses& single) {
    Poses learned{};
    bool valid = false;
    for (size_t i = 0; i < 4; ++i) {
      const double travel = single[i][i] - open[i];
      if (!(travel >= 0.18)) continue;
      valid = true;
      for (size_t j = 0; j < 4; ++j) {
        const double extra = single[i][j] - open[j];
        // Similar movements are ambiguous. Don't learn a deliberately closed pair.
        if (i != j && extra > 0.04 && extra < travel * 0.8)
          learned[i][j] = std::min(0.65, extra / travel);
      }
    }
    if (!valid) return false;
    resting = open;
    ClearLearning();
    spill = learned;
    separation = 1.f;
    enabled = true;
    return true;
  }

  bool triggerTouchOnly = false;  // Binary index curl, independent of capacitive proximity.
  bool ignoreTriggerTouch = false;    // suppress a damaged/stuck capacitive trigger touch sensor
  bool ignoreStickTouch = false;      // suppress a damaged/stuck capacitive thumbstick touch sensor
  bool ignorePadTouch = false;        // suppress a damaged/stuck capacitive trackpad touch sensor

  bool operator==(const ControllerFingerCalibration&) const = default;

  static ControllerFingerCalibration Default() { return {}; }

  bool IsDefault() const {
    ControllerFingerCalibration d = Default();
    if (adaptive || spill != d.spill) return false;
    auto approx = [](float a, float b) { return std::abs(a - b) <= 1e-4f; };
    if (!enabled || triggerTouchOnly || ignoreTriggerTouch || ignoreStickTouch || ignorePadTouch) return false;
    if (!approx(smoothing, d.smoothing) || !approx(gripTouchThreshold, d.gripTouchThreshold) ||
        !approx(gripForceMin, d.gripForceMin) || !approx(gripForceMax, d.gripForceMax) || stickDeadzone >= 0.0f)
      return false;
    for (size_t i = 0; i < 4; ++i) {
      if (!approx(fingers[i].min, d.fingers[i].min) || !approx(fingers[i].max, d.fingers[i].max) ||
          !approx(fingers[i].curve, d.fingers[i].curve) || !approx(fingers[i].fistBias, d.fingers[i].fistBias))
        return false;
    }
    return true;
  }

  static float Clean(float v, float lo, float hi, float fallback) {
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
  }

  void Sanitize() {
    separation = Clean(separation, 0.f, 1.f, 1.f);
    if (!adaptive) ClearLearning();
    for (size_t i = 0; i < 4; ++i) {
      floorShift[i] = Clean(float(floorShift[i]), -0.08f, 0.08f, 0.f);
      for (size_t j = 0; j < 4; ++j)
        spillShift[i][j] = spill[i][j] > 0 ? Clean(float(spillShift[i][j]), -0.15f, 0.15f, 0.f) : 0;
    }
    for (size_t i = 0; i < 4; ++i) {
      resting[i] = Clean(float(resting[i]), 0.f, 1.f, 0.f);
      for (size_t j = 0; j < 4; ++j)
        spill[i][j] = i == j ? 0 : Clean(float(spill[i][j]), 0.f, 0.65f, 0.f);
    }
    for (size_t i = 0; i < 4; ++i) {
      auto& f = fingers[i];
      f.min = Clean(f.min, 0.0f, 0.90f, 0.0f);
      f.max = Clean(f.max, std::min(0.95f, f.min + 0.05f), 1.0f, 1.0f);
      if (f.max < f.min + 0.05f) f.min = std::max(0.0f, f.max - 0.05f);
      f.curve = Clean(f.curve, 0.10f, 0.90f, 0.50f);
      f.fistBias = Clean(f.fistBias, 0.05f, 0.95f, kDefaultFistBias[i]);
    }
    smoothing = Clean(smoothing, 20.0f, 600.0f, 250.0f);
    gripTouchThreshold = Clean(gripTouchThreshold, 0.05f, 1.0f, 0.70f);
    gripForceMin = Clean(gripForceMin, 0.0f, 0.90f, 0.0f);
    gripForceMax = Clean(gripForceMax, std::min(0.95f, gripForceMin + 0.05f), 1.0f, 1.0f);
    if (gripForceMax < gripForceMin + 0.05f) gripForceMin = std::max(0.0f, gripForceMax - 0.05f);
    if (!std::isfinite(stickDeadzone) || stickDeadzone < 0.0f) stickDeadzone = -1.0f;
    else stickDeadzone = std::clamp(stickDeadzone, 0.0f, 0.95f);
  }

  static double SchlickBias(double x, double b) {
    x = std::clamp(std::isfinite(x) ? x : 0.0, 0.0, 1.0);
    b = std::clamp(std::isfinite(b) ? b : 0.5, 0.05, 0.95);
    if (std::abs(b - 0.5) <= 1e-5) return x;
    const double denom = (1.0 / b - 2.0) * (1.0 - x) + 1.0;
    return denom > 1e-9 ? std::clamp(x / denom, 0.0, 1.0) : x;
  }

  double RemapFinger(size_t index, double raw) const {
    const double v = std::isfinite(raw) ? std::clamp(raw, 0.0, 1.0) : 0.0;
    if (!enabled || index >= 4) return v;
    const auto& f = fingers[index];
    const double floor = Floor(index);
    const double span = std::max(double(f.max) - floor, 0.05);
    const double norm = std::clamp((v - floor) / span, 0.0, 1.0);
    return SchlickBias(norm, f.curve);
  }

  double RemapGripForce(double raw) const {
    const double v = std::isfinite(raw) ? std::clamp(raw, 0.0, 1.0) : 0.0;
    if (!enabled) return v;
    if (gripForceMin <= 1e-5f && gripForceMax >= 1.0f - 1e-5f) return v;
    if (v <= double(gripForceMin)) return 0.0;
    const double span = std::max(double(gripForceMax) - double(gripForceMin), 0.05);
    return std::clamp((v - double(gripForceMin)) / span, 0.0, 1.0);
  }

  ControllerInput Apply(const ControllerInput& raw) const {
    if (!enabled) return raw;
    ControllerInput out = raw;
    const Pose input{raw.fingerIndex, raw.fingerMiddle, raw.fingerRing, raw.fingerPinky};
    auto corrected = [&](size_t j) {
      // Use the strongest prediction only. Rescale the remaining range so a fist
      // still reaches the calibrated ceiling even when several fingers move.
      double leak = 0;
      for (size_t i = 0; i < 4; ++i) {
        if (triggerTouchOnly && i == 0 && (ignoreTriggerTouch || !raw.triggerTouch) &&
            !raw.triggerClick && raw.trigger <= 0.05) continue;
        const double weight = adaptive ? std::clamp(spill[i][j] + spillShift[i][j], 0.0, 0.65) : spill[i][j];
        leak = std::max(leak, weight * (input[i] - resting[i]));
      }
      const double range = fingers[j].max - resting[j];
      if (range <= 0 || leak <= 0) return RemapFinger(j, input[j]);
      leak = std::min(leak * separation, range * 0.75);
      const double movement = std::max(0.0, input[j] - resting[j] - leak);
      return RemapFinger(j, std::min(input[j], resting[j] + movement * range / (range - leak)));
    };
    out.fingerIndex = corrected(0);
    out.fingerMiddle = corrected(1);
    out.fingerRing = corrected(2);
    out.fingerPinky = corrected(3);
    out.gripForce = RemapGripForce(raw.gripForce);
    if (ignoreTriggerTouch) out.triggerTouch = out.triggerClick || out.trigger > 0.05;
    if (triggerTouchOnly)
      out.fingerIndex = (out.triggerTouch || out.triggerClick || out.trigger > 0.05) ? 1.0 : 0.0;
    if (ignoreStickTouch) out.thumbstickTouch = out.thumbstickClick;
    if (ignorePadTouch) {
      out.trackpadTouch = out.trackpadClick;
      if (!out.trackpadTouch) {
        out.trackpadX = 0.0;
        out.trackpadY = 0.0;
        out.trackpadForce = 0.0;
      }
    }
    return out;
  }

  nlohmann::json ToJson() const {
    ControllerFingerCalibration c = *this;
    c.Sanitize();
    static constexpr const char* kNames[4] = {"index", "middle", "ring", "pinky"};
    nlohmann::json jf = nlohmann::json::object();
    for (size_t i = 0; i < 4; ++i) {
      jf[kNames[i]] = {{"min", c.fingers[i].min},
                       {"max", c.fingers[i].max},
                       {"curve", c.fingers[i].curve},
                       {"fistBias", c.fingers[i].fistBias}};
    }
    return {{"enabled", c.enabled},
            {"adaptive", c.adaptive}, {"locked", c.locked},
            {"floorShift", c.floorShift}, {"spillShift", c.spillShift},
            {"resting", c.resting}, {"spill", c.spill}, {"separation", c.separation},
            {"fingers", std::move(jf)},
            {"smoothing", c.smoothing},
            {"gripTouchThreshold", c.gripTouchThreshold},
            {"gripForceMin", c.gripForceMin},
            {"gripForceMax", c.gripForceMax},
            {"stickDeadzone", c.stickDeadzone},
            {"triggerTouchOnly", c.triggerTouchOnly},
            {"ignoreTriggerTouch", c.ignoreTriggerTouch},
            {"ignoreStickTouch", c.ignoreStickTouch},
            {"ignorePadTouch", c.ignorePadTouch}};
  }

  static ControllerFingerCalibration FromJson(const nlohmann::json& j) {
    ControllerFingerCalibration c = Default();
    if (!j.is_object()) return c;
    if (j.contains("enabled") && j["enabled"].is_boolean()) c.enabled = j["enabled"].get<bool>();
    auto num = [](const nlohmann::json& o, const char* k, float fallback) {
      const auto it = o.find(k);
      return it != o.end() && it->is_number() ? it->get<float>() : fallback;
    };
    auto flag = [](const nlohmann::json& o, const char* k, bool fallback) {
      const auto it = o.find(k);
      return it != o.end() && it->is_boolean() ? it->get<bool>() : fallback;
    };
    c.smoothing = num(j, "smoothing", c.smoothing);
    c.separation = num(j, "separation", 1.f);
    auto readPose = [](const nlohmann::json& a, Pose& p) {
      if (!a.is_array() || a.size() != 4) return;
      for (size_t i = 0; i < 4; ++i)
        if (a[i].is_number()) p[i] = a[i].get<double>();
    };
    if (j.contains("resting")) readPose(j["resting"], c.resting);
    c.adaptive = flag(j, "adaptive", false);
    c.locked = flag(j, "locked", false);
    if (j.contains("floorShift")) readPose(j["floorShift"], c.floorShift);
    if (j.contains("spillShift") && j["spillShift"].is_array() && j["spillShift"].size() == 4)
      for (size_t i = 0; i < 4; ++i) readPose(j["spillShift"][i], c.spillShift[i]);
    if (j.contains("spill") && j["spill"].is_array() && j["spill"].size() == 4)
      for (size_t i = 0; i < 4; ++i) readPose(j["spill"][i], c.spill[i]);
    c.gripTouchThreshold = num(j, "gripTouchThreshold", c.gripTouchThreshold);
    c.gripForceMin = num(j, "gripForceMin", c.gripForceMin);
    c.gripForceMax = num(j, "gripForceMax", c.gripForceMax);
    c.stickDeadzone = num(j, "stickDeadzone", c.stickDeadzone);
    c.triggerTouchOnly = flag(j, "triggerTouchOnly", false);
    c.ignoreTriggerTouch = flag(j, "ignoreTriggerTouch", false);
    c.ignoreStickTouch = flag(j, "ignoreStickTouch", false);
    c.ignorePadTouch = flag(j, "ignorePadTouch", false);
    static constexpr const char* kNames[4] = {"index", "middle", "ring", "pinky"};
    if (const auto jf = j.find("fingers"); jf != j.end() && jf->is_object()) {
      for (size_t i = 0; i < 4; ++i) {
        const auto it = jf->find(kNames[i]);
        if (it == jf->end() || !it->is_object()) continue;
        c.fingers[i].min = num(*it, "min", c.fingers[i].min);
        c.fingers[i].max = num(*it, "max", c.fingers[i].max);
        c.fingers[i].curve = num(*it, "curve", c.fingers[i].curve);
        c.fingers[i].fistBias = num(*it, "fistBias", c.fingers[i].fistBias);
      }
    }
    c.Sanitize();
    return c;
  }

  static std::map<std::string, ControllerFingerCalibration> ParseAll(const nlohmann::json& settings) {
    std::map<std::string, ControllerFingerCalibration> out;
    if (!settings.is_object()) return out;
    const auto it = settings.find("fingerCalibration");
    if (it == settings.end() || !it->is_object()) return out;
    for (const auto& [serial, val] : it->items()) {
      if (!serial.empty() && val.is_object()) out[serial] = FromJson(val);
    }
    return out;
  }
};

// One learner per controller. A sustained pose counts once, independent of report rate.
struct FingerLearning {
  ControllerFingerCalibration::Pose anchor{};
  double since = 0, last = -1;
  int pose = -1;
  bool sampled = false;

  void Observe(ControllerFingerCalibration& c, const ControllerInput& in) {
    if (!c.enabled || !c.adaptive || c.locked || in.gripClick || in.gripForce > 0.06 ||
        in.triggerClick || in.trigger > 0.05 || !std::isfinite(in.hostTime)) {
      pose = -1;
      return;
    }
    const ControllerFingerCalibration::Pose x{in.fingerIndex, in.fingerMiddle, in.fingerRing, in.fingerPinky};
    int current = 4;  // open
    bool stable = true;
    for (int i = 0; i < 4; ++i) {
      if (!(x[i] >= 0 && x[i] <= 1)) { pose = -1; return; }
      if (i == 0 && c.triggerTouchOnly) continue;
      if (std::abs(x[i] - anchor[i]) > 0.035) stable = false;
      if (x[i] - c.resting[i] > 0.55) {
        if (current != 4) { pose = -1; return; }
        current = i;
      }
    }
    if (current != 0 && in.triggerTouch && !c.ignoreTriggerTouch) { pose = -1; return; }
    for (int j = 0; j < 4; ++j) {
      if (j == current || (j == 0 && c.triggerTouchOnly)) continue;
      const double expected = current == 4 ? 0 : c.spill[current][j] * (x[current] - c.resting[current]);
      if (x[j] > std::max(c.resting[j], double(c.fingers[j].min)) + expected + 0.10) {
        pose = -1;
        return;
      }
    }
    const double gap = in.hostTime - last;
    last = in.hostTime;
    if (pose != current || !stable || gap <= 0 || gap > 0.2) {
      anchor = x;
      since = last;
      sampled = false;
      pose = current;
      return;
    }
    if (sampled || last - since < 0.45) return;
    sampled = true;
    for (int j = 0; j < 4; ++j) {
      if (j == 0 && c.triggerTouchOnly) continue;
      if (current == 4) {
        const double target = std::clamp(x[j] + 0.015 - c.fingers[j].min, -0.08, 0.08);
        c.floorShift[j] += 0.15 * (target - c.floorShift[j]);
      } else if (c.spill[current][j] > 0 && c.separation > 0) {
        const double ratio = std::max(0.0, x[j] - c.resting[j]) / (x[current] - c.resting[current]);
        const double target = std::clamp(ratio - c.spill[current][j], -0.15, 0.15);
        auto& shift = c.spillShift[current][j];
        shift += 0.15 * (target - shift);
      }
    }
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
