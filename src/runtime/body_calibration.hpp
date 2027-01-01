#pragma once

#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "covered_legs.hpp"

namespace lh::runtime {

// An expired request has an empty reason and follows both automatic limits.
inline bool CalibrationReady(const std::string& reason, double now, double stillSince, double lastAuto, bool slow) {
  if (reason == "VRChat") return slow;
  if (stillSince < 0) return false;
  return reason.empty() ? now - stillSince >= 2 && now - lastAuto >= 60 : now - stillSince >= 0.5;
}

// A leg measured standing straight: its hip joint in the waist tracker's frame, the shin's direction (ankle to knee)
// in the foot tracker's frame, and its two bones.
struct CalibratedLeg {
  Eigen::Vector3d hipInWaist = Eigen::Vector3d::Zero();
  Eigen::Vector3d shinAxis = Eigen::Vector3d::UnitY();  // unit, in the foot tracker's frame
  double thigh = 0.45, shin = 0.45;                     // m
};

// Standing straight, from lit poses: the shin is vertical, so world up seen from the foot tracker is its shin; the hip
// joint sits above the foot, drawn in towards the waist (feet stand a little wider than the hips) and a little under
// the waist tracker; the leg from hip to foot tracker splits evenly into thigh and shin.
// nullopt when the poses aren't a standing body: the waist 0.55-1.3 m over the foot, the foot within 0.45 m of it
// sideways.
inline std::optional<CalibratedLeg> MeasureLeg(const Eigen::Isometry3d& waist, const Eigen::Isometry3d& foot, double scale = 1) {
  constexpr double kHipDown = 0.09, kHipIn = 0.25, kHipMaxOut = 0.13;
  const Eigen::Vector3d w = waist.translation(), f = foot.translation();
  const double rise = w.y() - f.y();
  Eigen::Vector3d side(f.x() - w.x(), 0, f.z() - w.z());
  if (rise < 0.55 || rise > 1.3 || side.norm() > 0.45) return std::nullopt;
  side *= 1 - kHipIn;
  if (side.norm() > kHipMaxOut) side *= kHipMaxOut / side.norm();
  const Eigen::Vector3d hip = w + side - Eigen::Vector3d(0, kHipDown * scale, 0);
  CalibratedLeg leg;
  leg.hipInWaist = waist.inverse() * hip;
  leg.shinAxis = (foot.linear().transpose() * Eigen::Vector3d::UnitY()).normalized();
  const double length = (hip - f).norm();
  leg.thigh = leg.shin = 0.5 * length;
  return leg;
}

// A covered foot on its calibrated leg: the hip rides on the waist, the shin points where the foot tracker's turn puts
// it, and the knee goes where the thigh reaches it with the least move from the foot's last place (a two-bone leg
// whose thigh follows the shin). The foot doesn't go under floorY (where it was covered, lying in bed or standing).
inline Eigen::Vector3d CalibratedFoot(const CalibratedLeg& leg, const Eigen::Isometry3d& waist, const Eigen::Matrix3d& foot,
                                      const Eigen::Vector3d& lastFoot, double floorY) {
  const Eigen::Vector3d hip = waist * leg.hipInWaist;
  const Eigen::Vector3d shin = leg.shin * (foot * leg.shinAxis);
  const Eigen::Vector3d reach = lastFoot + shin - hip;
  const Eigen::Vector3d knee = reach.norm() > 1e-6 ? Eigen::Vector3d(hip + leg.thigh * reach.normalized()) : Eigen::Vector3d(hip - Eigen::Vector3d(0, leg.thigh, 0));
  Eigen::Vector3d out = knee - shin;
  out.y() = std::max(out.y(), floorY);
  return out;
}

// Keep completed samples in the same upright frame even if the head moves before another tracker recovers.
using TrackerPositions = std::vector<std::pair<std::string, Eigen::Vector3d>>;
inline std::optional<Eigen::Isometry3d> StandingFrame(const std::optional<Eigen::Isometry3d>& head) {
  if (!head || !head->matrix().allFinite() || head->linear()(1, 1) < 0.98481) return std::nullopt;
  Eigen::Vector3d right = head->linear().col(0);
  right.y() = 0;
  if (right.norm() < 0.75) return std::nullopt;
  Eigen::Isometry3d frame = Eigen::Isometry3d::Identity();
  frame.linear().col(0) = right.normalized();
  frame.linear().col(2) = frame.linear().col(0).cross(Eigen::Vector3d::UnitY());
  frame.translation() = head->translation();
  return frame.inverse();
}

inline constexpr double kStandingTolerance = 0.20;
// The session origin is arbitrary. Estimate the floor from standing eye height, even with no feet.
inline BodyRoles GuessStandingRoles(const TrackerPositions& trackers, double height, const BodyRoles& known) {
  BodyRoles out;
  if (trackers.empty() || !(height >= 1.2 && height <= 2.2)) return out;
  const double tall = height * 0.936;
  // Height as a share of eye height, distance from the centerline (m), and how far sideways a tracker may stray.
  struct Spot { BodyRole left, right; double height, side, sideSlack; };
  const Spot spots[] = {{BodyRole::LeftFoot, BodyRole::RightFoot, 0.06, 0.12, 0.25},
                        {BodyRole::LeftKnee, BodyRole::RightKnee, 0.30, 0.11, 0.2},
                        {BodyRole::Waist, BodyRole::Waist, 0.57, 0, 0.15},
                        {BodyRole::Chest, BodyRole::Chest, 0.78, 0, 0.12},
                        {BodyRole::LeftElbow, BodyRole::RightElbow, 0.68, 0.30, 0.25}};
  // A stable assigned foot gives a standing-height check even when the room has no calibrated floor.
  for (const auto& [serial, p] : trackers) {
    const auto role = known.find(serial);
    if (role != known.end() && (role->second == BodyRole::LeftFoot || role->second == BodyRole::RightFoot) &&
        std::abs(p.y() + tall * (1 - spots[0].height)) > kStandingTolerance) return {};
  }
  constexpr double kMaxCost = 1.35, kPairBonus = 0.25;
  const auto costAt = [tall](const Eigen::Vector3d& p, const Spot& spot) -> std::optional<double> {
    if (!p.allFinite() || std::abs(p.z()) > 0.45 || (spot.side != 0 && std::abs(p.x()) < 0.045)) return std::nullopt;
    const double dh = std::abs((p.y() + tall) / tall - spot.height), ds = std::abs(std::abs(p.x()) - spot.side);
    if (dh > 0.09 || ds > spot.sideSlack) return std::nullopt;
    return dh / 0.09 + ds / spot.sideSlack;
  };
  std::set<BodyRole> taken;
  for (const auto& [serial, role] : known) taken.insert(role);
  struct Fit { double cost; size_t tracker; BodyRole role; };
  std::vector<Fit> fits;
  for (size_t t = 0; t < trackers.size(); ++t) {
    const auto& [serial, p] = trackers[t];
    if (known.count(serial)) continue;
    for (const auto& spot : spots) {
      const auto role = p.x() < 0 ? spot.left : spot.right;
      auto cost = costAt(p, spot);
      if (!cost || taken.count(role)) continue;
      if (spot.side != 0) {
        const auto opposite = p.x() < 0 ? spot.right : spot.left;
        for (const auto& [other, q] : trackers) {
          if (q.x() * p.x() >= 0 || std::abs(q.y() - p.y()) > 0.10 || std::abs(q.x() + p.x()) >= 0.10) continue;
          const auto it = known.find(other);
          if (it == known.end() ? taken.count(opposite) != 0 : it->second != opposite) continue;
          const auto partner = costAt(q, spot);
          if (!partner || *partner - kPairBonus > kMaxCost) continue;
          *cost -= kPairBonus;
          break;
        }
      }
      if (*cost <= kMaxCost) fits.push_back({*cost, t, role});
    }
  }
  // Require a clear best match in both directions. Never give a runner-up the other side by default.
  for (const auto& f : fits) {
    const bool uncertain = std::any_of(fits.begin(), fits.end(), [&](const Fit& other) {
      return &other != &f && (other.tracker == f.tracker || other.role == f.role) && other.cost < f.cost + 0.25;
    });
    if (!uncertain) out[trackers[f.tracker].first] = f.role;
  }
  return out;
}

inline BodyRoles GuessRoles(const std::optional<Eigen::Isometry3d>& head, TrackerPositions trackers,
                            double height = 1.75, const BodyRoles& known = {}) {
  const auto frame = StandingFrame(head);
  if (!frame) return {};
  for (auto& [serial, p] : trackers) p = *frame * p;
  return GuessStandingRoles(trackers, height, known);
}

inline bool BodyDevicePresent(const DeviceUpdate& d) {
  return d.enabled && d.connected && d.pose.state != TrackingState::Disconnected;
}

// Sample at 20 Hz. Dropouts reset only unfinished samples.
struct RoleDetection {
  double start = 0, last = -1e9;
  std::optional<Eigen::Isometry3d> head;
  struct Sample {
    double since;
    Eigen::Vector3d first, mean;
    int count;
  };
  std::map<std::string, Sample> samples;
  std::map<std::string, Eigen::Vector3d> stable;
  std::set<std::string> present;
  bool finished = false, matched = false;
  std::string calibration;
  double sampleHeight = 1.75;
  std::optional<double> sampleFloor, eyeLevel;

