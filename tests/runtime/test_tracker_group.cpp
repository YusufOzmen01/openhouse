#include "openvr/lost_hold.hpp"
#include "openvr/settings_cache.hpp"
#include "openvr/tracker_groups.hpp"
#include "tracker_group_cases.hpp"
#include "runtime/update_connection.hpp"

#include <gtest/gtest.h>
#include <Eigen/Geometry>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace {
using namespace lh;
using Json = nlohmann::json;
using V = Eigen::Vector3d;
using Q = Eigen::Quaterniond;
constexpr auto kPrimary = "example-hip-front";
constexpr auto kSecond = "example-hip-back";

DeviceUpdate Tracker(std::string id, double x) {
  DeviceUpdate u;
  u.serial = std::move(id);
  u.connected = u.pose.valid = true;
  u.pose.lightAge = .005;
  u.pose.state = TrackingState::Tracking;
  u.pose.result = TrackingResult::RunningOk;
  u.pose.worldFromImu.position[0] = x;
  return u;
}

Q Rotation(const DevicePose& p) {
  const auto& q = p.worldFromImu.orientation;
  return {q[0], q[1], q[2], q[3]};
}
V Position(const DevicePose& p) { return V(p.worldFromImu.position.data()); }

// A first learn needs both members to turn together by at least 10 degrees.
// Turn the pair up to 15 degrees about the line through both IMUs,
// which keeps both positions and the relative pose, and back at poll ==
// polls. Past that the turn continues as a sine with period 2 * polls.
void TurnTogether(DevicePose& a, DevicePose& b, int poll, int polls) {
  const double angle = .2617993877991494 * std::sin(3.141592653589793 * poll / polls);
  V axis = Position(b) - Position(a);
  if (axis.norm() < 1e-9) axis = V::UnitX();
  const Q turn(Eigen::AngleAxisd(angle, axis.normalized()));
  for (auto* p : {&a, &b}) {
    const Q q = turn * Rotation(*p);
    p->worldFromImu.orientation = {q.w(), q.x(), q.y(), q.z()};
  }
}
void TurnTogether(std::vector<DeviceUpdate>& frame, int poll, int polls) {
  for (size_t i = 0; i + 1 < frame.size(); i += 2) TurnTogether(frame[i].pose, frame[i + 1].pose, poll, polls);
}

// The ungrouped path gives Device::Update the physical primary verbatim.
// Compare every input it consumes, including the IMU-to-head transform.
void CheckPrimary(const DeviceUpdate& out, const DeviceUpdate& physical) {
  EXPECT_EQ(out.serial, physical.serial);
  EXPECT_EQ(out.connected, physical.connected);
  EXPECT_EQ(out.enabled, physical.enabled);
  const auto& x = out.pose;
  const auto& y = physical.pose;
  EXPECT_EQ(x.valid, y.valid);
  EXPECT_EQ(x.result, y.result);
  EXPECT_EQ(x.state, y.state);
  EXPECT_EQ(x.hostTime, y.hostTime);
  EXPECT_EQ(x.worldFromImu.position, y.worldFromImu.position);
  EXPECT_EQ(x.worldFromImu.orientation, y.worldFromImu.orientation);
  EXPECT_EQ(x.imuFromHead.position, y.imuFromHead.position);
  EXPECT_EQ(x.imuFromHead.orientation, y.imuFromHead.orientation);
  EXPECT_EQ(x.velocity, y.velocity);
  EXPECT_EQ(x.acceleration, y.acceleration);
  EXPECT_EQ(x.angularVelocity, y.angularVelocity);
}

class PairTest : public testing::Test {
 protected:
  DeviceUpdate a = Tracker(kPrimary, 1), b = Tracker(kSecond, 1.18), out;
  runtime::TrackerGroup group;
  double now = 1, maxStep = 0, maxTurn = 0, turnLimit = .041;
  void Tick(int count = 1, double lag = 0) {
    while (count--) {
      now += .01;
      a.pose.hostTime = now - lag;
      b.pose.hostTime = now;
      const auto before = out.pose;
      out = group.Present(a, b, now, false);
      if (out.pose.valid && before.valid && (group.State().returning || group.State().secondary)) {
        const auto shown = [&](const DevicePose& p, double time) -> V {
          return Position(p) + std::clamp(time - p.hostTime, 0., .05) * V(p.velocity.data());
        };
        maxStep = std::max(maxStep, (shown(out.pose, now) - shown(before, now - .01) -
                                     .01 * V(before.velocity.data())).norm());
        maxTurn = std::max(maxTurn, Rotation(out.pose).angularDistance(Rotation(before)));
      }
    }
  }
  void Learn() {
    const auto turnA = a.pose.worldFromImu.orientation, turnB = b.pose.worldFromImu.orientation;
    for (int i = 1; i <= 70; ++i) {
      a.pose.worldFromImu.orientation = turnA;
      b.pose.worldFromImu.orientation = turnB;
      TurnTogether(a.pose, b.pose, i, 70);
      Tick();
    }
    a.pose.worldFromImu.orientation = turnA;
    b.pose.worldFromImu.orientation = turnB;
    ASSERT_TRUE(group.State().learned);
    EXPECT_NEAR(group.State().offset, .18, 1e-9);
    EXPECT_EQ(group.State().primary, 1);
  }
  void CheckPrimarySpin(bool sudden) {
    Learn();
    constexpr double degree = 3.141592653589793 / 180, rate = 720 * degree;
    // Spin about the line through the two IMUs, keeping both positions fixed.
    b.pose.valid = false;
    a.pose.angularVelocity[0] = sudden ? 0 : rate;
    Tick();
    ASSERT_EQ(group.State().primary, 1);
    b.pose.valid = true;
    a.pose.angularVelocity[0] = b.pose.angularVelocity[0] = rate;
    double peak = 0;
    int admitted = 0;
    for (int i = 1; i <= 50; ++i) {
      const Q expected = Eigen::AngleAxisd(out.pose.angularVelocity[0] * .01, V::UnitX()) * Rotation(out.pose);
      const Q target(Eigen::AngleAxisd(rate * .01 * i, V::UnitX()));
      a.pose.worldFromImu.orientation = b.pose.worldFromImu.orientation = {target.w(), target.x(), 0, 0};
      now += .01;
      a.pose.hostTime = b.pose.hostTime = now;
      out = group.Present(a, b, now, true);
      ASSERT_TRUE(out.pose.valid);
      peak = std::max(peak, expected.angularDistance(Rotation(out.pose)) / degree);
      if (!admitted && group.State().secondary > 0) admitted = i;
    }
    RecordProperty("firstBlendMs", admitted * 10);
    RecordProperty("peakCorrectionMicrodegrees", int(std::round(peak * 1e6)));
    EXPECT_EQ(admitted, 0);
    EXPECT_LE(peak, sudden ? 7.2 + 1e-8 : 1e-8);
    EXPECT_EQ(group.State().primary, 1);
    EXPECT_NEAR(Rotation(out.pose).angularDistance(Rotation(a.pose)), 0, 1e-8);
  }
  void TearDown() override {
    // Bound corrections added by fusion. A plain primary can jump by itself.
    RecordProperty("maxStepMicrons", int(std::ceil(maxStep * 1e6)));
    RecordProperty("maxTurnMicroradians", int(std::ceil(maxTurn * 1e6)));
    EXPECT_LE(maxStep, .016);
    EXPECT_LE(maxTurn, std::max(turnLimit, .05236));
  }
};

TEST_F(PairTest, RealMotionNotRejectedDuringReturnGlide) {
  for (bool hidesInvalid : {false, true}) {
    SCOPED_TRACE(hidesInvalid);
    group = {};
    a.pose.velocity[0] = b.pose.velocity[0] = 1.5;
    int wrongCarrier = 0;
    for (int i = 1; i <= 116; ++i) {
      const double t = 1 + .01 * i;
      a.pose.hostTime = b.pose.hostTime = t;
      a.pose.valid = i <= 70 || i >= 76;
      b.pose.valid = i <= 70 || i > 76;
      a.pose.worldFromImu.position[0] = 1 + 1.5 * (t - 1.70);
      b.pose.worldFromImu.position[0] = a.pose.worldFromImu.position[0] + (i <= 76 ? .18 : .09);
      a.pose.worldFromImu.orientation = b.pose.worldFromImu.orientation = {1, 0, 0, 0};
      if (i <= 70) TurnTogether(a.pose, b.pose, i, 70);
      out = group.Present(a, b, t, hidesInvalid);
      if (i == 70) ASSERT_TRUE(group.State().learned);
      ASSERT_EQ(out.pose.valid, a.pose.valid);
      if (i >= 76 && group.State().primary != 1) ++wrongCarrier;
    }
    RecordProperty(hidesInvalid ? "hiddenFinalMm" : "heldFinalMm", int(std::round(Position(out.pose).x() * 1000)));
    EXPECT_EQ(wrongCarrier, 0);
    EXPECT_NEAR(Position(out.pose).x(), 1.690, 1e-9);
  }
}

TEST_F(PairTest, NoCarrierOscillationWithStationaryPrimary) {
  for (bool hidesInvalid : {false, true}) {
    SCOPED_TRACE(hidesInvalid);
    group = {};
    now = 1;
    a = Tracker(kPrimary, 1);
    b = Tracker(kSecond, 1.18);
    out = {};
    Learn();
    auto poll = [&] {
      now += .01;
      a.pose.hostTime = b.pose.hostTime = now;
      out = group.Present(a, b, now, hidesInvalid);
    };
    a.pose.worldFromImu.position[0] = 1.024;
    b.pose.valid = false;
    for (int i = 0; i < 3; ++i) poll();
    ASSERT_EQ(group.State().primary, 1);
    a.pose.worldFromImu.position[0] = 1;
    b.pose.valid = true;
    double peak = 0;
    int switches = 0;
    bool primary = true;
    for (int i = 0; i < 40; ++i) {
      b.pose.worldFromImu.position[0] = i % 2 ? 1.248 : 1.216;
      poll();
      ASSERT_TRUE(out.pose.valid);
      if (primary != (group.State().primary == 1)) ++switches;
      primary = group.State().primary == 1;
      if (i >= 1) peak = std::max(peak, std::abs(Position(out.pose).x() - 1));
    }
    RecordProperty(hidesInvalid ? "hiddenSwitches" : "heldSwitches", switches);
    EXPECT_EQ(switches, 0);
    EXPECT_NEAR(peak, 0, 1e-9);
    EXPECT_NEAR(Position(out.pose).x(), 1, 1e-9);
  }
}

// Historical review sequence names identify their original inputs. In v1
// a steady fresh A outside a hand-back passes through its own jumps.
TEST_F(PairTest, ReflectionOnFreshIncumbentDoesNotLeadAway) {
  for (bool hidesInvalid : {false, true}) {
    SCOPED_TRACE(hidesInvalid);
    group = {};
    now = 1;
    a = Tracker(kPrimary, 1);
    b = Tracker(kSecond, 1.18);
    out = {};
    Learn();
    auto poll = [&] {
      now += .01;
      a.pose.hostTime = b.pose.hostTime = now;
      out = group.Present(a, b, now, hidesInvalid);
    };
    b.pose.valid = false;
    poll();
    b.pose.valid = true;
    for (int i = 0; i < 20; ++i) poll();
    ASSERT_EQ(group.State().primary, 1);
    a.pose.worldFromImu.position[0] = 1.25;
    double peak = 0;
    int carried = 0;
    for (int i = 0; i < 40; ++i) {
      poll();
      ASSERT_TRUE(out.pose.valid);
      peak = std::max(peak, (Position(out.pose) - V::UnitX()).norm());
      if (group.State().secondary == 1) ++carried;
    }
    RecordProperty(hidesInvalid ? "hiddenPeakMm" : "heldPeakMm", int(std::round(peak * 1000)));
    EXPECT_NEAR(Position(out.pose).x(), 1.25, 1e-9);
    EXPECT_DOUBLE_EQ(peak, .25);
    EXPECT_EQ(carried, 0);
    EXPECT_TRUE(group.State().conflict);
  }
}

TEST_F(PairTest, ReanchorRequiresContinuousHiddenTimeAfterGrace) {
  Learn();
  for (int grace : {0, 150, 500}) {
    for (int duration : {500, grace + 490, grace + 500}) {
      SCOPED_TRACE(testing::Message() << grace << " ms grace, " << duration << " ms lost");
      auto filter = group;
      auto front = a, back = b;
      front.pose.valid = back.pose.valid = false;
      Pose held = a.pose.worldFromImu;
      // A host hold can differ from the predicted display at the last poll.
      if (grace) held.position[0] = .99;
      for (int ms = 0; ms < duration; ms += 10) {
        const double t = 2 + ms / 1000.;
        front.pose.hostTime = back.pose.hostTime = t;
        ASSERT_FALSE(filter.Present(front, back, t, true).pose.valid);
        if (openvr::LostPoseValid(false, true, ms / 1000., grace / 1000.)) filter.SetHeldPose(held);
      }
      front.pose.valid = back.pose.valid = true;
      front.pose.worldFromImu.position[0] += 1;
      back.pose.worldFromImu.position[0] += 1;
      const double t = 2 + duration / 1000.;
      front.pose.hostTime = back.pose.hostTime = t;
      const auto result = filter.Present(front, back, t, true);
      ASSERT_TRUE(result.pose.valid);
      EXPECT_NEAR(Position(result.pose).x(), duration >= grace + 500 ? 2 : held.position[0], 1e-9);
    }
  }
}

TEST_F(PairTest, HeldHostReturnStartsAtHeldPose) {
  constexpr double degree = 3.141592653589793 / 180, speed = 540 * degree;
  auto sample = [&](double t) {
    a.pose.hostTime = b.pose.hostTime = t;
    const double dt = t - 1.70;
    a.pose.worldFromImu.position[0] = 1 + 1.5 * dt;
    b.pose.worldFromImu.position[0] = a.pose.worldFromImu.position[0] + .18;
    a.pose.velocity[0] = b.pose.velocity[0] = 1.5;
    a.pose.angularVelocity[0] = b.pose.angularVelocity[0] = speed;
    a.pose.worldFromImu.orientation = b.pose.worldFromImu.orientation =
        {std::cos(speed * dt / 2), std::sin(speed * dt / 2), 0, 0};
    return group.Present(a, b, t, false);
  };
  for (int i = 1; i <= 70; ++i) sample(1 + .01 * i);
  ASSERT_TRUE(group.State().learned);
  group.Present(a, b, 1.71, false);
  const auto held = group.Present(a, b, 1.72, false).pose;
  ASSERT_TRUE(held.valid);
  ASSERT_NEAR(Position(held).x(), 1, 1e-9);
  ASSERT_NEAR(Rotation(held).angularDistance(Q::Identity()), 0, 1e-9);
  a.pose.valid = b.pose.valid = false;
  ASSERT_FALSE(group.Present(a, b, 1.73, false).pose.valid);
  a.pose.valid = b.pose.valid = true;
  const auto returned = sample(1.74).pose;
  ASSERT_TRUE(returned.valid);
  const double degrees = Rotation(returned).angularDistance(Rotation(held)) / degree;
  RecordProperty("returnMicrons", int(std::round(Position(returned).x() * 1e6)));
  RecordProperty("returnMillidegrees", int(std::round(degrees * 1000)));
  EXPECT_NEAR(Position(returned).x(), Position(held).x(), 1e-9);
  EXPECT_NEAR(degrees, 0, 1e-9);
}

TEST_F(PairTest, PrimaryDisconnectAndReturn) {
  Learn();
  a.connected = a.pose.valid = false;
  a.pose.worldFromImu.position[0] = 9;
  Tick(20);
  EXPECT_TRUE(out.connected && out.pose.valid);
  EXPECT_EQ(out.serial, kPrimary);
  EXPECT_NEAR(Position(out.pose).x(), 1, 1e-9);
  EXPECT_EQ(group.State().secondary, 1);
  a = Tracker(kPrimary, 1.01);
  Tick();
  EXPECT_TRUE(group.State().waiting);
  Tick(5);
  EXPECT_TRUE(group.State().waiting);
  Tick();
  EXPECT_FALSE(group.State().waiting);
  EXPECT_EQ(group.State().primary, 1);
  EXPECT_DOUBLE_EQ(Position(out.pose).x(), 1.01);
}

TEST_F(PairTest, SecondaryDropoutAndBothLost) {
  Learn();
  b.pose.valid = false;
  Tick(15);
  EXPECT_EQ(group.State().primary, 1);
  EXPECT_TRUE(out.pose.valid);
  a.pose.valid = false;
  Tick(20);
  EXPECT_FALSE(out.pose.valid);
  EXPECT_TRUE(out.connected);
  EXPECT_EQ(out.pose.result, TrackingResult::RunningOutOfRange);
  b.pose.valid = true;
  Tick();
  EXPECT_FALSE(out.pose.valid);
  EXPECT_FALSE(group.State().confirmed);
  a.pose.valid = true;
  Tick(3);
  ASSERT_TRUE(group.State().confirmed);
  a.pose.valid = false;
  Tick();
  EXPECT_TRUE(out.pose.valid);
  EXPECT_NEAR(Position(out.pose).x(), 1, 1e-9);
}

TEST_F(PairTest, MoveDuringJointLoss) {
  Learn();
  const auto held = out.pose;
  a.pose.valid = b.pose.valid = false;
  Tick(100);
  EXPECT_FALSE(out.pose.valid);
  a.pose.valid = b.pose.valid = true;
  a.pose.worldFromImu.position[0] += .30;
  b.pose.worldFromImu.position[0] += .30;
  Tick();
  EXPECT_TRUE(out.pose.valid);
  EXPECT_NEAR((Position(out.pose) - Position(held)).norm(), 0, 1e-8);
  Tick(21);
  EXPECT_NEAR(Position(out.pose).x(), 1.30, 1e-8);
}

TEST_F(PairTest, RotatingReturnClearsAngleBeforeTranslation) {
  Learn();
  const auto held = out.pose;
  a.pose.valid = b.pose.valid = false;
  Tick(112);
  a.pose.valid = b.pose.valid = true;
  // Turn 24 degrees while lost, then continue at 1 rad/s on return.
  turnLimit = .06236;  // 3 degrees of host correction plus 0.01 rad of motion
  for (int i = 0; i <= 22; ++i) {
    const double yaw = .419 + i * .01;
    a.pose.worldFromImu.orientation = b.pose.worldFromImu.orientation = {std::cos(yaw / 2), 0, std::sin(yaw / 2), 0};
    a.pose.angularVelocity[1] = b.pose.angularVelocity[1] = 1;
    a.pose.worldFromImu.position = {1.30, 0, 0};
    b.pose.worldFromImu.position = {1.30 + .18 * std::cos(yaw), 0, -.18 * std::sin(yaw)};
    b.pose.velocity = {-.18 * std::sin(yaw), 0, -.18 * std::cos(yaw)};
    Tick();
    ASSERT_TRUE(out.pose.valid);
    if (!i) {
      EXPECT_LT(Rotation(out.pose).angularDistance(Rotation(held)), 1e-8);
      EXPECT_LT((Position(out.pose) - Position(held)).norm(), 1e-8);
    }
    if (i >= 7) EXPECT_LT(Rotation(out.pose).angularDistance(Rotation(a.pose)), .08726);
    EXPECT_NEAR(Position(out.pose).x(), std::min(1.30, 1 + i * .015), 1e-8);
  }
}

TEST_F(PairTest, DarkSecondaryCannotWinAConflictAgainstFreshPrimary) {
  Learn();
  // The previous display is closer to B, but B has stopped seeing light.
  a.pose.worldFromImu.position[0] += .04;
  b.pose.lightAge = .08;
  Tick();
  EXPECT_EQ(group.State().primary, 1);
  Tick(10);
  EXPECT_NEAR(Position(out.pose).x(), 1.04, 1e-8);
}

TEST_F(PairTest, DarknessCannotRestoreADisputedSecondary) {
  Learn();
  a.pose.worldFromImu.position[0] += .53;
  Tick(40);
  ASSERT_EQ(group.State().primary, 1);
  b.pose.valid = false;
  Tick();
  b.pose.valid = true;
  for (int i = 1; i <= 10; ++i) {
    a.pose.lightAge = .01 * i;
    a.pose.worldFromImu.position[0] += .001;
    b.pose.worldFromImu.position[0] += .020;
    Tick();
    ASSERT_TRUE(out.pose.valid);
    CheckPrimary(out, a);
    EXPECT_FALSE(group.State().confirmed);
  }
  a.pose.lightAge = .005;
  Tick(10);
  EXPECT_GT(Position(out.pose).x(), 1.03);
}

TEST_F(PairTest, NewerInvalidCarrierCannotBypassDisputedHandoff) {
  Learn();
  a.pose.worldFromImu.position[0] += .53;
  Tick(40);
  ASSERT_EQ(group.State().primary, 1);
  // A stalls while its light is still within the grace period. B then reports loss 51 ms ahead of A.
  for (int i = 1; i <= 4; ++i) Tick(1, i * .01);
  b.pose.valid = false;
  now += .011;
  b.pose.hostTime = now;
  const auto before = out.pose;
  out = group.Present(a, b, now, true);
  ASSERT_TRUE(before.valid && out.pose.valid);
  EXPECT_NEAR(b.pose.hostTime - a.pose.hostTime, .051, 1e-9);
  EXPECT_EQ(out.pose.hostTime, a.pose.hostTime);
  EXPECT_NEAR((Position(out.pose) - Position(before)).norm(), 0, 1e-9);
  Tick(4, .051);
  for (int i = 1; i <= 120; ++i) {
    if (i <= 10) a.pose.worldFromImu.position[0] += .001;
    Tick(1, .051);
    ASSERT_TRUE(out.pose.valid);
    if (i <= 10) EXPECT_NEAR(Position(out.pose).x(), 1.53 + i * .001, 1e-8);
  }
  EXPECT_NEAR(Position(out.pose).x(), 1.54, 1e-8);
}

TEST_F(PairTest, SkewedSingleReturnGlidesOnBothHosts) {
  Learn();
  const auto held = out.pose;
  for (bool hidesInvalid : {false, true}) {
    SCOPED_TRACE(hidesInvalid);
    auto filter = group;
    a.pose.valid = b.pose.valid = false;
    a.pose.hostTime = b.pose.hostTime = now + .01;
    ASSERT_FALSE(filter.Present(a, b, now + .01, hidesInvalid).pose.valid);
    a.pose.valid = true;
    a.pose.worldFromImu.position[0] = 1.53;
    a.pose.worldFromImu.orientation = {std::cos(.21), 0, std::sin(.21), 0};
    Q last = Rotation(held);
    for (int i = 0; i <= 36; ++i) {
      b.pose.hostTime = now + .70 + i * .01;
      a.pose.hostTime = b.pose.hostTime - .051;
      const auto p = filter.Present(a, b, b.pose.hostTime, hidesInvalid).pose;
      ASSERT_TRUE(p.valid);
      EXPECT_EQ(p.hostTime, a.pose.hostTime);
      EXPECT_NEAR(Position(p).x(), Position(held).x() + std::min(.53, i * .015), 1e-8);
      EXPECT_LE(last.angularDistance(Rotation(p)), i ? .05236 : 1e-8);
      last = Rotation(p);
    }
    EXPECT_NEAR(last.angularDistance(Rotation(a.pose)), 0, 1e-8);
  }
}

