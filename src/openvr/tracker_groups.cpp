#include "tracker_groups.hpp"
#include "common/tracker_names.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <stdexcept>

namespace lh::openvr {
namespace {
using Json = nlohmann::json;

bool Label(const Json& value) {
  if (!value.is_string()) return false;
  const auto& text = value.get_ref<const std::string&>();
  return !text.empty() && telemetry::IsTrackerName(text) && telemetry::TrimTrackerName(text) == text;
}

bool Valid(const Json& row) {
  if (!row.is_object() || !row.contains("name") || !Label(row["name"]) ||
      !row.contains("enabled") || !row["enabled"].is_boolean() || !row.contains("serials")) return false;
  if (row.contains("mode") && row["mode"] != "shadow" && row["mode"] != "fused") return false;
  const auto& s = row["serials"];
  return s.is_array() && s.size() == 2 && Label(s[0]) && Label(s[1]) && s[0] != s[1];
}

bool FusedMode(const Json& row) {
  return row.contains("mode") && row["mode"] == "fused";
}

bool Finite(const DevicePose& p) {
  auto finite = [](const auto& values) {
    return std::all_of(values.begin(), values.end(), [](double x) { return std::isfinite(x); });
  };
  auto pose = [&](const Pose& x) { return finite(x.position) && finite(x.orientation); };
  return std::isfinite(p.hostTime) && std::isfinite(p.lightAge) && std::isfinite(p.positionVariance) &&
         pose(p.worldFromImu) && pose(p.worldFromHead) && pose(p.imuFromHead) &&
         finite(p.velocity) && finite(p.angularVelocity) && finite(p.acceleration);
}

bool Finite(const runtime::TrackerGroup::Status& s) {
  return std::isfinite(s.primary) && std::isfinite(s.secondary) && std::isfinite(s.offset) &&
         std::isfinite(s.distance) && std::isfinite(s.degrees);
}

bool Tracked(const DevicePose& pose) {
  return pose.valid && pose.state == TrackingState::Tracking && pose.lightAge <= .030;
}

bool VisibleTracker(const DeviceInfo& info) {
  if (info.role != DeviceRole::Tracker) return false;
  std::string cls = info.deviceClass;
  for (char& c : cls) c = char(std::tolower(static_cast<unsigned char>(c)));
  return cls != "null";
}

Json Groups(const Json& settings) {
  return settings.contains("trackerGroups") ? settings["trackerGroups"] : Json::array();
}
}  // namespace

void TrackerGroups::Clear() {
  pairs_.clear();
  geometry_.clear();
  stations_.clear();
  stable_.clear();
  config_ = Json::array();
  warnings_.clear();
  readError_.clear();
}

Json TrackerGroups::Reload(std::istream& input) {
  Json settings;
  if (input) settings = Json::parse(input, nullptr, false);
  if (input.bad() || !settings.is_object()) {
    if (readError_.empty()) {
      readError_ = HasGroups() ? "Cannot read settings.json. Keeping the last tracker groups."
                               : "Cannot read settings.json. No saved tracker groups available.";
      log_(LogLevel::Warn, readError_);
    }
    return nullptr;
  }
  Configure(settings);
  return settings;
}

std::vector<std::string> TrackerGroups::Warnings() const {
  auto result = warnings_;
  if (!readError_.empty()) result.push_back(readError_);
  return result;
}

bool TrackerGroups::Eligible(const DeviceState& d) {
  return d.info.connected && d.info.enabled && VisibleTracker(d.info) && Tracked(d.pose);
}

void TrackerGroups::SetNames(const Json& settings) {
  const auto names = settings.find("trackerNames");
  for (auto& p : pairs_) {
    p.firstName = p.first;
    if (names == settings.end() || !names->is_object()) continue;
    const auto it = names->find(p.first);
    if (it != names->end() && Label(*it)) p.firstName = it->get<std::string>();
  }
}

bool TrackerGroups::CanEnable(const Json& row, const std::vector<DeviceState>& devices, const Json& previous) {
  if (row.is_null()) return true;  // removing
  if (!Valid(row)) return false;
  if (!row["enabled"].get<bool>()) return true;
  // A mode switch reserves no new devices. Allow a return to shadow even in darkness.
  // Edit still checks the previous row against the file before accepting the change.
  if (Valid(previous) && previous["enabled"] == true && previous["serials"] == row["serials"] &&
      previous["name"] == row["name"] && FusedMode(previous) != FusedMode(row)) return true;
  const auto& primary = row["serials"][0].get_ref<const std::string&>();
  return std::any_of(devices.begin(), devices.end(), [&](const auto& d) {
    return d.info.serial == primary && Eligible(d);
  });
}

void TrackerGroups::Configure(const Json& settings) {
  const auto rows = Groups(settings);
  if (!settings.is_object() || !rows.is_array()) {
    const std::string msg = "Invalid trackerGroups. Keeping previous groups.";
    if (readError_ != msg) log_(LogLevel::Warn, msg);
    readError_ = msg;
    return;
  }
  readError_.clear();
  if (rows == config_) return;
  config_ = rows;
  warnings_.clear();
  auto warn = [&](const std::string& message) {
    warnings_.push_back(message);
    log_(LogLevel::Warn, message);
  };
  std::vector<Pair> next;
  std::map<std::string, int> count;
  for (const auto& row : rows)
    if (Valid(row)) for (const auto& s : row["serials"]) ++count[s.get<std::string>()];

  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows[i];
    if (!Valid(row)) {
      warn("Ignoring trackerGroups[" + std::to_string(i) +
           "]: expected a name, two distinct serials, enabled and optional mode (shadow or fused)");
      continue;
    }
    Pair pair;
    pair.name = row["name"];
    pair.firstName = pair.first = row["serials"][0].get<std::string>();
    pair.second = row["serials"][1];
    pair.enabled = row["enabled"];
    pair.fused = FusedMode(row);
    if (count[pair.first] > 1 || count[pair.second] > 1) {
      const auto& shared = count[pair.first] > 1 ? pair.first : pair.second;
      warn(pair.name + ": duplicate serial " + shared + " across groups. All pairs using it are ignored.");
      continue;
    }
    const auto old = std::find_if(pairs_.begin(), pairs_.end(), [&](const Pair& p) {
      return p.first == pair.first && p.second == pair.second && p.enabled == pair.enabled;
    });
    if (old != pairs_.end()) {
      old->name = pair.name;
      if (old->fused != pair.fused) {
        if (pair.fused) old->filter.EnterFused(old->glide);
        old->fused = pair.fused;
        old->shadowFailed = false;
        old->firstTime = old->lastRecord = -1;
        log_(LogLevel::Info, pair.name + (pair.fused ? " mode: fused" : " mode: shadow"));
      }
      next.push_back(std::move(*old));
    } else {
      if (pair.enabled) log_(LogLevel::Info, "Tracker group configured: " + pair.name);
      next.push_back(std::move(pair));
    }
  }
  pairs_ = std::move(next);
}

