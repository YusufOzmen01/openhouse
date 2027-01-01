#pragma once

#include <nlohmann/json.hpp>

#include <cmath>
#include <iomanip>
#include <set>
#include <sstream>
#include <string>

namespace lh::report {

inline std::string String(const nlohmann::json& object, const std::string& key) {
  const auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

inline bool ValidDetectionStatus(const std::string& status) {
  return status == "idle" || status == "sampling" || status == "complete" || status == "uncertain";
}

// Older drivers have no detection telemetry and persist guesses over manual choices.
inline std::string DetectionStatus(const nlohmann::json& settings) {
  const auto detection = settings.find("roleDetection");
  if (detection == settings.end() || !detection->is_object()) return {};
  const auto elapsed = detection->find("elapsed"), status = detection->find("status");
  if (elapsed == detection->end() || !elapsed->is_number() || !std::isfinite(elapsed->get<double>()) || *elapsed < 0 ||
      status == detection->end() || !status->is_string()) return {};
  const auto& value = status->get_ref<const std::string&>();
  return ValidDetectionStatus(value) ? value : std::string();
}

inline std::string TrackerAssignments(const std::set<std::string>& present, const nlohmann::json& settings,
                                      std::string status) {
  const std::string heading = "\nTracker assignments\n";
  const auto roles = settings.find("trackerRoles"), sources = settings.find("trackerRoleSources"),
             conflicts = settings.find("bodyRoles");
  if (!ValidDetectionStatus(status) ||
      roles == settings.end() || !roles->is_object() || sources == settings.end() ||
      !sources->is_object() || conflicts == settings.end() || !conflicts->is_object())
    return heading + "  Unavailable\n";

  auto title = [](std::string s) {
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] -= 'a' - 'A';
    return s;
  };
  std::ostringstream out;
  out << heading << "  Detection status: " << title(status) << "\n";
  if (present.empty()) return out.str() + "  No connected, enabled trackers\n";
  out << "\n  Serial           Role           Source\n" << std::left;
  for (const auto& serial : present) {
    const auto source = String(*sources, serial);
    std::string role = title(String(*roles, serial)), detail;
    if (const auto it = conflicts->find(serial); it != conflicts->end()) {
      const auto owner = String(*it, "unusedBy");
      role = "Conflict";
      detail = title(String(*it, "role")) + (present.count(owner) ? " assigned to " + owner : " (stale owner)");
    } else if (role.empty()) {
      role = source == "Manual" ? "No role" : "Unassigned";
    }
    out << "  " << std::setw(16) << serial << ' ';
    if (source.empty()) out << role << '\n';
    else out << std::setw(14) << role << ' ' << source << '\n';
    if (!detail.empty()) out << "                   " << detail << '\n';
  }
  return out.str();
}

}  // namespace lh::report
