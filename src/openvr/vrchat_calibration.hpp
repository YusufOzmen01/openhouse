#pragma once

// VRChat's full-body calibration, read from its log (output_log_*.txt) while its IK debug logging is on. Opening
// calibration already logs "Calibrating trackers..." and a first guess of which tracker is which body part
// ("Avatar calibration for tracker: LHR-... as 13 (primary)"); confirming the pose logs them again, then
// "Restore tracking...": that's the moment the player stands calibrated, and the parts in force.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <optional>
#include <regex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#ifdef __linux__
#include <sys/stat.h>
#endif

#include "background_writer.hpp"
#include "platform/external_file.hpp"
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
  static const std::regex slot(R"(Avatar calibration for tracker: (\S{1,256}) as (\d{1,3}) \(primary\))");
  std::smatch m;
  if (std::regex_search(line, m, slot)) {
    out.slots[m[1]] = std::atoi(m[2].str().c_str());
    return true;
  }
  return false;
}

// Where VRChat keeps its logs: the Windows profile, or Proton's prefix in each Steam library.
inline std::vector<std::filesystem::path> VrchatLogDirectories(const std::atomic<bool>& cancel) {
  namespace fs = std::filesystem;
  std::vector<fs::path> out;
  if (cancel) return {};
  const auto add = [&](const fs::path& dir) {
    const auto path = fs::weakly_canonical(dir);
    if (std::find(out.begin(), out.end(), path) == out.end()) out.push_back(path);
  };
#ifdef _WIN32
  if (const auto home = platform::Env("USERPROFILE"); !home.empty())
    add(platform::FsPath(home) / "AppData" / "LocalLow" / "VRChat" / "VRChat");
#else
  const char* home = std::getenv("HOME");
  if (!home) return out;
  std::vector<fs::path> steams = {fs::path(home) / ".local/share/Steam", fs::path(home) / ".steam/steam",
                                  fs::path(home) / ".var/app/com.valvesoftware.Steam/.local/share/Steam"};
  std::vector<fs::path> libraries;
  for (const auto& steam : steams) {
    libraries.push_back(steam);
    const auto file = steam / "steamapps" / "libraryfolders.vdf";
    const auto text = platform::ReadDiscoveryFile(file, &cancel);
    if (!text) throw std::runtime_error("cannot read Steam library index");
    for (const auto& path : platform::VdfValuesOfKey(*text, "path")) libraries.push_back(platform::FsPath(path));
  }
  for (const auto& lib : libraries) {
    if (cancel) return {};
    const fs::path dir = lib / "steamapps/compatdata/438100/pfx/drive_c/users/steamuser/AppData/LocalLow/VRChat/VRChat";
    add(dir);
  }
#endif
  return out;
}