TEST_F(PairTest, StalledPrimaryCannotRewindReturnOnEitherHost) {
  Learn();
  a.pose.worldFromImu.position[0] += .30;
  b.pose.worldFromImu.position[0] += .30;
  for (bool hidesInvalid : {false, true}) {
    SCOPED_TRACE(hidesInvalid);
    auto filter = group;
    a.pose.valid = b.pose.valid = false;
    a.pose.hostTime = b.pose.hostTime = now + .01;
    ASSERT_FALSE(filter.Present(a, b, now + .01, hidesInvalid).pose.valid);
    const double start = now + .70;
    auto last = out.pose;
    for (int i = 0; i <= 22; ++i) {
      const double frame = start + .01 * i;
      a.pose.valid = true;
      b.pose.valid = i < 20;
      if (i <= 9 || i >= 22) a.pose.hostTime = frame;
      b.pose.hostTime = frame;
      const auto p = filter.Present(a, b, frame, hidesInvalid).pose;
      ASSERT_TRUE(p.valid);
      const double mm = 1000 * (Position(p).x() - 1);
      if (i == 20) RecordProperty(hidesInvalid ? "hiddenHostMm" : "heldHostMm", int(std::round(mm)));
      EXPECT_NEAR(mm, 15 * std::min(i, 20), 1e-6);
      if (i == 20) EXPECT_EQ(p.hostTime, a.pose.hostTime);
      EXPECT_GE(mm, 1000 * (Position(last).x() - 1) - 1e-6);
      EXPECT_LE((Position(p) - Position(last)).norm(), .01500001);
      last = p;
    }
  }
}

TEST_F(PairTest, RandomStallsAndInvalidReturnsStayBoundedOnEitherHost) {
  Learn();
  std::mt19937 rng(379);
  a.pose.worldFromImu.position[0] += .30;
  b.pose.worldFromImu.position[0] += .30;
  // Turn about the line between the IMUs so the return target stays fixed.
  a.pose.worldFromImu.orientation = b.pose.worldFromImu.orientation = {std::cos(.5), std::sin(.5), 0, 0};
  double backward = 0, step = 0, turn = 0;
  for (bool hidesInvalid : {false, true}) {
    for (int trial = 0; trial < 100; ++trial) {
      SCOPED_TRACE(testing::Message() << hidesInvalid << " trial " << trial);
      auto filter = group;
      auto last = out.pose;
      int pairs = 0;
      double dateA = now, dateB = now;
      // Joint loss, a common return, independent stalls and losses, then a clean tail.
      for (int i = -1; i < 70; ++i) {
        const double frame = now + .02 + .01 * i;
        for (auto* p : {&a.pose, &b.pose}) {
          if (i <= 0 || i >= 40 || rng() % 3 == 0) p->hostTime = frame;
          if (i <= 0 || i >= 40) p->valid = i >= 0;
          else if (rng() % 7 == 0) p->valid = !p->valid;
          if (i > 0 && i < 40 && trial >= 50 && rng() % 4 == 0)
            p->hostTime = frame + (rng() % 2 ? 10 : -10);
        }
        const auto p = filter.Present(a, b, frame, hidesInvalid).pose;
        const bool usableB = b.pose.valid && b.pose.hostTime <= frame + .002 && frame - b.pose.hostTime <= .025;
        const bool usableA = a.pose.valid && a.pose.hostTime <= frame + .002 && frame - a.pose.hostTime <= .025;
        if (!b.pose.valid || b.pose.hostTime > frame + .002) pairs = 0;
        if (usableA && usableB && a.pose.hostTime > dateA && b.pose.hostTime > dateB) {
          ++pairs;
          dateA = a.pose.hostTime;
          dateB = b.pose.hostTime;
        }
        ASSERT_EQ(p.valid, a.pose.valid || (usableB && pairs >= 3));
        if (!p.valid) continue;
        ASSERT_TRUE(p.hostTime == std::min(frame, a.pose.hostTime) || p.hostTime == std::min(frame, b.pose.hostTime));
        const V delta = Position(p) - Position(last);
        backward = std::max(backward, -delta.x());
        step = std::max(step, delta.norm());
        turn = std::max(turn, Rotation(p).angularDistance(Rotation(last)));
        ASSERT_LE(backward, .001);
        ASSERT_LE(step, .01500001);
        ASSERT_LE(turn, .05236);
        ASSERT_LE(Rotation(p).angularDistance(Rotation(a.pose)),
                  Rotation(last).angularDistance(Rotation(a.pose)) + 1e-8);
        last = p;
      }
      EXPECT_NEAR(Position(last).x(), 1.30, 1e-8);
      EXPECT_NEAR(Rotation(last).angularDistance(Rotation(a.pose)), 0, 1e-8);
    }
  }
  RecordProperty("backwardMicrons", int(std::round(backward * 1e6)));
  RecordProperty("peakStepMicrons", int(std::round(step * 1e6)));
  RecordProperty("peakTurnMicroradians", int(std::round(turn * 1e6)));
}

TEST_F(PairTest, FutureReportThenDisconnectCannotFreezeSurvivor) {
  Learn();
  // one valid report five seconds ahead, then only the survivor.
  for (bool hidden : {false, true}) {
    auto filter = group;
    auto bad = a, good = b;
    bad.pose.hostTime = now + .01 + 5;
    good.pose.hostTime = now + .01;
    const auto first = filter.Present(bad, good, now + .01, hidden).pose;
    EXPECT_EQ(first.hostTime, good.pose.hostTime);
    EXPECT_EQ(filter.State().secondary, 1);
    bad.connected = false;
    for (int i = 1; i <= 12; ++i) {
      good.pose.hostTime = now + .01 + .01 * i;
      good.pose.worldFromImu.position[0] += .001;
      const auto p = filter.Present(bad, good, good.pose.hostTime, hidden).pose;
      ASSERT_TRUE(p.valid);
      EXPECT_EQ(p.hostTime, good.pose.hostTime);
      EXPECT_NEAR(Position(p).x(), 1 + .001 * i, 1e-8);
    }
  }
}

TEST_F(PairTest, CrossingFiftyMsLeadDoesNotInventMotion) {
  Learn();
  // 10 ms of host time, 8 ms of motion, 51 -> 49 ms lead.
  for (bool hidden : {false, true}) {
    auto filter = group;
    auto source = a;
    source.pose.velocity[0] = 1;
    source.pose.angularVelocity[0] = 4;
    source.pose.hostTime = now + .051;
    const auto first = filter.Present(source, {}, now, hidden).pose;
    source.pose.hostTime += .008;
    source.pose.worldFromImu.position[0] += .008;
    source.pose.worldFromImu.orientation = {std::cos(.016), std::sin(.016), 0, 0};
    const auto next = filter.Present(source, {}, now + .010, hidden).pose;
    ASSERT_TRUE(first.valid && next.valid);
    EXPECT_NEAR(Position(next).x() - Position(first).x(), .008, 1e-9);
    EXPECT_NEAR(Rotation(next).angularDistance(Rotation(first)), .032, 1e-9);
    EXPECT_LE(next.hostTime, now + .010);
  }
}

TEST_F(PairTest, DelayedSurvivorKeepsItsActualAge) {
  Learn();
  // the surviving report advances only 10 ms in a 60 ms frame.
  for (bool hidden : {false, true}) {
    auto filter = group;
    auto first = a, other = b;
    first.pose.hostTime = 10;
    other.pose.hostTime = 9.980;
    first.pose.velocity[0] = other.pose.velocity[0] = .1;
    other.pose.worldFromImu.position[0] -= .002;
    ASSERT_EQ(filter.Present(first, other, 10, hidden).pose.hostTime, 10);
    for (int i = 0; i < 8; ++i) {
      const double host = 10.060 + .01 * i;
      other.pose.hostTime = 9.990 + .01 * i;
      other.pose.worldFromImu.position[0] += .001;
      const auto p = filter.Present({}, other, host, hidden).pose;
      // 70 ms late is no longer fresh. Without A the host must hold.
      EXPECT_FALSE(p.valid);
      EXPECT_STREQ(filter.State().Carrier(), "lost");
    }
  }
}

TEST_F(PairTest, HostPollAloneAdvancesReturnAndQualification) {
  Learn();
  a.pose.valid = b.pose.valid = false;
  ASSERT_FALSE(group.Present(a, b, now, false).pose.valid);
  a.pose.valid = true;
  a.pose.hostTime = now;
  a.pose.worldFromImu.position[0] += .30;
  group.Present(a, b, now, false);
  // Repeated stamps still allow the host to animate the correction.
  EXPECT_NEAR(Position(group.Present(a, b, now + .01, false).pose).x(), 1.015, 1e-8);
  a.pose.hostTime += .01;
  EXPECT_NEAR(Position(group.Present(a, b, now + .01, false).pose).x(), 1.015, 1e-8);
  runtime::TrackerGroup cold;
  for (int i = 0; i < 100; ++i) {
    a.pose.hostTime = b.pose.hostTime = now + .01 * i + .0021;
    b.pose.valid = true;
    cold.Present(a, b, now + .01 * i, false);
  }
  EXPECT_FALSE(cold.State().learned);
}

TEST_F(PairTest, TimingGateIncludesLeadEndpointAndExcludesBadDates) {
  Learn();
  // B still needs a date within the lead and freshness limits. A Tracking A
  // hands over only for a non-finite date or one off by the 1 s delivery
  // timeout. Its zero-lead fallback never publishes a future date.
  for (double lag : {-.002, .050, -.002001, .050001, .999, -.999, 1., -1.,
                     std::numeric_limits<double>::quiet_NaN()}) {
    for (bool primary : {false, true}) {
      auto filter = group;
      a.pose.hostTime = b.pose.hostTime = now + .01;
      (primary ? a : b).pose.hostTime -= lag;
      auto p = filter.Present(a, b, now + .01, false).pose;
      ASSERT_TRUE(p.valid);
      const auto& state = filter.State();
      const bool takeB = primary && (!std::isfinite(lag) || std::abs(lag) >= 1.);
      EXPECT_EQ(state.secondary, takeB ? 1 : 0) << lag;
      EXPECT_EQ(p.hostTime, takeB ? b.pose.hostTime : primary && lag < -.002 ? now + .01 : a.pose.hostTime) << lag;
    }
  }
}

TEST_F(PairTest, TrackingPrimaryKeepsCarryingThroughReportDelayAndEarlyDates) {
  // On a recorded chest pair, in 2,051 of 2,071 chest outage crossings A was still Tracking. Its
  // own pose, stopped at the 50 ms projection, beat every spare pose. All 12
  // real chest carries were such spans, one with reports 20-45 ms ahead.
  Learn();
  for (bool hidden : {false, true}) {
    for (double lag : {.051, .2, .5, .99, -.0021, -.045, -.196, -.99}) {
      auto filter = group;
      auto front = a, back = b;
      for (int i = 1; i <= 30; ++i) {
        const double host = now + .01 * i;
        front.pose.hostTime = host - lag;
        back.pose.hostTime = host;
        front.pose.worldFromImu.position[0] = 1 + .001 * i;
        back.pose.worldFromImu.position[0] = 1.18 + .001 * i;
        const auto p = filter.Present(front, back, host, hidden).pose;
        ASSERT_TRUE(p.valid);
        ASSERT_EQ(filter.State().primary, 1) << lag << " " << i;
        EXPECT_TRUE(filter.State().confirmed);
        EXPECT_EQ(p.hostTime, std::min(front.pose.hostTime, host));
        EXPECT_NEAR(Position(p).x(), 1 + .001 * i, 1e-9);
        EXPECT_EQ(p.velocity, Tracker(kPrimary, 0).pose.velocity);
      }
    }
  }
}

TEST_F(PairTest, CoastingPrimaryHandsOverAfterFiftyMilliseconds) {
  // The filter reports Coasting after 250 ms without light, and while it
  // holds a pose across a reset or a suspect reacquisition with any light
  // age. Time every valid state other than Tracking the same way.
  Learn();
  for (auto state : {TrackingState::Coasting, TrackingState::Acquiring}) {
    auto filter = group;
    auto front = a, back = b;
    front.pose.state = state;
    front.pose.lightAge = .02;
    for (int i = 1; i <= 8; ++i) {
      const double host = now + .011 * i;
      front.pose.hostTime = back.pose.hostTime = host;
      filter.Present(front, back, host, false);
      EXPECT_EQ(filter.State().secondary, i >= 6 ? 1 : 0) << i;
    }
  }
}

TEST_F(PairTest, LearnNeedsAPlausibleSeparationAndFirstCommonRotation) {
  // In a recorded session a first learn accepted 176.9 cm after 0.5 s of a
  // still relative pose. The real chest pair sits 35-44 cm apart and the
  // session's largest relearn was 47.2 cm.
  constexpr double degree = 3.141592653589793 / 180;
  double clock = 10;
  // Returns seconds from the run's start to the learn, or -1.
  auto run = [&](runtime::TrackerGroup& g, double seconds, double separation, double rateA, double rateB,
                 bool rigid) {
    const double start = clock;
    double learnedAt = -1;
    for (; clock < start + seconds - 1e-9; clock += .01) {
      auto first = Tracker(kPrimary, 0), second = Tracker(kSecond, separation);
      const Q qa(Eigen::AngleAxisd(rateA * degree * (clock - start), V::UnitY()));
      const Q qb(Eigen::AngleAxisd((rigid ? rateA : rateB) * degree * (clock - start), V::UnitY()));
      first.pose.worldFromImu.orientation = {qa.w(), qa.x(), qa.y(), qa.z()};
      second.pose.worldFromImu.orientation = {qb.w(), qb.x(), qb.y(), qb.z()};
      if (rigid) {
        const V arm = qa * V(separation, 0, 0);
        second.pose.worldFromImu.position = {arm.x(), arm.y(), arm.z()};
      }
      first.pose.hostTime = second.pose.hostTime = clock;
      g.Present(first, second, clock, true);
      if (learnedAt < 0 && g.State().calibratedNow) learnedAt = clock - start;
    }
    return learnedAt;
  };
  {
    // Desk pair, both still.
    runtime::TrackerGroup g;
    EXPECT_LT(run(g, 3, 1.769, 0, 0, false), 0);
    EXPECT_FALSE(g.State().learned);
  }
  {
    // A worn and turning 20 degrees/s, B on the desk.
    runtime::TrackerGroup g;
    EXPECT_LT(run(g, 3, 1.769, 20, 0, false), 0);
  }
  {
    // A rigid but impossible separation, even turning together.
    runtime::TrackerGroup g;
    EXPECT_LT(run(g, 3, 1.769, 30, 30, true), 0);
    runtime::TrackerGroup edge;
    EXPECT_LT(run(edge, 3, .81, 30, 30, true), 0);
    runtime::TrackerGroup inside;
    EXPECT_GT(run(inside, 3, .79, 30, 30, true), 0);
    EXPECT_NEAR(inside.State().offset, .79, 1e-9);
  }
  runtime::TrackerGroup body;
  {
    // Real 0.37 m pair standing still: no first learn without turning.
    EXPECT_LT(run(body, 3, .37, 0, 0, false), 0);
    EXPECT_FALSE(body.State().learned);
    // The same still window learns once both have turned 10 degrees.
    const double at = run(body, 1, .37, 30, 30, true);
    EXPECT_NEAR(at, .34, .011);
    EXPECT_NEAR(body.State().offset, .37, 1e-9);
  }
  {
    // Turning together from the start: the usual 0.5 s window.
    runtime::TrackerGroup g;
    EXPECT_NEAR(run(g, 1, .37, 30, 30, true), .5, .011);
    EXPECT_NEAR(g.State().offset, .37, 1e-9);
  }
  {
    // A relearn after a geometry change needs no rotation.
    auto g = body;
    g.InvalidateCalibration();
    EXPECT_NEAR(run(g, 1, .37, 0, 0, false), .5, .011);
    EXPECT_TRUE(g.State().learned);
    // Every learn keeps the separation bound, even turning.
    g.InvalidateCalibration();
    EXPECT_LT(run(g, 3, .9, 30, 30, true), 0);
    EXPECT_FALSE(g.State().learned);
  }
  {
    // An explicit relearn keeps the old estimate against an impossible one.
    auto g = body;
    g.Relearn();
    EXPECT_LT(run(g, 3, .9, 0, 0, false), 0);
    EXPECT_TRUE(g.State().learned && g.State().relearning);
    EXPECT_NEAR(g.State().offset, .37, 1e-9);
    // A still relearn of the real mount completes.
    EXPECT_NEAR(run(g, 1, .37, 0, 0, false), .5, .011);
    EXPECT_FALSE(g.State().relearning);
  }
}

TEST_F(PairTest, OnlyAPairWithoutAnEstimateNeedsTheFirstLearnTurn) {
  // The overlay asks for a turn exactly while the turn gate applies.
  EXPECT_TRUE(group.NeedsFirstLearn());
  Tick(100);
  EXPECT_FALSE(group.State().learned);
  EXPECT_TRUE(group.NeedsFirstLearn());
  // Re-learn before the first learn still needs the turn.
  group.Relearn();
  Tick(100);
  EXPECT_FALSE(group.State().learned);
  EXPECT_TRUE(group.NeedsFirstLearn());
  Learn();
  EXPECT_FALSE(group.NeedsFirstLearn());
  // A relearn keeps the estimate and completes while still.
  group.Relearn();
  EXPECT_FALSE(group.NeedsFirstLearn());
  b.pose.worldFromImu.position[0] = 1.2;
  Tick(100);
  EXPECT_FALSE(group.State().relearning);
  EXPECT_NEAR(group.State().offset, .2, 1e-9);
  EXPECT_FALSE(group.NeedsFirstLearn());
  // Changed geometry revokes the offset but keeps the estimate.
  group.InvalidateCalibration();
  EXPECT_FALSE(group.State().learned);
  EXPECT_FALSE(group.NeedsFirstLearn());
  Tick(100);
  EXPECT_TRUE(group.State().learned);
  EXPECT_FALSE(group.NeedsFirstLearn());
  // A new filter (enable toggle, serial edit, role change, Shadow failure).
  group = {};
  EXPECT_TRUE(group.NeedsFirstLearn());
}

TEST_F(PairTest, Chest51309KeepsPlausibleCoastingSecondaryAcrossFiftyMs) {
  Learn();
  // Replay the chest carrier history and report ages in a translated frame.
  // A returns far away with fresh light. B holds the last credible pose,
  // then sees light again.
  struct Poll { double t, lagA, lagB, errorA; bool coast; };
  const Poll polls[] = {
      {51.287043, .009718, .033695, .69097, true}, {51.298071, .012753, .044723, .69460, true},
      {51.309194, .019880, .055846, .69798, true}, {51.313171, .015864, .059823, .70150, true},
      {51.323566, .010274, .010274, .70280, false}, {51.342559, .017278, .017278, .70287, false},
      {51.377643, .024389, .028385, .70098, false}, {51.425251, .064004, .068000, .68239, false}};
  for (bool hidden : {false, true}) {
    auto filter = group;
    auto front = a, back = b;
    // Neither dark report permits secondary carriage.
    back.pose.worldFromImu.position[0] += .267;
    front.pose.hostTime = back.pose.hostTime = 50.6063;
    front.pose.state = TrackingState::Coasting;
    front.pose.lightAge = .360;
    back.pose.lightAge = .192;
    filter.Present(front, back, 50.6156, hidden);
    EXPECT_EQ(filter.State().primary, 1);
    back.pose.worldFromImu.position[0] -= .267;
    front.pose.state = TrackingState::Tracking;
    back.pose.hostTime = 51.253348;
    back.pose.state = TrackingState::Coasting;
    back.pose.lightAge = 1e9;
    filter.Present({}, back, 51.272646, hidden);
    ASSERT_STREQ(filter.State().Carrier(), "lost");
    double prior = 1, last = polls[0].t;
    for (auto frame : polls) {
      SCOPED_TRACE(frame.t);
      front.pose.hostTime = frame.t - frame.lagA;
      front.pose.lightAge = 0;
      front.pose.worldFromImu.position[0] = 1 + frame.errorA;
      back.pose.hostTime = frame.t - frame.lagB;
      back.pose.state = frame.coast ? TrackingState::Coasting : TrackingState::Tracking;
      back.pose.lightAge = frame.coast ? 1e9 : .004;
      auto p = filter.Present(front, back, frame.t, hidden).pose;
      ASSERT_TRUE(p.valid);
      EXPECT_EQ(filter.State().primary, 1);
      EXPECT_EQ(p.hostTime, front.pose.hostTime);
      EXPECT_GE(Position(p).x(), prior - 1e-9);
      EXPECT_LE(Position(p).x() - prior, 1.5 * std::min(.01, frame.t - last) + 1e-9);
      prior = Position(p).x();
      last = frame.t;
    }
  }
}

TEST_F(PairTest, Chest196FreshCarrierSurvivesPeerLossAndDisputedReturn) {
  Learn();
  // First relapse: B stops updating and drops out. A remains plausible.
  b.pose.state = TrackingState::Coasting;
  b.pose.lightAge = 1e9;
  for (int i = 1; i <= 105; ++i) {
    now += .01;
    a.pose.hostTime = now;
    b.pose.valid = i < 10;
    const auto p = group.Present(a, b, now, true).pose;
    ASSERT_TRUE(p.valid);
    EXPECT_EQ(p.hostTime, now);
    EXPECT_EQ(group.State().primary, 1);
  }
  b = Tracker(kSecond, 1.18);
  Tick(50);
  // Second relapse: A jumps while fresh. B stalls and resumes.
  a.pose.worldFromImu.position[0] += .531;
  Tick(30);
  ASSERT_EQ(group.State().primary, 1);
  b.pose.state = TrackingState::Coasting;
  b.pose.lightAge = 1e9;
  for (double lag : {.02237, .03344, .04838, .05570, .06940, .082325}) {
    now = b.pose.hostTime + lag;
    a.pose.hostTime = now - .018385;
    const auto p = group.Present(a, b, now, true).pose;
    EXPECT_EQ(group.State().primary, 1);
    EXPECT_EQ(p.hostTime, a.pose.hostTime);
    EXPECT_EQ(Position(p), Position(a.pose));
  }
  b = Tracker(kSecond, 1.18 + .045);
  Tick();
  EXPECT_EQ(group.State().primary, 1);
  EXPECT_EQ(Position(out.pose), Position(a.pose));
}

TEST_F(PairTest, SampleAgeSweepSelectsOnlyAFreshBackup) {
  Learn();
  for (bool primary : {false, true}) {
    for (int ms = 30; ms <= 100; ++ms) {
      auto filter = group;
      for (int i = 1; i <= 20; ++i) {
        const double host = now + .01 * i;
        a.pose.hostTime = b.pose.hostTime = host;
        (primary ? a : b).pose.hostTime -= .001 * ms;
        filter.Present(a, b, host, false);
      }
      // Report delay alone never moves a Tracking A to B.
      EXPECT_EQ(filter.State().secondary, 0) << ms;
    }
  }
  // In an actual A outage (invalid, beyond the fade, or dated 1 s off) B
  // carries only while its own light age plus report delay is <=30 ms.
  // A stale B is refused. B's light age is 5 ms, so 25 ms of delay sits on
  // the limit and is skipped.
  for (bool hidden : {false, true}) {
    for (int outage = 0; outage < 3; ++outage) {
      for (int ms = 0; ms <= 100; ++ms) {
        if (ms == 25) continue;
        auto filter = group;
        auto front = a, back = b;
        for (int i = 1; i <= 20; ++i) {
          const double host = now + .01 * i;
          front.pose.hostTime = back.pose.hostTime = host;
          back.pose.hostTime -= .001 * ms;
          if (outage == 0) front.pose.valid = false;
          if (outage == 1) front.pose.lightAge = .171;
          if (outage == 2) front.pose.hostTime -= 1.01;
          filter.Present(front, back, host, hidden);
        }
        EXPECT_EQ(filter.State().secondary, ms < 25 ? 1 : 0) << hidden << " " << outage << " " << ms;
      }
    }
  }
}

