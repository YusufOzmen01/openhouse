#pragma once

#include <filesystem>
#include <string_view>

#include "platform/platform.hpp"
#include "runtime/model_scale.hpp"
#include "runtime/covered_legs.hpp"

namespace lh::openvr {

// An empty host serial counts toward membership, but automatic claims wait for the registration batch.
inline std::set<std::string> AssignableTrackers(const std::map<std::string, std::string>& hostSerials,
                                                const runtime::BodyRoles& manual) {
  std::set<std::string> out;
  for (const auto& [radio, host] : hostSerials)
    if (!host.empty() || manual.count(radio)) out.insert(radio);
  return out;
}

// VRChat and Standable see the registered serial. Older profiles can still name the radio.
inline runtime::BodyRoles RadioRoles(const runtime::BodyRoles& roles, const std::map<std::string, std::string>& hostSerials) {
  runtime::BodyRoles out;
  if (roles.empty()) return out;
  for (const auto& [radio, host] : hostSerials) {
    if (host.empty()) continue;
    // Never borrow another connected radio's assignment as an alias.
    const bool alias = host != radio && !hostSerials.count(host);
    auto it = roles.find(alias ? host : radio);
    if (alias && it == roles.end()) it = roles.find(radio);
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
inline runtime::BodyRoles StandableRoles(const nlohmann::json& file) {
  using R = BodyRole;
  // Steam build 26843454, Standable.exe role table RVA 0x157420: 4/5 left upper arm/forearm, 10/11 right upper arm/forearm.
  static constexpr R roles[] = {R::None, R::None, R::Chest, R::Waist, R::LeftElbow, R::LeftElbow, R::None, R::LeftKnee,
                                R::None, R::LeftFoot, R::RightElbow, R::RightElbow, R::None, R::RightKnee, R::None, R::RightFoot};
  runtime::BodyRoles out;
  for (const auto& [serial, d] : file.items()) {
    if (serial.empty() || !d.is_object() || !d.contains("id") || d["id"] != serial ||
        !d.contains("deviceType") || d["deviceType"] != 0 || !d.contains("role") || !d["role"].is_number_integer()) continue;
    const auto id = d["role"].get<uint64_t>();
    if (id < std::size(roles) && roles[id] != R::None) out[serial] = roles[id];
  }
  return out;
}

struct StandableProfile {
  using Clock = std::chrono::steady_clock;
  std::filesystem::path path;
  runtime::BodyRoles roles;
  std::optional<Clock::time_point> missingSince;

  void Poll(const std::atomic<bool>* cancel = nullptr, std::optional<Clock::time_point> at = {}) {
    if (cancel && *cancel) return;
    if (path.empty()) {
      const auto dir = runtime::DriverResourceDirectory("standable", cancel);
      if (dir.empty()) return;
      path = platform::FsPath(dir).parent_path() / "saves" / "dm_devices.json";
    }
    std::error_code ec;
    if (std::filesystem::status(path, ec).type() == std::filesystem::file_type::not_found) {
      // A file replacement can briefly leave no profile at all.
      const auto now = at.value_or(Clock::now());
      if (!missingSince) missingSince = now;
      else if (now - *missingSince >= std::chrono::seconds(1)) {
        roles.clear();
        path.clear();
        missingSince.reset();
      }
      return;
    }
    missingSince.reset();
    const auto text = platform::ReadDiscoveryFile(path, cancel, 4u << 20, false);
    if (!text || (cancel && *cancel)) return;
    const auto file = nlohmann::json::parse(*text, nullptr, false);
    if (file.is_object()) roles = StandableRoles(file);
  }
};

}  // namespace lh::openvr