  void Restart(double now, std::string reason) {
    if (reason.empty()) reason = std::move(calibration);  // retrying guesses must not cancel a pending measurement
    *this = {};
    start = now;
    calibration = std::move(reason);
  }

  void CancelCalibration(const std::string& reason) {
    if (calibration == reason) calibration.clear();
  }

  bool Due(double now) const { return !finished && (now - start >= 5 || now - last >= 0.05); }

  void RetainPresent(const std::set<std::string>& current) {
    const auto gone = [&](const auto& entry) { return !current.count(entry.first); };
    std::erase_if(samples, gone);
    if (std::erase_if(stable, gone)) matched = false;
  }

  void CheckDimensions(double height, std::optional<double> floor, std::optional<double> eyes = {}) {
    // Keep the level of completed samples through dropouts and gradual movement.
    if (sampleHeight == height && sampleFloor == floor &&
        (!eyes || !eyeLevel || std::abs(*eyes - *eyeLevel) <= kStandingTolerance)) return;
    eyeLevel.reset();
    sampleHeight = height;
    sampleFloor = floor;
    samples.clear();
    stable.clear();
    matched = false;
    if (last - start < 5) finished = false;
  }

  // A confirmed pose can be brief. Other trackers may keep sampling once the legs are ready.
  std::string RolesApplied(bool complete, const std::map<BodyRole, std::string>& owners) {
    const bool ready = owners.count(BodyRole::Waist) && owners.count(BodyRole::LeftFoot) && owners.count(BodyRole::RightFoot);
    // A complete set of claims can still be missing a foot that is about to connect.
    if (!calibration.empty() && !ready && last - start < 5) {
      finished = false;
      return {};
    }
    finished |= complete;
    return finished || ready ? std::exchange(calibration, {}) : std::string();
  }

