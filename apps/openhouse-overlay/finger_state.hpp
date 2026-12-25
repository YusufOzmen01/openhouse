#pragma once
#include <array>
#include <cmath>
#include <optional>
#include <string_view>
#include <nlohmann/json.hpp>
#include "openvr/finger_overrides_json.hpp"
#include "openvr/finger_calibration_protocol.hpp"

namespace openhouse::viewer {

struct FingerState {
  using Joints = std::array<std::array<float, 3>, 25>;
  uint64_t generation = 0, sequence = 0, epoch = 0;
  std::optional<bool> left;
  std::optional<lh::openvr::FingerOverrides> sensorOverrides;
  bool naturalWorkflow = false;
  bool attached = false, identityUnconfirmed = false, previewPending = false;
  bool busy = false, saved = false, fileError = false, measuring = false, preview = false, haveRaw = false;
  int step = -1, failed = -1, neighbours = 0, count = 0;
  double age = 0, elapsed = 0;
  std::string error, mode;
  std::array<float, 4> raw{}, curl{}, splay{};
  Joints joints{};

  // Wrist-relative joints to screen offsets in units of preview height.
  static std::array<float, 2> Project(const Joints& from, const Joints& to, int i, float t, bool left) {
    auto coord = [&](int k) { return std::lerp(from[i][k], to[i][k], t); };
    const float side = left ? -1.f : 1.f;
    const float depth = side * coord(0), y = coord(1), z = coord(2);
    return {side*4*(.72f*z - .69f*y + .18f*depth + .028f),
            .88f + 4*(.72f*y + .69f*z - .26f*depth)};
  }

  bool Left(std::string_view role) const { return left.value_or(role == "left_hand"); }

  bool OwnsDraft(std::string_view serial, std::string_view local, uint64_t expected) const {
    return !local.empty() && serial == local && generation == expected && step >= 0;
  }

  bool Ended(uint64_t expected, double stateAge, bool pending) const {
    // A start or retry reply can precede the first status for its new generation.
    return !pending && stateAge >= 0 && stateAge <= .25 &&
           (generation > expected || (generation == expected && step < 0));
  }

  bool Stale(double stateAge) const {
    return !std::isfinite(stateAge) || stateAge < 0 || stateAge + age > .25;
  }