TEST_F(PairTest, FirstUnpairedStepCannotTakeOverOnAnUnexplainedJump) {
  Learn();
  for (bool primary : {false, true}) {
    for (double age : {.049, .051, .099, .101, .125}) {
      auto filter = group;
      auto first = a, second = b;
      auto& peer = primary ? first : second;
      auto& outlier = primary ? second : first;
      peer.pose.hostTime = now + .01 - age;
      outlier.pose.hostTime = now + .01;
      outlier.pose.worldFromImu.position[0] += .080;
      const auto p = filter.Present(first, second, now + .01, true).pose;
      EXPECT_FALSE(filter.State().secondary);
      EXPECT_EQ(filter.State().confirmed, !primary);
      EXPECT_EQ(p.hostTime, first.pose.hostTime);
      EXPECT_NEAR(Position(p).x(), primary ? 1. : 1.080, 1e-8);
    }
  }
}

TEST_F(PairTest, DelayedPeerCannotReplaceADarkPrimary) {
  Learn();
  for (bool primary : {false, true}) {
    auto filter = group;
    auto first = a, second = b;
    auto& peer = primary ? first : second;
    auto& carrier = primary ? second : first;
    peer.pose.valid = false;
    filter.Present(first, second, now, false);
    peer.pose.valid = true;
    carrier.pose.state = TrackingState::Coasting;
    carrier.pose.lightAge = .35;
    for (int i = 1; i <= 25; ++i) {
      const double host = now + .01 * i;
      carrier.pose.hostTime = host;
      peer.pose.hostTime = host - .056;
      const auto p = filter.Present(first, second, host, false).pose;
      if (i >= 22) {
        EXPECT_EQ(filter.State().primary, 1);
        EXPECT_EQ(p.hostTime, first.pose.hostTime);
        EXPECT_EQ(p.state, first.pose.state);
      }
    }
  }
}

TEST_F(PairTest, RepeatedFlashExpiresDuringCoast) {
  Learn();
  // A duplicate from uninterrupted B tracking can carry until it ages out.
  b.pose.hostTime = now;
  a.pose.state = TrackingState::Coasting;
  a.pose.lightAge = .4;
  for (int i = 1; i < 10; ++i) {
    a.pose.hostTime = now + .01 * i;
    group.Present(a, b, a.pose.hostTime, false);
    EXPECT_EQ(group.State().secondary, i <= 2 ? 1 : 0);
  }
}

TEST_F(PairTest, SampleDatesDescribeCarrierEvenAcrossLoss) {
  for (bool learned : {false, true}) {
    if (learned) Learn();
    b.pose.valid = false;
    Tick(1, .04);
    EXPECT_EQ(out.pose.hostTime, a.pose.hostTime);
    a.pose.valid = false;
    Tick(1, -20);
    ASSERT_FALSE(out.pose.valid);
    a.pose.valid = true;
    Tick(1, .07);
    ASSERT_TRUE(out.pose.valid);
    EXPECT_EQ(out.pose.hostTime, a.pose.hostTime);
    b.pose.valid = true;
    Tick();
    EXPECT_EQ(out.pose.hostTime, now);
  }
}

// The device timestamps can lie. Generate the physical measurement first,
// from a continuous 3D trajectory whose derivative is known independently.
constexpr double kRad = 3.141592653589793 / 180;
struct Motion {
  double speed, phase, spin, frequency;
  V axis;
  Q mount;

  V Point(double t) const {
    return {1 + speed * t, .12 * std::sin(frequency * t + phase), .09 * std::cos(3 * t + phase)};
  }
  V Speed(double t) const {
    return {speed, .12 * frequency * std::cos(frequency * t + phase), -.27 * std::sin(3 * t + phase)};
  }
  Q Turn(double t) const {
    return Q(Eigen::AngleAxisd(spin * (.85 * t + .05 * std::sin(3 * t)), axis));
  }
  V Gyro(double t) const { return spin * (.85 + .15 * std::cos(3 * t)) * axis; }

  DeviceUpdate Sample(bool second, double t, double epoch, std::mt19937& rng) const {
    auto noise = [&] { return (int(rng() % 2001) - 1000) * .001; };
    auto jitter = [&] { return V(noise(), noise(), noise()); };
    const Q q = Turn(t);
    const V arm = q * V(second ? .18 : 0, 0, 0);
    const Q measured = Eigen::AngleAxisd(.10 * kRad * noise(), V::UnitZ()) * q * (second ? mount : Q::Identity());
    auto sample = Tracker(second ? kSecond : kPrimary, 0);
    auto& p = sample.pose;
    p.hostTime = epoch + t;
    p.worldFromImu.orientation = {measured.w(), measured.x(), measured.y(), measured.z()};
    Eigen::Map<V>(p.worldFromImu.position.data()) = Point(t) + arm + .0005 * jitter();
    Eigen::Map<V>(p.velocity.data()) = Speed(t) + Gyro(t).cross(arm) + .015 * jitter();
    Eigen::Map<V>(p.angularVelocity.data()) = Gyro(t) + .02 * jitter();
    return sample;
  }
};

struct Display {
  V point;
  Q turn;
  // Compare in the host frame, undoing the sample age exactly once. Also
  // check the unprojected pose below so a fabricated timestamp cannot pass.
  Display(const DevicePose& p, double now) {
    const double age = std::clamp(now - p.hostTime, 0., .050);
    const V w(p.angularVelocity.data());
    point = Position(p) + age * V(p.velocity.data());
    turn = Rotation(p);
    if (w.norm()) turn = Eigen::AngleAxisd(age * w.norm(), w.normalized()) * turn;
  }
};

TEST_F(PairTest, AllOcclusionCellsAndDirectedTransitions) {
  using namespace occlusion;
  int edges = 0, polls = 0, direct = 0, boundaries = 0, waits = 0, caps = 0;
  for (bool hidden : {false, true}) for (int from = 0; from < kCells; ++from) for (int to = 0; to < kCells; ++to) {
    SCOPED_TRACE(testing::Message() << hidden << " " << from << " -> " << to);
    runtime::TrackerGroup filter;
    openvr::TrackerGroups alone([](LogLevel, const std::string&) {});
    double t = 1, frozen = 0;
    DevicePose previous;
    bool lost = false, hadOutage = false;
    const bool disputed = (from + to) % 2 == 0;
    auto poll = [&](int left, int right, bool training, Expect expected) {
      t += .01;
      ++polls;
      auto sample = [&](int x, bool back) {
        auto u = Tracker(back ? kSecond : kPrimary, .4 * t + (back ? .18 : 0));
        auto& p = u.pose;
        p.hostTime = t;
        p.velocity[0] = .4;
        p.angularVelocity[0] = .8;
        p.worldFromImu.orientation = {std::cos(.4*t), std::sin(.4*t), 0, 0};
        p.imuFromHead.position[1] = .025;
        p.acceleration[1] = back ? -.7 : .5;
        if (x == Gap) p.lightAge = .040;
        if (x == C) p.lightAge = .080;
        if (x == D) {
          p.lightAge = .240;
          p.state = TrackingState::Coasting;
          p.result = TrackingResult::RunningOutOfRange;
        }
        if (x == X) p.valid = false;
        if (!training && back) p.worldFromImu.position[1] = disputed ? .16 : .008;
        return u;
      };
      std::vector<DeviceUpdate> physical{sample(left, false), sample(right, true)};
      auto input = physical;
      alone.Publish(physical, t, {}, true, hidden);
      const auto out = filter.Present(input[0], input[1], t, hidden);
      const auto& state = filter.State();
      const bool second = expected.secondary;
      ASSERT_EQ(state.secondary, second ? 1 : 0);
      ASSERT_EQ(state.waiting, expected.waiting);
      ASSERT_EQ(state.returnTimedOut, expected.timedOut);
      waits += state.waiting;
      caps += state.returnTimedOut;
      if (!training) ASSERT_EQ(state.learned, expected.learned);
      ASSERT_EQ(out.pose.valid, left != X || second);
      ASSERT_EQ(state.primary, !second && left != X ? 1 : 0);
      if (second) EXPECT_EQ(out.pose.acceleration, input[1].pose.acceleration);
      const bool litA = Lit(left);
      if (second || left == X) hadOutage = true;
      if (!hadOutage && litA) ASSERT_FALSE(state.returning);
      if (litA && !state.returning) {
        CheckPrimary(out, physical[0]);
        hadOutage = false;
      }
      if (!out.pose.valid) {
        lost = true;
        frozen = 0;
        return;
      }
      ASSERT_EQ(out.pose.hostTime, t);
      if (previous.valid) {
        EXPECT_GT(out.pose.hostTime, previous.hostTime);
        const V delta = Position(out.pose) - Position(previous);
        if (lost) {
          EXPECT_LT(delta.norm(), 1e-8);
          EXPECT_LT(Rotation(previous).angularDistance(Rotation(out.pose)), 1e-8);
        } else {
          EXPECT_LE((delta - .004 * V::UnitX()).norm(), .01500001);
          const Q expected = Eigen::AngleAxisd(.008, V::UnitX()) * Rotation(previous);
          EXPECT_LE(expected.angularDistance(Rotation(out.pose)), 3 * kRad + 1e-8);
        }
        frozen = (litA || second) && delta.norm() < 1e-9 ? frozen + .01 : 0;
        EXPECT_LE(frozen, .100001);
      }
      previous = out.pose;
      lost = false;
    };
    direct += Transition(from, to, disputed, poll, [&] {
      filter = {};
      lost = hadOutage = false;
      previous = {};
      ++boundaries;
    });
    ++edges;
    ASSERT_FALSE(filter.State().returning);
    ASSERT_EQ(filter.State().primary, 1);
    ASSERT_FALSE(HasFailure());
  }
  EXPECT_EQ(edges, 2 * kCells * kCells);
  EXPECT_GT(waits, 0);
  EXPECT_EQ(caps, 0);
  RecordProperty("waiting", waits);
  RecordProperty("caps", caps);
  RecordProperty("edges", edges);
  RecordProperty("direct", direct);
  RecordProperty("resets", boundaries);
  RecordProperty("polls", polls);
}

TEST_F(PairTest, LightAndTimeoutEndpoints) {
  Learn();
  for (bool hidden : {false, true}) {
    for (double age : {.030, .030001, .050, .050001, .170, .170001}) {
      for (double other : {.030, .030001, .100}) {
        auto filter = group;
        auto front = a, back = b;
        front.pose.lightAge = age;
        back.pose.lightAge = other;
        front.pose.hostTime = back.pose.hostTime = now + .01;
        const auto result = filter.Present(front, back, now + .01, hidden);
        EXPECT_EQ(filter.State().secondary, age > .170 && other <= .030 ? 1 : 0);
        if (age <= .030) CheckPrimary(result, front);
      }
    }
    for (int agreement : {0, 1, 2}) {
      auto filter = group;
      auto front = a, back = b;
      front.pose.valid = false;
      back.pose.hostTime = now + .01;
      filter.Present(front, back, now + .01, hidden);
      front.pose.valid = true;
      const int release = agreement == 0 ? 0 : agreement == 1 ? 6 : 4;
      double last = 1;
      for (int i = 0; i <= 315; ++i) {
        const double t = now + .02 + i * .01;
        front.pose.hostTime = back.pose.hostTime = t;
        const bool dispute = !agreement || (agreement == 2 && i == 4);
        front.pose.worldFromImu.position[0] = dispute ? 1.12 : 1.02;
        const auto result = filter.Present(front, back, t, hidden);
        ASSERT_EQ(filter.State().waiting, i < release);
        ASSERT_FALSE(filter.State().returnTimedOut);
        if (dispute) ASSERT_FALSE(filter.State().confirmed);
        ASSERT_EQ(filter.State().primary, i >= release ? 1 : 0);
        EXPECT_GE(Position(result.pose).x(), last - 1e-9);
        EXPECT_LE(Position(result.pose).x() - last, .01500001);
        if (i < release) EXPECT_NEAR(Position(result.pose).x(), 1, 1e-9);
        if (i >= release + 8) CheckPrimary(result, front);
        last = Position(result.pose).x();
      }
    }
  }
}

TEST_F(PairTest, ReturningPrimaryUsesMovingPeerUntilPeerLoss) {
  Learn();
  for (bool hidden : {false, true}) for (int loss : {0, 1, 2, 3}) {
    auto filter = group;
    auto front = a, back = b;
    double last = 1;
    for (int i = 0; i < 180; ++i) {
      const double t = now + .01 * (i + 1);
      back = b;
      front.pose.hostTime = t - .007;
      back.pose.hostTime = t;
      front.pose.valid = i != 0;
      // Keep interrupting agreement without a conflict until B's loss.
      if (i < 120 && i % 4 == 0) front.pose.lightAge = .032;
      else front.pose.lightAge = .005;
      front.pose.worldFromImu.position[0] = i < 120 ? 1 + .002 * i : 1.45;
      back.pose.worldFromImu.position[0] = 1.18 + .002 * i;
      back.pose.velocity[0] = .2;
      if (i == 120) {
        if (loss == 0) back.pose.lightAge = .030001;
        if (loss == 1) back.pose.valid = false;
        if (loss == 2) back.pose.state = TrackingState::Coasting;
        if (loss == 3) back.pose.hostTime = t + .003;
      }
      const auto result = filter.Present(front, back, t, hidden);
      ASSERT_EQ(filter.State().secondary, i < 120 ? 1 : 0);
      ASSERT_FALSE(filter.State().returnTimedOut);
      const double x = Position(result.pose).x();
      if (i < 120) {
        EXPECT_NEAR(x, 1 + .002 * i, 1e-9);
        EXPECT_EQ(result.pose.velocity, back.pose.velocity);
        EXPECT_EQ(result.pose.hostTime, t);
      } else {
        EXPECT_EQ(result.pose.hostTime, front.pose.hostTime);
        EXPECT_EQ(result.pose.velocity, front.pose.velocity);
        EXPECT_LE(x - last, (i == 120 ? .017 : .015) + 1e-9);
        if (i >= 135) CheckPrimary(result, front);
      }
      last = x;
    }
  }
}

TEST_F(PairTest, ReturnEndsImmediatelyOnAngularConflict) {
  Learn();
  a.pose.valid = false;
  Tick();
  a.pose.valid = true;
  for (int i = 0; i <= 30; ++i) {
    if (i == 10) now += .051;
    const double angle = i == 4 ? 5.01 * kRad : 0;
    a.pose.worldFromImu.orientation = {std::cos(angle / 2), std::sin(angle / 2), 0, 0};
    a.pose.lightAge = i == 15 ? .040 : .005;
    Tick();
    EXPECT_EQ(group.State().secondary, i < 4 ? 1 : 0);
    EXPECT_EQ(group.State().conflict, i == 4);
    if (i >= 5) CheckPrimary(out, a);
  }
}

TEST_F(PairTest, HostRewindAndRepeatedPollCannotSpendTwoGlideSteps) {
  Learn();
  for (bool hidden : {false, true}) {
    auto filter = group;
    a.pose.valid = b.pose.valid = false;
    ASSERT_FALSE(filter.Present(a, b, now + .01, hidden).pose.valid);
    a.pose.valid = true;
    a.pose.worldFromImu.position[0] = 2.2;
    double last = 1;
    for (int i = 0; i <= 110; ++i) {
      const double t = now + .02 + i * .01;
      a.pose.hostTime = t;
      const auto output = filter.Present(a, b, t, hidden);
      const double x = Position(output.pose).x();
      EXPECT_GE(x, last - 1e-9);
      EXPECT_LE(x - last, .01500001);
      if (i <= 80) EXPECT_NEAR(x, 1 + .015 * i, 1e-8);
      if (i >= 80) CheckPrimary(output, a);
      for (double repeat : {t, t - .005}) {
        const auto duplicate = filter.Present(a, b, repeat, hidden);
        EXPECT_NEAR(Position(duplicate.pose).x(), x, 1e-8);
        EXPECT_EQ(duplicate.pose.hostTime, t);
      }
      last = x;
    }
  }
}

TEST_F(PairTest, UnlearnedDarkAndInvalidInputsCannotBorrowTheOtherMount) {
  for (bool hidden : {false, true}) for (double ageA : {.005, .080, .200})
    for (double ageB : {.005, .080, .200}) for (int mask = 0; mask < 4; ++mask) {
      runtime::TrackerGroup filter;
      auto first = a, second = b;
      first.pose.hostTime = second.pose.hostTime = now;
      first.pose.lightAge = ageA;
      second.pose.lightAge = ageB;
      first.pose.valid = (mask & 1) != 0;
      second.pose.valid = (mask & 2) != 0;
      const auto result = filter.Present(first, second, now, hidden);
      EXPECT_FALSE(filter.State().learned);
      EXPECT_EQ(filter.State().secondary, 0);
      CheckPrimary(result, first);
    }
}

TEST_F(PairTest, BothQuarantinedReflectionWins) {
  Learn();
  for (bool hidden : {false, true}) {
    auto filter = group;
    auto front = a, back = b;
    for (int i = 1; i <= 43; ++i) {
      front.pose.hostTime = back.pose.hostTime = now + .01 * i;
      back.pose.valid = i > 3;
      if (i > 3) front.pose.worldFromImu.position[0] = 1.25;
      CheckPrimary(filter.Present(front, back, front.pose.hostTime, hidden), front);
      EXPECT_EQ(filter.State().conflict, i > 3);
    }
  }
}

TEST_F(PairTest, RealSpinWithGradualPeerError) {
  Learn();
  for (bool hidden : {false, true}) {
    auto filter = group;
    auto front = a, back = b;
    for (int i = 1; i <= 40; ++i) {
      const double t = now + .01 * i, u = std::max(0., .01 * (i - 2));
      const double angle = kRad * (i <= 7 ? 4000 * u * u : 10 + 400 * (u - .05));
      for (auto* pose : {&front.pose, &back.pose}) {
        pose->hostTime = t;
        pose->angularVelocity[0] = kRad * (i <= 7 ? 8000 * u : 400);
        pose->worldFromImu.orientation = {std::cos(angle / 2), std::sin(angle / 2), 0, 0};
      }
      // Cross the 170 ms end of the fade on the same polls as the old 50 ms trigger.
      front.pose.lightAge = .005 + (i <= 6 ? .04 * i : 0.);
      // Keep B continuously tracked to exercise the in-carry conflict.
      back.pose.worldFromImu.position[0] = 1.18 + .020 * std::clamp(i - 7, 0, 4);
      const auto result = filter.Present(front, back, t, hidden);
      // The first 20 mm is inside the gate. Revoke on the next poll.
      ASSERT_EQ(filter.State().secondary, i >= 5 && i <= 8 ? 1 : 0);
      ASSERT_EQ(filter.State().waiting, i >= 7 && i <= 8);
      EXPECT_NEAR(Position(result.pose).x(), i == 8 ? 1.015 : 1., 1e-9);
      EXPECT_NEAR(Rotation(result.pose).angularDistance(Rotation(front.pose)), 0, 1e-9);
    }
  }
}

TEST_F(PairTest, InterruptedConfirmationWhilePrimaryGoesDark) {
  Learn();
  for (bool hidden : {false, true}) {
    auto filter = group;
    auto front = a, back = b;
    for (int i = 1; i <= 25; ++i) {
      const double t = now + .01 * i;
      front.pose.hostTime = back.pose.hostTime = t;
      back.pose.valid = i != 1;
      if (i >= 4) {
        front.pose.worldFromImu.position[0] = 1.09;
        front.pose.lightAge = .005 + .01 * (i - 4);
      }
      if (i >= 21) front.pose.state = TrackingState::Coasting;
      const auto result = filter.Present(front, back, t, hidden);
      CheckPrimary(result, front);
      if (i >= 4) EXPECT_FALSE(filter.State().confirmed);
    }
  }
}

TEST_F(PairTest, LatePairCannotAddGyroToNextBurstCorrection) {
  Learn();
  // Chest at 250.17 s: two late dates followed by a poll 2.837 ms
  // later. Host prediction was disabled for the preceding publication.
  const double first = now + .01, dt = .002837;
  a.pose.hostTime = b.pose.hostTime = first - .051527;
  a.pose.angularVelocity[0] = b.pose.angularVelocity[0] = .2;
  const auto held = group.Present(a, b, first, true).pose;
  ASSERT_EQ(held.angularVelocity[0], 0);
  a.pose.hostTime = b.pose.hostTime = first + dt - .046371;
  a.pose.worldFromImu.orientation = b.pose.worldFromImu.orientation = {std::cos(.01), std::sin(.01), 0, 0};
  const auto next = group.Present(a, b, first + dt, true).pose;
  EXPECT_LE(Display(next, first + dt).turn.angularDistance(Rotation(held)), 300 * dt * kRad + 1e-9);
}

TEST_F(PairTest, Chest51425MovingPairDoesNotDropAlignmentAtFiftyMs) {
  Learn();
  // Chest B moved 24 mm into the 47.6 ms poll gap. Both samples
  // arrived late, then returned inside the prediction horizon together.
  a.pose.worldFromImu.position[0] += .70;
  Tick(30);
  ASSERT_EQ(group.State().primary, 1);
  b.pose.velocity[0] = .44;
  const double start = now + .01;
  auto poll = [&](double dt, double lagA, double lagB, double travel) {
    const double host = start + dt;
    a.pose.hostTime = host - lagA;
    b.pose.hostTime = host - lagB;
    b.pose.worldFromImu.position[0] = 1.18 + travel;
    auto p = group.Present(a, b, host, true).pose;
    EXPECT_EQ(group.State().primary, 1);
    EXPECT_EQ(p.hostTime, a.pose.hostTime);
    return p;
  };
  poll(0, .024389, .028385, 0);
  const auto late = poll(.047608, .064004, .068, .024);
  EXPECT_EQ(late.velocity[0], 0);
  EXPECT_NEAR(Position(late).x(), 1.70, 1e-8);
  const auto next = poll(.057937, .042363, .042363, .042);
  EXPECT_NEAR(Position(next).x(), 1.70, 1e-8);
}

TEST_F(PairTest, StuckPairHoldsBothProjectionsAcrossTheHorizon) {
  Learn();
  a.pose.velocity[0] = b.pose.velocity[0] = 1;
  for (int i = 0; i <= 20; ++i) {
    const double host = now + .01 * i;
    const auto p = group.Present(a, b, host, false).pose;
    EXPECT_NEAR(Display(p, host).point.x(), 1 + std::min(i, 5) * .01, 1e-8) << i;
  }
}

TEST_F(PairTest, StuckReportCannotDriveOrReverseMotionPastTheHorizon) {
  Learn();
  for (bool hidden : {false, true}) {
    for (double lead : {0., 5.}) {
      auto filter = group;
      auto source = a;
      source.pose.hostTime = now + lead;
      source.pose.velocity[0] = 1;
      source.pose.angularVelocity[0] = 720 * kRad;
      for (int i = 0; i <= 30; ++i) {
        const double host = now + .01 * i;
        const auto p = filter.Present(source, {}, host, hidden).pose;
        ASSERT_TRUE(p.valid);
        const Display d(p, host);
        const double predicted = lead ? 0 : .01 * std::min(i, 5);
        ASSERT_NEAR(d.point.x(), 1 + predicted, 1e-8) << i;
        ASSERT_NEAR(d.turn.angularDistance(Q::Identity()), predicted * 720 * kRad, 1e-8) << i;
      }
    }
  }
}

