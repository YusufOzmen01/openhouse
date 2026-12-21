#pragma once

#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include "covered_legs.hpp"

namespace lh::runtime {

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

// The session origin is arbitrary. Estimate the floor from standing eye height, even with no feet.
using TrackerPositions = std::vector<std::pair<std::string, Eigen::Vector3d>>;
inline BodyRoles GuessRoles(const std::optional<Eigen::Isometry3d>& head, const TrackerPositions& trackers,
                            double height = 1.75, const BodyRoles& known = {}) {
  BodyRoles out;
  if (!head || !head->matrix().allFinite() || trackers.empty() || !(height >= 1.2 && height <= 2.2)) return out;
  const Eigen::Vector3d eyes = head->translation();
  const double tall = height * 0.936;
  const double floor = eyes.y() - tall;
  Eigen::Vector3d right = head->linear().col(0);
  right.y() = 0;
  if (right.norm() < 0.75) return out;
  right.normalize();
  // where each role sits: height as a share of eye height, sideways (m, + right), and how far sideways may stray
  struct Spot { BodyRole role; double height, side, sideSlack; };
  const Spot spots[] = {{BodyRole::LeftFoot, 0.06, -0.12, 0.25},  {BodyRole::RightFoot, 0.06, 0.12, 0.25},
                        {BodyRole::LeftKnee, 0.30, -0.11, 0.2},   {BodyRole::RightKnee, 0.30, 0.11, 0.2},
                        {BodyRole::Waist, 0.57, 0, 0.15},         {BodyRole::Chest, 0.78, 0, 0.12},
                        {BodyRole::LeftElbow, 0.68, -0.30, 0.25}, {BodyRole::RightElbow, 0.68, 0.30, 0.25}};
  std::set<BodyRole> taken;
  for (const auto& [serial, role] : known) taken.insert(role);
  struct Fit { double cost; size_t tracker; BodyRole role; };
  std::vector<Fit> fits;
  for (size_t t = 0; t < trackers.size(); ++t) {
    const auto& [serial, p] = trackers[t];
    if (known.count(serial) || !p.allFinite()) continue;
    const double h = (p.y() - floor) / tall, side = (p - eyes).dot(right);
    if (std::abs((p - eyes).dot(right.cross(Eigen::Vector3d::UnitY()))) > 0.45) continue;
    for (const auto& spot : spots) {
      const double dh = std::abs(h - spot.height), ds = std::abs(side - spot.side);
      if (dh > 0.09 || ds > spot.sideSlack || taken.count(spot.role)) continue;
      double cost = dh / 0.09 + ds / spot.sideSlack;
      if (spot.side != 0) {
        if (std::abs(side) < 0.045 || side * spot.side < 0) continue;
        // Prefer a mirrored partner at the same height, including an already identified one.
        for (const auto& [other, q] : trackers) {
          if (known.count(other) && known.at(other) == BodyRole::None) continue;
          if ((q - eyes).dot(right) * side >= 0 || std::abs(q.y() - p.y()) > 0.10) continue;
          if (std::abs((q - eyes).dot(right) + side) < 0.10) { cost -= 0.25; break; }
        }
      }
      if (cost <= 1.35) fits.push_back({cost, t, spot.role});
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

// Sample at 20 Hz. A dropout resets just that tracker. A moving or missing head resets the reference.
struct RoleDetection {
  double start = 0, last = -1e9;
  std::optional<Eigen::Isometry3d> head;
  struct Sample {
    double since, last;
    Eigen::Vector3d first, mean;
    int count;
  };
  std::map<std::string, Sample> samples;

  bool Update(double now, const std::vector<DeviceUpdate>& devices, std::optional<Eigen::Isometry3d> headset,
              const BodyRoles& known, double height, BodyRoles& result) {
    const bool timeout = now - start >= 5;
    if (!timeout && now - last < 0.05) return false;
    const auto lit = [now](const DeviceUpdate& d) {
      const auto& p = d.pose;
      return d.enabled && d.connected && p.valid && p.state == TrackingState::Tracking &&
             p.result == TrackingResult::RunningOk && p.holdLeft == 0 && std::abs(now - p.hostTime) < 0.25 &&
             Eigen::Map<const Eigen::Vector3d>(p.velocity.data()).norm() < 0.15 &&
             Eigen::Map<const Eigen::Vector3d>(p.angularVelocity.data()).norm() < 0.6;
    };
    for (const auto& d : devices)
      if (d.role == DeviceRole::Hmd && lit(d)) headset = IsometryFromPose(d.pose.worldFromHead);
    if (now - last > 0.2 || !head || !headset || (head->translation() - headset->translation()).norm() > 0.06 ||
        head->linear().col(0).dot(headset->linear().col(0)) < 0.98) {
      head = headset;
      samples.clear();
    }
    const double previous = last;
    last = now;
    if (!headset) return timeout;
    TrackerPositions stable;
    bool waiting = false;
    for (const auto& d : devices) {
      if (d.role != DeviceRole::Tracker) continue;
      const Eigen::Vector3d p = Eigen::Map<const Eigen::Vector3d>(d.pose.worldFromImu.position.data());
      if (!lit(d) || !p.allFinite()) {
        samples.erase(d.serial);
        if (d.enabled && d.connected && d.pose.state != TrackingState::Disconnected && !known.count(d.serial)) waiting = true;
        continue;
      }
      auto& sample = samples.try_emplace(d.serial, Sample{now, previous, p, p, 0}).first->second;
      if (sample.last != previous || (p - sample.first).norm() > 0.05) sample = {now, previous, p, p, 0};
      sample.last = now;
      sample.mean += (p - sample.mean) / ++sample.count;
      if (now - sample.since >= 0.95) stable.emplace_back(d.serial, sample.mean);
      else if (!known.count(d.serial)) waiting = true;
    }
    if (!timeout && (waiting || stable.empty())) return false;
    for (const auto& [serial, role] : GuessRoles(headset, stable, height, known)) result[serial] = role;
    return true;
  }
};

}  // namespace lh::runtime