void TrackerGroups::Warn(Pair& p, const std::string& warning) {
  if (p.warning == warning) return;
  p.warning = warning;
  if (!warning.empty()) log_(LogLevel::Warn, p.name + ": " + warning);
}

void TrackerGroups::CheckRoles(const std::vector<DeviceState>& devices) {
  for (auto& p : pairs_) {
    const bool wrong = p.enabled && std::any_of(devices.begin(), devices.end(), [&](const auto& d) {
      return (d.info.serial == p.first && !VisibleTracker(d.info)) ||
             (d.info.serial == p.second && d.info.role != DeviceRole::Tracker);
    });
    if (wrong == p.wrongRole) continue;
    p.wrongRole = wrong;
    p.filter = {};
    p.calibration = {};
    p.firstTime = -1;
    p.correcting = false;
    p.unavailable = false;
    p.tracked = false;
    Warn(p, wrong ? "Group ignored. A member is not a tracker or the primary is hidden." : "");
  }
}

// Coverage spans the last half second, including stations that are no
// longer the primary. Freeze both members' contributors at confirmation.
void TrackerGroups::Calibration::Include(const DevicePose& pose) {
  if (pose.primaryBase) used.insert(pose.primaryBase);
  for (const auto& c : pose.coverage)
    if (c.frames) used.insert(c.base);
}