TEST_F(PairTest, RepeatedFreshChallengesNeverOverruleA) {
  Learn();
  b.pose.valid = false;
  Tick();
  b.pose.valid = true;
  Tick(10);
  const double start = now;
  auto check = [&](int ms, int stamp, bool switched) {
    SCOPED_TRACE(ms);
    now = start + .001 * ms;
    a.pose.hostTime = start + .001 * stamp;
    b.pose.hostTime = now - .001;
    a.pose.velocity[0] = .01;
    const auto result = group.Present(a, b, now, false).pose;
    EXPECT_STREQ(group.State().Carrier(), switched ? "second" : "primary");
    EXPECT_EQ(result.hostTime, switched ? b.pose.hostTime : a.pose.hostTime);
    EXPECT_EQ(result.velocity[0], switched ? 0 : .01);
    EXPECT_EQ(Position(result), Position(a.pose));
  };
  a.pose.worldFromImu.position[0] = 1.25;
  check(10, 10, false);
  check(20, 10, false);
  check(30, 10, false);
  check(40, 40, false);  // 30 ms, only two distinct reports
  a.pose.worldFromImu.position[0] = 1;
  check(45, 45, false);  // agreement breaks the challenge
  a.pose.worldFromImu.position[0] = 1.25;
  for (int i = 50; i < 80; i += 5) check(i, i, false);
  check(80, 80, false);
  Tick(20);
  EXPECT_STREQ(group.State().Carrier(), "primary");
}

TEST_F(PairTest, InterleavedFreshReportsKeepPrimary) {
  Learn();
  a.pose.valid = false;
  Tick();
  a.pose.valid = true;
  Tick(10);
  ASSERT_STREQ(group.State().Carrier(), "primary");
  b.pose.worldFromImu.position[0] += .25;
  for (int i = 0; i < 12; ++i) {
    now += .005;
    (i % 2 ? a : b).pose.hostTime = now;
    out = group.Present(a, b, now, false);
    ASSERT_TRUE(out.pose.valid);
    EXPECT_NEAR(Position(out.pose).x(), 1, 1e-8);
    EXPECT_STREQ(group.State().Carrier(), "primary");
  }
  EXPECT_STREQ(group.State().Carrier(), "primary");
}

TEST_F(PairTest, SingleFlashIsLoggedWithoutQuarantine) {
  Learn();
  b.pose.valid = false;
  Tick();
  b.pose.valid = true;
  Tick(10);
  for (int i = 0; i <= 7; ++i) {
    a.pose.worldFromImu.position[0] = i == 0 ? 1.25 : 1;
    Tick();
    EXPECT_STREQ(group.State().Carrier(), "primary");
    EXPECT_EQ(group.State().conflict, i == 0);
    EXPECT_EQ(Position(out.pose), Position(a.pose));
  }
}

TEST_F(PairTest, FreshGradualDisputeAlwaysReturnsToPrimary) {
  Learn();
  for (bool back : {false, true}) {
    auto filter = group;
    auto front = a, rear = b;
    auto& incumbent = back ? rear : front;
    auto& peer = back ? front : rear;
    for (int i = 1; i <= 20; ++i) {
      const double host = now + .01 * i;
      front.pose.hostTime = rear.pose.hostTime = host;
      peer.pose.valid = i != 1;
      if (i > 2) incumbent.pose.worldFromImu.position[0] += .011;
      filter.Present(front, rear, host, false);
      ASSERT_STREQ(filter.State().Carrier(), back && i <= 4 ? "second" : "primary");
    }
    EXPECT_TRUE(filter.State().conflict);
    for (int i = 21; i <= 315; ++i) {
      const double host = now + .01 * i;
      front.pose.hostTime = rear.pose.hostTime = host;
      const auto result = filter.Present(front, rear, host, false);
      ASSERT_FALSE(filter.State().secondary);
      ASSERT_FALSE(filter.State().returnTimedOut);
      CheckPrimary(result, front);
    }
  }
}

TEST_F(PairTest, RandomReflectionsStayOnRigidMotion) {
  constexpr int trials = 4096, start = 85;
  constexpr double epoch = 100;
  int polls = 0, passedPrimary = 0, rejectedSecondary = 0;
  for (int trial = 0; trial < trials; ++trial) {
    const unsigned seed = 3900000 + trial;
    std::mt19937 rng(seed);
    auto unit = [&] { return double(rng() % 10001) / 10000; };
    const Motion motion{.6 + .9 * unit(), 6 * unit(), (240 + 480 * unit()) * kRad, 2 + 2 * unit(),
                        V(unit() - .5, unit() - .5, .1 + unit()).normalized(),
                        Q(Eigen::AngleAxisd(6 * unit(), V::UnitY()))};
    const int bad = trial % 2, mode = (trial / 2) % 3;
    const bool hidden = (trial / 6) % 2 != 0;
    // Start after loss of either device or uninterrupted tracking.
    const int initial = (trial / 12) % 3;
    const int length = trial < 12 ? 1 : trial < 24 ? 50 : 1 + int(rng() % 50);
    const double metres = trial < 12 ? .05 : trial < 24 ? .30 : .05 + .25 * unit();
    const V jump = metres * V(unit() - .5, unit() - .5, .001 + unit()).normalized();
    runtime::TrackerGroup filter;
    // Run the same motion and faults without any reflected secondary.
    runtime::TrackerGroup clean;
    for (int i = 0; i < start + length + 50; ++i) {
      const double t = .01 * i, host = epoch + t;
      DeviceUpdate sample[2];
      for (int j : {0, 1}) {
        // Independent sample grids with up to 19 ms of skew and no rewinds.
        const double lag = .001 * ((j == (trial / 36) % 2 ? 10 : 0) + rng() % 10);
        sample[j] = motion.Sample(j != 0, t - lag, epoch, rng);
        if (i == 70 && initial < 2 && j != initial) sample[j].pose.valid = false;
      }
      const auto baseline = clean.Present(sample[0], sample[1], host, hidden);
      if (i >= start && i < start + length) {
        // Keep the IMU intact. Alternate between opposite reflections
        // or between a reflection and truth, or hold one fixed offset.
        const double scale = mode == 0 || (i - start) % 2 == 0 ? 1. : mode == 1 ? -1. : 0.;
        Eigen::Map<V>(sample[bad].pose.worldFromImu.position.data()) += scale * jump;
        ++polls;
      }
      const auto result = filter.Present(sample[0], sample[1], host, hidden);
      ASSERT_TRUE(result.pose.valid) << seed << " frame " << i;
      if (i < start - 1) continue;
      ASSERT_TRUE(filter.State().learned);
      ASSERT_FALSE(filter.State().returning) << seed << " frame " << i;
      ASSERT_EQ(filter.State().primary, 1);
      CheckPrimary(result, sample[0]);
      if (bad) CheckPrimary(result, baseline);
      if (i >= start && i < start + length) {
        if (bad) ++rejectedSecondary;
        else ++passedPrimary;
      }
    }
  }
  RecordProperty("sequences", trials);
  RecordProperty("injectionPolls", polls);
  RecordProperty("primaryPolls", passedPrimary);
  RecordProperty("secondaryPolls", rejectedSecondary);
}

TEST_F(PairTest, RigidMotionSurvivesTimingFaultsOnBothHosts) {
  // measured 13.31 ms p99 skew. At 20 ms the largest translational
  // curvature term here is <0.5 mm. Allow 4 mm and 0.5 degrees including
  // mounting, measurement, velocity and fitted offset errors.
  constexpr int trials = 2048, faultEnd = 140;
  constexpr double epoch = 100, metres = .004, radians = .5 * kRad;
  double positionError = 0, angularError = 0, excess = 0, extraTurn = 0;
  int worstFreeze = 0, recovery = 0, duplicates = 0, outages = 0, resets = 0, unavailable = 0;
  for (bool hidden : {false, true}) {
    for (int trial = 0; trial < trials; ++trial) {
      const unsigned seed = 3840000 + trials * hidden + trial;
      std::mt19937 rng(seed);
      auto unit = [&] { return double(rng() % 10001) / 10000; };
      const Motion motion{.6 + .9 * unit(), 6 * unit(), (trial % 8 ? 240 + 480 * unit() : 720) * kRad,
                          2 + 2 * unit(), V(unit() - .5, unit() - .5, .1 + unit()).normalized(),
                          Q(Eigen::AngleAxisd(6 * unit(), V::UnitY()))};
      runtime::TrackerGroup filter;
      DeviceUpdate sample[2];
      double measured[2] = {};
      DevicePose last;
      double lastHost = 0;
      int frozenX = 0, frozenQ = 0;
      // Exercise every fault with a qualified survivor. Between bursts on
      // opposite members supply fresh evidence before asking B to carry again.
      int clock = 0;
      for (int i = 0; i <= faultEnd + 45; ++i) {
        if (i >= 65 && i < faultEnd && i % 5 == 0 && i != 115) {
          auto recoveryRng = rng;
          for (int j = 0; j < 5; ++j) {
            const double time = .01 * clock++;
            for (int side : {0, 1}) {
              measured[side] = time;
              sample[side] = motion.Sample(side != 0, time, epoch, recoveryRng);
            }
            lastHost = epoch + time;
            last = filter.Present(sample[0], sample[1], lastHost, hidden).pose;
            ASSERT_TRUE(last.valid);
          }
          ASSERT_TRUE(filter.State().confirmed) << seed << " frame " << i;
        }
        const double t = .01 * clock++, host = epoch + t;
        const bool fault = i >= 90 && i < faultEnd;
        const int bad = (trial / 7 + i / 5) % 2;
        // For part of the burst neither device has a usable timestamp.
        // Reports still move, but only one may supply the pose.
        const bool untimed = i >= 110 && i < 120;
        for (int j : {0, 1}) {
          auto& u = sample[j];
          // Repeat a complete measurement only while its true age is in
          // range. A reconnect starts with a new physical measurement.
          if (!fault && i > 0 && i < 90 && u.connected && u.pose.valid &&
              t - measured[j] <= .02000001 && rng() % 4 == 0) {
            ++duplicates;
          } else {
            measured[j] = t - .001 * (rng() % 21);
            u = motion.Sample(j != 0, measured[j], epoch, rng);
          }
          if (i >= 60 && i < 90 && j == bad && (i % 5 < 3 || rng() % 2)) {
            if (trial % 2) u.connected = false;
            else u.pose.valid = false;
            ++outages;
          }
          if (untimed) {
            u = motion.Sample(j != 0, t, epoch, rng);
            u.pose.hostTime = host + ((trial % 2) ? -10. : 10.);
            if (trial % 3 == 0 && j == bad) u.connected = false;
          } else if (fault && j == bad) {
            // A Tracking A hands over only once its date is off by the 1 s
            // delivery timeout. Shorter A date faults keep A; see
            // TrackingPrimaryKeepsCarryingThroughReportDelayAndEarlyDates.
            const double least = j == 0 ? 1. : 0.;
            const double jump = std::max(least, i % 5 == 0 ? 10. : .051 + 9.949 * unit());
            switch ((trial + i / 5) % 6) {
              case 0: u.pose.hostTime = host + jump; break;
              case 1: u.pose.hostTime = host - jump; break;
              case 2: u.pose.hostTime = .01 * (i % 5); ++resets; break;
              case 3: u = motion.Sample(j != 0, t - jump, epoch, rng); break;
              case 4: u.pose.hostTime = host + least + (i % 2 ? .049 : .051); break;
              case 5: u.pose.hostTime = host + least + .0021; break;
            }
          }
        }

        const auto p = filter.Present(sample[0], sample[1], host, hidden).pose;
        if (untimed && !sample[0].connected) {
          // An impossible clock cannot license B when A is absent.
          ASSERT_FALSE(p.valid);
          ++unavailable;
          last.valid = false;
          continue;
        }
        ASSERT_TRUE(p.valid) << seed << " frame " << i;
        if (i >= 60) ASSERT_TRUE(filter.State().learned) << seed;
        if (i >= faultEnd + 40) ASSERT_EQ(filter.State().primary, 1) << seed;
        if (fault && !untimed) {
          ASSERT_EQ(p.hostTime, sample[1 - bad].pose.hostTime) << seed << " frame " << i;
          ASSERT_EQ(bad ? filter.State().secondary : filter.State().primary, 0) << seed;
        }
        if (untimed) {
          ASSERT_EQ(p.hostTime, trial % 2 ? host - 10. : host) << seed;
          ASSERT_TRUE(filter.State().primary == 1 || filter.State().secondary == 1);
        } else {
          ASSERT_TRUE(p.hostTime == sample[0].pose.hostTime || p.hostTime == sample[1].pose.hostTime) << seed;
          ASSERT_LE(std::abs(host - p.hostTime), .02000001) << seed;
        }
        const Display display(p, host);
        const double date = p.hostTime - epoch;
        const double distance = std::max((Position(p) - motion.Point(date)).norm(),
                                         (display.point - motion.Point(t)).norm());
        const double angle = std::max(Rotation(p).angularDistance(motion.Turn(date)),
                                      display.turn.angularDistance(motion.Turn(t)));
        if (i >= faultEnd && (distance > metres || angle > radians))
          recovery = std::max(recovery, (i - faultEnd + 1) * 10);
        ASSERT_LE(recovery, 100) << seed << " frame " << i;
        if (i < 90 || i >= faultEnd + 10 || (fault && !untimed)) {
          ASSERT_LE(distance, metres) << seed << " frame " << i;
          ASSERT_LE(angle, radians) << seed << " frame " << i;
          positionError = std::max(positionError, distance);
          angularError = std::max(angularError, angle);
        }
        if (i > 0 && last.valid) {
          const Display prior(last, lastHost);
          const V step = display.point - prior.point;
          const Q rotation = display.turn * prior.turn.conjugate();
          const V travel = motion.Point(t) - motion.Point(t - .01);
          const Q turn = motion.Turn(t) * motion.Turn(t - .01).conjugate();
          // Bound the full error vector so opposite motion cannot cancel.
          excess = std::max(excess, (step - travel).norm());
          extraTurn = std::max(extraTurn, rotation.angularDistance(turn));
          ASSERT_LE(excess, .015) << seed << " frame " << i;
          ASSERT_LE(extraTurn, 3 * kRad) << seed << " frame " << i;
          // Both the x component and spin about axis are strictly positive.
          ASSERT_GE(step.x(), -1e-9) << seed << " frame " << i;
          const Eigen::AngleAxisd delta(rotation);
          const double spin = delta.axis().dot(motion.axis) * delta.angle();
          ASSERT_GE(spin, -1e-9) << seed << " frame " << i;
          frozenX = step.x() < 1e-8 ? frozenX + 10 : 0;
          frozenQ = spin < 1e-8 ? frozenQ + 10 : 0;
          worstFreeze = std::max({worstFreeze, frozenX, frozenQ});
          ASSERT_LE(worstFreeze, 100) << seed << " frame " << i;
        }
        last = p;
        lastHost = host;
      }
    }
  }
  RecordProperty("sequences", trials * 2);
  RecordProperty("unavailablePolls", unavailable);
  RecordProperty("duplicates", duplicates);
  RecordProperty("outages", outages);
  RecordProperty("resets", resets);
  RecordProperty("errorMicrons", int(std::ceil(positionError * 1e6)));
  RecordProperty("errorMicrodegrees", int(std::ceil(angularError / kRad * 1e6)));
  RecordProperty("extraMicrons", int(std::ceil(excess * 1e6)));
  RecordProperty("extraMicrodegrees", int(std::ceil(extraTurn / kRad * 1e6)));
  RecordProperty("maxFreezeMs", worstFreeze);
  RecordProperty("maxRecoveryMs", recovery);
}

TEST_F(PairTest, PrimaryMotionNeedsNoJointConfirmation) {
  Learn();
  b.pose.valid = false;
  Tick();
  for (int i = 0; i < 30; ++i) {
    a.pose.worldFromImu.position[0] += .015;
    Tick();
  }
  EXPECT_NEAR(Position(out.pose).x(), 1.45, 1e-8);
  b.pose.valid = true;
  b.pose.worldFromImu.position[0] = 1.63;
  for (int i = 0; i < 8; ++i) {
    const auto before = Position(out.pose);
    now += .01;
    a.pose.hostTime = b.pose.hostTime = now;
    out = group.Present(a, b, now, false);
    ASSERT_TRUE(out.pose.valid);
    EXPECT_LE((Position(out.pose) - before).norm(), i ? .03000001 : .01500001);
    EXPECT_EQ(group.State().primary, 1);
  }
  EXPECT_NEAR(Position(out.pose).x(), 1.45, 1e-8);
}

TEST_F(PairTest, DarkButValidDriftAndRecovery) {
  Learn();
  for (int i = 1; i <= 80; ++i) {
    a.pose.lightAge = i * .01;
    if (i > 3) a.pose.worldFromImu.position[0] += .002;
    if (i == 26) a.pose.state = TrackingState::Coasting;
    Tick();
    // B qualifies past 170 ms light age (i = 18). One 15 mm step closes A's drift.
    if (i >= 19) EXPECT_NEAR(Position(out.pose).x(), 1, 1e-6);
  }
  EXPECT_TRUE(out.pose.valid);
  EXPECT_EQ(out.pose.result, TrackingResult::RunningOk);
  EXPECT_NEAR(group.State().offset, .18, 1e-9);
  a = Tracker(kPrimary, 1);
  Tick(40);
  EXPECT_EQ(group.State().primary, 1);
  a.pose.lightAge = b.pose.lightAge = .25;
  Tick();
  EXPECT_TRUE(out.pose.valid);
  EXPECT_EQ(group.State().primary, 1);
}

TEST_F(PairTest, ValidPrimaryAlwaysProducesValidPose) {
  for (bool learned : {false, true}) {
    if (learned) Learn();
    for (double lag : {0., .04, .06, -.06}) {
      for (bool valid : {true, false}) {
        for (bool connected : {true, false}) {
          for (bool enabled : {true, false}) {
            for (double age : {.005, .15, .25, 1e9}) {
              for (auto state : {TrackingState::Tracking, TrackingState::Coasting}) {
                a.pose.state = state;
                a.pose.lightAge = b.pose.lightAge = age;
                b.connected = connected;
                b.pose.valid = valid;
                b.enabled = enabled;
                Tick(1, lag);
                ASSERT_TRUE(out.connected && out.pose.valid);
              }
            }
          }
        }
      }
    }
    a = Tracker(kPrimary, 1);
    b = Tracker(kSecond, 1.18);
  }
}

TEST_F(PairTest, CoastingUsesLastAcceptedLightAndPreservesResult) {
  Learn();
  a.pose.state = b.pose.state = TrackingState::Coasting;
  a.pose.lightAge = .02;
  b.pose.lightAge = .03;
  b.pose.result = TrackingResult::RunningOutOfRange;
  b.pose.worldFromImu.position[0] += .08;
  Tick(1, .02);
  EXPECT_TRUE(out.pose.valid);
  EXPECT_EQ(out.pose.state, a.pose.state);
  EXPECT_EQ(out.pose.result, a.pose.result);
  EXPECT_EQ(group.State().primary, 1);
  Tick(60, .02);
  EXPECT_EQ(Position(out.pose), Position(a.pose));
  EXPECT_NEAR(group.State().offset, .18, 1e-9);
  a.pose.valid = false;
  Tick();
  EXPECT_FALSE(out.pose.valid);
}

TEST_F(PairTest, AlternatingCoversInBothDirections) {
  for (bool firstIsA : {false, true}) {
    group = {};
    a = Tracker(kPrimary, 1);
    b = Tracker(kSecond, 1.18);
    Learn();
    auto& peer = firstIsA ? a.pose : b.pose;
    auto& carrier = firstIsA ? b.pose : a.pose;
    auto peerShare = [&] { return firstIsA ? group.State().primary : group.State().secondary; };
    for (int i = 1; i <= 40; ++i) {
      peer.lightAge = i * .01;
      Tick();
    }
    peer.lightAge = .005;
    Tick(10);
    ASSERT_EQ(group.State().primary, 1);
    for (int i = 1; i <= 100; ++i) {
      carrier.lightAge = i * .01;
      if (i >= 17) carrier.state = TrackingState::Coasting;
      carrier.worldFromImu.position[0] += .002;
      Tick();
      // A hands over past 170 ms light age. B hands back at once.
      EXPECT_EQ(peerShare(), firstIsA || i > 17 ? 1 : 0);
      if (i >= 30) {
        EXPECT_EQ(peerShare(), 1);
        EXPECT_NEAR(Position(out.pose).x(), 1, 1e-8);
      }
    }
  }
}

TEST_F(PairTest, LateDisputedPeerCannotEnterAtDarknessThreshold) {
  Learn();
  b.pose.lightAge = .5;
  Tick(20);
  // The last fresh pairs already disputed this mount.
  b.pose.lightAge = .005;
  b.pose.worldFromImu.position[0] += .12;
  for (int i = 1; i <= 60; ++i) {
    a.pose.lightAge = .01 * i;
    if (i > 17) a.pose.state = TrackingState::Coasting;
    Tick();
    EXPECT_EQ(group.State().primary, 1);
    CheckPrimary(out, a);
    EXPECT_FALSE(group.State().confirmed);
  }
}

TEST_F(PairTest, CoastWithNewHitsStillTimesOut) {
  Learn();
  b.pose.lightAge = .3;
  Tick(20);
  a.pose.state = TrackingState::Coasting;
  b.pose.lightAge = .005;
  b.pose.worldFromImu.position[0] += .40;
  Tick(50);
  EXPECT_EQ(group.State().secondary, 1);
  b.pose.worldFromImu.position[0] -= .40;
  Tick(2);
  EXPECT_EQ(group.State().secondary, 1);
  Tick(20);
  EXPECT_EQ(group.State().secondary, 1);
}

TEST_F(PairTest, ReturningPrimaryRelapsesAfterBriefAgreement) {
  Learn();
  a.pose.lightAge = 1.3;
  a.pose.worldFromImu.position[0] += .318;
  Tick(20);
  b.pose.lightAge = .23;
  Tick(5);
  a.pose.lightAge = .004;
  Tick(15);
  EXPECT_EQ(group.State().primary, 1);
  b.pose.lightAge = .005;
  a.pose.worldFromImu.position[0] = 1;
  Tick(20);
  EXPECT_EQ(group.State().primary, 1);
  a.pose.worldFromImu.position[0] = 1.265;
  Tick(79);
  EXPECT_EQ(group.State().primary, 1);
  EXPECT_EQ(Position(out.pose), Position(a.pose));
  a.pose.worldFromImu.position[0] = 1;
  Tick(25);
  EXPECT_EQ(group.State().primary, 1);
  Tick(20);
  EXPECT_EQ(Position(out.pose), Position(a.pose));
}

TEST_F(PairTest, IndependentClocksAndJitterBridgeShortOpticalGaps) {
  // Poll at irregular intervals during translation. Independent IMU sample
  // grids and intermittent missed sweeps give different ages and packet lag.
  int bridged = 0, i = 0;
  double longest = 0;
  auto run = [&](double duration, bool cover, bool turn = false) {
    const double start = now, until = now + duration;
    while (now < until) {
      now += .005 + .001 * ((i++ * 13) % 7);
      auto sample = [&](DevicePose& p, double x, double period, double phase, double lightPeriod) {
        p.hostTime = phase + period * std::floor((now - phase) / period);
        p.lightAge = std::fmod(p.hostTime - phase, lightPeriod);
        p.velocity[0] = .25;
        p.worldFromImu.position[0] = x + .25 * p.hostTime;
      };
      sample(a.pose, 1, .003999, 0, .045);
      sample(b.pose, 1.18, .004003, .0013, .041);
      a.pose.worldFromImu.orientation = b.pose.worldFromImu.orientation = {1, 0, 0, 0};
      if (turn) TurnTogether(a.pose, b.pose, int((now - start) * 1000), int(duration * 1000));
      if (cover) {
        a.pose.lightAge = .30;
      } else {
        for (const auto* p : {&a.pose, &b.pose}) {
          const double age = p->lightAge + (now - p->hostTime);
          if (age > .030) ++bridged;
          longest = std::max(longest, age);
        }
      }
      out = group.Present(a, b, now, false);
      ASSERT_TRUE(out.pose.valid);
      EXPECT_NEAR(Position(out.pose).x(), 1 + .25 * out.pose.hostTime, 1e-8);
    }
  };
  run(.7, false, true);
  ASSERT_TRUE(group.State().learned);
  EXPECT_NEAR(group.State().offset, .18, 1e-8);
  run(.2, true);
  EXPECT_EQ(group.State().secondary, b.pose.lightAge + (now - b.pose.hostTime) <= .030 ? 1 : 0);
  run(.25, false);
  EXPECT_EQ(group.State().primary, 1);
  run(.20, false);
  EXPECT_GT(group.State().primary, .4);
  EXPECT_GT(bridged, 50);
  EXPECT_GT(longest, .045);
  EXPECT_LE(longest, .050);
  RecordProperty("over30ms", bridged);
  RecordProperty("maxAgeMicros", int(longest * 1e6));
}