// Skip calibrations already on disk when watching starts, including after an opt-out.
class VrchatLogWatcher {
 public:
  // New lines since the last call, parsed: calibrating when calibration opens; confirmed, with the slots last given,
  // when the player confirms the pose (they stand in it now).
  VrchatCalibration Poll(double now, const std::atomic<bool>& cancel = false) {
    VrchatCalibration out;
    namespace fs = std::filesystem;
    const bool initial = !lastScan_;
    if (initial) {
      started_ = fs::file_time_type::clock::now();
#ifdef __MINGW32__
      // MinGW truncates last_write_time to seconds, even for a log created just after startup.
      started_ = std::chrono::floor<std::chrono::seconds>(started_);
#endif
    }
    const bool refresh = initial || now - *lastScan_ >= (found_ ? 10 : 1);
    auto discovered = refresh ? VrchatLogDirectories(cancel) : std::vector<fs::path>{};
    bool found = false;
    // Drain every changed log, oldest first. A filename breaks ties on coarse clocks.
    using Stamp = std::pair<fs::file_time_type, fs::path>;
    std::vector<Stamp> changed;
    std::vector<fs::path> skipped;
    std::optional<Stamp> newest;
    bool readHeight = false;
    for (auto& [path, log] : logs_) log.seen = false;
    for (const auto& dir : refresh ? discovered : dirs_) {
      if (cancel) return {};
      if (!fs::is_directory(dir)) continue;  // absent is optional, access errors invalidate the baseline
      found = true;
      const bool newlyIndexed = refresh && std::find(dirs_.begin(), dirs_.end(), dir) == dirs_.end();
      for (const auto& e : fs::directory_iterator(dir)) {
        if (cancel) return {};
        const auto name = e.path().filename().u8string();
        if (name.rfind(u8"output_log_", 0) != 0 || e.path().extension() != ".txt") continue;
        if (fs::is_directory(e.path())) throw std::runtime_error("a directory in a log's place");
        // Asked of the file: MSVC's directory entry has what the listing said, and Windows leaves the size of a file
        // that's still open, as VRChat's log is, out of date there.
        const Stamp stamp{fs::last_write_time(e.path()), e.path()};
        const auto size = fs::file_size(e.path());
        auto [it, fresh] = logs_.try_emplace(e.path());
        auto& log = it->second;
        if (fresh) {
          const auto saved = std::find_if(absent_.begin(), absent_.end(), [&](const auto& item) { return item.first == e.path(); });
          if (saved != absent_.end()) {
            log = std::move(saved->second);
            absent_.erase(saved);
            fresh = false;
          }
        }
        // A new name in an observed directory is evidence of a new session. A newly indexed
        // library needs creation evidence too: an ordinary append changes the mtime of an old log.
        const bool old = fresh && (initial || stamp.first < started_ - std::chrono::milliseconds(10) ||
                                   (newlyIndexed && !CreatedSinceStart(e.path())));
        if (old && size) {
          log.offset = size;
          skipped.push_back(e.path());
        }
        if (!newest || *newest < stamp) newest = stamp, readHeight = old;
        if (size < log.size) log = {};
        if (size == log.size && stamp.first != log.modified && !log.boundary.empty()) log.verify = true;
        log.modified = stamp.first;
        log.seen = true;
        log.size = size;
        if (log.offset < size || log.verify) changed.push_back(stamp);
      }
    }
    // A failed enumeration cannot establish which sessions were already on disk.
    if (cancel) return {};
    found_ = found;
    if (refresh) {
      dirs_ = std::move(discovered);
      lastScan_ = now;
    }
    // Keep a bounded set of cursors through rotation, never unfinished calibration state.
    for (auto it = logs_.begin(); it != logs_.end();) {
      auto& log = it->second;
      if (log.seen) { ++it; continue; }
      log.ClearFragments();
      log.verify = !log.boundary.empty();
      if (absent_.size() == 32) absent_.erase(absent_.begin());
      absent_.emplace_back(it->first, std::move(log));
      it = logs_.erase(it);
    }
    if (readHeight && !latestHeight_) {
      const auto& path = newest->second;
      const auto size = logs_.at(path).size;
      Log tail;
      tail.size = size;
      tail.offset = size > (4u << 20) ? size - (4u << 20) : 0;
      Read(path, tail, out, cancel, true);
      logs_.at(path).boundary = std::move(tail.boundary);
    }
    // Even skipped logs need continuity evidence. Never wait for leases on historical files.
    for (const auto& path : skipped) {
      if (cancel) return {};
      auto& log = logs_.at(path);
      if (!log.boundary.empty()) continue;
      auto in = platform::OpenExternalFile(path);
      const auto n = std::min<uintmax_t>(log.offset, kBoundary);
      if (in && Seek(in.get(), log.offset - n)) {
        log.boundary.resize(n);
        if (std::fread(log.boundary.data(), 1, n, in.get()) != n) log.boundary.clear();
      }
    }
    std::sort(changed.begin(), changed.end());
    for (const auto& [time, path] : changed) {
      if (cancel) return {};
      Read(path, logs_.at(path), out, cancel, false);
    }
    return out;
  }
  bool Found() const { return found_; }