// Compare against the learned geometry, never the preceding poll. A rigid
// frame change maps every contributor by the same rotation and translation.
bool TrackerGroups::Calibration::Changed(const Geometry& current) const {
  if (used.empty()) return false;
  const auto anchor = *used.begin();
  if (!stations.count(anchor) || !current.count(anchor)) return true;
  const auto transform = current.at(anchor).rawFromBase * stations.at(anchor).rawFromBase.inverse();
  auto close = [](const Eigen::Isometry3d& delta) {
    return delta.translation().norm() <= RoomSettle::kNewEpoch &&
           Eigen::AngleAxisd(delta.rotation()).angle() <= RoomSettle::kNewEpochRad;
  };
  for (auto id : used) {
    auto it = current.find(id);
    if (it == current.end() || !it->second.Good() || !stations.count(id)) return true;
    const auto& before = stations.at(id);
    if (it->second.serial != before.serial ||
        !close((transform * before.rawFromBase).inverse() * it->second.rawFromBase)) return true;
  }
  // A single contributor cannot witness its own correction. If it moved,
  // check the rest of the room for evidence of a common frame change.
  if (used.size() == 1 && !close(stations.at(anchor).rawFromBase.inverse() * current.at(anchor).rawFromBase)) {
    for (const auto& [id, before] : stations) {
      auto it = current.find(id);
      if (id != anchor && before.Good() && it != current.end() && it->second.Good() &&
          !close((transform * before.rawFromBase).inverse() * it->second.rawFromBase)) return true;
    }
  }
  return false;
}

// Keep the host's full-room settlement unchanged. Time each station
// independently so changes in coverage do not restart a stable station.
void TrackerGroups::UpdateRoom(const SessionSnapshot& room, const Eigen::Isometry3d& rawFromWorld,
                               double now, uint64_t resets, bool trimApplied) {
  stable_.clear();
  geometry_.clear();
  const bool newRoom = resets != resets_ || room.roomId != roomId_ || room.originEpoch != originEpoch_;
  const bool newEpoch = newRoom || trimApplied != trimApplied_ || room.levelSettled != levelSettled_;
  trimApplied_ = trimApplied;
  levelSettled_ = room.levelSettled;
  if (newRoom) {
    roomId_ = room.roomId;
    originEpoch_ = room.originEpoch;
    stations_.clear();
    resets_ = resets;
  }
  if (std::none_of(pairs_.begin(), pairs_.end(), [](const Pair& p) { return p.Reserved(); })) {
    stations_.clear();
    return;
  }
  std::erase_if(stations_, [&](const auto& entry) {
    return std::none_of(room.bases.begin(), room.bases.end(), [&](const auto& b) { return b.id == entry.first; });
  });
  for (const auto& b : room.bases) {
    auto base = RoomSettle::Station(b, rawFromWorld);
    // Accepted light can precede this session's first OOTX for a saved base.
    base.visible = true;
    geometry_.emplace(b.id, base);
    // A saved origin may never be seen, so it cannot supply gravity
    // samples. A rigid pair only needs a common stable frame. Accept a
    // completed Steam trim, still requiring each contributing station
    // to be placed and still in the actual host frame.
    if (stations_[b.id].Update({base}, now) && (room.levelSettled || trimApplied)) stable_.insert(b.id);
  }
  for (auto& p : pairs_) {
    if (newEpoch || p.calibration.Changed(geometry_)) {
      p.filter.InvalidateCalibration();
      p.calibration = {};
      p.ready = false;
    }
  }
}

bool TrackerGroups::Stable(const DevicePose& pose) const {
  if (!pose.primaryBase || !stable_.count(pose.primaryBase)) return false;
  // Coverage lists the stations used for optical updates in the last 0.5 s.
  for (const auto& c : pose.coverage)
    if (c.frames && !stable_.count(c.base)) return false;
  return true;
}