  bool Update(double now, const std::vector<DeviceUpdate>& devices, std::optional<Eigen::Isometry3d> headset,
              const RoleSources& known, std::optional<double> floor = {}, double height = 1.75) {
    if (!Due(now)) return false;
    const bool timeout = now - start >= 5;
    const auto lit = [now](const DeviceUpdate& d) {
      const auto& p = d.pose;
      return d.enabled && d.connected && p.valid && p.state == TrackingState::Tracking &&
             p.result == TrackingResult::RunningOk && p.holdLeft == 0 && std::abs(now - p.hostTime) < 0.25 &&
             Eigen::Map<const Eigen::Vector3d>(p.velocity.data()).norm() < 0.15 &&
             Eigen::Map<const Eigen::Vector3d>(p.angularVelocity.data()).norm() < 0.6;
    };
    for (const auto& d : devices)
      if (d.role == DeviceRole::Hmd && lit(d)) headset = IsometryFromPose(d.pose.worldFromHead);
    if (floor && headset && std::abs(headset->translation().y() - *floor - 0.936 * height) > kStandingTolerance) headset.reset();
    const auto frame = StandingFrame(headset);
    CheckDimensions(height, floor, frame ? std::optional(headset->translation().y()) : std::nullopt);
    if (now - last > 0.2 || !head || !headset || (head->translation() - headset->translation()).norm() > 0.06 ||
        head->linear().col(0).dot(headset->linear().col(0)) < 0.98) {
      head = headset;
      if (frame) samples.clear();  // A missing frame takes the same restart path as an interrupted tracker below.
    }
    last = now;
    bool recovering = false;
    size_t count = 0;
    for (const auto& d : devices) {
      if (d.role != DeviceRole::Tracker || !BodyDevicePresent(d)) continue;
      ++count;
      if (!present.count(d.serial)) present.insert(d.serial);
      if (stable.count(d.serial)) continue;
      const Eigen::Vector3d p = Eigen::Map<const Eigen::Vector3d>(d.pose.worldFromImu.position.data());
      const auto prior = samples.find(d.serial);
      if (!frame || !lit(d) || !p.allFinite() || (prior != samples.end() && (p - prior->second.first).norm() > 0.05)) {
        // Give an interrupted sample one more tick to restart before matching the others.
        if (samples.erase(d.serial) && !known.count(d.serial)) recovering = true;
        continue;
      }
      auto& sample = samples.try_emplace(d.serial, Sample{now, p, p, 0}).first->second;
      sample.mean += (p - sample.mean) / ++sample.count;
      if (now - sample.since < 0.95) {
        if (!known.count(d.serial)) recovering = true;
        continue;
      }
      if (stable.empty()) eyeLevel = headset->translation().y();
      stable.emplace(d.serial, *frame * sample.mean);
      matched = false;
      samples.erase(d.serial);
    }
    if (count != present.size()) {
      std::erase_if(present, [&](const auto& serial) {
        return std::none_of(devices.begin(), devices.end(), [&](const auto& d) {
          return d.serial == serial && d.role == DeviceRole::Tracker && BodyDevicePresent(d);
        });
      });
      RetainPresent(present);
    }
    const bool candidate = std::any_of(stable.begin(), stable.end(), [&](const auto& t) { return !known.count(t.first); });
    if (!timeout && (recovering || !candidate || matched)) return false;
    finished = matched = true;
    return true;
  }

  // Match only after the final settings refresh. Manual opt-outs and conflict losers also have a source.
  BodyRoles Match(double height, const ResolvedBodyRoles& claims) {
    if (height != sampleHeight) return {};
    // The final refresh can add or release a foot. A timeout ends sampling without supplying evidence.
    if (!sampleFloor) for (const auto& [serial, role] : claims.roles) {
      if ((role == BodyRole::LeftFoot || role == BodyRole::RightFoot) && present.count(serial) && !stable.count(serial)) {
        finished = last - start >= 5;
        return {};
      }
    }
    finished = true;
    BodyRoles known = claims.roles;
    for (const auto& [serial, source] : claims.sources) known.try_emplace(serial, BodyRole::None);
    return GuessStandingRoles({stable.begin(), stable.end()}, height, known);
  }
};

}  // namespace lh::runtime