 private:
  bool CreatedSinceStart([[maybe_unused]] const std::filesystem::path& path) const {
#if defined(__linux__) && defined(STATX_BTIME)
    struct statx info{};
    if (::statx(AT_FDCWD, path.c_str(), 0, STATX_BTIME, &info) == 0 && (info.stx_mask & STATX_BTIME)) {
      const auto birth = std::chrono::seconds(info.stx_btime.tv_sec) + std::chrono::nanoseconds(info.stx_btime.tv_nsec);
      return birth >= std::chrono::file_clock::to_sys(started_).time_since_epoch();
    }
#endif
    return false;
  }

  static constexpr size_t kBoundary = 64;
  static bool Seek(FILE* in, uintmax_t offset) {
#ifdef _WIN32
    return !_fseeki64(in, offset, SEEK_SET);
#else
    return !fseeko(in, offset, SEEK_SET);
#endif
  }
  std::vector<std::filesystem::path> dirs_;
  bool found_ = false;
  struct Span { uintmax_t end; uint64_t order; };
  struct Log {
    uintmax_t offset = 0, size = 0;
    std::filesystem::file_time_type modified{};
    std::vector<Span> unread;
    bool seen = false, verify = false;
    std::optional<VrchatCalibration> pending;
    std::string partial, boundary;
    bool oversized = false;

    void ClearFragments() {
      pending.reset();
      partial.clear();
      oversized = false;
    }
  };
  std::map<std::filesystem::path, Log> logs_;
  std::vector<std::pair<std::filesystem::path, Log>> absent_;

  uint64_t sequence_ = 0, lastDelayed_ = 0, latestConfirmation_ = 0, latestHeight_ = 0;

  void Read(const std::filesystem::path& path, Log& log, VrchatCalibration& out,
            const std::atomic<bool>& cancel, bool heightOnly) {
    const auto order = ++sequence_;
    ReadLines(path, log, out, cancel, heightOnly, order);
    std::erase_if(log.unread, [&](const Span& span) { return span.end <= log.offset; });
    if (cancel || log.offset == log.size || (!log.unread.empty() && log.unread.back().end == log.size)) return;
    // Consecutive retries of one file share an order until a competing append or event intervenes.
    if (!log.unread.empty() && log.unread.back().order >= std::max({lastDelayed_, latestConfirmation_, latestHeight_})) {
      log.unread.back().end = log.size;
      return;
    }
    // Bound even alternating inaccessible files. Drop the oldest ambiguous prefix through its next newline.
    if (log.unread.size() == 128) {
      log.offset = log.unread.front().end;
      log.unread.erase(log.unread.begin());
      log.ClearFragments();
      log.boundary.clear();
      log.oversized = true;
    }
    log.unread.push_back({log.size, order});
    lastDelayed_ = order;
  }