bool TrackerGroups::Hidden(const DeviceInfo& device) const {
  return device.role == DeviceRole::Tracker && std::any_of(pairs_.begin(), pairs_.end(), [&](const Pair& p) {
    return p.Reserved() && p.second == device.serial;
  });
}

bool TrackerGroups::Primary(const std::string& serial) const {
  for (const auto& p : pairs_) if (p.Reserved() && p.first == serial) return true;
  return false;
}

bool TrackerGroups::Changed(const std::string& serial) const {
  for (const auto& p : pairs_) if (p.changed && p.first == serial) return true;
  return false;
}

runtime::TrackerGroup* TrackerGroups::FusedFilter(const std::string& serial) {
  for (auto& p : pairs_) if (p.Reserved() && p.fused && p.first == serial) return &p.filter;
  return nullptr;
}

void TrackerGroups::Publish(std::vector<DeviceUpdate>& updates, double now,
                            const Record& record, bool settled, bool hidesInvalid, bool detailed) {
  for (auto& p : pairs_) {
    p.changed = false;
    if (!p.Reserved()) continue;
    DeviceUpdate *a = nullptr, *b = nullptr;
    for (auto& u : updates) {
      if (u.serial == p.first) a = &u;
      if (u.serial == p.second) b = &u;
    }
    if ((a && a->role != DeviceRole::Tracker) || (b && b->role != DeviceRole::Tracker)) {
      p.unavailable = true;
      Warn(p, "Group ignored. A member is not a tracker.");
      continue;
    }
    p.unavailable = !a || !a->enabled;
    const bool stalled = a && a->enabled && a->deliveryStalled;
    const bool offline = a && a->enabled && !a->connected && !stalled;
    const bool sample = record && (a || b) && (detailed || now - p.lastRecord >= .01);
    auto capture = [&](const DeviceUpdate& u, bool shadow) {
      const auto& pose = u.pose;
      Json row = {{"t", now}, {"pt", pose.hostTime}, {"valid", pose.valid},
                  {"connected", u.connected && (shadow || u.enabled)},
                  {"p", pose.worldFromImu.position}, {"q", pose.worldFromImu.orientation}};
      if (!shadow) {
        row.update({{"source", u.serial}, {"age", pose.lightAge}, {"pair", {p.first, p.second}},
                    {"mode", p.fused ? "fused" : "shadow"}});
        if (detailed)
          row.update({{"revision", u.roomRevision}, {"epoch", pose.trackingEpoch}, {"state", int(pose.state)},
                      {"v", pose.velocity}, {"w", pose.angularVelocity}, {"variance", pose.positionVariance},
                      {"updates", pose.updates}, {"primaryBase", pose.primaryBase}, {"light", u.acceptedLight},
                      {"stalled", u.deliveryStalled}, {"stalledValid", u.stalledPoseValid}});
      } else {
        const auto& status = p.filter.State();
        row.update({{"shadow", p.first}, {"second", p.second}, {"result", int(pose.result)},
                    {"v", pose.velocity}, {"w", pose.angularVelocity}, {"acceleration", pose.acceleration},
                    {"carrier", status.Carrier()}, {"conflict", status.conflict},
                    {"distance", status.distance}, {"degrees", status.degrees}});
        if (detailed) {
          row.update({{"revision", a->roomRevision}, {"ready", p.ready}, {"learned", status.learned},
                      {"confirmed", status.confirmed}});
          const auto& mount = p.filter.SecondaryFromPrimary();
          if (status.learned) row["secondaryFromPrimary"] = {{"p", mount.position}, {"q", mount.orientation}};
        }
      }
      record(row);
    };
    if (sample) {
      if (a) capture(*a, false);
      if (b) capture(*b, false);
      p.lastRecord = now;
    }
    if (!p.tracked && a && a->enabled && a->connected && Tracked(a->pose)) {
      p.tracked = true;
      log_(LogLevel::Info, p.name + ": primary tracking");
    }
    auto present = [&] {
      const DeviceUpdate absent;
      const auto& second = b ? *b : absent;
      if (!p.Active() || p.unavailable) {
        p.filter.CheckSecondary(second, now);
        return;
      }
      p.changed = p.fused && a->pose.hostTime != p.firstTime;
      p.firstTime = a->pose.hostTime;
      p.ready = settled || (Stable(a->pose) && Stable(second.pose));
      if (!p.fused && (!Finite(a->pose) || !Finite(second.pose))) throw std::runtime_error("nonfinite input");
      // Only the candidate can use a timed-out but still attached A.
      // Keep its original date for the stale-pose stop and B failover.
      // Never train on it or revive a lost filter. Shadow stays physical.
      const bool wasStopped = p.filter.Stopped();
      auto output = [&] {
        if (!stalled || !a->stalledPoseValid)
          return p.filter.Present(*a, second, now, hidesInvalid, p.ready);
        auto coast = *a;
        coast.connected = coast.pose.valid = true;
        coast.pose.state = TrackingState::Coasting;
        coast.pose.result = TrackingResult::RunningOutOfRange;
        return p.filter.Present(coast, second, now, hidesInvalid, p.ready);
      }();
      const auto& state = p.filter.State();
      if (p.fused) {
        // The sample date is unchanged when prediction reaches its limit.
        // Signal the transition once so the host receives the stopped pose.
        p.changed |= wasStopped != p.filter.Stopped();
        *a = std::move(output);
        // Leave fresh A on the physical callback cadence even if B's clock
        // advances. A glide can advance and finish between physical samples.
        const auto& pose = a->pose;
        const bool correcting = state.returning || state.secondary != 0;
        if (correcting || p.correcting)
          p.changed |= p.lastPose.position != pose.worldFromImu.position ||
                       p.lastPose.orientation != pose.worldFromImu.orientation ||
                       p.lastVelocity != pose.velocity || p.lastGyro != pose.angularVelocity;
        p.correcting = correcting;
        p.lastPose = pose.worldFromImu;
        p.lastVelocity = pose.velocity;
        p.lastGyro = pose.angularVelocity;
      } else {
        const auto& pose = output.pose;
        if (!Finite(pose) || !Finite(state)) throw std::runtime_error("nonfinite shadow");
        if (sample) capture(output, true);
      }
      // Include the final exact sample even if the physical date repeats.
      p.changed |= p.glide.Apply(*a, now, p.fused);
      if (state.calibratedNow) {
        p.calibration = {geometry_, {}};
        p.calibration.Include(a->pose);
        p.calibration.Include(second.pose);
        log_(LogLevel::Info, p.name + (state.shifted ? " offset relearned " : " offset learned ") +
                            std::to_string(state.offset * 100) + " cm" +
                            (settled ? "" : " using stable stations"));
      }
      if (state.returnTimedOut)
        log_(LogLevel::Warn, p.name + " primary return timed out, gliding to primary (gap " +
                             std::to_string(state.distance * 100) + " cm, " +
                             std::to_string(state.degrees) + " degrees)");
      if (state.conflict && now - p.lastWarn >= 2) {
        p.lastWarn = now;
        log_(LogLevel::Warn, p.name + " fresh trackers disagree by " + std::to_string(state.distance * 100) +
                             " cm, " + std::to_string(state.degrees) + " degrees");
      }
      if (p.carrier != state.Carrier() && now - p.lastReport >= 2) {
        p.lastReport = now;
        p.carrier = state.Carrier();
        log_(LogLevel::Info, p.name + " carrier: " + p.carrier);
      }
    };
    if (p.fused) {
      present();
    } else if (!p.shadowFailed) {
      try {
        present();
      } catch (...) {
        // Discard potentially poisoned calibration. Reservation, source recording
        // and the physical primary continue independently of this filter.
        p.filter = {};
        p.calibration = {};
        p.shadowFailed = true;
        log_(LogLevel::Warn, p.name + ": shadow disabled after fusion error. Physical tracking continues.");
      }
    }
    std::string warning;
    if (!p.tracked) warning = "waiting for " + p.firstName + " to track. ";
    if (p.unavailable) warning += a ? "Primary disabled. " : "Primary missing. ";
    if (!p.tracked || p.unavailable)
      warning += "No group pose. Second hidden.";
    else if (stalled)
      warning = "Primary data stalled. Second hidden.";
    else if (offline && !p.fused)
      warning = "Primary offline. Second hidden.";
    else if (offline)
      warning = a->pose.valid ? "Primary offline. Second tracker carries the primary identity."
                              : "Primary offline. No group pose. Second hidden.";
    if (!b || !b->enabled || !b->connected) {
      if (!warning.empty()) warning += " ";
      warning += !b ? "Second missing." : !b->enabled ? "Second disabled." : "Second offline.";
    }
    Warn(p, warning);
    if (b) {
      b->connected = b->pose.valid = false;
      b->pose.state = TrackingState::Disconnected;
      b->pose.result = TrackingResult::Uninitialized;
    }
  }
}

