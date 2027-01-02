#pragma once
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include "lh/bug_report.hpp"
#include "lh/telemetry.hpp"
#include "telemetry_client.hpp"

namespace openhouse::viewer {

// Report > Save bug report: the zip is written on its own thread (a long recording takes
// a few seconds); the menu bar says how it went.
class BugReport {
 public:
  ~BugReport() { if (thread_.joinable()) thread_.join(); }
  bool Busy() const { return busy_; }
  std::string Status() { std::lock_guard lock(mutex_); return status_; }
  void Save(const TelemetryClient& client) {
    if (busy_) return;
    if (thread_.joinable()) thread_.join();
    lh::BugReportOptions options;
    options.summary = Summary(client);
    for (const auto& l : client.Logs()) {
      char time[32];
      std::snprintf(time, sizeof time, "%10.3f ", l.time);
      options.log += time + std::string(lh::LogLevelName(l.level)) + " " + (l.serial.empty() ? "" : l.serial + " ") + l.text + "\n";
    }
    busy_ = true;
    { std::lock_guard lock(mutex_); status_ = "Saving the bug report..."; }
    try {
      thread_ = std::thread([this, options = std::move(options)] {
        std::string error;
        const std::string path = lh::SaveBugReport(options, &error);
        std::lock_guard lock(mutex_);
        status_ = path.empty() ? "Bug report failed: " + error : "Bug report saved: " + path;
        busy_ = false;
      });
    } catch (const std::system_error& e) {
      std::lock_guard lock(mutex_);
      status_ = std::string("Bug report failed: ") + e.what();
      busy_ = false;
    }
  }

 private:
  static std::string Summary(const TelemetryClient& client) {
    if (!client.Connected()) return "viewer: not connected to the driver\n\nTracker assignments\n  Unavailable (disconnected)\n";
    if (!client.HaveState()) return "viewer: waiting for driver state\n\nTracker assignments\n  Unavailable\n";
    const State& s = client.Current();
    std::string out = "driver " + (client.Version().empty() ? std::string("(older than 1.0)") : client.Version()) + " in " +
                      client.Host() + "\nroom " + s.room.id + (s.room.settled ? ", settled" : ", not settled") + "\n\ndevices:\n";
    for (const auto& d : s.devices)
      out += "  " + d.serial + " " + d.role + " " + d.model + ": " + (d.connected ? d.state : "disconnected") + "\n";
    out += s.TrackerAssignments(lh::telemetry::HostClockSeconds());
    out += "\nbase stations:\n";
    char line[160];
    for (const auto& b : s.bases) {
      std::snprintf(line, sizeof line, "  %s channel %s: %s%s, %.1f mm, %d keyframes\n", b.serial.c_str(),
                    b.channel.empty() ? "?" : b.channel.c_str(), b.seen ? "seen" : "not seen",
                    !b.placed ? ", not placed" : b.learned ? ", learned" : ", learning", b.sigma * 1000, b.observations);
      out += line;
    }
    return out;
  }

  std::thread thread_;
  std::atomic<bool> busy_{false};
  std::mutex mutex_;
  std::string status_;
};

}  // namespace openhouse::viewer