  void ReadLines(const std::filesystem::path& path, Log& log, VrchatCalibration& out,
                 const std::atomic<bool>& cancel, bool heightOnly, uint64_t order) {
    auto in = platform::OpenExternalFile(path, &cancel);
    if (!in || !Seek(in.get(), log.offset - log.boundary.size())) {
      if (heightOnly && !cancel) throw std::runtime_error("couldn't open initial VRChat log");
      return;
    }
    char chunk[16384];
    // A path can return with a longer replacement. Resume only if the bytes at the cursor still match.
    if (!log.boundary.empty()) {
      if (std::fread(chunk, 1, log.boundary.size(), in.get()) != log.boundary.size()) return;
      if (log.boundary.compare(0, log.boundary.size(), chunk, log.boundary.size())) {
        log.offset = 0;
        log.ClearFragments();
        log.boundary.clear();
        if (!Seek(in.get(), 0)) return;
      }
    }
    log.verify = false;
    auto span = log.unread.begin();
    while (log.offset < log.size && !cancel) {
      const auto count = std::min<uintmax_t>(sizeof chunk, log.size - log.offset);
      if (std::fread(chunk, 1, count, in.get()) != count) {
        if (heightOnly) throw std::runtime_error("couldn't read initial VRChat log");
        return;  // retry the unread chunk
      }
      log.offset += count;
      const char* end = chunk + count;
      for (const char* p = chunk; p < end;) {
        const auto nl = std::find(p, end, '\n');
        // Skip oversized lines through their newline, even across polls.
        log.oversized |= log.partial.size() + (nl - p) > 8192;
        if (!log.oversized) log.partial.append(p, nl);
        if (nl == end) break;
        p = nl + 1;
        VrchatCalibration line;
        const bool parsed = !log.oversized && ParseVrchatLine(log.partial, line);
        log.partial.clear();
        log.oversized = false;
        if (!parsed) continue;
        const auto lineEnd = log.offset - (end - p);
        while (span != log.unread.end() && span->end < lineEnd) ++span;
        const auto stamp = span == log.unread.end() ? order : span->order;
        if (line.eyeHeight > 0 && stamp >= latestHeight_) {
          latestHeight_ = stamp;
          out.eyeHeight = line.eyeHeight;
        }
        if (heightOnly) continue;
        auto& pending = log.pending;
        if (line.calibrating) {
          pending.emplace();
          out.calibrating |= stamp >= latestConfirmation_;
        }
        if (line.confirmed && pending) {
          if (stamp >= latestConfirmation_) {
            latestConfirmation_ = stamp;
            out.confirmed = true;
            out.slots = std::move(pending->slots);
          }
          pending.reset();
        }
        if (pending) for (const auto& [serial, slot] : line.slots) {
          std::erase_if(pending->slots, [slot](const auto& entry) { return entry.second == slot; });
          pending->slots[serial] = slot;
        }
      }
      log.boundary.append(end - std::min<uintmax_t>(count, kBoundary), end);
      if (log.boundary.size() > kBoundary) log.boundary.erase(0, log.boundary.size() - kBoundary);
    }
  }
  std::optional<double> lastScan_;
  std::filesystem::file_time_type started_{};
};

// One poll at a time. Only the worker touches the watcher. The driver takes the
// result once busy_ clears, before posting another job.
class VrchatMonitor {
 public:
  struct Result {
    VrchatCalibration event;
    bool found = false, failed = false;
  };

  void Stop() {
    Reset();
    worker_.Stop();
    started_ = false;
    retryStart_ = 0;
    watcher_ = {};
    result_.reset();
  }
  void Reset() {
    cancel_ = true;
    lastPoll_.reset();  // discard even a poll still in flight
    ready_ = false;
  }
  bool Ready() const { return ready_; }

  std::optional<Result> Tick(double now, bool requested = false) {
    if (busy_) return {};
    if (!lastPoll_) result_.reset();
    if (result_) {
      if (!result_->failed) ready_ = true;
      return std::exchange(result_, std::nullopt);
    }
    // Throttle automatic polls only. An explicit enable must finish even at a frozen replay timestamp.
    if (!requested && ((!started_ && now < retryStart_) || (lastPoll_ && now - *lastPoll_ < 0.5))) return {};
    lastPoll_ = now;
    // Never post to an unstarted writer: its fallback runs synchronously on the pose thread.
    if (!started_) {
      try {
        worker_.Start();
        started_ = true;
      } catch (...) {
        retryStart_ = now + 0.5;
        return Result{{}, false, true};
      }
    }
    cancel_ = false;
    busy_ = true;
    worker_.Post([this, now, initial = !ready_] {
      try {
        if (initial) watcher_ = {};
        result_ = Result{watcher_.Poll(now, cancel_), watcher_.Found()};
      } catch (...) {
        result_.emplace().failed = true;
      }
      busy_ = false;
    });
    return {};
  }

 private:
  std::optional<double> lastPoll_;
  bool started_ = false;
  double retryStart_ = 0;
  bool ready_ = false;
  std::atomic<bool> busy_{false}, cancel_{false};
  std::optional<Result> result_;
  VrchatLogWatcher watcher_;
  BackgroundWriter worker_;
};

}  // namespace lh::openvr