  static std::optional<FingerState> Parse(const nlohmann::json& j) {
    try {
      auto bounded = [](const auto& a, auto& out, double min, double max) {
        if (!a.is_array() || a.size() != out.size()) return false;
        for (size_t i = 0; i < out.size(); ++i) {
          if (!a[i].is_number()) return false;
          double x = a[i].template get<double>();
          if (!std::isfinite(x) || x < min || x > max) return false;
          out[i] = float(x);
        }
        return true;
      };
      FingerState f;
      if (!j.at("generation").is_number_unsigned()) return {};
      j.at("generation").get_to(f.generation);
      if (j.contains("epoch")) {
        if (!j.at("epoch").is_number_unsigned()) return {};
        j.at("epoch").get_to(f.epoch);
      }
      if (j.contains("workflow")) {
        if (!j.at("workflow").is_number_integer()) return {};
        f.naturalWorkflow = j.at("workflow") == lh::openvr::finger_calibration_protocol::kWorkflow;
      }
      if (j.contains("left")) f.left = j.at("left").get<bool>();
      if (j.contains("sensorOverrides")) {
        f.sensorOverrides = lh::openvr::ParseFingerOverrides(j.at("sensorOverrides"));
        if (!f.sensorOverrides) return {};
      }
      f.attached = j.value("attached", true);
      f.identityUnconfirmed = j.value("identityUnconfirmed", false);
      if (f.identityUnconfirmed && (f.attached || j.contains("frame"))) return {};
      j.at("saved").get_to(f.saved);
      j.at("fileError").get_to(f.fileError);
      j.at("busy").get_to(f.busy);
      if (j.contains("step")) {
        auto integer = [&](const char* key, int& value, int low, int high) {
          const auto& n = j.at(key);
          if (!n.is_number_integer()) return false;
          if (n.is_number_unsigned()) {
            if (n.get<uint64_t>() > uint64_t(high)) return false;
          } else if (n.get<int64_t>() < low || n.get<int64_t>() > high) return false;
          value = n.get<int>();
          return true;
        };
        if (!integer("step", f.step, 0, lh::openvr::finger_calibration_protocol::kVerified) || !integer("count", f.count, 0, 1024) ||
            !integer("failedFinger", f.failed, -1, 3) || !integer("neighbours", f.neighbours, 0, 15)) return {};
        j.at("measuring").get_to(f.measuring);
        j.at("preview").get_to(f.preview);
        f.previewPending = j.value("previewPending", false);
        j.at("elapsed").get_to(f.elapsed);
        j.at("error").get_to(f.error);
        if (!std::isfinite(f.elapsed) || f.elapsed < 0 || f.elapsed > 4) return {};
        if (j.contains("raw")) {
          if (!bounded(j.at("raw"), f.raw, 0, 1)) return {};
          f.haveRaw = true;
        }
      }
      if (j.contains("frame")) {
        const auto& frame = j.at("frame");
        if (!frame.at("sequence").is_number_unsigned()) return {};
        frame.at("sequence").get_to(f.sequence);
        frame.at("age").get_to(f.age);
        frame.at("mode").get_to(f.mode);
        const auto& joints = frame.at("joints");
        if (!std::isfinite(f.age) || f.age < 0 || !joints.is_array() || joints.size() != f.joints.size() ||
            !bounded(frame.at("curl"), f.curl, 0, 1) || !bounded(frame.at("splay"), f.splay, -1, 1)) return {};
        for (size_t i = 0; i < f.joints.size(); ++i)
          if (!bounded(joints[i], f.joints[i], -.5, .5)) return {};
      }
      if (f.preview && (f.previewPending || !f.sequence || f.mode != "calibrated")) return {};
      return f;
    } catch (const nlohmann::json::exception&) { return {}; }
  }
};

struct FingerReset {
  std::string serial;
  uint64_t generation = 0, connection = 0, epoch = 0;

  bool Matches(const std::string& selected, const FingerState& state, uint64_t current) const {
    return !serial.empty() && serial == selected && generation == state.generation && connection == current &&
           epoch == state.epoch && state.attached && state.saved && !state.busy && !state.fileError;
  }
};

// Unmatched replies, including heartbeats and late saves, must not replace a timeout notice.
inline bool IsPendingReply(uint64_t id, uint64_t fingerPending, bool commandPending) {
  return id && (id == fingerPending || commandPending);
}

struct FingerGuide {
  int step = -1;
  double cue = 0;
  bool previewRequested = false, closing = false;
  std::optional<double> rejectedSave{};

  void Restart() { *this = {.closing = closing}; }

  // Wait for the command's reply (and possibly a new generation), even across a quick reopen.
  bool CancelOnExit(bool leaving, bool active, bool pending) {
    const bool cancel = active && (leaving || closing);
    closing = cancel && pending;
    return cancel && !pending;
  }

  void Follow(const FingerState& state, double now, double stateTime) {
    // Only a newer active status proves the rejected save left this draft open.
    if (rejectedSave && stateTime > *rejectedSave) rejectedSave.reset();
    if (state.step != step) {
      step = state.step;
      cue = step < lh::openvr::finger_calibration_protocol::kVerified && state.error.empty() ? now + (step == 0 ? 5 : step < 3 ? 2 : .01) : 0;
    }
    if (state.preview || state.previewPending) previewRequested = false;
  }
  bool CaptureDue(double now, bool pending) const { return cue && now >= cue && !pending; }
  bool KeepAfterRejection(std::string_view action, double now, double hostTime) {
    if (action == "save") rejectedSave = hostTime;
    if (action == "capture") cue = now + (step < 3 ? 2 : .01);
    if (action == "preview") previewRequested = false;
    return action == "capture" || action == "retry" || action == "preview" || action == "save";
  }
};

}  // namespace openhouse::viewer
