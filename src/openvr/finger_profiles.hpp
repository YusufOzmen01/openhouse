#pragma once
#include <atomic>
#include <fstream>
#include <optional>
#include <map>
#include <set>
#include <vector>
#include <nlohmann/json.hpp>
#include "finger_calibration.hpp"
#include "finger_overrides_json.hpp"
#include "platform/platform.hpp"

namespace lh::openvr {

// Shared with driver settings. An unreadable existing file must never become an empty one.
template<class Change>
bool UpdateJsonFile(const std::filesystem::path& path, Change change, std::atomic_flag* cancelled = nullptr,
                    nlohmann::json::parser_callback_t validate = {}) {
  using nlohmann::json;
  json file;
  if (std::filesystem::exists(path)) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open settings");
    file = json::parse(in, validate);
    // A raw NUL also ends a JSON token stream, but does not set the file's EOF bit.
    if (!in.eof() || in.fail() || !file.is_object()) throw std::runtime_error("invalid settings");
  }
  if (!change(file)) return false;
  std::filesystem::create_directories(path.parent_path());
  auto temp = path;
  temp += ".tmp";
  {
    std::ofstream out(temp);
    out << file.dump(2) << "\n";
    out.close();
    if (!out) throw std::runtime_error("cannot write temporary settings");
  }
  // Cancellation and replacement compete once, after all potentially slow preparation.
  if (cancelled && cancelled->test_and_set()) {
    std::filesystem::remove(temp);
    throw std::runtime_error("finger edit cancelled");
  }
  platform::ReplaceFile(temp, path);
  return true;
}

using FingerProfiles = std::map<std::string, FingerProfile>;

inline std::optional<FingerProfile> ProfileFor(const FingerProfiles& profiles, const std::string& id) {
  if (auto it = profiles.find(id); it != profiles.end()) return it->second;
  return {};
}

using FingerOverridesBySerial = std::map<std::string, FingerOverrides>;
inline FingerOverrides OverridesFor(const FingerOverridesBySerial& overrides, const std::string& id) {
  if (auto it = overrides.find(id); it != overrides.end()) return it->second;
  return {};
}
struct FingerOverrideChange { FingerOverrides expected, value; };

struct FingerEdit {
  std::string serial;
  std::optional<FingerProfile> expected, save;
  std::optional<FingerOverrideChange> overrideChange{};
};

// A conflict returns the latest snapshot for the driver to reconcile without writing.
struct FingerSnapshot {
  FingerProfiles profiles;
  bool committed = false;
  FingerOverridesBySerial overrides;
};

inline FingerSnapshot ReadFingerProfiles(const std::filesystem::path& path, const FingerEdit* edit = nullptr,
                                         std::atomic_flag* cancelled = nullptr) {
  platform::ProcessLock lock;
  if (edit) {
    std::filesystem::create_directories(path.parent_path());
    if (!lock.Acquire(std::chrono::seconds(1), path)) throw std::runtime_error("finger profiles busy");
  }
  using nlohmann::json;
  FingerSnapshot result;
  auto& profiles = result.profiles;
  // Reject ambiguous profiles before the parser can silently replace an earlier key.
  std::vector<std::set<std::string>> keys;
  using Event = json::parse_event_t;
  auto uniqueKeys = [&](int, Event event, json& value) {
    if (event == Event::object_start) keys.emplace_back();
    if (event == Event::object_end) keys.pop_back();
    if (event == Event::key && !keys.back().insert(value.get<std::string>()).second)
      throw std::runtime_error("duplicate finger profile key");
    return true;
  };
  result.committed = UpdateJsonFile(path, [&](json& file) {
    if (file.is_null()) file = {{"version", 1}, {"controllers", json::object()}};
    if (!file.at("version").is_number_integer() || file.at("version") != 1 || !file.at("controllers").is_object())
      throw std::runtime_error("invalid finger profile file");
    auto& controllers = file.at("controllers");
    for (const auto& [id, entry] : controllers.items()) {
      auto values = [&](const char* name) {
        const auto& v = entry.at(name);
        if (!v.is_array() || v.size() != 4 || !std::all_of(v.begin(), v.end(), [](auto& n) { return n.is_number(); }))
          throw std::runtime_error("invalid finger readings");
        return v.get<FingerValues>();
      };
      FingerProfile p{values("open"), values("rest"), values("closed")};
      if (id.empty() || p.InvalidFinger() >= 0) throw std::runtime_error("invalid finger profile");
      profiles.emplace(id, p);
    }
    if (file.contains("sensorOverrides")) {
      const auto& entries = file.at("sensorOverrides");
      if (!entries.is_object()) throw std::runtime_error("invalid sensor override map");
      for (const auto& [id, entry] : entries.items()) {
        auto o = ParseFingerOverrides(entry);
        if (id.empty() || !o) throw std::runtime_error("invalid sensor overrides");
        if (!o->Default()) result.overrides.emplace(id, *o);
      }
    }
    if (!edit) return false;
    const auto& [serial, expected, save, change] = *edit;
    if (serial.empty()) throw std::runtime_error("missing serial");
    if (change) {
      if (OverridesFor(result.overrides, serial) != change->expected) return false;
      if (!change->value.Valid()) throw std::runtime_error("invalid sensor overrides");
      if (!file.contains("sensorOverrides")) file["sensorOverrides"] = json::object();
      if (change->value.Default()) {
        file["sensorOverrides"].erase(serial);
        result.overrides.erase(serial);
      } else {
        file["sensorOverrides"][serial] = FingerOverridesJson(change->value);
        result.overrides[serial] = change->value;
      }
      return true;
    }
    if (ProfileFor(profiles, serial) != expected) return false;
    if (save) {
      if (save->InvalidFinger() >= 0) throw std::runtime_error("invalid finger profile");
      controllers[serial] = {{"open", save->open}, {"rest", save->rest}, {"closed", save->closed}};
      profiles[serial] = *save;
    } else {
      if (!profiles.erase(serial)) throw std::runtime_error("missing finger profile");
      controllers.erase(serial);
    }
    return true;
  }, cancelled, uniqueKeys);
  return result;
}

}  // namespace lh::openvr
