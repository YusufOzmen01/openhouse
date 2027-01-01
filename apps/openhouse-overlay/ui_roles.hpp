#pragma once
#include <algorithm>
#include <string_view>
#include <nlohmann/json.hpp>

namespace openhouse::overlay {

// The older driver clears a role with an empty string and locks the menu during VRChat calibration.
struct RoleMenu {
  bool modern, vrchat, manual, conflict;
  std::string_view role;

  struct Choice { const char* wire; bool selected; };
  bool Locked() const { return !modern && vrchat; }
  Choice Automatic() const { return {"", !manual}; }
  Choice NoRole() const { return {modern ? "none" : "", (!modern || manual) && role.empty() && !conflict}; }
  Choice Named(const char* wire) const { return {wire, (!modern || manual) && role == wire}; }
};

inline bool TrackerHold(const nlohmann::json& settings) { return settings.value("holdCoveredTrackers", false); }

inline bool TrackerHoldReady(const nlohmann::json& settings, const auto& trackers) {
  return TrackerHold(settings) && std::any_of(trackers.begin(), trackers.end(), [](const auto* d) { return d->holdCovered; });
}

inline bool MissingFootPivot(const auto& roles) {
  return !roles.count("waist") && ((roles.count("left foot") && !roles.count("left knee")) ||
                                    (roles.count("right foot") && !roles.count("right knee")));
}

}  // namespace openhouse::overlay