bool TrackerGroups::Relearn(const std::string& primary) {
  for (auto& p : pairs_) if (p.Active() && !p.shadowFailed && p.first == primary) {
    p.filter.Relearn();
    log_(LogLevel::Info, p.name + " offset relearn requested");
    return true;
  }
  return false;
}

Json TrackerGroups::Status() const {
  Json rows = Json::array();
  for (const auto& p : pairs_) {
    const auto& s = p.filter.State();
    // A retained calibration is useful on reconnect, but its last pose
    // difference must not look like a current measurement in the overlay.
    const bool live = p.Active() && !p.unavailable && !p.shadowFailed;
    rows.push_back({{"warning", p.warning}, {"name", p.name}, {"serials", {p.first, p.second}}, {"enabled", p.enabled},
                    {"mode", p.fused ? "fused" : "shadow"}, {"shadowFailed", p.shadowFailed},
                    {"waiting", p.Reserved() && !p.tracked}, {"wrongRole", p.wrongRole}, {"stationsReady", p.ready},
                    {"learned", s.learned}, {"confirmed", s.confirmed}, {"relearning", s.relearning}, {"offset", s.offset},
                    {"primary", live ? s.primary : 0}, {"secondary", live ? s.secondary : 0},
                    {"carrier", live ? s.Carrier() : "lost"}, {"conflict", live && s.conflict},
                    {"distance", live ? s.distance : -1}, {"degrees", live ? s.degrees : -1},
                    // The overlay asks for a turn while the first learn waits for one.
                    {"learnTurn", live && p.ready && p.filter.NeedsFirstLearn()}});
  }
  return rows;
}