TEST_F(PairTest, LongGapOrConflictRestartsAgreement) {
  Learn();
  b.pose.lightAge = .3;
  Tick(10);
  for (bool conflict : {false, true}) {
    b.pose.lightAge = .005;
    Tick(24);
    EXPECT_EQ(group.State().primary, 1);
    b.pose.lightAge = conflict ? .04 : .051;
    if (conflict) b.pose.worldFromImu.position[0] += .05;
    Tick();
    b.pose.worldFromImu.position[0] = 1.18;
    b.pose.lightAge = .005;
    Tick(8);
    EXPECT_EQ(group.State().primary, 1);
    b.pose.lightAge = .2;
    Tick();
  }
}

TEST_F(PairTest, CalibrationRejectsSpikesAndAveragesNoise) {
  Tick(50);
  b.pose.worldFromImu.position[0] += .10;
  Tick();
  EXPECT_FALSE(group.State().learned);
  a.pose.worldFromImu.position[0] = 1;
  for (int i = 0; i < 60; ++i) {
    b.pose.worldFromImu.position[0] = i % 2 ? 1.175 : 1.185;
    a.pose.worldFromImu.orientation = b.pose.worldFromImu.orientation = {1, 0, 0, 0};
    TurnTogether(a.pose, b.pose, i, 60);
    Tick();
  }
  EXPECT_TRUE(group.State().learned);
  EXPECT_NEAR(group.State().offset, .18, .0003);
}

TEST_F(PairTest, ReturnEndsWhenDisplayCatchesUp) {
  Learn();
  a.pose.valid = false;
  Tick();
  b.pose.valid = false;
  Tick(10);
  b.pose.valid = true;
  b.pose.worldFromImu.position[0] += .60;
  Tick();
  a.pose.valid = true;
  a.pose.worldFromImu.position[0] += .60;
  // Internal prediction and both sources agree immediately, but the
  // displayed trajectory needs 400 ms to catch up to the new position.
  Tick(30);
  EXPECT_TRUE(group.State().returning);
  Tick(30);
  EXPECT_FALSE(group.State().returning);
  EXPECT_EQ(Position(out.pose), Position(a.pose));
}

TEST_F(PairTest, SlowSlipTracksButUnstableRelearnDoesNotReplaceOffset) {
  Learn();
  b.pose.worldFromImu.position[0] += .01;
  Tick(500);
  EXPECT_NEAR(group.State().offset, .18632, .0001);
  const double before = group.State().offset;
  group.Relearn();
  for (int i = 0; i < 5; ++i) {
    b.pose.worldFromImu.position[0] = i % 2 ? 1.27 : 1.32;
    Tick(60);
    EXPECT_TRUE(group.State().relearning);
    EXPECT_NEAR(group.State().offset, before, 1e-9);
  }
  b.pose.valid = false;
  Tick();
  EXPECT_TRUE(out.pose.valid);
  EXPECT_EQ(group.State().primary, 1);
}

TEST_F(PairTest, AccelerationFollowsPhysicalCarrier) {
  Learn();
  a.pose.acceleration[0] = 1;
  b.pose.acceleration[0] = 5;
  a.pose.lightAge = .2;
  Tick(10);
  ASSERT_EQ(group.State().secondary, 1);
  EXPECT_EQ(out.pose.acceleration[0], 5);
  a.pose.lightAge = .005;
  Tick(6);
  EXPECT_EQ(out.pose.acceleration[0], 5);
  Tick();
  EXPECT_EQ(out.pose.acceleration[0], 1);
}

TEST_F(PairTest, LateJoinAndInterruptedLearning) {
  b.connected = false;
  Tick(80);
  EXPECT_TRUE(out.pose.valid);
  b.connected = true;
  a.pose.valid = false;
  Tick(20);
  EXPECT_FALSE(out.pose.valid);
  a.pose.valid = true;
  Tick(40);
  b.pose.state = TrackingState::Coasting;
  Tick(60);
  b.pose.state = TrackingState::Tracking;
  for (int i = 1; i <= 52; ++i) {
    TurnTogether(a.pose, b.pose, i, 52);
    Tick();
    a.pose.worldFromImu.orientation = b.pose.worldFromImu.orientation = {1, 0, 0, 0};
    if (i == 40) EXPECT_FALSE(group.State().learned);
  }
  EXPECT_TRUE(group.State().learned);
  EXPECT_LT(group.State().secondary, .15);
}

TEST_F(PairTest, BeltShiftRequiresConfirmationAndStableEvidence) {
  Learn();
  b.pose.worldFromImu.position[0] += .09;
  Tick(250);
  EXPECT_NEAR(group.State().offset, .18, 1e-9);
  group.Relearn();
  Tick(190);
  EXPECT_TRUE(group.State().conflict);
  EXPECT_NEAR(group.State().offset, .18, 1e-9);
  a.pose.lightAge = .08;
  Tick(30);
  EXPECT_TRUE(group.State().learned && group.State().relearning);
  a.pose.lightAge = .005;
  Tick(190);
  EXPECT_NEAR(group.State().offset, .18, 1e-9);
  Tick(20);
  EXPECT_NEAR(group.State().offset, .27, 1e-9);
  EXPECT_FALSE(group.State().conflict);
  a.pose.valid = false;
  Tick();
  EXPECT_NEAR(Position(out.pose).x(), 1, 1e-9);
}

TEST_F(PairTest, ReflectionOnEitherTracker) {
  Learn();
  a.pose.worldFromImu.position[0] += .25;
  Tick(30);
  EXPECT_TRUE(group.State().conflict);
  EXPECT_EQ(group.State().primary, 1);
  EXPECT_EQ(Position(out.pose), Position(a.pose));
  a.pose.worldFromImu.position[0] = 1;
  Tick(45);
  b.pose.worldFromImu.orientation = {std::cos(.25), 0, std::sin(.25), 0};
  Tick(30);
  EXPECT_EQ(group.State().primary, 1);
  EXPECT_NEAR(Rotation(out.pose).angularDistance(Q::Identity()), 0, 1e-9);
  EXPECT_NEAR(group.State().offset, .18, 1e-9);
}

TEST_F(PairTest, AlignOlderAndRejectStale) {
  Learn();
  a.pose.worldFromImu.position[0] = .96;
  a.pose.velocity[0] = 1;
  b.pose.velocity[0] = 1;
  Tick(1, .04);
  EXPECT_EQ(Position(out.pose), Position(a.pose));
  a.pose.worldFromImu.position[0] = 6;
  // Report delay alone keeps A. A date 1 s old is invalid.
  Tick(1, 1.);
  EXPECT_EQ(group.State().primary, 0);
  EXPECT_LT(Position(out.pose).x(), 1.01);
  const auto before = out.pose;
  b.pose.valid = false;
  a.pose.worldFromImu.position[0] = 1.003;
  Tick(1, .051);
  EXPECT_TRUE(out.pose.valid);
  EXPECT_EQ(out.pose.hostTime, a.pose.hostTime);
  // No stale velocity for the host to integrate over an unbounded age.
  EXPECT_EQ(out.pose.velocity[0], 0);
  EXPECT_LE((Position(out.pose) - Position(before) - .01 * V(before.velocity.data())).norm(), .01500001);
}

TEST_F(PairTest, PrimaryDuringSteady720DegreeSpin) { CheckPrimarySpin(false); }

TEST_F(PairTest, PrimaryAfterSudden720DegreeSpinUp) { CheckPrimarySpin(true); }

TEST_F(PairTest, AngularTimeAlignmentAndRateLimit) {
  Learn();
  a.pose.angularVelocity[1] = 1;
  a.pose.worldFromImu.orientation = {std::cos(.01), 0, -std::sin(.01), 0};
  Tick(1, .02);
  EXPECT_NEAR(group.State().degrees, 0, 1e-8);
  a.pose.angularVelocity = {};
  a.pose.worldFromImu.orientation = {1, 0, 0, 0};
  b.pose.lightAge = .09;
  for (int i = 0; i < 10; ++i) {
    const double share = group.State().secondary;
    Tick();
    EXPECT_LE(std::abs(group.State().secondary - share), .01 / .15 + 1e-10);
  }
}

TEST_F(PairTest, UnconfirmedFreshPrimaryMotionIsPassedThrough) {
  Learn();
  b.pose.valid = false;
  Tick();
  for (int i = 1; i <= 40; ++i) {
    a.pose.worldFromImu.position[2] += .015;
    Tick();
    const double expected = i * .015;
    EXPECT_NEAR(Position(out.pose).z(), expected, 1e-8);
  }
  // A brief optical gap with no B does not change A.
  a.pose.lightAge = .2;
  Tick();
  a.pose.lightAge = .005;
  Tick(10);
  EXPECT_NEAR(Position(out.pose).z(), .600, 1e-8);
  a.pose.worldFromImu.position[2] = b.pose.worldFromImu.position[2] = .355;
  b.pose.valid = true;
  Tick(45);
  EXPECT_EQ(group.State().primary, 1);
  b.pose.valid = false;
  Tick();
  a.pose.worldFromImu.position[2] += .015;
  Tick();
  EXPECT_NEAR(Position(out.pose).z(), .370, 1e-8);
}

TEST_F(PairTest, SharedReacquisitionGlideIsNotClipped) {
  Learn();
  // Both devices report the same 1.5 m/s correction with zero velocity.
  for (int i = 0; i < 40; ++i) {
    a.pose.worldFromImu.position[2] += .015;
    b.pose.worldFromImu.position[2] += .015;
    Tick();
    EXPECT_NEAR(Position(out.pose).z(), Position(a.pose).z(), 1e-8);
  }
}

TEST_F(PairTest, RotatingLeverArmAndHead) {
  b.pose.worldFromImu.orientation = {0, 0, 1, 0};
  a.pose.imuFromHead.position[0] = .04;
  Learn();
  a.pose.valid = false;
  b.pose.angularVelocity[2] = 2;
  for (int i = 1; i <= 50; ++i) {
    const double t = i * .02;
    b.pose.worldFromImu.orientation = {0, -std::sin(t / 2), std::cos(t / 2), 0};
    Tick();
    EXPECT_NEAR(out.pose.velocity[0], .36 * std::sin(t), 1e-8);
    EXPECT_NEAR(out.pose.velocity[1], -.36 * std::cos(t), 1e-8);
    EXPECT_NEAR(out.pose.worldFromHead.position[0], 1.18 - .14 * std::cos(t), 1e-8);
  }
}

Json Row(const std::string& first = kPrimary, const std::string& second = kSecond) {
  return {{"name", "hip"}, {"serials", {first, second}}, {"enabled", true}, {"mode", "fused"}};
}
class GroupSettings : public testing::Test {
 protected:
  int warnings = 0;
  openvr::TrackerGroups groups{[&](LogLevel level, const std::string&) { warnings += level == LogLevel::Warn; }};
  DeviceInfo info;
  void SetUp() override { info.serial = kSecond; }
};

TEST_F(GroupSettings, ModeSwitchGlidesFromTheActualPublication) {
  for (bool firstFresh : {true, false}) {
    groups.Clear();
    auto row = Row();
    auto mode = [&](const char* value) {
      row["mode"] = value;
      groups.Configure({{"trackerGroups", {row}}});
    };
    mode("shadow");
    DevicePose previous;
    for (int i = 0; i <= 570; ++i) {
      const double t = 1 + i * .01;
      if (i == 520) mode("fused");
      if (i == 546) mode("shadow");
      std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), Tracker(kSecond, i < (firstFresh ? 500 : 501) ? 1.273 : 1.393)};
      auto& a = frame[0].pose;
      auto& b = frame[1].pose;
      a.hostTime = b.hostTime = t;
      if (i <= 70) TurnTogether(frame, i, 70);
      if (i >= 500) {
        if (!firstFresh && i > 500) b.worldFromImu.orientation = {std::cos(.3), std::sin(.3), 0, 0};
        if (!firstFresh || i < 520) {
          a.state = TrackingState::Coasting;
          a.lightAge = .2;
          a.result = TrackingResult::RunningOutOfRange;
        }
      }
      const auto input = frame;
      groups.Publish(frame, t);
      if (i >= 520) {
        ASSERT_LE((Position(a) - Position(previous)).norm(), .01500001);
        ASSERT_LE(Rotation(a).angularDistance(Rotation(previous)), 3 * kRad + 1e-9);
        auto repeat = input;
        groups.Publish(repeat, t);
        ASSERT_NEAR((Position(a) - Position(repeat[0].pose)).norm(), 0, 1e-9);
      }
      if (firstFresh || i < 520 || i >= 558) CheckPrimary(frame[0], input[0]);
      if (i == 545) ASSERT_NEAR(Position(a).x(), firstFresh ? 1. : 1.12, 1e-9);
      previous = a;
    }
  }
}

TEST_F(GroupSettings, LateStationDriftAndBetweenSnapshots) {
  enum Case { Late, Drift, Between, Unstamped };
  for (auto test : {Late, Drift, Between, Unstamped}) {
    groups.Clear();
    groups.Configure({{"trackerGroups", {Row()}}});
    SessionSnapshot room;
    room.roomId = "one";
    for (uint32_t id : {1, 2, 3}) {
      auto& base = room.bases.emplace_back();
      base.id = id;
      base.serial = std::to_string(id);
      base.known = base.learned = base.seen = true;
      base.worldFromBase.position[0] = id;
    }
    const int change = test == Drift ? 7436 : 520;
    for (int i = 0; i <= change + 600; ++i) {
      const double t = 1 + i * .01;
      const int k = i - change;
      const bool between = test == Between || test == Unstamped;
      const bool corrected = k >= (between ? 1 : 0);
      const double bias = test == Drift ? std::clamp(.00003 * (i - 416), 0., .12) : .12;
      std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), Tracker(kSecond, 1.273 + (corrected ? 0 : bias))};
      auto& a = frame[0].pose;
      auto& b = frame[1].pose;
      a.hostTime = b.hostTime = t;
      // Learning waits for ready stations. Turn until the sine ends at 400.
      if (i <= 400) TurnTogether(frame, i, 50);
      a.primaryBase = 1;
      b.primaryBase = 2;
      if (!between && i >= 416) {
        b.primaryBase = 3;
        b.coverage = {{3, 1, 5}};
        if (i < 466) b.coverage.push_back({2, 1, 5});
      }
      if (corrected) {
        room.bases[b.primaryBase - 1].worldFromBase.position[0] = b.primaryBase - .12;
        // The pose batch sees the solve before the next 26-poll snapshot.
        if (test != Unstamped) frame[0].roomRevision = frame[1].roomRevision = 1;
      }
      if (k >= (between ? 1 : 350)) {
        a.state = TrackingState::Coasting;
        a.lightAge = .2;
        a.result = TrackingResult::RunningOutOfRange;
      }
      if (i % 26 == 0) groups.UpdateRoom(room, Eigen::Isometry3d::Identity(), t, 0, true);
      groups.Publish(frame, t, {}, false);
      const auto& st = groups.FusedFilter(kPrimary)->State();
      if (k == -1) {
        ASSERT_TRUE(st.confirmed);
        ASSERT_NEAR(st.offset, test == Drift ? .392964 : .393, .000001);
      }
      if (k == (between ? 1 : 0)) ASSERT_FALSE(st.confirmed);
      ASSERT_NEAR(Position(a).x(), 1., 1e-9) << test << " poll " << i;
    }
  }
}

TEST_F(GroupSettings, SecondaryLossDiscardsConfirmationEvenBetweenPairedPolls) {
  enum Loss { Disconnect, JointCoast, LongDisconnect, Invalid, Acquiring, Reset, Missing, Disabled, CounterReset };
  for (auto loss : {Disconnect, JointCoast, LongDisconnect, Invalid, Acquiring, Reset, Missing, Disabled, CounterReset}) {
    SCOPED_TRACE(loss);
    groups.Clear();
    groups.Configure({{"trackerGroups", {Row()}}});
    SessionSnapshot room;
    room.roomId = "one";
    for (uint32_t id : {1, 2, 3}) {
      auto& station = room.bases.emplace_back();
      station.id = id;
      station.known = station.seen = station.learned = true;
      station.worldFromBase.position[0] = id;
    }
    const int resume = loss == LongDisconnect ? 1621 : 622;
    const int repair = resume + 10;
    for (int i = 100; i <= repair + 2; ++i) {
      const double t = i * .01;
      std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), Tracker(kSecond, i >= resume && i < repair ? 1.153 : 1.273)};
      auto& a = frame[0].pose;
      auto& b = frame[1].pose;
      a.hostTime = b.hostTime = t;
      if (i <= 170) TurnTogether(frame, i - 100, 70);
      a.primaryBase = 1;
      b.primaryBase = 2;
      a.coverage = {{1, 1, 5}};
      b.coverage = {{2, 1, 5}};
      b.trackingEpoch = loss == Reset && i >= 621;
      b.updates = loss == CounterReset && i >= 621 ? i - 621 : i;
      if (i >= 621 && i < repair) {
        a.state = TrackingState::Coasting;
        a.lightAge = .2;
        a.result = TrackingResult::RunningOutOfRange;
      }
      if (i >= 621 && i < resume) {
        if (loss == Disconnect || loss == LongDisconnect) frame[1].connected = false;
        if (loss == JointCoast) b.state = TrackingState::Coasting;
        if (loss == Invalid) b.valid = false;
        if (loss == Acquiring) b.state = TrackingState::Acquiring;
        if (loss == Disabled) frame[1].enabled = false;
        if (loss == Missing) frame.pop_back();
      }
      if (i % 25 == 0) groups.UpdateRoom(room, Eigen::Isometry3d::Identity(), t, 0, true);
      groups.Publish(frame, t, {}, true, true);
      const auto& st = groups.FusedFilter(kPrimary)->State();
      if (i < 620) continue;
      ASSERT_TRUE(st.learned);
      ASSERT_EQ(st.confirmed, i == 620 || i == repair + 2) << i;
      ASSERT_EQ(st.secondary, 0) << i;
      ASSERT_NEAR(Position(a).x(), 1., 1e-9) << i;
    }
  }
}

TEST_F(GroupSettings, DetailedShadowReportsMountAndLightOnEveryPoll) {
  auto row = Row();
  row["mode"] = "shadow";
  groups.Configure({{"trackerGroups", {row}}});
  for (int i = 0; i < 600; ++i) {
    double t = 1 + .002 * i;
    std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), Tracker(kSecond, 1.273)};
    for (auto& u : frame) {
      u.roomRevision = 7;
      u.pose.hostTime = t;
      u.pose.positionVariance = 1e-6;
      u.acceptedLight = {{1, uint64_t(i / 4)}};
    }
    if (i <= 300) TurnTogether(frame, i, 300);
    auto original = frame[0];
    std::vector<Json> rows;
    groups.Publish(frame, t, [&](const Json& r) { rows.push_back(r); }, true, true, true);
    CheckPrimary(frame[0], original);
    ASSERT_EQ(rows.size(), 3);
    ASSERT_EQ(rows[1]["light"][0][1], i / 4);
    ASSERT_EQ(rows[1]["variance"], 1e-6);
    ASSERT_EQ(rows[1]["v"].size(), 3);
    ASSERT_EQ(rows[1]["w"].size(), 3);
    ASSERT_EQ(rows[2]["revision"], 7);
    if (i > 300) {
      ASSERT_TRUE(rows[2]["confirmed"].get<bool>());
      ASSERT_NEAR(rows[2]["secondaryFromPrimary"]["p"][0].get<double>(), -.273, 1e-9);
    }
  }
}

TEST_F(PairTest, ConflictRevokesUntilThreeNewPairsEvenWithoutRoomEvents) {
  Learn();
  for (bool turn : {false, true}) {
    if (turn) b.pose.worldFromImu.orientation = {std::cos(.05), std::sin(.05), 0, 0};
    else b.pose.worldFromImu.position[0] += .12;
    Tick();
    ASSERT_TRUE(group.State().conflict);
    ASSERT_FALSE(group.State().confirmed);
    b = Tracker(kSecond, 1.18);
    for (int i = 1; i <= 3; ++i) {
      a.pose.valid = true;
      Tick();
      for (int j = 0; j < 5; ++j) group.Present(a, b, now, false);
      EXPECT_EQ(group.State().confirmed, i == 3);
      a.pose.valid = false;
      Tick();
      EXPECT_EQ(group.State().secondary, i == 3 ? 1 : 0);
    }
    a.pose.valid = true;
    Tick(10);
  }
}

TEST_F(PairTest, SameBatchRevisionStopsOngoingCarryBeforeAnyPoseStep) {
  Learn();
  a.pose.lightAge = .2;
  Tick(5);
  ASSERT_EQ(group.State().secondary, 1);
  a.roomRevision = b.roomRevision = 1;
  Tick();
  EXPECT_FALSE(group.State().confirmed);
  EXPECT_EQ(group.State().primary, 1);
  b.pose.worldFromImu.position[0] -= .12;
  Tick(30);
  CheckPrimary(out, a);
}

