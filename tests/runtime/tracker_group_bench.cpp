// Offline only. Each 100 Hz diagnostic trace contains the light-blanked
// device followed by its unblanked reference, on the same replay clock.
#include "runtime/tracker_group.hpp"

#include <Eigen/Geometry>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>

namespace {
using V = Eigen::Vector3d;
using Q = Eigen::Quaterniond;
using Vec = std::array<double, 3>;
V Vec3(const Vec& a) { return {a[0], a[1], a[2]}; }
Vec Pack(const V& v) { return {v.x(), v.y(), v.z()}; }
Q Rotation(const lh::Pose& p) {
  const auto& q = p.orientation;
  return Q(q[0], q[1], q[2], q[3]).normalized();
}

lh::DeviceUpdate Read(const std::string& line, double& time) {
  const auto j = nlohmann::json::parse(line);
  lh::DeviceUpdate u;
  u.serial = j.at("serial");
  time = j.at("t");
  auto& p = u.pose;
  p.hostTime = j.at("pt");
  u.connected = j.at("state") != "disconnected";
  p.valid = j.at("valid").get<int>() != 0;
  p.result = lh::TrackingResult(j.at("result").get<int>());
  p.state = j.at("state") == "tracking" ? lh::TrackingState::Tracking : lh::TrackingState::Coasting;
  p.lightAge = j.at("age");
  p.positionVariance = j.at("variance");
  p.worldFromImu.position = j.at("position").get<Vec>();
  p.worldFromImu.orientation = j.at("orientation").get<std::array<double, 4>>();
  p.velocity = j.at("velocity").get<Vec>();
  p.angularVelocity = j.at("omega").get<Vec>();
  p.acceleration = j.at("acceleration").get<Vec>();
  return u;
}

void MoveToBack(lh::DevicePose& p, double separation) {
  auto& pose = p.worldFromImu;
  const Q q = Rotation(pose);
  const V arm = q * V(0, 0, separation);
  const Q back = q * Q(0, 0, 1, 0);
  pose.position = Pack(Vec3(pose.position) + arm);
  pose.orientation = {back.w(), back.x(), back.y(), back.z()};
  p.velocity = Pack(Vec3(p.velocity) + Vec3(p.angularVelocity).cross(arm));
}

// The host sees sample poses with an age. Evaluate the correction in
// host time while keeping the scorer's original sample-time error columns.
Q DisplayRotation(const lh::DevicePose& pose, double now) {
  const V w = Vec3(pose.angularVelocity);
  Q q = Rotation(pose.worldFromImu);
  const double age = std::clamp(now - pose.hostTime, 0., .05);
  if (w.norm() > 0) q = Eigen::AngleAxisd(age * w.norm(), w.normalized()) * q;
  return q;
}

struct Metrics {
  lh::DevicePose previous;
  bool gap = false;
  void Write(const lh::DevicePose& p, const lh::DevicePose& ref) {
    double mm = -1, deg = -1, step = -1, turn = -1;
    double jump = -1;
    if (p.valid && previous.valid) {
      step = 1000 * (Vec3(p.worldFromImu.position) - Vec3(previous.worldFromImu.position)).norm();
      turn = Rotation(p.worldFromImu).angularDistance(Rotation(previous.worldFromImu)) * 57.295779513;
    }
    if (gap) {
      jump = step;
      step = turn = -1;
    }
    // The reference report can trail its twin by one IMU sample.
    const double dt = p.hostTime - ref.hostTime;
    if (p.valid && ref.valid && std::abs(dt) <= .05) {
      mm = 1000 * (Vec3(p.worldFromImu.position) - Vec3(ref.worldFromImu.position) - dt * Vec3(ref.velocity)).norm();
      const V w = Vec3(ref.angularVelocity);
      Q q = Rotation(ref.worldFromImu);
      if (w.norm() > 0) q = Eigen::AngleAxisd(dt * w.norm(), w.normalized()) * q;
      deg = Rotation(p.worldFromImu).angularDistance(q) * 57.295779513;
    }
    std::cout << ',' << p.valid << ',' << mm << ',' << deg << ',' << step << ',' << turn << ',' << jump;
    gap = !p.valid;
    if (p.valid) previous = p;
  }
};
}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) return 2;
  bool chest = false, referenceB = false;
  for (int i = 3; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--chest") chest = true;
    else if (arg == "--reference-b") referenceB = true;
    else return 2;
  }
  std::ifstream first(argv[1]), second(argv[2]);
  if (!first || !second) return 3;
  lh::runtime::TrackerGroup group;
  Metrics single, fused;
  std::cout << std::setprecision(12)
            << "t,reference,age,ageA,ageB,learned,offset,share,conflict,a,mmA,degA,stepA,turnA,gapA,f,mmF,degF,stepF,turnF,gapF"
            << (chest ? ",distance,degrees" : "") << ",correction,gapTurn,poseTime" << '\n';
  std::string a, b, r, other;
  size_t frames = 0;
  double lastPoll = 0;
  while (std::getline(first, a)) {
    if (!std::getline(first, r) || !std::getline(second, b) || !std::getline(second, other)) return 4;
    double t, tb, tr, to;
    auto primary = Read(a, t);
    auto secondary = Read(b, tb);
    const auto firstRef = Read(r, tr);
    const auto check = Read(other, to);
    const auto& ref = referenceB ? check : firstRef;
    if (t != tb || t != tr || t != to || firstRef.serial != check.serial || ref.serial == primary.serial ||
        primary.serial != secondary.serial) return 5;
    secondary.serial = "example-secondary";
    MoveToBack(secondary.pose, chest ? .225 : .18);
    // t is the common replay host poll, pt is a device measurement.
    if (!std::isfinite(t) || (frames && t < lastPoll)) return 7;
    const auto output = group.Present(primary, secondary, t, true);
    const auto& state = group.State();
    std::cout << t << ',' << ref.pose.valid << ',' << ref.pose.lightAge << ',' << primary.pose.lightAge << ','
              << secondary.pose.lightAge << ',' << state.learned << ',' << state.offset << ',' << state.secondary
              << ',' << state.conflict;
    single.Write(primary.pose, ref.pose);
    // Measure correction beyond gyro-predicted motion, with the same
    // clock and world-space convention as the physical poses.
    double correction = -1, gapTurn = -1;
    if (output.pose.valid && fused.previous.valid) {
      const auto& old = fused.previous;
      const Q turn = DisplayRotation(output.pose, t);
      Q expected = DisplayRotation(old, lastPoll);
      if (fused.gap) {
        gapTurn = expected.angularDistance(turn) * 57.295779513;
      } else {
        const double dt = std::clamp(t - lastPoll, 0., .05);
        const V w = Vec3(old.angularVelocity);
        if (w.norm() > 0) expected = Eigen::AngleAxisd(dt * w.norm(), w.normalized()) * expected;
        correction = expected.angularDistance(turn) * 57.295779513;
      }
    }
    fused.Write(output.pose, ref.pose);
    if (chest) std::cout << ',' << state.distance << ',' << state.degrees;
    std::cout << ',' << correction << ',' << gapTurn << ',' << output.pose.hostTime << '\n';
    lastPoll = t;
    ++frames;
  }
  return !frames || std::getline(second, b) ? 6 : 0;
}
