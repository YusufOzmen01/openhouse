#pragma once

#include <filesystem>
#include <fstream>
#include <string_view>

#include "runtime/covered_legs.hpp"

namespace lh::openvr {

// VRChat and Standable see the registered serial. Older profiles can still name the radio.
inline runtime::BodyRoles RadioRoles(const runtime::BodyRoles& roles, const std::map<std::string, std::string>& hostSerials) {
  runtime::BodyRoles out;
  for (const auto& [radio, host] : hostSerials) {
    // Never borrow another connected radio's assignment as an alias.
    auto it = roles.find(hostSerials.count(host) ? radio : host);
    if (it == roles.end()) it = roles.find(radio);
    if (it != roles.end()) out[radio] = it->second;
  }
  return out;
}

inline BodyRole SteamTrackerRole(std::string_view role) {
  using R = BodyRole;
  if (role == "TrackerRole_Waist") return R::Waist;
  if (role == "TrackerRole_Chest") return R::Chest;
  if (role == "TrackerRole_LeftElbow") return R::LeftElbow;
  if (role == "TrackerRole_RightElbow") return R::RightElbow;
  if (role == "TrackerRole_LeftWrist" || role == "TrackerRole_LeftHand") return R::LeftHand;
  if (role == "TrackerRole_RightWrist" || role == "TrackerRole_RightHand") return R::RightHand;
  if (role == "TrackerRole_LeftKnee") return R::LeftKnee;
  if (role == "TrackerRole_RightKnee") return R::RightKnee;
  if (role == "TrackerRole_LeftFoot" || role == "TrackerRole_LeftAnkle") return R::LeftFoot;
  if (role == "TrackerRole_RightFoot" || role == "TrackerRole_RightAnkle") return R::RightFoot;
  return R::None;
}

// Standable 3.1.0 Beta 3. Only physical trackers have type zero and a matching device id.
// The resolver further restricts these to serials connected to our driver.
inline runtime::BodyRoles StandableRoles(const std::filesystem::path& path) {
  std::ifstream in(path);
  if (!in) return {};
  const auto file = nlohmann::json::parse(in, nullptr, false);
  if (!file.is_object()) return {};
  using R = BodyRole;
  static constexpr R roles[] = {R::None, R::None, R::Chest, R::Waist, R::None, R::LeftElbow, R::None, R::LeftKnee,
                                R::None, R::LeftFoot, R::RightElbow, R::None, R::None, R::RightKnee, R::None, R::RightFoot};
  runtime::BodyRoles out;
  for (const auto& [serial, d] : file.items()) {
    if (serial.empty() || !d.is_object() || !d.contains("id") || d["id"] != serial ||
        !d.contains("deviceType") || d["deviceType"] != 0 || !d.contains("role") || !d["role"].is_number_integer()) continue;
    const auto id = d["role"].get<uint64_t>();
    if (id < std::size(roles) && roles[id] != R::None) out[serial] = roles[id];
  }
  return out;
}

}  // namespace lh::openvr