TEST_F(GroupSettings, I6RandomCorrectionsJoinsAndDriftStayWithinTruthBounds) {
  int carries = 0, revoked = 0;
  for (int trial = 0; trial < 4096; ++trial) {
    std::mt19937 rng(3990000 + trial);
    const int phase = rng() % 26, change = 450 + rng() % 90;
    const int join = change - 80 + rng() % 100;
    const int dark = change - 12 + rng() % 66;
    const bool event = trial % 4 != 0;
    const bool drift = trial % 3 == 0;
    const bool control = trial % 8 == 1;
    const double bias = (rng() % 2 ? 1 : -1) * (.045 + (rng() % 140) * .001);
    const double turn = (rng() % 2 ? 1 : -1) * (.11 + (rng() % 120) * .001);
    groups.Clear();
    groups.Configure({{"trackerGroups", {Row()}}});
    SessionSnapshot room;
    for (uint32_t id : {1, 2, 3}) {
      auto& base = room.bases.emplace_back();
      base.id = id;
      base.serial = std::to_string(id);
      base.known = base.learned = base.seen = true;
    }
    // Ground truth moves independently of the learnt mount. Both the
    // primary's simulated coast and the corrected spare follow that truth.
    for (int i = 0; i < change + 110; ++i) {
      const double t = 1 + i * .01;
      const double truth = .7 + .1 * t;
      const bool corrected = i >= change && !control;
      const double fraction = corrected || control ? 0 : drift ? std::clamp((i - 300) / 90., 0., 1.) : 1.;
      std::vector<DeviceUpdate> frame{Tracker(kPrimary, truth), Tracker(kSecond, truth + .273 + bias * fraction)};
      auto& a = frame[0].pose;
      auto& b = frame[1].pose;
      a.hostTime = b.hostTime = t;
      a.velocity[0] = b.velocity[0] = .1;
      a.primaryBase = 1;
      b.primaryBase = i < join ? 2 : 3;
      if (i >= join && i < join + 50) b.coverage = {{3, 1, 5}, {2, 1, 5}};
      const double angle = turn * fraction / 2;
      b.worldFromImu.orientation = {std::cos(angle), std::sin(angle), 0, 0};
      // Learning waits for ready stations. Turn until the sine ends at 400.
      if (i <= 400) TurnTogether(frame, i, 50);
      const Q truthTurn = Rotation(a);
      // Without an event inject a sensor-only correction visible to both
      // fresh members. An unobserved change must have a revision edge.
      if (event && corrected) {
        frame[0].roomRevision = frame[1].roomRevision = 1;
        room.bases[join <= change ? 2 : 1].worldFromBase.position[0] = -bias;
      }
      if (i >= (event ? dark : std::max(dark, change + 1))) {
        a.state = TrackingState::Coasting;
        a.lightAge = .2;
      }
      if ((i + phase) % 26 == 0) groups.UpdateRoom(room, Eigen::Isometry3d::Identity(), t, 0, true);
      groups.Publish(frame, t, {}, false, trial % 2 == 0);
      const auto& st = groups.FusedFilter(kPrimary)->State();
      if (i == change && corrected) {
        ASSERT_FALSE(st.confirmed) << trial;
        ++revoked;
      }
      if (control && i == change + 100) {
        ASSERT_EQ(st.secondary, 1) << trial;
        ++carries;
      }
      ASSERT_TRUE(a.valid);
      ASSERT_LE((Position(a) - V(truth, 0, 0)).norm(), .03000001) << trial << " poll " << i;
      ASSERT_LE(Rotation(a).angularDistance(truthTurn), 5 * kRad + 1e-9) << trial << " poll " << i;
    }
  }
  RecordProperty("sequences", 4096);
  RecordProperty("controls", carries);
  RecordProperty("corrections", revoked);
}

TEST_F(GroupSettings, CorrectedStationRevokesOffsetUntilFreshPairsConfirmIt) {
  groups.Configure({{"trackerGroups", {Row()}}});
  SessionSnapshot room;
  for (uint32_t id : {1, 2}) {
    auto& base = room.bases.emplace_back();
    base.id = id;
    base.serial = std::to_string(id);
    base.known = base.learned = base.seen = true;
  }
  // The spare's station and its estimate both shift by -120 mm.
  for (int i = 0; i <= 1100; ++i) {
    const double t = 1 + i * .01;
    if (i == 400) room.bases[1].worldFromBase.position[0] = -.120;
    if (i % 25 == 0) groups.UpdateRoom(room, Eigen::Isometry3d::Identity(), t, 0, true);
    std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), Tracker(kSecond, i < 400 ? 1.393 : 1.273)};
    // Learning waits for ready stations. Turn until the sine ends at 400.
    if (i <= 400) TurnTogether(frame, i, 50);
    frame[0].pose.primaryBase = 1;
    frame[1].pose.primaryBase = 2;
    frame[0].pose.hostTime = frame[1].pose.hostTime = t;
    if ((i >= 750 && i < 850) || i == 1100) {
      frame[0].pose.state = TrackingState::Coasting;
      frame[0].pose.lightAge = .2;
    }
    const auto physical = frame[0];
    groups.Publish(frame, t, {}, false);
    const auto& state = groups.FusedFilter(kPrimary)->State();
    if (i == 399) ASSERT_NEAR(state.offset, .393, 1e-9);
    if (i >= 400 && i < 850) {
      ASSERT_FALSE(state.learned);
      ASSERT_EQ(state.secondary, 0);
      CheckPrimary(frame[0], physical);
    }
    ASSERT_NEAR(Position(frame[0].pose).x(), 1, 1e-9) << i;
    if (i == 1100) {
      EXPECT_NEAR(state.offset, .273, 1e-9);
      EXPECT_EQ(state.secondary, 1);
    }
  }
}

TEST_F(GroupSettings, LearnedGeometryUsesBothMembersCoverageAndSurvivesRigidChanges) {
  enum Change { Rigid, Unused, Coverage, Origin, Reset, TrimLoss, Primary, Single };
  for (auto change : {Rigid, Unused, Coverage, Origin, Reset, TrimLoss, Primary, Single}) {
    SCOPED_TRACE(change);
    groups.Clear();
    groups.Configure({{"trackerGroups", {Row()}}});
    SessionSnapshot room;
    for (uint32_t id : {1, 2, 3, 4}) {
      auto& base = room.bases.emplace_back();
      base.id = id;
      base.serial = std::to_string(id);
      base.known = base.learned = base.seen = true;
      base.worldFromBase.position[0] = id;
    }
    auto raw = Eigen::Isometry3d::Identity();
    for (int i = 0; i <= 400; ++i) {
      const double t = 1 + i * .01;
      if (i == 400) {
        if (change == Rigid) {
          raw.translate(V(1, 2, 3));
          raw.rotate(Eigen::AngleAxisd(.45, V::UnitY()));
        }
        if (change == Unused) room.bases[3].worldFromBase.position[0] += .12;
        if (change == Coverage) room.bases[2].worldFromBase.orientation = {std::cos(.01), 0, std::sin(.01), 0};
        if (change == Primary || change == Single) room.bases[0].worldFromBase.position[0] += .12;
        if (change == Origin) ++room.originEpoch;
      }
      if (i % 25 == 0)
        groups.UpdateRoom(room, raw, t, i == 400 && change == Reset, i != 400 || change != TrimLoss);
      std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), Tracker(kSecond, 1.273)};
      // Learning waits for ready stations. Turn until the sine ends at 400.
      if (i <= 400) TurnTogether(frame, i, 50);
      frame[0].pose.primaryBase = 1;
      frame[1].pose.primaryBase = change == Single ? 1 : 2;
      if (i < 380 && change != Single) frame[1].pose.coverage.push_back({3, 1, 5});
      frame[0].pose.hostTime = frame[1].pose.hostTime = t;
      if (i == 400) frame[0].pose.lightAge = .2;
      groups.Publish(frame, t, {}, false);
      const auto& state = groups.FusedFilter(kPrimary)->State();
      if (i == 399) ASSERT_TRUE(state.learned);
      // Kept or revoked, the estimate remains, so no turn is asked for.
      if (i >= 399) EXPECT_FALSE(groups.Status()[0]["learnTurn"].get<bool>());
      if (i == 400) {
        const bool keep = change == Rigid || change == Unused;
        EXPECT_EQ(state.learned, keep);
        EXPECT_EQ(state.secondary, keep ? 1 : 0);
      }
    }
  }
}

TEST_F(GroupSettings, CoastingSamplePublishesStoppedPredictionAtFiftyMilliseconds) {
  // No date, connection, validity or result change can rescue
  // the stopped callback. The driver must receive a source change.
  for (bool fused : {false, true}) {
    auto row = Row();
    row["mode"] = fused ? "fused" : "shadow";
    groups.Clear();
    groups.Configure({{"trackerGroups", {row}}});
    DeviceUpdate host;
    for (int i = 0; i <= 120; ++i) {
      const double now = 1.7 + .01 * i;
      std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), Tracker(kSecond, 1.273)};
      auto& a = frame[0];
      a.pose.velocity[0] = .6;
      a.pose.hostTime = i ? 1.71 : 1.70;
      frame[1].pose.hostTime = now;
      if (i) {
        a.pose.state = TrackingState::Coasting;
        a.pose.result = TrackingResult::RunningOutOfRange;
        a.pose.lightAge = .2;
      }
      runtime::ApplyConnection(a, false, true, now - a.pose.hostTime);
      const auto physical = a;
      groups.Publish(frame, now);
      if (!fused) {
        EXPECT_FALSE(groups.Changed(kPrimary));
        CheckPrimary(a, physical);
        continue;
      }
      ASSERT_EQ(groups.Changed(kPrimary), i <= 1 || i == 6) << i;
      if (groups.Changed(kPrimary)) host = a;
      ASSERT_TRUE(host.connected && host.pose.valid);
      EXPECT_EQ(host.pose.hostTime, i ? 1.71 : 1.70);
      EXPECT_EQ(host.pose.velocity[0], i < 6 ? .6 : 0);
      EXPECT_NEAR(Position(host.pose).x(), i < 6 ? 1 : 1.030, 1e-9);
    }
  }
}

TEST_F(GroupSettings, RecordedHipCoastUsesEveryQualifiedSpareSample) {
  std::ifstream input(std::filesystem::path(LH_SOURCE_DIR) / "tests/runtime/hip_coast.txt");
  ASSERT_TRUE(input);
  groups.Configure({{"trackerGroups", {Row()}}});
  int index = 392604, carried = 0;
  std::string line;
  while (std::getline(input, line)) {
    if (line.starts_with('#')) continue;
    std::istringstream data(line);
    double now;
    ASSERT_TRUE(data >> now);
    std::vector<DeviceUpdate> frame{Tracker(kPrimary, 0), Tracker(kSecond, 0)};
    for (auto& u : frame) {
      auto& p = u.pose;
      bool coasting;
      ASSERT_TRUE(data >> p.hostTime >> p.lightAge >> coasting);
      if (coasting) {
        p.state = TrackingState::Coasting;
        p.result = TrackingResult::RunningOutOfRange;
      }
      for (auto& v : p.worldFromImu.position) ASSERT_TRUE(data >> v);
      for (auto& v : p.worldFromImu.orientation) ASSERT_TRUE(data >> v);
      for (auto& v : p.velocity) ASSERT_TRUE(data >> v);
      for (auto& v : p.angularVelocity) ASSERT_TRUE(data >> v);
      p.worldFromHead = p.worldFromImu;
    }
    const auto& b = frame[1].pose;
    const auto physical = Position(frame[0].pose);
    groups.Publish(frame, now, {}, true, true);
    if (index >= 393069) {
      const auto& state = groups.FusedFilter(kPrimary)->State();
      ASSERT_TRUE(state.learned && frame[0].pose.valid);
      // At 393071 B's effective light age was 31.3 ms. It must yield
      // for that one poll and reacquire on the next.
      const bool eligible = index != 393071;
      ASSERT_EQ(state.secondary, eligible ? 1 : 0) << index;
      if (eligible) {
        ++carried;
        EXPECT_EQ(frame[0].pose.hostTime, b.hostTime);
      }
      if (index == 393159) {
        EXPECT_GT((Position(frame[0].pose) - physical).norm(), .55);
        // Allow for the short lead-in's independently learned mount.
        EXPECT_LT((Position(frame[0].pose) - V(-.4402, -1.2661, -1.3215)).norm(), .03);
      }
    }
    ++index;
  }
  EXPECT_EQ(index, 393160);
  EXPECT_EQ(carried, 90);
}

TEST_F(GroupSettings, AttachedDeliveryStallKeepsCandidateAndShadowStaysPhysical) {
  constexpr double last = 155051.950932329, resume = 155053.090795;
  for (bool fused : {false, true}) {
    for (bool learned : {false, true}) {
      openvr::TrackerGroups pair([](LogLevel, const std::string&) {});
      auto row = Row();
      row["mode"] = fused ? "fused" : "shadow";
      pair.Configure({{"trackerGroups", {row}}});
      auto poll = [&](double now, double date, bool attached = true, bool valid = true, int turn = 0) {
        std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), Tracker(kSecond, 1.18)};
        TurnTogether(frame, turn, 70);
        frame[0].pose.hostTime = date;
        frame[0].pose.valid = valid;
        frame[0].pose.velocity[0] = .1;
        frame[1].pose.hostTime = now;
        runtime::ApplyConnection(frame[0], false, attached, now - date);
        const auto physical = frame[0];
        Json shadow;
        pair.Publish(frame, now, [&](const Json& r) { if (r.contains("shadow")) shadow = r; }, true, true);
        if (!fused) {
          CheckPrimary(frame[0], physical);
          EXPECT_FALSE(pair.Changed(kPrimary));
        }
        if (attached && valid && now - date >= 1.) {
          EXPECT_FALSE(physical.connected || physical.pose.valid);
          EXPECT_TRUE(physical.deliveryStalled);
          EXPECT_EQ(pair.Status()[0]["secondary"], learned ? 1 : 0);
          EXPECT_EQ(pair.Status()[0]["warning"].get<std::string>().find("Primary offline"), std::string::npos);
          if (fused) {
            EXPECT_TRUE(frame[0].connected && frame[0].pose.valid);
            EXPECT_EQ(frame[0].pose.hostTime, learned ? now : date);
            EXPECT_EQ(frame[0].pose.velocity[0], 0);
          } else {
            EXPECT_EQ(shadow["valid"], true);
            EXPECT_EQ(shadow["pt"], learned ? now : date);
          }
        }
        return frame[0];
      };
      if (learned)
        for (int i = 70; i > 0; --i) poll(last - .01 * i, last - .01 * i, true, true, 70 - i);
      poll(last, last);
      EXPECT_TRUE(poll(155052.949749, last).pose.valid);
      poll(155052.9601895, last);
      EXPECT_TRUE(poll(resume + .022, resume).pose.valid);
      if (!learned) {
        EXPECT_FALSE(poll(resume + 1.1, resume, true, false).pose.valid);
        EXPECT_FALSE(poll(resume + 1.2, resume, false).pose.valid);
        EXPECT_NE(pair.Status()[0]["warning"].get<std::string>().find("Primary offline"), std::string::npos);
      }
    }
  }
}

TEST_F(GroupSettings, CapIsLoggedOnceAndNeverSnapsTheDisplay) {
  int caps = 0;
  openvr::TrackerGroups pair([&](LogLevel level, const std::string& message) {
    if (level == LogLevel::Warn && message.find("primary return timed out") != std::string::npos) ++caps;
  });
  pair.Configure({{"trackerGroups", {Row()}}});
  auto poll = [&](double t, double x, bool valid = true, int turn = 0) {
    std::vector<DeviceUpdate> inputs{Tracker(kPrimary, x), Tracker(kSecond, 1.18)};
    TurnTogether(inputs, turn, 70);
    inputs[0].pose.valid = valid;
    inputs[0].pose.hostTime = inputs[1].pose.hostTime = t;
    pair.Publish(inputs, t);
    return Position(inputs[0].pose).x();
  };
  for (int i = 0; i < 70; ++i) poll(1 + .01 * i, 1, true, i);
  poll(1.7, 1, false);
  for (double t : {1.71, 2.71, 4.701, 4.701, 4.700}) EXPECT_NEAR(poll(t, 1.02), 1, 1e-9);
  EXPECT_EQ(caps, 0);
  EXPECT_NEAR(poll(4.71, 1.02), 1.0135, 1e-9);
  EXPECT_EQ(caps, 1);
  EXPECT_NEAR(poll(4.71, 1.02), 1.0135, 1e-9);
  for (int i = 1; i <= 100; ++i)
    EXPECT_NEAR(poll(4.71 + .01 * i, 1.02), std::min(1.02, 1.0135 + .015 * i), 1e-9);
  EXPECT_EQ(caps, 1);
}

TEST_F(GroupSettings, CapReleasesAtThreeSecondsWhenPrimaryIsNotFresh) {
  // The 3 s ownership cap must hold even when the returned primary is
  // between fresh and stale at the deadline (sweep gaps, 31-50 ms ages).
  int caps = 0;
  openvr::TrackerGroups pair([&](LogLevel level, const std::string& message) {
    if (level == LogLevel::Warn && message.find("primary return timed out") != std::string::npos) ++caps;
  });
  pair.Configure({{"trackerGroups", {Row()}}});
  auto poll = [&](double t, double x, bool valid = true, double age = .005, int turn = 0) {
    std::vector<DeviceUpdate> inputs{Tracker(kPrimary, x), Tracker(kSecond, 1.18)};
    TurnTogether(inputs, turn, 70);
    inputs[0].pose.lightAge = age;
    inputs[0].pose.valid = valid;
    inputs[0].pose.hostTime = inputs[1].pose.hostTime = t;
    pair.Publish(inputs, t);
    return Position(inputs[0].pose).x();
  };
  for (int i = 0; i < 70; ++i) poll(1 + .01 * i, 1, true, .005, i);
  const auto learned = pair;
  for (double age : {0., .031, .040, .050}) {
    SCOPED_TRACE(age);
    const int before = caps;
    pair = learned;
    const double start = 1.71;
    double previous = 1;
    poll(start - .01, 1, false);
    for (int i = 0; i <= 302; ++i) {
      // Zero selects a 40 ms age every fourth poll, including the deadline.
      const double light = !i ? .005 : age ? age : (i % 4 == 0 ? .040 : .005);
      const double x = poll(start + i * .01, 1.02, true, light);
      ASSERT_EQ(pair.Status()[0]["carrier"], i < 300 ? "second" : "primary") << "poll " << i;
      EXPECT_EQ(caps, before + (i >= 300));
      EXPECT_LE(std::abs(x - previous), .015 + 1e-9);
      previous = x;
    }
  }
}

TEST_F(GroupSettings, AbsentEmptyAndGood) {
  groups.Configure(Json::object());
  EXPECT_FALSE(groups.Hidden(info));
  groups.Configure({{"trackerGroups", {Row()}}});
  EXPECT_TRUE(groups.Hidden(info));
  groups.Configure({{"trackerGroups", Json::array()}});
  EXPECT_FALSE(groups.Hidden(info));
  EXPECT_EQ(warnings, 0);
}

TEST_F(GroupSettings, ShadowByDefaultAndOnlyExactModesAccepted) {
  Json legacy = Row();
  legacy.erase("mode");
  Json settings = {{"trackerGroups", {legacy}}};
  groups.Configure(settings);
  ASSERT_EQ(groups.Status()[0]["mode"], "shadow");
  EXPECT_TRUE(groups.Hidden(info));
  EXPECT_FALSE(groups.Fused(kPrimary));
  std::string error;
  for (const auto& invalid : Json::array({nullptr, true, 1, "Shadow", "fuse", "", Json::array()})) {
    Json bad = Row("third", "fourth");
    bad["mode"] = invalid;
    EXPECT_FALSE(groups.CanEnable(bad, {}));
    EXPECT_FALSE(groups.Edit(settings, {{"previous", nullptr}, {"group", bad}}, &error));
    groups.Configure({{"trackerGroups", {bad, legacy}}});
    ASSERT_EQ(groups.Status().size(), 1u);
    EXPECT_EQ(groups.Warnings().size(), 1u);
    EXPECT_TRUE(groups.Hidden(info));
  }
  Json before = legacy;
  before["mode"] = "shadow";
  EXPECT_TRUE(groups.Edit(settings, {{"previous", before}, {"group", Row()}}, &error));
  EXPECT_FALSE(groups.Edit(settings, {{"previous", before}, {"group", nullptr}}, &error));
  groups.Configure(settings);
  EXPECT_TRUE(groups.Fused(kPrimary));
  EXPECT_EQ(groups.Status()[0]["mode"], "fused");
}

TEST_F(GroupSettings, ShadowNeverInvalidatesOrRepublishesPhysicalPrimary) {
  Json row = Row();
  row.erase("mode");
  groups.Configure({{"trackerGroups", {row}}});
  std::vector<DeviceUpdate> raw{Tracker(kPrimary, 1), Tracker(kSecond, 1.18)};
  raw[0].pose.state = TrackingState::Coasting;
  raw[1].batteryPercent = 72;
  for (int i = 0; i < 3; ++i) {
    if (i) raw[0].pose.state = TrackingState::Tracking;
    raw[1].pose.hostTime = 1 + i * .02;
    raw[0].pose.hostTime = 1;
    auto frame = raw;
    groups.Publish(frame, raw[1].pose.hostTime);
    EXPECT_EQ(frame[0].pose.result, TrackingResult::RunningOk);
    EXPECT_EQ(frame[0].pose.hostTime, 1);
    EXPECT_TRUE(frame[0].connected && frame[0].pose.valid);
    EXPECT_FALSE(groups.Changed(kPrimary));
    EXPECT_FALSE(frame[1].connected || frame[1].pose.valid);
    EXPECT_EQ(frame[1].batteryPercent, 72);
    EXPECT_TRUE(groups.Hidden(info));
  }
}

TEST_F(GroupSettings, RejectMalformedRowsIndependently) {
  groups.Configure({{"trackerGroups", "hip"}});
  Json bad = Row();
  bad["serials"] = {kPrimary};
  Json type = Row();
  type["enabled"] = 2;
  groups.Configure({{"trackerGroups", {nullptr, 3, bad, type, Row(kPrimary, kPrimary), Row()}},
                    {"unrelatedSetting", true}});
  EXPECT_EQ(warnings, 6);
  EXPECT_TRUE(groups.Hidden(info));
  EXPECT_EQ(groups.Status().size(), 1u);
}

TEST_F(GroupSettings, DuplicateSerialRejectsBothAndKeepsChest) {
  auto chest = Row("example-upper-front", "example-upper-back");
  chest["name"] = "chest";
  groups.Configure({{"trackerGroups", {Row(), Row(kSecond, "example-spare"), chest}}});
  EXPECT_EQ(warnings, 2);
  ASSERT_EQ(groups.Warnings().size(), 2u);
  EXPECT_NE(groups.Warnings().front().find("duplicate"), std::string::npos);
  EXPECT_FALSE(groups.Hidden(info));
  EXPECT_EQ(groups.Status().size(), 1u);
  info.serial = "example-upper-back";
  EXPECT_TRUE(groups.Hidden(info));
}

TEST_F(GroupSettings, LiveTogglePreservesSourcesAndSettings) {
  std::vector<DeviceUpdate> physical = {Tracker(kPrimary, 1), Tracker(kSecond, 1.18)};
  physical[1].batteryPercent = 72;
  Json settings = {{"mixedLight", true}};
  std::string error;
  ASSERT_TRUE(groups.Edit(settings, {{"previous", nullptr}, {"group", Row()}}, &error));
  auto raw = physical;
  int recorded = 0;
  for (int i = 0; i < 80; ++i) {
    groups.Configure(settings);
    raw = physical;
    raw[0].pose.hostTime = raw[1].pose.hostTime = 2 + i * .01;
    TurnTogether(raw, i, 80);
    groups.Publish(raw, 2 + i * .01, [&](const Json& u) {
      if (u.at("source") == kSecond && u.at("valid").get<bool>() && u.at("connected").get<bool>()) ++recorded;
    });
  }
  EXPECT_GT(recorded, 0);
  EXPECT_TRUE(groups.Status()[0]["learned"].get<bool>());
  EXPECT_FALSE(raw[1].connected || raw[1].pose.valid);
  EXPECT_EQ(raw[1].batteryPercent, 72);
  EXPECT_TRUE(groups.Relearn(kPrimary));
  EXPECT_TRUE(groups.Status()[0]["learned"].get<bool>());
  EXPECT_TRUE(groups.Status()[0]["relearning"].get<bool>());
  raw = physical;
  raw[0].connected = raw[0].pose.valid = false;
  raw[1].pose.hostTime = 3;
  groups.Publish(raw, 3);
  EXPECT_TRUE(raw[0].connected && raw[0].pose.valid);
  EXPECT_NEAR(Position(raw[0].pose).x(), 1, 1e-9);
  EXPECT_EQ(groups.Status()[0]["carrier"], "second");
  EXPECT_NE(groups.Status()[0]["warning"].get<std::string>().find("carries"), std::string::npos);
  EXPECT_GT(warnings, 0);
  Json off = Row();
  off["enabled"] = false;
  ASSERT_TRUE(groups.Edit(settings, {{"previous", Row()}, {"group", off}}, &error));
  groups.Configure(settings);
  raw = physical;
  groups.Publish(raw, 4);
  EXPECT_FALSE(groups.Hidden(info));
  EXPECT_TRUE(raw[1].connected && raw[1].pose.valid);
  EXPECT_TRUE(settings["mixedLight"].get<bool>());
  EXPECT_FALSE(groups.Edit(settings, {{"previous", Row()}, {"group", nullptr}}, &error));
}