// Change only the selected row. Keep unknown settings and malformed siblings
// intact, and refuse a stale edit if a hand edit changed the same pair.
bool TrackerGroups::Edit(Json& settings, const Json& command, std::string* error) {
  Json rows = Groups(settings);
  *error = "Check tracker group settings";
  if (!rows.is_array()) return false;
  const auto& old = command.at("previous");
  const auto& value = command.at("group");
  auto found = rows.end();
  if (!old.is_null()) {
    if (!Valid(old)) return false;
    found = std::find_if(rows.begin(), rows.end(), [&](const Json& row) {
      return Valid(row) && row["serials"] == old.at("serials") && row["name"] == old.at("name") &&
             row["enabled"] == old.at("enabled") && FusedMode(row) == FusedMode(old);
    });
    if (found == rows.end()) return false;
  }
  if (value.is_null()) {
    if (found == rows.end()) return false;
    rows.erase(found);
  } else {
    if (!Valid(value)) return false;
    for (auto it = rows.begin(); it != rows.end(); ++it) {
      if (it == found || !Valid(*it)) continue;
      for (const auto& s : (*it)["serials"]) {
        if (s == value["serials"][0] || s == value["serials"][1]) {
          *error = "Tracker already belongs to another group";
          return false;
        }
      }
    }
    if (found == rows.end()) {
      rows.push_back(Json::object());
      found = rows.end() - 1;
    }
    for (const auto* k : {"name", "serials", "enabled"}) (*found)[k] = value[k];
    (*found)["mode"] = FusedMode(value) ? "fused" : "shadow";
  }
  settings["trackerGroups"] = std::move(rows);
  error->clear();
  return true;
}

}  // namespace lh::openvr
