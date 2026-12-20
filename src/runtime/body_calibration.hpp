#pragma once

#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>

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

}  // namespace lh::runtime

#include <map>
#include <vector>
#include "lh/session.hpp"

namespace lh::runtime {

// Body roles from where trackers sit on a standing body, by height between the floor (the lowest tracker) and the
// eyes, and by side from the head's facing (its +x is the right). Each role goes to the tracker that fits it best.
inline std::map<std::string, BodyRole> GuessRoles(const std::optional<Eigen::Isometry3d>& head,
                                                  const std::vector<std::pair<std::string, Eigen::Vector3d>>& trackers) {
  std::map<std::string, BodyRole> out;
  if (!head || trackers.empty()) return out;
  double floor = trackers.front().second.y();
  for (const auto& t : trackers) floor = std::min(floor, t.second.y());
  const Eigen::Vector3d eyes = head->translation();
  const double tall = eyes.y() - floor;
  if (tall < 1.0) return out;  // not standing
  Eigen::Vector3d right = head->linear().col(0);
  right.y() = 0;
  if (right.norm() < 1e-6) return out;
  right.normalize();
  // where each role sits: height as a share of eye height, sideways (m, + right), and how far sideways may stray
  struct Spot { BodyRole role; double height, side, sideSlack; };
  const Spot spots[] = {{BodyRole::LeftFoot, 0.06, -0.12, 0.25},  {BodyRole::RightFoot, 0.06, 0.12, 0.25},
                        {BodyRole::LeftKnee, 0.30, -0.11, 0.2},   {BodyRole::RightKnee, 0.30, 0.11, 0.2},
                        {BodyRole::Waist, 0.57, 0, 0.15},         {BodyRole::Chest, 0.78, 0, 0.12},
                        {BodyRole::LeftElbow, 0.68, -0.30, 0.25}, {BodyRole::RightElbow, 0.68, 0.30, 0.25}};
  struct Fit { double cost; size_t tracker; size_t spot; };
  std::vector<Fit> fits;
  for (size_t t = 0; t < trackers.size(); ++t) {
    const Eigen::Vector3d p = trackers[t].second;
    const double h = (p.y() - floor) / tall, side = (p - eyes).dot(right);
    for (size_t k = 0; k < std::size(spots); ++k) {
      const double dh = std::abs(h - spots[k].height), ds = std::abs(side - spots[k].side);
      if (dh > 0.09 || ds > spots[k].sideSlack) continue;
      fits.push_back({dh / 0.09 + ds / spots[k].sideSlack, t, k});
    }
  }
  std::sort(fits.begin(), fits.end(), [](const Fit& a, const Fit& b) { return a.cost < b.cost; });
  std::vector<bool> trackerUsed(trackers.size()), spotUsed(std::size(spots));
  for (const auto& f : fits) {
    if (trackerUsed[f.tracker] || spotUsed[f.spot]) continue;
    trackerUsed[f.tracker] = spotUsed[f.spot] = true;
    out[trackers[f.tracker].first] = spots[f.spot].role;
  }
  return out;
}

}  // namespace lh::runtime