TEST_F(GroupSettings, LearnTurnHintShowsOnlyWhileTheFirstLearnWaits) {
  // The overlay hint follows the first-learn turn gate in both modes.
  constexpr auto kOther = "example-hip-other";
  uint64_t resets = 0;
  for (const char* mode : {"shadow", "fused"}) {
    SCOPED_TRACE(mode);
    groups.Clear();
    auto row = Row();
    row["mode"] = mode;
    double t = 1;
    std::string second = kSecond;
    auto status = [&] { return groups.Status().at(0); };
    auto hint = [&] { return status().at("learnTurn").get<bool>(); };
    auto tick = [&](int n, bool turn = false, double x = 1.18) {
      for (int i = 1; i <= n; ++i) {
        t += .01;
        std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), Tracker(second, x)};
        frame[0].pose.hostTime = frame[1].pose.hostTime = t;
        if (turn) TurnTogether(frame, i, n);
        groups.Publish(frame, t);
      }
    };
    groups.Configure({{"trackerGroups", {row}}});
    EXPECT_FALSE(hint());  // the primary has not tracked yet
    tick(1);
    EXPECT_TRUE(hint());
    tick(100);
    EXPECT_FALSE(status()["learned"].get<bool>());
    EXPECT_TRUE(hint());
    tick(70, true);
    ASSERT_TRUE(status()["learned"].get<bool>());
    EXPECT_FALSE(hint());
    // A relearn keeps the estimate and needs no turn.
    ASSERT_TRUE(groups.Relearn(kPrimary));
    EXPECT_FALSE(hint());
    tick(100, false, 1.2);
    EXPECT_FALSE(status()["relearning"].get<bool>());
    EXPECT_NEAR(status()["offset"].get<double>(), .2, 1e-9);
    EXPECT_FALSE(hint());
    // A geometry change revokes the offset but keeps the estimate.
    groups.UpdateRoom({}, Eigen::Isometry3d::Identity(), t, ++resets);
    tick(1, false, 1.2);
    EXPECT_TRUE(status()["stationsReady"].get<bool>());
    EXPECT_FALSE(status()["learned"].get<bool>());
    EXPECT_FALSE(hint());
    tick(100, false, 1.2);
    EXPECT_TRUE(status()["learned"].get<bool>());
    EXPECT_FALSE(hint());
    // An enable toggle starts a new pair, which needs a turn again.
    auto off = row;
    off["enabled"] = false;
    groups.Configure({{"trackerGroups", {off}}});
    tick(1);
    EXPECT_FALSE(hint());
    groups.Configure({{"trackerGroups", {row}}});
    tick(1);
    EXPECT_FALSE(status()["learned"].get<bool>());
    EXPECT_TRUE(hint());
    tick(70, true);
    ASSERT_TRUE(status()["learned"].get<bool>());
    EXPECT_FALSE(hint());
    // So does a serial edit.
    auto edited = Row(kPrimary, kOther);
    edited["mode"] = mode;
    second = kOther;
    groups.Configure({{"trackerGroups", {edited}}});
    tick(1);
    EXPECT_FALSE(status()["learned"].get<bool>());
    EXPECT_TRUE(hint());
    tick(70, true);
    ASSERT_TRUE(status()["learned"].get<bool>());
    EXPECT_FALSE(hint());
    // A mode switch keeps the learned pair.
    edited["mode"] = std::string(mode) == "fused" ? "shadow" : "fused";
    groups.Configure({{"trackerGroups", {edited}}});
    tick(1);
    EXPECT_TRUE(status()["learned"].get<bool>());
    EXPECT_FALSE(hint());
  }
}

TEST_F(GroupSettings, ReturnPublishesBetweenPhysicalReports) {
  groups.Configure({{"trackerGroups", {Row()}}});
  std::vector<DeviceUpdate> physical = {Tracker(kPrimary, 1), Tracker(kSecond, 1.18)};
  auto poll = [&](double host) {
    auto frame = physical;
    groups.Publish(frame, host);
    return frame.front().pose;
  };
  for (int i = 0; i < 70; ++i) {
    for (auto& u : physical) u.pose.hostTime = 1 + .01 * i;
    poll(1 + .01 * i);
  }
  for (auto& u : physical) u.pose.valid = false;
  ASSERT_FALSE(poll(1.7).valid);
  for (auto& u : physical) {
    u.pose.valid = true;
    u.pose.hostTime = 1.71;
    u.pose.worldFromImu.position[0] += .30;
  }
  ASSERT_NEAR(Position(poll(1.71)).x(), 1, 1e-8);
  ASSERT_NEAR(Position(poll(1.72)).x(), 1.015, 1e-8);
  EXPECT_TRUE(groups.Changed(kPrimary));
  poll(1.72);
  EXPECT_FALSE(groups.Changed(kPrimary));
}

TEST_F(GroupSettings, PeerClockCannotRepublishFreshPrimaryOrChest) {
  auto chest = Row("example-upper-front", "example-upper-back");
  chest["name"] = "chest";
  groups.Configure({{"trackerGroups", {Row(), chest}}});
  std::vector<DeviceUpdate> physical = {Tracker(kPrimary, 1), Tracker(kSecond, 1.18),
                                        Tracker("example-upper-front", 2), Tracker("example-upper-back", 2.12)};
  auto tick = [&](double now, int turn = 0) {
    auto frame = physical;
    TurnTogether(frame, turn, 80);
    groups.Publish(frame, now);
    EXPECT_FALSE(frame[1].connected);
    EXPECT_FALSE(frame[3].connected);
  };
  for (int i = 0; i < 80; ++i) {
    for (auto& u : physical) u.pose.hostTime = 1 + i * .01;
    tick(1 + i * .01, i);
  }
  tick(1.79);
  EXPECT_FALSE(groups.Changed(kPrimary));
  physical[1].pose.hostTime += .01;
  tick(1.80);
  EXPECT_FALSE(groups.Changed(kPrimary));  // B alone cannot republish fresh A.
  physical[0].pose.hostTime += .005;
  tick(1.805);
  EXPECT_TRUE(groups.Changed(kPrimary));  // primary is still the older sample
  EXPECT_FALSE(groups.Changed("example-upper-front"));
  groups.Relearn(kPrimary);
  auto status = groups.Status();
  ASSERT_EQ(status.size(), 2u);
  EXPECT_TRUE(status[0]["learned"].get<bool>());
  EXPECT_TRUE(status[0]["relearning"].get<bool>());
  EXPECT_FALSE(status[1]["relearning"].get<bool>());
  EXPECT_NEAR(status[1]["offset"].get<double>(), .12, 1e-8);
}

// The driver takes settings.json from the cache: its last good contents stay while the file can't be read.
TEST_F(GroupSettings, CachedSettingsKeepLearnedPairAcrossPartialWriteAndReadFailure) {
  std::mutex m;
  std::string text;
  int reads = 0;
  openvr::SettingsCache cache([&](const std::string&) -> std::optional<Json> {
    std::lock_guard lock(m);
    ++reads;
    Json j = Json::parse(text, nullptr, false);
    if (!j.is_object()) return std::nullopt;
    return j;
  }, std::chrono::milliseconds(1));
  const auto file = [&](std::string contents) {
    int until;
    {
      std::lock_guard lock(m);
      text = std::move(contents);
      until = reads + 2;   // the second read starts once the first one's contents are in
    }
    cache.Get("settings.json");
    for (bool seen = false; !seen; std::this_thread::sleep_for(std::chrono::milliseconds(1))) {
      std::lock_guard lock(m);
      seen = reads >= until;
    }
    groups.Configure(cache.Get("settings.json"));
  };
  file(Json({{"trackerGroups", {Row()}}}).dump());
  for (int i = 0; i < 70; ++i) {
    auto frame = std::vector<DeviceUpdate>{Tracker(kPrimary, 1), Tracker(kSecond, 1.18)};
    frame[0].pose.hostTime = frame[1].pose.hostTime = 1 + .01 * i;
    TurnTogether(frame, i, 70);
    groups.Publish(frame, 1 + .01 * i);
  }
  ASSERT_TRUE(groups.Hidden(info));
  for (const char* broken : {"", "{", "{\"trackerGroups\":[", "null", "[]", "{}junk"}) {
    file(broken);
    EXPECT_TRUE(groups.Hidden(info));
    EXPECT_TRUE(groups.Status()[0]["learned"].get<bool>());
  }
  EXPECT_EQ(warnings, 0);
  file("{\"trackerGroups\":null}");
  EXPECT_TRUE(groups.Hidden(info));
  EXPECT_TRUE(groups.Status()[0]["learned"].get<bool>());
  EXPECT_EQ(warnings, 1);
  EXPECT_FALSE(groups.Warnings().empty());
  file("{}");
  EXPECT_FALSE(groups.Hidden(info));
  EXPECT_TRUE(groups.Warnings().empty());
}

TEST_F(GroupSettings, MissingAndDisabledMembersWarnWithoutRegisteringSecond) {
  groups.Configure({{"trackerGroups", {Row()}}});
  std::vector<DeviceUpdate> frame{Tracker(kSecond, 1.18)};
  groups.Publish(frame, 1.);
  EXPECT_FALSE(frame.back().connected);
  EXPECT_TRUE(groups.Hidden(info));
  auto message = [&] { return groups.Status()[0]["warning"].get<std::string>(); };
  EXPECT_NE(message().find("Primary missing"), std::string::npos);
  groups.Publish(frame, 1.01);
  frame = {Tracker(kPrimary, 1), Tracker(kSecond, 1.18)};
  frame[0].enabled = false;
  groups.Publish(frame, 2.);
  EXPECT_NE(message().find("Primary disabled"), std::string::npos);
  EXPECT_EQ(groups.Status()[0]["carrier"], "lost");
  frame = {Tracker(kPrimary, 1)};
  groups.Publish(frame, 3.);
  EXPECT_NE(message().find("Second missing"), std::string::npos);
  EXPECT_TRUE(frame[0].pose.valid);
  frame.push_back(Tracker(kSecond, 1.18));
  frame.back().enabled = false;
  groups.Publish(frame, 4.);
  EXPECT_NE(message().find("Second disabled"), std::string::npos);
  const int count = warnings;
  groups.Publish(frame, 4.01);
  EXPECT_EQ(warnings, count);
  EXPECT_GE(count, 4);
}

TEST_F(GroupSettings, ActivationRequiresAnEligiblePrimary) {
  DeviceState d;
  d.info.serial = kPrimary;
  EXPECT_FALSE(groups.CanEnable(Row(), {}));
  EXPECT_FALSE(groups.CanEnable(Row(), {d}));
  d.info.connected = true;
  d.info.enabled = false;
  EXPECT_FALSE(groups.CanEnable(Row(), {d}));
  d.info.enabled = true;
  d.info.role = DeviceRole::Controller;
  EXPECT_FALSE(groups.CanEnable(Row(), {d}));
  d.info.role = DeviceRole::Tracker;
  d.info.deviceClass = "NULL";
  EXPECT_FALSE(groups.CanEnable(Row(), {d}));
  d.info.deviceClass = "generic_tracker";
  EXPECT_FALSE(groups.CanEnable(Row(), {d}));
  d.pose.valid = true;
  d.pose.state = TrackingState::Tracking;
  EXPECT_FALSE(groups.CanEnable(Row(), {d}));  // still no accepted light
  d.pose.lightAge = .005;
  EXPECT_TRUE(groups.CanEnable(Row(), {d}));
  auto off = Row();
  off["enabled"] = false;
  EXPECT_TRUE(groups.CanEnable(off, {}));
}

#ifdef LH_TEST_USB
TEST_F(GroupSettings, NeverAttachedPrimaryReservesSecondUntilFirstTrackingPose) {
  // Use a real Tracker 3.0 config and a controller-only capture. Session
  // reports the preinitialized tracker as connected even before attachment.
  namespace fs = std::filesystem;
  const auto data = fs::path(LH_SOURCE_DIR) / "tests/data/captures";
  const auto dir = fs::temp_directory_path() /
                   ("group-preinit-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directory(dir));
  std::ifstream model(data / "lh2-five-devices/device-configs/device-0.json");
  ASSERT_TRUE(model);
  auto config = Json::parse(model);
  config["device_serial_number"] = kPrimary;
  ASSERT_TRUE(std::ofstream(dir / "primary.json") << config);
  SessionOptions options;
  options.replayPath = (data / "controller_static_10s.lhraw").string();
  options.steamDatabasePath = "-";
  options.preinitDirectory = dir.string();
  options.replayRealtime = false;
  auto session = Session::Create(options);
  std::string error;
  ASSERT_TRUE(session->Start(&error)) << error;
  const auto snapshot = session->Snapshot();
  const auto raw = session->Updates();
  session->Stop();
  auto primary = std::find_if(snapshot.devices.begin(), snapshot.devices.end(),
                              [](const DeviceState& d) { return d.info.serial == kPrimary; });
  ASSERT_NE(primary, snapshot.devices.end());
  ASSERT_TRUE(primary->info.enabled && primary->info.connected);
  ASSERT_EQ(primary->info.role, DeviceRole::Tracker);
  ASSERT_FALSE(primary->pose.valid);
  ASSERT_EQ(primary->pose.result, TrackingResult::Uninitialized);
  EXPECT_FALSE(groups.CanEnable(Row(), snapshot.devices));

  std::vector<std::string> logs;
  openvr::TrackerGroups pair([&](LogLevel l, const std::string& msg) {
    if (l == LogLevel::Warn) logs.push_back(msg);
  });
  pair.Configure({{"trackerGroups", {Row()}}});
  pair.SetNames({{"trackerNames", {{kPrimary, "Front"}}}});
  ASSERT_TRUE(pair.Hidden(info));  // before the first host registration pass
  auto update = std::find_if(raw.begin(), raw.end(), [](const DeviceUpdate& u) { return u.serial == kPrimary; });
  ASSERT_NE(update, raw.end());
  auto second = Tracker(kSecond, 1.18);
  for (int i = 0; i < 80; ++i) {
    second.pose.hostTime = 1 + .01 * i;
    std::vector<DeviceUpdate> frame{*update, second};
    pair.Publish(frame, second.pose.hostTime);
    EXPECT_FALSE(frame[0].pose.valid || frame[1].connected || frame[1].pose.valid);
    EXPECT_TRUE(pair.Hidden(info));
  }
  ASSERT_EQ(logs.size(), 1u);
  EXPECT_EQ(logs.front(), "hip: " + pair.Status()[0]["warning"].get<std::string>());
  EXPECT_EQ(logs.front().find("hip: waiting for Front to track"), 0u);
  EXPECT_TRUE(pair.Status()[0]["waiting"].get<bool>());
  EXPECT_FALSE(pair.Relearn(kPrimary));
  EXPECT_FALSE(pair.Status()[0]["learned"].get<bool>());
  for (int i = 0; i < 70; ++i) {
    std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), second};
    frame[0].pose.hostTime = frame[1].pose.hostTime = 2 + .01 * i;
    TurnTogether(frame, i, 70);
    pair.Publish(frame, 2 + .01 * i);
    EXPECT_TRUE(frame[0].pose.valid);
    EXPECT_FALSE(frame[1].connected);
  }
  EXPECT_FALSE(pair.Status()[0]["waiting"].get<bool>());
  EXPECT_TRUE(pair.Status()[0]["learned"].get<bool>());
  EXPECT_EQ(pair.Status()[0]["warning"], "");
}
#endif

TEST_F(GroupSettings, IncompleteRoomRequiresOnlyTheStationsUsedByThisPair) {
  groups.Configure({{"trackerGroups", {Row()}}});
  SessionSnapshot room;
  for (uint32_t id : {1, 2, 3}) {
    auto& base = room.bases.emplace_back();
    base.id = id;
    base.serial = "station-" + std::to_string(id);
    base.seen = base.known = true;
    base.learned = id != 3;
    base.worldFromBase.position[0] = id;
  }
  const auto raw = Eigen::Isometry3d::Identity();
  openvr::RoomSettle global;
  int step = 0;
  unsigned resets = 0;
  auto run = [&](int snapshots, bool useThird) {
    for (int n = 0; n < snapshots; ++n) {
      const double now = 1 + .25 * step++;
      std::vector<openvr::RoomSettle::Base> stations;
      for (const auto& b : room.bases) stations.push_back(openvr::RoomSettle::Station(b, raw));
      const bool settled = global.Update(stations, now) && room.levelSettled;
      ASSERT_FALSE(settled);
      groups.UpdateRoom(room, raw, now, resets);
      for (int i = 0; i < 25; ++i) {
        std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), Tracker(kSecond, 1.18)};
        frame[0].pose.primaryBase = 1;
        frame[1].pose.primaryBase = 2;
        if (useThird) frame[1].pose.coverage.push_back({3, 1, 5});
        frame[0].pose.hostTime = frame[1].pose.hostTime = now + .01 * i;
        TurnTogether(frame, 25 * step + i, 50);
        groups.Publish(frame, now + .01 * i, {}, settled);
        ASSERT_TRUE(frame[0].pose.valid);
      }
    }
  };
  room.levelSettled = false;
  run(16, false);
  EXPECT_FALSE(groups.Status()[0]["stationsReady"].get<bool>());
  room.levelSettled = true;
  run(4, true);
  EXPECT_FALSE(groups.Status()[0]["learned"].get<bool>());
  room.bases[1].worldFromBase.position[0] += .01;
  run(12, false);
  EXPECT_FALSE(groups.Status()[0]["stationsReady"].get<bool>());
  run(3, false);
  EXPECT_TRUE(groups.Status()[0]["learned"].get<bool>());
  ++resets;
  groups.Relearn(kPrimary);
  run(4, false);
  EXPECT_FALSE(groups.Status()[0]["stationsReady"].get<bool>());
  EXPECT_TRUE(groups.Status()[0]["relearning"].get<bool>());
}

TEST_F(GroupSettings, FinishedHostTrimAllowsStablePairWithoutOriginSamples) {
  groups.Configure({{"trackerGroups", {Row()}}});
  SessionSnapshot room;
  auto& base = room.bases.emplace_back();
  base.id = 1;
  base.serial = "station";
  base.known = base.seen = base.learned = true;
  for (int n = 0; n < 36; ++n) {
    const double now = 1 + .25 * n;
    if (n == 16) base.worldFromBase.position[0] += .01;
    groups.UpdateRoom(room, Eigen::Isometry3d::Identity(), now, 0, n >= 16);
    for (int i = 0; i < 25; ++i) {
      std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), Tracker(kSecond, 1.18)};
      for (auto& u : frame) {
        u.pose.primaryBase = 1;
        u.pose.hostTime = now + .01 * i;
      }
      TurnTogether(frame, 25 * n + i, 50);
      groups.Publish(frame, frame[0].pose.hostTime, {}, false);
    }
    EXPECT_EQ(groups.Status()[0]["stationsReady"], n >= 28);
    EXPECT_EQ(groups.Status()[0]["learned"], n >= 30);
  }
}

TEST_F(GroupSettings, UnsettledRoomPausesLearningButKeepsTracking) {
  groups.Configure({{"trackerGroups", {Row()}}});
  double t = 1;
  auto tick = [&](bool settled, double x, int turn = 0) {
    std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), Tracker(kSecond, x)};
    TurnTogether(frame, turn, 60);
    t += .01;
    frame[0].pose.hostTime = frame[1].pose.hostTime = t;
    groups.Publish(frame, t, {}, settled);
    ASSERT_TRUE(frame[0].pose.valid);
  };
  for (int i = 0; i < 100; ++i) tick(false, 1.25);
  EXPECT_FALSE(groups.Status()[0]["learned"].get<bool>());
  for (int i = 0; i < 60; ++i) tick(true, 1.18, i);
  EXPECT_TRUE(groups.Status()[0]["learned"].get<bool>());
  groups.Relearn(kPrimary);
  for (int i = 0; i < 250; ++i) tick(false, 1.25);
  EXPECT_NEAR(groups.Status()[0]["offset"].get<double>(), .18, 1e-9);
}

TEST_F(GroupSettings, CleanupClearsConfigAndCalibration) {
  const Json settings = {{"trackerGroups", {Row()}}};
  groups.Configure(settings);
  for (int i = 0; i < 70; ++i) {
    std::vector<DeviceUpdate> frame{Tracker(kPrimary, 1), Tracker(kSecond, 1.18)};
    frame[0].pose.hostTime = frame[1].pose.hostTime = 1 + .01 * i;
    TurnTogether(frame, i, 70);
    groups.Publish(frame, 1 + .01 * i);
  }
  EXPECT_TRUE(groups.Status()[0]["learned"].get<bool>());
  groups.Clear();
  EXPECT_FALSE(groups.Hidden(info));
  EXPECT_TRUE(groups.Status().empty());
  groups.Configure(settings);
  EXPECT_TRUE(groups.Hidden(info));
  EXPECT_FALSE(groups.Status()[0]["learned"].get<bool>());
}

TEST_F(GroupSettings, NeverHideAController) {
  groups.Configure({{"trackerGroups", {Row()}}});
  DeviceState controller;
  controller.info.serial = kPrimary;
  controller.info.role = DeviceRole::Controller;
  groups.CheckRoles({controller});
  EXPECT_FALSE(groups.Hidden(info));
  EXPECT_TRUE(groups.Status()[0]["wrongRole"].get<bool>());
  EXPECT_FALSE(groups.Status()[0]["warning"].get<std::string>().empty());
  EXPECT_EQ(warnings, 1);
}

class HipAndChest : public GroupSettings {
 protected:
  static constexpr auto kFront = "example-chest-front";
  static constexpr auto kBack = "example-chest-back";
  Json hip = Row(), chest = Row(kFront, kBack);
  std::vector<DeviceUpdate> sources{Tracker(kPrimary, 1), Tracker(kSecond, 1.18),
                                    Tracker(kFront, 2), Tracker(kBack, 2.225)};
  std::vector<DeviceUpdate> frame;
  double now = 1;

  void SetUp() override {
    chest["name"] = "chest";
    groups.Configure({{"trackerGroups", {hip, chest}}});
  }
  bool Hidden(const std::string& serial) {
    info.serial = serial;
    return groups.Hidden(info);
  }
  // A first learn turns each pair together and ends where it began.
  void Tick(int n = 1, bool turn = false) {
    for (int i = 1; i <= n; ++i) {
      now += .01;
      frame = sources;
      for (auto& u : frame) u.pose.hostTime = now;
      if (turn) TurnTogether(frame, i, n);
      groups.Publish(frame, now);
    }
  }
};

