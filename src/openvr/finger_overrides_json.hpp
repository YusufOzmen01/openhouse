#pragma once
#include <optional>
#include <nlohmann/json.hpp>
#include "finger_overrides.hpp"

namespace lh::openvr {
inline nlohmann::json FingerOverridesJson(const FingerOverrides& o) {
  return {{"triggerTouchOnly",o.triggerTouchOnly},{"ignoreTriggerTouch",o.ignoreTriggerTouch},
          {"ignoreStickTouch",o.ignoreStickTouch},{"ignorePadTouch",o.ignorePadTouch},
          {"stickDeadzone",o.stickDeadzone}};
}
inline std::optional<FingerOverrides> ParseFingerOverrides(const nlohmann::json& j) {
  if (!j.is_object()) return {};
  FingerOverrides o;
  auto read = [&](const char* key, bool& value) {
    if (auto it = j.find(key); it != j.end()) {
      if (!it->is_boolean()) return false;
      value = it->get<bool>();
    }
    return true;
  };
  if (!read("triggerTouchOnly", o.triggerTouchOnly) || !read("ignoreTriggerTouch", o.ignoreTriggerTouch) ||
      !read("ignoreStickTouch", o.ignoreStickTouch) || !read("ignorePadTouch", o.ignorePadTouch)) return {};
  if (auto it = j.find("stickDeadzone"); it != j.end()) {
    if (!it->is_number()) return {};
    o.stickDeadzone = it->get<float>();
  }
  return o.Valid() ? std::optional{o} : std::nullopt;
}
} // namespace lh::openvr
