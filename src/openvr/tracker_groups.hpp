#pragma once

#include "runtime/tracker_group.hpp"
#include "room_publisher.hpp"
#include <nlohmann/json.hpp>
#include <functional>
#include <istream>

namespace lh::openvr {

// Owned by the driver polling thread. Snapshot and Session stay physical.
class TrackerGroups {
 public:
  using Message = std::function<void(LogLevel, const std::string&)>;
  explicit TrackerGroups(Message log) : log_(std::move(log)) {}
  void Clear();
  // Null means the caller must leave the current tuning alone.
  nlohmann::json Reload(std::istream& input);
  bool HasGroups() const { return !config_.empty(); }
  std::vector<std::string> Warnings() const;
  static bool Eligible(const DeviceState& device);
  void SetNames(const nlohmann::json& settings);
  static bool CanEnable(const nlohmann::json& row, const std::vector<DeviceState>& devices,
                        const nlohmann::json& previous = nullptr);
  void Configure(const nlohmann::json& settings);
  void CheckRoles(const std::vector<DeviceState>& devices);
  void UpdateRoom(const SessionSnapshot& room, const Eigen::Isometry3d& rawFromWorld, double now,
                  uint64_t resets, bool trimApplied = false);
  bool Hidden(const DeviceInfo& device) const;
  bool Changed(const std::string& serial) const;
  bool Primary(const std::string& serial) const;
  runtime::TrackerGroup* FusedFilter(const std::string& serial);
  bool Fused(const std::string& serial) { return FusedFilter(serial) != nullptr; }
  using Record = std::function<void(const nlohmann::json&)>;
  void Publish(std::vector<DeviceUpdate>& updates, double now,
               const Record& record = {}, bool settled = true, bool hidesInvalid = false,
               bool detailed = false);
  nlohmann::json Status() const;
  bool Relearn(const std::string& primary);
  static bool Edit(nlohmann::json& settings, const nlohmann::json& command, std::string* error);

 private:
  using Geometry = std::map<uint32_t, RoomSettle::Base>;
  struct Calibration {
    Geometry stations;
    std::set<uint32_t> used;
    void Include(const DevicePose& pose);
    bool Changed(const Geometry& current) const;
  };
  struct Pair {
    std::string name, first, second, firstName;
    bool enabled = false, wrongRole = false, changed = false;
    bool fused = false, shadowFailed = false;
    runtime::TrackerGroup filter;
    runtime::ModeGlide glide;
    Calibration calibration;
    double lastReport = -1e9, lastWarn = -1e9, lastRecord = -1e9;
    double firstTime = -1;
    bool correcting = false;
    Pose lastPose;
    std::array<double, 3> lastVelocity{}, lastGyro{};
    std::string carrier, warning;
    bool unavailable = false, tracked = false, ready = false;
    // Reserve the serial before registration. Activation needs a real pose.
    bool Reserved() const { return enabled && !wrongRole; }
    bool Active() const { return Reserved() && tracked; }
  };
  void Warn(Pair& pair, const std::string& warning);
  bool Stable(const DevicePose& pose) const;
  Geometry geometry_;
  std::string roomId_;
  uint64_t originEpoch_ = 0;
  bool trimApplied_ = false, levelSettled_ = false;
  std::map<uint32_t, RoomSettle> stations_;
  std::set<uint32_t> stable_;
  uint64_t resets_ = 0;
  Message log_;
  std::string readError_;
  std::vector<std::string> warnings_;
  nlohmann::json config_ = nlohmann::json::array();
  std::vector<Pair> pairs_;
};

}  // namespace lh::openvr