TEST_F(HipAndChest, SwitchWithOfflinePrimaryKeepsDeviceSetAndCalibration) {
  hip["mode"] = "shadow";
  Json settings = {{"trackerGroups", {hip, chest}}};
  groups.Configure(settings);
  Tick(70, true);
  sources[0].connected = sources[0].pose.valid = false;
  for (auto mode : {"shadow", "fused", "shadow"}) {
    auto next = hip;
    next["mode"] = mode;
    if (next != hip) {
      std::string error;
      ASSERT_TRUE(groups.CanEnable(next, {}, hip));
      ASSERT_TRUE(groups.Edit(settings, {{"previous", hip}, {"group", next}}, &error));
      groups.Configure(settings);
      hip = next;
    }
    EXPECT_TRUE(Hidden(kSecond) && Hidden(kBack));
    EXPECT_FALSE(Hidden(kPrimary) || Hidden(kFront));
    now += .02;
    frame = sources;
    for (auto& u : frame) u.pose.hostTime = now;
    std::vector<Json> rows;
    groups.Publish(frame, now, [&](const Json& row) { rows.push_back(row); });
    bool fused = next["mode"] == "fused";
    EXPECT_EQ(groups.Fused(kPrimary), fused);
    EXPECT_EQ(groups.Changed(kPrimary), fused);
    EXPECT_EQ(frame[0].connected, fused);
    EXPECT_EQ(frame[0].pose.valid, fused);
    EXPECT_FALSE(frame[1].connected || frame[3].connected);
    EXPECT_TRUE(groups.Status()[0]["learned"].get<bool>());
    ASSERT_EQ(rows.size(), fused ? 4u : 5u);
    EXPECT_EQ(rows[1]["source"], kSecond);
    EXPECT_TRUE(rows[1]["valid"].get<bool>());
    if (!fused) {
      const auto& shadow = rows[2];
      EXPECT_EQ(shadow.at("shadow"), kPrimary);
      EXPECT_EQ(shadow.at("second"), kSecond);
      EXPECT_EQ(shadow.at("t"), now);
      EXPECT_EQ(shadow.at("pt"), now);
      EXPECT_EQ(shadow.at("carrier"), "second");
      EXPECT_TRUE(shadow.at("valid").get<bool>());
      EXPECT_FALSE(shadow.contains("pose"));
    }
  }
}

TEST_F(HipAndChest, ShadowFailureIsLatchedPerPairAndSourcesContinue) {
  hip["mode"] = chest["mode"] = "shadow";
  for (bool injectException : {false, true}) {
    groups.Clear();
    groups.Configure({{"trackerGroups", {hip, chest}}});
    Tick(70, true);
    const auto before = warnings;
    int physical = 0, other = 0, attempts = 0;
    for (int i = 0; i < 4; ++i) {
      now += .02;
      frame = sources;
      for (auto& u : frame) u.pose.hostTime = now;
      if (i == 0 && !injectException)
        frame[1].pose.worldFromImu.position[0] = std::numeric_limits<double>::quiet_NaN();
      groups.Publish(frame, now, [&](const Json& r) {
        if (r.contains("source")) ++physical;
        if (r.value("shadow", "") == kFront) ++other;
        if (r.value("shadow", "") == kPrimary) {
          ++attempts;
          if (injectException) throw std::runtime_error("shadow callback");
        }
      });
      EXPECT_EQ(frame[0].pose.worldFromImu.position[0], 1);
      EXPECT_TRUE(frame[0].pose.valid && frame[0].connected);
      EXPECT_TRUE(Hidden(kSecond) && Hidden(kBack));
      EXPECT_FALSE(frame[1].connected || frame[3].connected);
      EXPECT_TRUE(groups.Status()[0]["shadowFailed"].get<bool>());
      EXPECT_TRUE(groups.Status()[1]["learned"].get<bool>());
    }
    EXPECT_EQ(physical, 16);
    EXPECT_EQ(other, 4);
    EXPECT_EQ(attempts, injectException ? 1 : 0);
    EXPECT_EQ(warnings - before, 1);
  }
}

TEST_F(HipAndChest, PublishedReturnLimitsCorrectionEvenWhenReportsArriveInBursts) {
  Tick(70, true);
  sources[2].pose.valid = sources[3].pose.valid = false;
  Tick(112);
  sources[2].pose.valid = sources[3].pose.valid = true;
  sources[2].pose.imuFromHead.position[0] = .04;
  double sample = now;
  const double start = now + .01;
  Q before = Q::Identity();
  int i = 0;
  // Turn 24 degrees while lost, then continue at 1 rad/s. Check the
  // display at each host poll, including a duplicate and a late batch.
  for (double dt : {.010, .008, .000, .028, .004, .010, .010, .010, .010, .010}) {
    now += .010;
    sample += dt;
    const double yaw = .419 + sample - start;
    const Q target(Eigen::AngleAxisd(yaw, V::UnitY()));
    frame = sources;
    for (auto& u : frame) u.pose.hostTime = sample;
    for (int j : {2, 3}) {
      frame[j].pose.angularVelocity[1] = 1;
      frame[j].pose.worldFromImu.orientation = {target.w(), 0, target.y(), 0};
    }
    // The single-tracker pipeline already supplies the head pose.
    frame[2].pose.worldFromHead.position = {2 + .04 * std::cos(yaw), 0, -.04 * std::sin(yaw)};
    frame[3].pose.worldFromImu.position = {2 + .225 * std::cos(yaw), 0, -.225 * std::sin(yaw)};
    groups.Publish(frame, now);
    ASSERT_TRUE(frame[2].pose.valid);
    const auto& p = frame[2].pose;
    const Q actual = Rotation(p);
    const Q expected = Eigen::AngleAxisd(i ? .010 : 0., V::UnitY()) * before;
    const Q shown = Display(p, now).turn;
    EXPECT_LE(expected.angularDistance(shown), i ? .05236 : 1e-8);
    if (i >= 8) EXPECT_LT(actual.angularDistance(target), .08726);
    EXPECT_NEAR(p.worldFromHead.position[0], Position(p).x() + (actual * V(.04, 0, 0)).x(), 1e-9);
    EXPECT_NEAR(Position(frame[0].pose).x(), 1, 1e-9);
    before = shown;
    ++i;
  }
}

TEST_F(HipAndChest, OnlyLongHiddenLossWithTwoFreshAgreeingReturnsCanReanchor) {
  Tick(70, true);
  const auto learned = groups;
  for (int mode = 0; mode < 5; ++mode) {
    groups = learned;
    sources[2].pose.valid = sources[3].pose.valid = false;
    Tick(mode == 1 ? 10 : 70);
    frame = sources;
    for (auto& u : frame) {
      u.pose.hostTime = now + .01;
      u.pose.valid = true;
    }
    frame[2].pose.worldFromImu.position[0] += .78;
    frame[3].pose.worldFromImu.position[0] += mode == 2 ? .67 : .78;
    if (mode == 3) frame[3].pose.lightAge = .1;
    groups.Publish(frame, now + .01, {}, true, mode != 4);
    ASSERT_TRUE(frame[2].pose.valid);
    EXPECT_NEAR(Position(frame[2].pose).x(), mode == 0 ? 2.78 : 2, 1e-8);
    EXPECT_NEAR(Position(frame[0].pose).x(), 1, 1e-8);
  }
}

TEST_F(HipAndChest, LearnSeparatelyAndRecordAllPhysicalSources) {
  EXPECT_FALSE(Hidden(kPrimary));
  EXPECT_FALSE(Hidden(kFront));
  EXPECT_TRUE(Hidden(kSecond));
  EXPECT_TRUE(Hidden(kBack));
  sources[3].pose.valid = false;
  Tick(70, true);
  ASSERT_TRUE(groups.Status()[0]["learned"].get<bool>());
  EXPECT_FALSE(groups.Status()[1]["learned"].get<bool>());
  sources[3].pose.valid = true;
  sources[3].batteryPercent = 61;
  Tick(70, true);
  now += .02;
  frame = sources;
  for (auto& u : frame) u.pose.hostTime = now;
  std::vector<std::string> recorded;
  groups.Publish(frame, now, [&](const Json& u) {
    EXPECT_TRUE(u.at("valid").get<bool>() && u.at("connected").get<bool>());
    recorded.push_back(u.at("source"));
  });
  EXPECT_EQ(recorded, (std::vector<std::string>{kPrimary, kSecond, kFront, kBack}));
  EXPECT_EQ(frame[3].batteryPercent, 61);
  EXPECT_FALSE(frame[1].connected || frame[1].pose.valid);
  EXPECT_FALSE(frame[3].connected || frame[3].pose.valid);
  auto rows = groups.Status();
  ASSERT_EQ(rows.size(), 2u);
  EXPECT_EQ(rows[0]["name"], "hip");
  EXPECT_EQ(rows[1]["name"], "chest");
  EXPECT_NEAR(rows[0]["offset"].get<double>(), .18, 1e-9);
  EXPECT_NEAR(rows[1]["offset"].get<double>(), .225, 1e-9);
  EXPECT_EQ(rows[0]["carrier"], "primary");
  EXPECT_EQ(rows[1]["carrier"], "primary");

  sources[0].connected = sources[2].connected = false;
  Tick();
  EXPECT_TRUE(frame[0].connected && frame[0].pose.valid && frame[2].connected && frame[2].pose.valid);
  EXPECT_EQ(frame[0].serial, kPrimary);
  EXPECT_EQ(frame[2].serial, kFront);
  EXPECT_NEAR(Position(frame[0].pose).x(), 1, 1e-9);
  EXPECT_NEAR(Position(frame[2].pose).x(), 2, 1e-9);
  EXPECT_EQ(groups.Status()[0]["carrier"], "second");
  EXPECT_EQ(groups.Status()[1]["carrier"], "second");
}

TEST_F(HipAndChest, ChestConflictLossAndInvalidSettingsLeaveHipRunning) {
  Tick(70, true);
  sources[3].pose.worldFromImu.position[0] += .05;
  Tick();
  EXPECT_TRUE(groups.Status()[1]["conflict"].get<bool>());
  EXPECT_FALSE(groups.Status()[0]["conflict"].get<bool>());
  sources[2].enabled = false;
  Tick();
  const auto lost = groups.Status()[1];
  EXPECT_EQ(lost["carrier"], "lost");
  EXPECT_EQ(lost["distance"], -1);
  EXPECT_FALSE(lost["conflict"].get<bool>());
  EXPECT_NE(lost["warning"].get<std::string>().find("disabled"), std::string::npos);
  EXPECT_TRUE(groups.Status()[1]["learned"].get<bool>());
  EXPECT_EQ(groups.Status()[0]["warning"], "");
  EXPECT_EQ(groups.Status()[0]["carrier"], "primary");

  DeviceState controller;
  controller.info.serial = kBack;
  controller.info.role = DeviceRole::Controller;
  groups.CheckRoles({controller});
  EXPECT_FALSE(Hidden(kBack));
  EXPECT_TRUE(groups.Status()[1]["wrongRole"].get<bool>());
  chest["serials"] = {kFront};
  groups.Configure({{"trackerGroups", {chest, hip}}});
  ASSERT_EQ(groups.Warnings().size(), 1u);
  ASSERT_EQ(groups.Status().size(), 1u);
  sources[0].connected = false;
  Tick();
  EXPECT_TRUE(Hidden(kSecond));
  EXPECT_TRUE(frame[0].connected && frame[0].pose.valid);
  EXPECT_EQ(groups.Status()[0]["carrier"], "second");
  EXPECT_TRUE(frame[3].connected && frame[3].pose.valid);
}

TEST_F(HipAndChest, SharedSerialOnReloadExposesBothPairsAndNamesTheConflict) {
  Tick(70, true);
  chest["serials"][0] = kSecond;
  for (bool enabled : {true, false}) {
    chest["enabled"] = enabled;
    groups.Configure({{"trackerGroups", {hip, chest}}});
    EXPECT_TRUE(groups.Status().empty());
    const auto messages = groups.Warnings();
    ASSERT_EQ(messages.size(), 2u);
    EXPECT_NE(messages[0].find("hip"), std::string::npos);
    EXPECT_NE(messages[1].find("chest"), std::string::npos);
    for (const auto& m : messages) EXPECT_NE(m.find(kSecond), std::string::npos);
    Tick();
    for (const auto& u : frame) {
      EXPECT_FALSE(Hidden(u.serial));
      EXPECT_TRUE(u.connected && u.pose.valid);
    }
  }
}

TEST_F(HipAndChest, EditToggleAndRemoveHipWhileChestSuppliesTheFrontPose) {
  Json settings = {{"trackerGroups", {chest}}, {"mixedLight", true}};
  groups.Configure(settings);
  Tick(70, true);
  sources[2].connected = false;
  std::string error;
  auto edit = [&](const Json& before, const Json& after) {
    ASSERT_TRUE(groups.Edit(settings, {{"previous", before}, {"group", after}}, &error)) << error;
    groups.Configure(settings);
    Tick();
    EXPECT_TRUE(frame[2].connected && frame[2].pose.valid);
    EXPECT_TRUE(Hidden(kBack));
    EXPECT_FALSE(frame[3].connected);
    EXPECT_EQ(groups.Status()[0]["carrier"], "second");
    EXPECT_FALSE(groups.Status()[0]["relearning"].get<bool>());
    EXPECT_NEAR(Position(frame[2].pose).x(), 2, 1e-9);
  };
  edit(nullptr, hip);
  Tick(70, true);
  EXPECT_TRUE(groups.Relearn(kPrimary));
  Json off = hip;
  off["enabled"] = false;
  edit(hip, off);
  EXPECT_FALSE(Hidden(kSecond));
  EXPECT_TRUE(frame[1].connected && frame[1].pose.valid);
  edit(off, hip);
  EXPECT_TRUE(Hidden(kSecond));
  EXPECT_FALSE(frame[1].connected);
  EXPECT_FALSE(groups.Status()[1]["learned"].get<bool>());
  edit(hip, off);
  edit(off, nullptr);
  EXPECT_EQ(settings["trackerGroups"], Json::array({chest}));
  EXPECT_TRUE(settings["mixedLight"].get<bool>());
}

TEST_F(HipAndChest, ChestTwistNeedsExplicitRelearnWithoutInterruptingHip) {
  auto twist = [&](double radians) {
    sources[3].pose.worldFromImu.orientation = {std::cos(radians / 2), std::sin(radians / 2), 0, 0};
  };
  for (int i = 0; i < 4; ++i) {
    twist(i % 2 ? .055 : 0);  // alternating 3.15 degrees breaks the stable window
    Tick(30, true);
  }
  EXPECT_FALSE(groups.Status()[1]["learned"].get<bool>());
  EXPECT_TRUE(groups.Status()[0]["learned"].get<bool>());
  twist(0);
  Tick(60, true);
  ASSERT_TRUE(groups.Status()[1]["learned"].get<bool>());
  sources[0].pose.valid = false;
  twist(.11);  // persistent 6.3 degrees, no change in spacing
  Tick(220);
  EXPECT_TRUE(groups.Status()[1]["conflict"].get<bool>());
  ASSERT_TRUE(groups.Relearn(kFront));
  Tick(190);
  EXPECT_TRUE(groups.Status()[1]["relearning"].get<bool>());
  EXPECT_FALSE(groups.Status()[0]["relearning"].get<bool>());
  Tick(20);
  EXPECT_FALSE(groups.Status()[1]["relearning"].get<bool>());
  EXPECT_FALSE(groups.Status()[1]["conflict"].get<bool>());
  EXPECT_TRUE(frame[0].pose.valid);
  EXPECT_EQ(groups.Status()[0]["carrier"], "second");
}

TEST_F(HipAndChest, FrontBackAndSideMountsFollowBendsAndArches) {
  for (bool side : {false, true}) {
    groups.Clear();
    groups.Configure({{"trackerGroups", {hip, chest}}});
    const V arm = side ? V(.16, 0, .12) : V(0, 0, .25);
    const Q mount = side ? Q(Eigen::AngleAxisd(1.57, V::UnitY())) : Q(0, 0, 1, 0);
    const V front(2, 0, 0);
    // Learn during a bend, lie back, then reverse through an arch with
    // the primary occluded. The second's tangential velocity must cancel.
    for (int i = 0; i < 260; ++i) {
      const double angle = 1.6 * std::sin(.02 * i);
      const Q q(Eigen::AngleAxisd(angle, V::UnitX()));
      const Q back = q * mount;
      const V offset = q * arm;
      const V w(3.2 * std::cos(.02 * i), 0, 0);
      auto& a = sources[2].pose;
      auto& b = sources[3].pose;
      a.valid = i < 80;
      a.worldFromImu.orientation = {q.w(), q.x(), q.y(), q.z()};
      b.worldFromImu.orientation = {back.w(), back.x(), back.y(), back.z()};
      Eigen::Map<V>(b.worldFromImu.position.data()) = front + offset;
      Eigen::Map<V>(b.velocity.data()) = w.cross(offset);
      a.angularVelocity = b.angularVelocity = {w.x(), 0, 0};
      Tick();
      ASSERT_TRUE(frame[2].pose.valid);
      EXPECT_LT((Position(frame[2].pose) - front).norm(), 1e-8);
      EXPECT_LT(Rotation(frame[2].pose).angularDistance(q), 1e-8);
      EXPECT_LT(V(frame[2].pose.velocity.data()).norm(), 1e-8);
    }
    EXPECT_EQ(groups.Status()[1]["carrier"], "second");
    EXPECT_NEAR(groups.Status()[1]["offset"].get<double>(), arm.norm(), 1e-8);
    EXPECT_EQ(groups.Status()[0]["carrier"], "primary");
  }
}

TEST_F(PairTest, PrimaryDateFaultsBelowTheTimeoutAreNeverWorseThanPrimaryAlone) {
  // Accepted: since the failover trigger change a Tracking A whose reports stall or are
  // dated ahead by less than the 1 s delivery timeout keeps carrying, so a
  // moving A can freeze and then step on resume even with a fresh confirmed
  // B. Fused must never be worse than the same A with B invalid. This
  // replaces the 51 ms-1 s A date faults RigidMotionSurvivesTimingFaultsOn-
  // BothHosts carried before the failover trigger change.
  Learn();
  constexpr double speed = 1;
  struct Result {
    std::vector<double> error;
    std::vector<bool> valid;
    double maxStep = 0;
  };
  // stall: A's last report keeps its date and position. Otherwise A reports
  // its current position dated `fault` seconds ahead of the poll.
  auto run = [&](bool hidden, bool stall, double fault, bool withB) {
    Result r;
    auto filter = group;
    auto front = a, back = b;
    front.pose.velocity = back.pose.velocity = {speed, 0, 0};
    back.pose.valid = withB;
    const int faultPolls = int(std::round(fault * 100));
    double t = now, lastShown = 0;
    bool previous = false;
    for (int i = 1; i <= 20 + faultPolls + 60; ++i) {
      t += .01;
      const double x = 1 + speed * (t - now);
      const bool faulty = i > 20 && i <= 20 + faultPolls;
      if (!faulty || !stall) {
        front.pose.worldFromImu.position[0] = x;
        front.pose.hostTime = t + (faulty ? fault : 0);
      }
      back.pose.hostTime = t;
      back.pose.worldFromImu.position[0] = x + .18;
      const auto p = filter.Present(front, back, t, hidden).pose;
      if (i == 20 && withB) EXPECT_TRUE(filter.State().confirmed);
      r.valid.push_back(p.valid);
      if (!p.valid) {
        r.error.push_back(0);
        previous = false;
        continue;
      }
      const double shown = Position(p).x() + std::clamp(t - p.hostTime, 0., .05) * p.velocity[0];
      r.error.push_back(std::abs(shown - x));
      if (previous && i > 20) r.maxStep = std::max(r.maxStep, std::abs(shown - lastShown));
      lastShown = shown;
      previous = true;
    }
    return r;
  };
  for (bool hidden : {false, true}) {
    for (bool stall : {true, false}) {
      for (double fault : {.1, .3, .95}) {
        SCOPED_TRACE(testing::Message() << "hidden " << hidden << " stall " << stall << " fault " << fault);
        const auto fused = run(hidden, stall, fault, true), alone = run(hidden, stall, fault, false);
        ASSERT_EQ(fused.error.size(), alone.error.size());
        double worst = 0;
        for (size_t i = 0; i < fused.error.size(); ++i) {
          EXPECT_GE(int(fused.valid[i]), int(alone.valid[i])) << i;
          if (fused.valid[i] && alone.valid[i]) EXPECT_LE(fused.error[i], alone.error[i] + 1e-6) << i;
          worst = std::max(worst, fused.error[i]);
        }
        EXPECT_LE(fused.maxStep, alone.maxStep + 1e-6);
        // A review measured the stall freeze at 50 / 250 / 900 mm, bounded by
        // the 1 s timeout at 1 m/s.
        EXPECT_LE(worst, speed * 1. + 1e-6);
      }
    }
  }
}

TEST_F(PairTest, CurrentBehaviourCapDuringPrimaryStallReturnsToAFrozenPrimary) {
  // Documents today's behaviour, does not endorse it (an open issue). B
  // carries after an A loss and A returns agreeing but never for 60 ms in a
  // row, so the 3 s cap runs out. If A's reports then stall across the
  // deadline, the cap still hands ownership to the frozen A, which is off
  // by its stall at 1 m/s. A fix would change these expectations.
  Learn();
  constexpr double speed = 1;
  for (int stallPolls : {0, 20, 50, 90}) {
    SCOPED_TRACE(stallPolls);
    auto filter = group;
    auto front = a, back = b;
    front.pose.velocity = back.pose.velocity = {speed, 0, 0};
    double t = now, lastShown = 0, worst = 0, maxStep = 0;
    int caps = 0, capPoll = -1, lastB = -1;
    const int lossStart = 20, returnStart = 30, stallStart = returnStart + 280, end = stallStart + stallPolls + 150;
    for (int i = 1; i <= end; ++i) {
      t += .01;
      const double x = 1 + speed * (t - now);
      const bool stalled = i >= stallStart && i < stallStart + stallPolls;
      front.pose.valid = !(i >= lossStart && i < returnStart);
      if (!stalled) {
        front.pose.hostTime = t;
        front.pose.worldFromImu.position[0] = x;
        front.pose.lightAge = i >= returnStart && i % 4 == 0 ? .040 : .005;
      }
      back.pose.hostTime = t;
      back.pose.worldFromImu.position[0] = x + .18;
      const auto p = filter.Present(front, back, t, true).pose;
      if (filter.State().returnTimedOut) {
        ++caps;
        capPoll = i - returnStart;
      }
      if (filter.State().secondary) lastB = i - returnStart;
      ASSERT_TRUE(p.valid) << i;
      const double shown = Position(p).x() + std::clamp(t - p.hostTime, 0., .05) * p.velocity[0];
      if (i > returnStart) {
        worst = std::max(worst, std::abs(shown - x));
        maxStep = std::max(maxStep, std::abs(shown - lastShown));
      }
      lastShown = shown;
    }
    EXPECT_EQ(caps, 1);
    EXPECT_EQ(capPoll, 300);
    EXPECT_EQ(lastB, 299);
    // The 200 ms stall ends before the cap; 500 and 900 ms span it.
    EXPECT_NEAR(worst, stallPolls >= 50 ? .01 * stallPolls * speed : 0., .011);
    EXPECT_LE(maxStep, .025 + 1e-6);
  }
}

TEST_F(PairTest, CurrentBehaviourDateOffOneSecondWithoutQualifiedBPublishesValidPrimary) {
  // Documents today's behaviour: a valid A dated at least 1 s
  // from the poll is an outage for failover, but without a qualified B the
  // group publishes that valid, stopped A rather than loss.
  for (bool learned : {false, true}) {
    if (learned) Learn();
    for (bool hidden : {false, true}) {
      for (double off : {-1.2, 1.2}) {
        SCOPED_TRACE(testing::Message() << "learned " << learned << " hidden " << hidden << " off " << off);
        auto filter = group;
        auto front = a, back = b;
        back.pose.valid = false;
        front.pose.hostTime = now + .01 - off;
        const auto p = filter.Present(front, back, now + .01, hidden).pose;
        EXPECT_TRUE(p.valid);
        EXPECT_EQ(p.state, TrackingState::Tracking);
        EXPECT_EQ(filter.State().primary, 1);
        EXPECT_EQ(filter.State().secondary, 0);
        EXPECT_EQ(Position(p), Position(front.pose));
      }
    }
  }
}
}  // namespace
