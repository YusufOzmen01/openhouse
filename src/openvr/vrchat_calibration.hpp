#pragma once

// VRChat's full-body calibration, read from its log (output_log_*.txt) while its IK debug logging is on. Opening
// calibration already logs "Calibrating trackers..." and a first guess of which tracker is which body part
// ("Avatar calibration for tracker: LHR-... as 13 (primary)"); confirming the pose logs them again, then
// "Restore tracking...": that's the moment the player stands calibrated, and the parts in force.

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <regex>
#include <string>
#include <vector>

#include "lh/session.hpp"
#include "platform/platform.hpp"

namespace lh::openvr {

// VRChat's tracker slots, as its log numbers them.
inline std::optional<lh::BodyRole> VrchatSlotRole(int slot) {
  switch (slot) {
    case 11: return lh::BodyRole::LeftFoot;
    case 12: return lh::BodyRole::RightFoot;
    case 13: return lh::BodyRole::Waist;
    case 18: return lh::BodyRole::LeftElbow;
    case 19: return lh::BodyRole::RightElbow;
    case 20: return lh::BodyRole::LeftKnee;
    case 21: return lh::BodyRole::RightKnee;
    case 24: return lh::BodyRole::Chest;
    default: return std::nullopt;
  }
}

struct VrchatCalibration {
  bool calibrating = false;                // calibration opened (the player isn't in the pose yet)
  bool confirmed = false;                  // the player just confirmed the calibration pose
  std::map<std::string, int> slots;        // serial -> VRChat's slot, from this calibration
  double eyeHeight = 0;                    // the player's real eye height as set in VRChat (m), when it said
};

// One log line into the calibration under way; true when it was one of ours.
inline bool ParseVrchatLine(const std::string& line, VrchatCalibration& out) {
  if (line.find("[IK Debug Log]") == std::string::npos) return false;
  if (line.find("[IK Debug Log] Calibrating trackers...") != std::string::npos) {
    out.calibrating = true;
    return true;
  }
  if (line.find("[IK Debug Log] Restore tracking...") != std::string::npos) {
    out.confirmed = true;
    return true;
  }
  if (const auto at = line.find("eye height:"); at != std::string::npos && line.find("Changed player height") != std::string::npos) {
    out.eyeHeight = std::atof(line.c_str() + at + 11);
    return out.eyeHeight > 0;
  }
  static const std::regex slot(R"(Avatar calibration for tracker: (\S+) as (\d{1,3}) \(primary\))");
  std::smatch m;
  if (std::regex_search(line, m, slot)) {
    out.slots[m[1]] = std::atoi(m[2].str().c_str());
    return true;
  }
  return false;
}

// Where VRChat keeps its logs: the Windows profile, or Proton's prefix in each Steam library.
inline std::vector<std::filesystem::path> VrchatLogDirectories() {
  namespace fs = std::filesystem;
  std::vector<fs::path> out;
  std::error_code ec;
#ifdef _WIN32
  if (const auto home = platform::Env("USERPROFILE"); !home.empty())
    out.push_back(platform::FsPath(home) / "AppData" / "LocalLow" / "VRChat" / "VRChat");
#else
  const char* home = std::getenv("HOME");
  if (!home) return out;
  std::vector<fs::path> steams = {fs::path(home) / ".local/share/Steam", fs::path(home) / ".steam/steam",
                                  fs::path(home) / ".var/app/com.valvesoftware.Steam/.local/share/Steam"};
  std::vector<fs::path> libraries;
  for (const auto& steam : steams) {
    libraries.push_back(steam);
    const auto file = steam / "steamapps" / "libraryfolders.vdf";
    if (!fs::is_regular_file(file, ec)) continue;
    std::ifstream vdf(file);
    std::string text;
    if (!std::getline(vdf, text, '\0')) continue;
    for (const auto& path : platform::VdfValuesOfKey(text, "path")) libraries.push_back(platform::FsPath(path));
  }
  for (const auto& lib : libraries) {
    const fs::path dir = lib / "steamapps/compatdata/438100/pfx/drive_c/users/steamuser/AppData/LocalLow/VRChat/VRChat";
    if (fs::is_directory(dir, ec) && std::find(out.begin(), out.end(), fs::weakly_canonical(dir, ec)) == out.end())
      out.push_back(fs::weakly_canonical(dir, ec));
  }
#endif
  out.erase(std::remove_if(out.begin(), out.end(), [&](const fs::path& p) { return !fs::is_directory(p, ec); }), out.end());
  return out;
}

// Skip calibrations already on disk when watching starts, including after an opt-out.
class VrchatLogWatcher {
 public:
  // New lines since the last call, parsed: calibrating when calibration opens; confirmed, with the slots last given,
  // when the player confirms the pose (they stand in it now).
  VrchatCalibration Poll(double now) {
    VrchatCalibration out;
    namespace fs = std::filesystem;
    std::error_code ec;
    const bool initial = !lastScan_;
    if (initial) started_ = fs::file_time_type::clock::now();
    if (initial || now - *lastScan_ >= (dirs_.empty() ? 1 : 10)) {
      lastScan_ = now;
      dirs_ = VrchatLogDirectories();
    }
    fs::path newest;
    fs::file_time_type newestTime{};
    bool readHeight = false;
    for (const auto& dir : dirs_)
      for (fs::directory_iterator it(dir, ec), end; it != end; it.increment(ec)) {
        const auto& e = *it;
        const auto name = e.path().filename().u8string();
        if (name.rfind(u8"output_log_", 0) != 0 || e.path().extension() != ".txt") continue;
        const auto t = e.last_write_time(ec);
        if (ec) continue;
        // An append can make any old log the newest. Skip its history before that happens.
        const bool old = (initial || t < started_ - std::chrono::milliseconds(10)) && !logs_.count(e.path());
        if (old) {
          const auto size = e.file_size(ec);
          if (ec) continue;
          auto& log = logs_[e.path()];
          log.offset = log.size = size;
        }
        if (newest.empty() || t > newestTime) {
          newest = e.path();
          newestTime = t;
          readHeight = old;
        }
      }
    if (newest.empty()) return out;
    auto& log = logs_[newest];
    auto& [offset, previousSize, pending] = log;
    if (readHeight) {
      std::ifstream in(newest, std::ios::binary);
      uintmax_t from = offset > (4u << 20) ? offset - (4u << 20) : 0;
      in.seekg(std::streamoff(from));
      for (std::string line; from < offset && std::getline(in, line); from += line.size() + 1) {
        VrchatCalibration l;
        if (ParseVrchatLine(line, l) && l.eyeHeight > 0) out.eyeHeight = l.eyeHeight;
      }
      return out;
    }
    const auto size = fs::file_size(newest, ec);
    if (ec) return out;
    if (size < previousSize || size < offset) log = {};
    if (size == previousSize) return out;
    std::ifstream in(newest, std::ios::binary);
    in.seekg(std::streamoff(offset));
    for (std::string text; offset < size;) {
      if (!std::getline(in, text)) return out;  // Retry from the last complete line on a read error.
      if (text.size() >= size - offset) break;  // Its newline wasn't in this poll's snapshot.
      if (in.eof()) return out;
      offset += text.size() + 1;
      VrchatCalibration line;
      if (!ParseVrchatLine(text, line)) continue;
      if (line.calibrating) pending.emplace(), out.calibrating = true;
      if (line.confirmed && pending) {
        out.confirmed = true;
        out.slots = std::move(pending->slots);
        pending.reset();
      }
      if (line.eyeHeight > 0) out.eyeHeight = line.eyeHeight;
      if (pending) for (const auto& [serial, slot] : line.slots) {
        std::erase_if(pending->slots, [slot](const auto& entry) { return entry.second == slot; });
        pending->slots[serial] = slot;
      }
    }
    previousSize = size;
    return out;
  }
  bool Found() const { return !dirs_.empty(); }

 private:
  std::vector<std::filesystem::path> dirs_;
  struct Log {
    uintmax_t offset = 0, size = 0;
    std::optional<VrchatCalibration> pending;
  };
  std::map<std::filesystem::path, Log> logs_;
  std::optional<double> lastScan_;
  std::filesystem::file_time_type started_{};
};

}  // namespace lh::openvr
