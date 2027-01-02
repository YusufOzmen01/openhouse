// Covered body: a covered tracker (or controller) swings with its body part around the joint above it.
#pragma once

#include <Eigen/Geometry>
#include <algorithm>
#include <cmath>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <string>

#include "lh/session.hpp"

namespace lh::runtime {

inline Eigen::Isometry3d IsometryFromPose(const Pose& p) {
  return Eigen::Isometry3d(Eigen::Translation3d(p.position[0], p.position[1], p.position[2]) *
                           Eigen::Quaterniond(p.orientation[0], p.orientation[1], p.orientation[2], p.orientation[3]).normalized());
}

// Where a covered tracker at p0 (rotation R0) is now: carried by its pivot (pivot0 -> pivotNow) and
// turned about it by the tracker's own rotation since (Rnow). Its own swing about the pivot moves it at most
// maxMove (against gyro drift); the pivot's carry is not capped.
inline Eigen::Vector3d CoveredLegPosition(const Eigen::Vector3d& p0, const Eigen::Vector3d& pivot0, const Eigen::Vector3d& pivotNow,
                                          const Eigen::Matrix3d& R0, const Eigen::Matrix3d& Rnow, double maxMove = 0.65) {
  const Eigen::Vector3d start = p0 + (pivotNow - pivot0), p = pivotNow + Rnow * R0.transpose() * (p0 - pivot0), move = p - start;
  return move.norm() > maxMove ? Eigen::Vector3d(start + move.normalized() * maxMove) : p;
}

// A pivot c0, fixed to its reference device's pose ref0 at pickup, with the reference now at refNow: rigidly (a point
// on the chest tracker turns with it), else carried by the reference's translation only (a tracker's own joint).
inline Eigen::Vector3d CarriedPoint(const Eigen::Vector3d& c0, const Eigen::Isometry3d& ref0, const Eigen::Isometry3d& refNow, bool rigid) {
  return rigid ? Eigen::Vector3d(refNow * (ref0.inverse() * c0)) : Eigen::Vector3d(c0 + (refNow.translation() - ref0.translation()));
}

// How far the headset has carried a covered device's pivot since pickup. Only moves a body can make count: a step
// faster than maxSpeed (a headset glitch or a jump in its pose) is left out, and the carry stops at maxCarry from
// the pickup (a slow drift, or a headset taken off and carried away). Under a blanket you don't go far.
struct HeadCarry {
  Eigen::Vector3d last = Eigen::Vector3d::Zero(), carry = Eigen::Vector3d::Zero();
  double t = 0;
  bool started = false;
};
inline Eigen::Vector3d CarryHead(HeadCarry& c, const Eigen::Vector3d& head, double now, double maxSpeed = 2.5, double maxCarry = 1.0) {
  if (!c.started) {
    c = HeadCarry{head, Eigen::Vector3d::Zero(), now, true};
    return c.carry;
  }
  const Eigen::Vector3d step = head - c.last;
  // a little allowance for the pose's own jitter over a short step
  if (step.norm() <= maxSpeed * std::max(now - c.t, 0.0) + 0.01) c.carry += step;
  if (c.carry.norm() > maxCarry) c.carry *= maxCarry / c.carry.norm();
  c.last = head;
  c.t = now;
  return c.carry;
}

// A shoulder's offset from the neck base at 1.75 m tall: to the side, down, and forward (along down x left).
struct ShoulderSize {
  double side, down, forward;
};
// Under a head (no chest tracker in use): an adult guess. Under a chest tracker: fitted from one user's recording
// behind the neck base along the neck-to-chest line, which leans forward.
inline constexpr ShoulderSize kHeadShoulder{0.175, 0.08, 0}, kChestShoulder{0.1575, 0.1455, -0.075};

// A shoulder, `size` from the neck base, times scale (the body height over 1.75 m). down and forward need not be unit
// or perpendicular (a chest tracker's mounting normal isn't); forward x down points left.
inline Eigen::Vector3d ShoulderPoint(const Eigen::Vector3d& neckBase, const Eigen::Vector3d& down, const Eigen::Vector3d& forward, bool left,
                                     double scale = 1, const ShoulderSize& size = kHeadShoulder) {
  const Eigen::Vector3d d = down.normalized(), l = forward.cross(d).normalized();
  return neckBase + scale * ((left ? size.side : -size.side) * l + size.down * d + size.forward * d.cross(l));
}

// A covered foot under its knee tracker: at its covered height y0 and its distance L from the knee, in
// the direction the unclamped swing put it (the knee is real, not drift, and L keeps the foot near it). Raising the
// knee slides the foot towards the hip, and pointing the foot (the ankle) no longer swings it. Out of reach
// (|h| >= L), or right under the knee: the fallback, CoveredLegPosition's clamped estimate.
inline Eigen::Vector3d CoveredFootOnFloor(const Eigen::Vector3d& swing, const Eigen::Vector3d& fallback, const Eigen::Vector3d& knee,
                                          double y0, double L) {
  const double h = knee.y() - y0;
  Eigen::Vector3d out(swing.x() - knee.x(), 0, swing.z() - knee.z());
  if (std::abs(h) >= L || out.norm() < 1e-6) return fallback;
  out = knee + out.normalized() * std::sqrt(L * L - h * h);
  out.y() = y0;
  return out;
}

// A covered foot hanging off its hip: thigh0 and shin0 are hip to knee and knee to foot at pickup, each turned
// since (thighTurn, shinTurn). A foot that would go below its covered height y0 (the floor or the
// bed) bends the knee instead: the knee rises, along the thigh's heading, until the foot is back at y0. Drawing a
// knee up in bed then slides the foot towards the hip, and a straight leg lifted from the hip lifts the foot.
inline Eigen::Vector3d CoveredLegFromHip(const Eigen::Vector3d& hip, const Eigen::Vector3d& thigh0, const Eigen::Vector3d& shin0,
                                         const Eigen::Matrix3d& thighTurn, const Eigen::Matrix3d& shinTurn, double y0) {
  const Eigen::Vector3d thigh = thighTurn * thigh0, shin = shinTurn * shin0, foot = hip + thigh + shin;
  if (foot.y() >= y0) return foot;
  const double a = thigh0.norm(), dy = std::clamp(y0 - shin.y() - hip.y(), -a, a);
  Eigen::Vector3d heading(thigh.x(), 0, thigh.z());
  if (heading.norm() < 1e-6) heading = Eigen::Vector3d(shin.x(), 0, shin.z());
  if (heading.norm() < 1e-6) return Eigen::Vector3d(foot.x(), y0, foot.z());
  Eigen::Vector3d out = hip + heading.normalized() * std::sqrt(a * a - dy * dy) + Eigen::Vector3d(0, dy, 0) + shin;
  out.y() = std::max(out.y(), y0);
  return out;
}

// What a covered device swings around. The shoulder hangs off the head's neck, so it needs the headset.
// A pivot is usable lit, or held and moved itself; a held one that nothing moves would only pass its drift on.
// None: the plain hold, and the pickup cleared, so a pivot that comes back is picked up late, from the pose then,
// without a jump. A different pivot is picked up afresh the same way.
enum class CoveredPivot { None, Pelvis, Head, LowerBack, Waist, EstimatedKnee, Knee, ChestShoulder, HeadShoulder, Elbow, ChestElbow, HeadElbow };
struct PivotCandidate {
  bool live = false, held = false, moved = false;
  bool Usable() const { return live && (!held || moved); }
};
// The candidates around one device: knee and elbow are its own side's. The headset is never held.
struct PivotCandidates {
  PivotCandidate head, chest, waist, knee, elbow;
};
inline CoveredPivot CoveredPivotChoice(BodyRole role, const PivotCandidates& c, bool controller = false) {
  using R = BodyRole;
  using P = CoveredPivot;
  switch (role) {
    case R::Chest: return c.head.Usable() ? P::Head : P::None;
    // Without a chest tracker it turns in place, and the legs hang off it. Not off
    // the head: lying down, every head turn swung it, and it ended further off than the plain hold.
    case R::Waist: return c.chest.Usable() ? P::LowerBack : P::Pelvis;
    case R::LeftKnee: case R::RightKnee: return c.waist.Usable() ? P::Waist : P::None;
    case R::LeftFoot: case R::RightFoot: return c.knee.Usable() ? P::Knee : c.waist.Usable() ? P::EstimatedKnee : P::None;
    case R::LeftElbow: case R::RightElbow: return !c.head.Usable() ? P::None : c.chest.Usable() ? P::ChestShoulder : P::HeadShoulder;
    case R::LeftHand: case R::RightHand:
      if (c.elbow.Usable()) return P::Elbow;
      return !controller || !c.head.Usable() ? P::None : c.chest.Usable() ? P::ChestElbow : P::HeadElbow;
    default: return P::None;
  }
}
inline bool ArmRole(BodyRole role) { return role >= BodyRole::LeftElbow; }
inline bool LeftRole(BodyRole role) {
  return role == BodyRole::LeftKnee || role == BodyRole::LeftFoot || role == BodyRole::LeftElbow || role == BodyRole::LeftHand;
}

inline const char* BodyRoleName(BodyRole role) {
  static const char* const kNames[] = {"none",      "waist",      "left knee",   "right knee", "left foot", "right foot",
                                       "chest",     "left elbow", "right elbow", "left hand",  "right hand"};
  return kNames[int(role)];
}
// tracker_roles.json's values: a BodyRoleName, else None.
inline BodyRole BodyRoleFromName(const std::string& name) {
  for (int r = int(BodyRole::Waist); r <= int(BodyRole::RightHand); ++r)
    if (name == BodyRoleName(BodyRole(r))) return BodyRole(r);
  return BodyRole::None;
}

// A saved "none" is a manual opt-out. An absent serial can still take an automatic role.
using BodyRoles = std::map<std::string, BodyRole>;
enum class RoleSource { Manual, VRChat, SteamVR, Standable, Detected };
using RoleSources = std::map<std::string, RoleSource>;
inline const char* RoleSourceName(RoleSource source) {
  static const char* const names[] = {"Manual", "VRChat", "SteamVR", "Standable", "Detected"};
  return names[int(source)];
}
struct ResolvedBodyRoles {
  BodyRoles roles;  // winners only
  RoleSources sources;
  std::map<std::string, std::string> unusedBy;  // a loser's serial -> the winner's
};
// First claim per serial wins. Within one source keep the connected owner, breaking new ties by serial.
inline ResolvedBodyRoles ResolveBodyRoles(const std::set<std::string>& present, std::map<BodyRole, std::string>& owners,
                                          const BodyRoles& manual, const BodyRoles& vrchat, const BodyRoles& steam,
                                          const BodyRoles& standable, const BodyRoles& detected) {
  ResolvedBodyRoles out;
  std::map<BodyRole, std::string> kept;
  const auto assign = [&](RoleSource source, const BodyRoles& roles) {
    for (const auto& [serial, role] : roles) {
      if (source == RoleSource::Detected && kept.count(role) && out.sources.at(kept.at(role)) != source) continue;
      if (!present.count(serial) || !out.sources.emplace(serial, source).second || role == BodyRole::None) continue;
      out.roles[serial] = role;
      auto& winner = kept[role];
      if (winner.empty() || (out.sources.at(winner) == source && owners[role] == serial)) winner = serial;
    }
  };
  assign(RoleSource::Manual, manual);
  assign(RoleSource::VRChat, vrchat);
  assign(RoleSource::SteamVR, steam);
  assign(RoleSource::Standable, standable);
  assign(RoleSource::Detected, detected);
  for (const auto& [serial, role] : out.roles)
    if (const auto& winner = kept.at(role); winner != serial) out.unusedBy[serial] = winner;
  for (const auto& [serial, winner] : out.unusedBy) out.roles.erase(serial);
  owners = std::move(kept);
  return out;
}

// A retry's old guesses stay visible but cannot reserve roles or count toward completion.
inline void RetainDetectedRoles(BodyRoles& detected, BodyRoles& retained, const std::set<std::string>& present,
                                ResolvedBodyRoles& current, const std::map<BodyRole, std::string>& owners) {
  std::erase_if(detected, [&](const auto& guess) {
    const auto it = current.roles.find(guess.first);
    return it == current.roles.end() || it->second != guess.second || current.sources.at(guess.first) == RoleSource::Manual;
  });
  std::erase_if(retained, [&](const auto& guess) {
    return !present.count(guess.first) || current.sources.count(guess.first) || owners.count(guess.second);
  });
  for (const auto& [serial, role] : retained) {
    current.roles[serial] = role;
    current.sources[serial] = RoleSource::Detected;
  }
}

// A host headset (a streamed one) under SteamVR: our devices' raw poses
// are rawFromWorld * worldFromHead, which a calibration tool offsets once more (sc) into the
// headset's space. sc from one of our devices, its raw pose and its session pose; the headset's session pose
// from its raw one.
inline Eigen::Isometry3d SpaceOffset(const Eigen::Isometry3d& rawDevice, const Eigen::Isometry3d& rawFromWorld,
                                     const Eigen::Isometry3d& worldFromHead) {
  return rawDevice * (rawFromWorld * worldFromHead).inverse();
}
inline Eigen::Isometry3d HostHead(const Eigen::Isometry3d& sc, const Eigen::Isometry3d& rawFromWorld, const Eigen::Isometry3d& rawHmd) {
  return (sc * rawFromWorld).inverse() * rawHmd;
}

}  // namespace lh::runtime
