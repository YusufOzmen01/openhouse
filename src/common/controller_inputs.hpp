#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lh::inputs {

enum : uint8_t {
  kFingers = 0x01,
  kTrackpad = 0x02,
  kTrigger = 0x04,
  kThumbstick = 0x08,
  kForce = 0x10,
  kAll = 0x1F,
};

inline constexpr uint8_t kInputs = 0x40;

struct Name { uint8_t input; const char* name; };
inline constexpr std::array<Name, 5> kNames = {{{kFingers, "fingers"}, {kTrackpad, "trackpad"}, {kTrigger, "trigger"},
                                                {kThumbstick, "thumbstick"}, {kForce, "force"}}};

inline uint8_t FromName(std::string_view name) {
  for (const auto& n : kNames)
    if (name == n.name) return n.input;
  return 0;
}
inline std::vector<std::string> ToNames(uint8_t inputs) {
  std::vector<std::string> names;
  for (const auto& n : kNames)
    if (inputs & n.input) names.push_back(n.name);
  return names;
}

struct State {
  uint8_t available = 0;
  bool outdated = false;
};

inline constexpr uint32_t kFirstBorealis = 1797880000;  // 2026-12-21

inline State FromDeviceInfo(const uint8_t* reply, int n) {
  if (n < 2 || reply[0] != 0x83) return {};
  uint32_t firmware = 0, hardware = 0;
  for (int at = 2; at + 5 <= n && at + 5 <= 2 + reply[1]; at += 5) {
    const uint8_t* v = reply + at + 1;
    const uint32_t value = v[0] | v[1] << 8 | v[2] << 16 | uint32_t(v[3]) << 24;
    if (reply[at] == kInputs) return {uint8_t(value & kAll)};
    if (reply[at] == 0x04) firmware = value;
    if (reply[at] == 0x09) hardware = value;
  }
  if (firmware < kFirstBorealis) return {};
  const uint8_t type = hardware >> 24;
  const uint8_t all = type == 0x11 ? kAll : type == 0x81 || type == 0x83 ? kTrackpad | kTrigger : 0;
  return {all, all != 0};
}

}  // namespace lh::inputs
