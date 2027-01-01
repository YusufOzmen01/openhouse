#include <gtest/gtest.h>

#include <nlohmann/json.hpp>
#include "lh/tracker.hpp"
#include "tracking/lighthouse_direct.hpp"
#include "tracking/lighthouse_model.hpp"

namespace {

lh::TrackedObjectModel Object() {
  lh::TrackedObjectModel model;
  model.points = {{{-0.08, -0.07, -0.02}}, {{0.08, -0.07, 0.02}},
                  {{-0.08, 0.07, 0.03}}, {{0.08, 0.07, -0.03}},
                  {{0, 0, 0.08}}, {{0.04, 0.01, -0.06}}};
  for (size_t i = 0; i < model.points.size(); ++i) {
    model.normals.push_back({0, 0, 1});
    model.channelToIndex[int(i)] = int(i);
  }
  return model;
}

std::string Config() {
  const auto m = Object();
  return nlohmann::json{{"device_class", "hmd"}, {"lighthouse_config", {
    {"modelPoints", m.points}, {"modelNormals", m.normals}}}}.dump();
}

lh::OpticalFrame Frame(const lh::TrackedObjectModel& m, int step, uint32_t serial = 123) {
  lh::OpticalFrame f;
  f.baseSerial = serial; f.axis = step % 2;
  f.syncTime = 1 + step / 120.0;
  f.nextSyncTime = f.syncTime + 1.0 / 120;
  f.idealPeriod = f.averagePeriod = 1.0 / 60;
  f.leftSyncIsReal = f.rightSyncIsReal = true;
  const double cal[7]{};
  for (size_t i = 0; i < m.points.size(); ++i) {
    const auto& p = m.points[i];
    lh::OpticalSample s;
    s.sensor = int(i); s.axis = f.axis; s.width = 5e-6;
    s.time = f.syncTime + 0.004 + i * 1e-5;
    s.angle = lh::model::Lh1Angle(s.axis, p[0], p[1], p[2] - 2, cal);
    f.samples.push_back(s);
  }
  return f;
}

TEST(TrackerCore, SyntheticBootstrapOpticalImuAndLoss) {
  const auto model = Object();
  lh::LighthouseDirect tracker(model);
  lh::BaseConfig base;
  base.valid = true; base.serial = 123; base.cal.resize(14);
  lh::BaseDynamicState dynamic;
  dynamic.accelDir = {0, 1, 0};
  tracker.OnBaseConfig(base, dynamic);
  double imuTime = 1;
  for (int step = 0; step < 100; ++step) {
    const auto f = Frame(model, step);
    while (imuTime < f.nextSyncTime) {
      lh::ImuSample imu;
      imu.time = imuTime; imu.accel = {0, 9.80665, 0};
      tracker.OnImu(imu); imuTime += 0.001;
    }
    tracker.OnFrame(f);
  }
  const auto pose = tracker.Pose();
  ASSERT_TRUE(pose);
  EXPECT_EQ(pose->status, lh::TrackingStatus::Optical);
  EXPECT_GT(pose->opticalUpdates, 150u);
  EXPECT_NEAR(pose->pose.position[0], 0, 1e-5);
  EXPECT_NEAR(pose->pose.position[1], 0, 1e-5);
  EXPECT_NEAR(pose->pose.position[2], -2, 1e-5);
  const auto& filter = tracker.Filter();
  EXPECT_TRUE(filter.P.allFinite());
  EXPECT_LT((filter.P - filter.P.transpose()).cwiseAbs().maxCoeff(), 1e-10);
  for (int i = 0; i < 700; ++i) {
    lh::ImuSample imu;
    imu.time = imuTime; imu.accel = {0, 9.80665, 0};
    tracker.OnImu(imu); tracker.AdvanceInertial(imuTime - 0.02);
    imuTime += 0.001;
  }
  ASSERT_TRUE(tracker.Pose());
  EXPECT_EQ(tracker.Pose()->status, lh::TrackingStatus::Lost);
}

// A device that never converges (live: an idle original Vive headset) ran leave-one-out
// on every frame and multi-start about once a second, starving the USB thread.
TEST(TrackerCore, ANeverConvergingDeviceRetriesTheCostlySolvesRarely) {
  const auto model = Object();
  lh::LighthouseDirect tracker(model);
  tracker.SetImprovements(true, 0);
  lh::BaseConfig base;
  base.valid = true; base.serial = 123; base.cal.resize(14);
  tracker.OnBaseConfig(base, {});
  size_t solves = 0;
  for (int step = 0; step < 120 * 20; ++step) {  // 20 s
    auto f = Frame(model, step);
    for (size_t i = 0; i < f.samples.size(); ++i) f.samples[i].angle += (i % 2 ? 0.01 : -0.01) * (step % 3 + 1);
    tracker.OnFrame(f);
    if (step == 120 * 8) solves = tracker.FallbackSolves();
  }
  EXPECT_FALSE(tracker.Bootstrapped());
  EXPECT_GT(solves, 2u);  // it does retry
  // Backed off by 8 s: leave-one-out every 2 s, multi-start every 8 s or more (it was every frame).
  EXPECT_LE(tracker.FallbackSolves() - solves, 12 / 2 + 12 / 8 + 2u);
}

TEST(TrackerCore, AddsASecondaryBaseWithoutChangingPrimaryFrame) {
  const auto model = Object();
  lh::LighthouseDirect tracker(model);
  lh::BaseConfig base;
  base.valid = true; base.serial = 123; base.cal.resize(14);
  tracker.OnBaseConfig(base, {});
  base.serial = 456; tracker.OnBaseConfig(base, {});
  // The original only adds an alternate base once updateCount > 260.
  for (int step = 0; step < 200; ++step) tracker.OnFrame(Frame(model, step));
  ASSERT_TRUE(tracker.Pose());
  ASSERT_EQ(tracker.Pose()->primaryBase, 123u);
  ASSERT_GT(tracker.Filter().updateCount, 0x104u);
  for (int step = 200; step < 220; ++step) {
    auto frame = Frame(model, step, 456);
    for (auto& s : frame.samples) {
      const auto& p = model.points[size_t(s.sensor)];
      s.angle = lh::model::Lh1Angle(s.axis, p[0] + 0.3, p[1] - 0.1, p[2] - 2.4, base.cal.data());
    }
    tracker.OnFrame(frame);
  }
  EXPECT_EQ(tracker.Filter().n, 37);
  EXPECT_TRUE(tracker.Filter().altBaseActive[0]);
  EXPECT_EQ(tracker.Pose()->primaryBase, 123u);
  EXPECT_NEAR(tracker.Filter().x[31], 0.3, 1e-4);
  EXPECT_NEAR(tracker.Filter().x[32], -0.1, 1e-4);
  EXPECT_NEAR(tracker.Filter().x[33], -0.4, 1e-4);
  EXPECT_TRUE(tracker.Filter().P.allFinite());
}

TEST(TrackerCore, LateLightFromAnEarlierPoseHasNoRejectedRows) {
  const auto model = Object();
  lh::LighthouseDirect tracker(model);
  lh::BaseConfig base;
  base.valid = true; base.serial = 123; base.cal.resize(14);
  tracker.OnBaseConfig(base, {});
  tracker.SetImprovements(true, 4.0, true);
  lh::LighthouseDirect::Seed seed;
  seed.base = 123; seed.time = 1.25; seed.calibrated = true;
  seed.baseFromImu.translation() = Eigen::Vector3d(1.0, 0, -2);
  ASSERT_TRUE(tracker.SeedPose(seed));

  // Both sweeps see the device at (0, 0, -2), a metre from the current estimate.
  lh::LighthouseDirect::RecoveryEvidence recovery{-1};
  EXPECT_FALSE(tracker.OnFrame(Frame(model, 0), &recovery));
  EXPECT_EQ(recovery.rejectedRows, 0);
  EXPECT_EQ(tracker.Filter().rejectedFrames, 0u);
  EXPECT_DOUBLE_EQ(tracker.LastOpticalTime(), seed.time);

  EXPECT_FALSE(tracker.OnFrame(Frame(model, 30), &recovery));
  EXPECT_GE(recovery.rejectedRows, 4);
  EXPECT_EQ(tracker.Filter().rejectedFrames, 1u);
}

TEST(TrackerCore, RejectedOpticalRowsExcludeGatedOutliers) {
  const auto model = Object();
  lh::LighthouseDirect tracker(model);
  lh::BaseConfig base;
  base.valid = true; base.serial = 123; base.cal.resize(14);
  tracker.OnBaseConfig(base, {});
  tracker.SetImprovements(true, 4.0, true);
  lh::LighthouseDirect::Seed seed;
  seed.base = 123; seed.time = 1.0; seed.calibrated = true;
  seed.baseFromImu.translation() = Eigen::Vector3d(0, 0, -2);
  ASSERT_TRUE(tracker.SeedPose(seed));
  auto& filter = tracker.FilterForTest();
  filter.P *= 1e-6;
  filter.omegaCorrectionLimit2 = 0.0;  // Force rejection after the per-row gate.
  auto frame = Frame(model, 0);
  frame.samples.resize(4);
  frame.samples.back().angle += 0.025;

  lh::LighthouseDirect::RecoveryEvidence recovery;
  EXPECT_FALSE(tracker.OnFrame(frame, &recovery));
  ASSERT_EQ(filter.gatedRows, 1u);
  EXPECT_EQ(recovery.rejectedRows, 3);
}

TEST(TrackerCore, OpticalCorrectionUsesAccelerometerClippingWindow) {
  const auto model = Object();
  const auto check = [&](double elapsed, uint32_t saturation, bool swing, bool accepted) {
    SCOPED_TRACE(elapsed);
    SCOPED_TRACE(saturation);
    SCOPED_TRACE(swing);
    lh::LighthouseDirect tracker(model);
    lh::BaseConfig base;
    base.valid = true; base.serial = 123; base.cal.resize(14);
    tracker.OnBaseConfig(base, {});
    tracker.SetImprovements(true, 0.01, swing);
    lh::LighthouseDirect::Seed seed;
    seed.base = 123; seed.time = 1.0; seed.calibrated = true;
    seed.baseFromImu.translation() = Eigen::Vector3d(0.28, 0, -2);
    ASSERT_TRUE(tracker.SeedPose(seed));
    lh::ImuSample clipped;
    clipped.time = seed.time;
    clipped.accel = {0, 9.80665, 0};
    clipped.saturated = saturation;
    tracker.OnImu(clipped);
    auto frame = Frame(model, 0);
    for (auto& sample : frame.samples) sample.time = seed.time + elapsed - sample.width / 2;
    lh::LighthouseDirect::RecoveryEvidence recovery;
    EXPECT_EQ(tracker.OnFrame(frame, &recovery), accepted);
    EXPECT_GT(tracker.Filter().lastOutliers, 3);
    EXPECT_EQ(tracker.Filter().rejectedFrames, accepted ? 0u : 1u);
    EXPECT_EQ(recovery.rejectedRows, accepted ? 0 : 6);
    EXPECT_DOUBLE_EQ(tracker.LastOpticalTime(), seed.time + (accepted ? elapsed : 0));
    EXPECT_FALSE(tracker.Filter().frameGateOff);
  };
  // 28 cm off: over the gate's move 0.125 s after the light (10 cm), under the clipped move (30 cm)
  check(0.125, 0x1, true, true);
  check(0.125, 0x8, true, false);   // a clipped gyro isn't a clipped accelerometer
  check(0.125, 0x1, false, false);  // the clipped move is for swings only
  // Past the clipping window, a short gap doesn't widen the gate (fast swings: kGapGateAfter)...
  check(0.250, 0x1, true, false);
  // ...a dark stretch does: 0.6 / 0.75 s without light, 70 / 85 cm.
  check(0.600, 0x1, true, true);
  check(0.750, 0x1, true, true);
}

// A foot landing until the light has it (upstream issue 357): the push that stops it, clipped at first, doesn't throw it
// up, and it still sinks a little.
TEST(TrackerCore, AClippedLandingNeitherRisesNorFallsOn) {
  const auto model = Object();
  const auto land = [&](bool stops, double push) {
    lh::LighthouseDirect tracker(model);
    lh::BaseConfig base;
    base.valid = true; base.serial = 123; base.cal.resize(14);
    tracker.OnBaseConfig(base, {});
    tracker.SetImprovements(true, 0.01, true);
    tracker.SetImpactStops(stops);
    lh::LighthouseDirect::Seed seed;
    seed.base = 123; seed.time = 1.0; seed.calibrated = true;
    seed.baseFromImu.translation() = Eigen::Vector3d(0, 0, -2);
    EXPECT_TRUE(tracker.SeedPose(seed));
    double t = seed.time;
    std::vector<std::array<double, 2>> out;   // height, vertical speed after each sample
    const auto sample = [&](double accel, uint32_t saturated) {
      lh::ImuSample s;
      s.time = t += 0.004;
      s.accel = {0, float(accel), 0};
      s.saturated = saturated;
      tracker.OnImu(s);
      const auto now = tracker.PredictNow();
      out.push_back({now.p[1], now.v[1]});
    };
    for (int i = 0; i < 30; ++i) sample(-3, 0);          // coming down, a bit faster than it falls
    for (int i = 0; i < 4; ++i) sample(8 * 9.80665, 2);  // the landing, clipped
    for (int i = 0; i < 8; ++i) sample(push, 0);         // the rest of the push
    return out;
  };
  const auto was = land(false, 40), now = land(true, 40);
  ASSERT_LT(now[29][1], -1.2);
  EXPECT_EQ(now[29], was[29]) << "nothing changes before the landing";
  for (size_t i = 30; i < now.size(); ++i) {
    EXPECT_LE(now[i][1], 0) << i;
    EXPECT_GE(now[i][1], -lh::LighthouseDirect::kLandingSink) << i;
    EXPECT_LE(now[i][0], now[i - 1][0]) << i;
  }
  EXPECT_GT(was.back()[1], 0.3) << "without it the same samples throw it up";
  EXPECT_LT(now[29][0] - now.back()[0], 0.02);
}

// Once the filter has taken the landing in, what the clipped reading didn't show of it is still in its speed: it doesn't
// sink on with that, but may rise.
TEST(TrackerCore, ALandingTheFilterHasStillHoldsTheFall) {
  const auto model = Object();
  const auto after = [&](bool stops, double wait, double push) {
    lh::LighthouseDirect tracker(model);
    lh::BaseConfig base;
    base.valid = true; base.serial = 123; base.cal.resize(14);
    tracker.OnBaseConfig(base, {});
    tracker.SetImprovements(true, 0.01, true);
    tracker.SetImpactStops(stops);
    lh::LighthouseDirect::Seed seed;
    seed.base = 123; seed.time = 1.0; seed.calibrated = true;
    seed.baseFromImu.translation() = Eigen::Vector3d(0.8, 0, -2);
    EXPECT_TRUE(tracker.SeedPose(seed));
    double t = seed.time;
    const auto sample = [&](double accel, uint32_t saturated) {
      lh::ImuSample s;
      s.time = t += 0.004;
      s.accel = {0, float(accel), 0};
      s.saturated = saturated;
      tracker.OnImu(s);
    };
    for (int i = 0; i < 30; ++i) sample(-3, 0);
    for (int i = 0; i < 2; ++i) sample(8 * 9.80665, 2);
    const double end = t + wait;
    while (t < end) sample(9.80665, 0);
    // Light too far off to be taken: the filter only comes up to its time, past the landing.
    auto frame = Frame(model, 0);
    for (auto& s : frame.samples) s.time = t - s.width / 2;
    EXPECT_FALSE(tracker.OnFrame(frame));
    for (int i = 0; i < 4; ++i) sample(push, 0);
    return tracker.PredictNow().v[1];
  };
  ASSERT_LT(after(false, 0.02, 9.80665), -0.6) << "still falling as far as the filter knows";
  EXPECT_NEAR(after(true, 0.02, 9.80665), -lh::LighthouseDirect::kLandingHoldSink, 1e-3);
  EXPECT_GT(after(true, 0.02, 80), 0) << "stepping off again isn't held";
  const double later = after(false, 0.16, 9.80665);
  ASSERT_LT(later, -lh::LighthouseDirect::kLandingHoldSink - 0.02);
  EXPECT_DOUBLE_EQ(after(true, 0.16, 9.80665), later) << "only for kLandingHold";
}

TEST(TrackerCore, OpticalOnlyRecoveryUsesFilterTime) {
  const auto model = Object();
  lh::LighthouseDirect tracker(model);
  lh::BaseConfig base;
  base.valid = true; base.serial = 123; base.cal.resize(14);
  tracker.OnBaseConfig(base, {});
  tracker.SetImprovements(true, 4.0, true);
  tracker.SetImuDisabled(true);
  lh::LighthouseDirect::Seed seed;
  seed.base = 123; seed.time = 1.25; seed.calibrated = true;
  seed.baseFromImu.translation() = Eigen::Vector3d(1, 0, -2);
  ASSERT_TRUE(tracker.SeedPose(seed));
  lh::ImuSample observation;
  observation.time = 1.5;
  tracker.OnImu(observation);
  auto& filter = tracker.FilterForTest();
  filter.x[6] = 0.25;
  lh::LighthouseDirect::RecoveryEvidence recovery;
  EXPECT_FALSE(tracker.OnFrame(Frame(model, 0), &recovery));
  EXPECT_EQ(recovery.rejectedRows, 0);
  EXPECT_FALSE(tracker.OnFrame(Frame(model, 30), &recovery));
  EXPECT_GE(recovery.rejectedRows, 4);
  EXPECT_DOUBLE_EQ(filter.x[6], 0.25);
  EXPECT_DOUBLE_EQ(tracker.LastOpticalTime(), seed.time);

  filter.x[0] = 0;
  filter.P.row(6).setZero();
  filter.P.col(6).setZero();
  auto frame = Frame(model, 30);
  for (auto& sample : frame.samples) sample.time = seed.time + 0.0001 - sample.width / 2;
  EXPECT_TRUE(tracker.OnFrame(frame, &recovery));
  EXPECT_EQ(recovery.rejectedRows, 0);
  EXPECT_GT(tracker.LastOpticalTime(), seed.time);
  EXPECT_LT(tracker.LastOpticalTime(), observation.time);
  EXPECT_TRUE(filter.holdImuCalibration);
  EXPECT_NEAR(filter.x[6], 0.125, 1e-5);
}

TEST(TrackerCore, RecordedTiltSeedsStateAndUncertainty) {
  const auto model = Object();
  lh::LighthouseDirect tracker(model);
  lh::BaseConfig base;
  base.valid = true; base.serial = 123; base.cal.resize(14);
  tracker.OnBaseConfig(base, {});
  tracker.SetRecordedTilt(123, {0.1, -0.2}, 1e-5);
  for (int step = 0; step < 20 && !tracker.Pose(); ++step) tracker.OnFrame(Frame(model, step));
  ASSERT_TRUE(tracker.Pose());
  EXPECT_DOUBLE_EQ(tracker.Filter().x[16], 0.1);
  EXPECT_DOUBLE_EQ(tracker.Filter().x[17], -0.2);
  EXPECT_DOUBLE_EQ(tracker.Filter().P(16, 16), 1e-5);
  EXPECT_DOUBLE_EQ(tracker.Filter().P(17, 17), 1e-5);
}

// The gate widens with the time it was dark, not with the time light came and was refused: that's a pose to reacquire
// (upstream issue 354).
TEST(TrackerCore, RefusedLightDoesNotWidenTheFrameGate) {
  const auto model = Object();
  const auto taken = [&](std::vector<double> at) {   // light 28 cm off the pose at these times: whether the last is taken
    lh::LighthouseDirect tracker(model);
    lh::BaseConfig base;
    base.valid = true; base.serial = 123; base.cal.resize(14);
    tracker.OnBaseConfig(base, {});
    tracker.SetImprovements(true, 0.01, true);
    lh::LighthouseDirect::Seed seed;
    seed.base = 123; seed.time = 1.0; seed.calibrated = true;
    seed.baseFromImu.translation() = Eigen::Vector3d(0.28, 0, -2);
    EXPECT_TRUE(tracker.SeedPose(seed));
    bool last = false;
    for (const double t : at) {
      auto frame = Frame(model, 0);
      for (auto& sample : frame.samples) sample.time = seed.time + t - sample.width / 2;
      last = tracker.OnFrame(frame);
    }
    return last;
  };
  EXPECT_TRUE(taken({0.60})) << "dark all along: as before";
  EXPECT_FALSE(taken({0.30, 0.60})) << "back after 0.3 s and refused";
  EXPECT_FALSE(taken({0.30, 0.40, 0.60}));
}

TEST(TrackerSession, ConfigLifecycleAndDatabaseValidation) {
  lh::Tracker tracker;
  tracker.OnDeviceAttached("A", "{}");
  ASSERT_EQ(tracker.Devices().size(), 1u);
  EXPECT_FALSE(tracker.Devices()[0].configured);
  EXPECT_FALSE(tracker.Devices()[0].error.empty());
  tracker.OnDeviceAttached("A", Config());
  EXPECT_TRUE(tracker.Devices()[0].configured);
  EXPECT_TRUE(tracker.Devices()[0].error.empty());
  tracker.OnDeviceAttached("A", "");  // second endpoint must not reset configuration
  EXPECT_TRUE(tracker.Devices()[0].configured);
  std::string error;
  EXPECT_TRUE(tracker.LoadBasePoses(R"({"bases":[{"serial":123,"pose":[0,0,0,1,1,2,3]}]})", &error));
  EXPECT_FALSE(tracker.LoadBasePoses(R"({"bases":[{"serial":123,"pose":[0,0,0,0,1,2,3]}]})", &error));
  EXPECT_FALSE(error.empty());
  const auto learned = R"({"bases":[],"known_objects":[{"serialNumber":"A","imu":{"gyro_bias":[0.1,0.2,0.3],"acc_bias":[0,0,0],"acc_scale":[1,1,1]}}]})";
  EXPECT_TRUE(tracker.LoadBasePoses(learned, &error));
  auto badCalibration = nlohmann::json::parse(learned);
  badCalibration["known_objects"][0]["imu"]["acc_scale"][1] = 0;
  EXPECT_FALSE(tracker.LoadBasePoses(badCalibration.dump(), &error));
  EXPECT_THROW(tracker.SetBasePose(0, {}), std::invalid_argument);
  tracker.OnDeviceDetached("A");
  EXPECT_FALSE(tracker.Devices()[0].attached);
  EXPECT_TRUE(tracker.PollPoses().empty());
  tracker.OnDeviceAttached("A", Config());
  EXPECT_TRUE(tracker.Devices()[0].configured);
}

TEST(TrackedObject, LegacyImuPoseAndValidation) {
  auto j = nlohmann::json::parse(Config());
  j["acc_bias"] = {1, 2, 3};
  j["trackref_from_imu"] = {0, 0, 0, 1, 0.1, 0.2, 0.3};
  lh::TrackedObjectModel model;
  ASSERT_TRUE(lh::TrackedObjectModel::FromJson(j.dump(), &model));
  EXPECT_EQ(model.accBias[1], 2);
  const auto imu = model.InImuFrame();
  EXPECT_NEAR(imu.points[0][0], model.points[0][0] - 0.1, 1e-15);
  j["lighthouse_config"]["modelNormals"] = nlohmann::json::array();
  EXPECT_FALSE(lh::TrackedObjectModel::FromJson(j.dump(), &model));
}

TEST(TrackerCore, AFullFilterGivesUpTheSlotGoneDarkLongest) {
  // Slot 0 is the primary base and is never given up. Slots 1-3 last gave a used frame at these times.
  const double fresh[4] = {0.0, 99.5, 99.9, 98.5};
  EXPECT_EQ(lh::SlotToGiveUp(fresh, 100.0), 0);  // none dark for more than kSlotDark
  const double dark[4] = {0.0, 99.5, 97.0, 96.0};
  EXPECT_EQ(lh::SlotToGiveUp(dark, 100.0), 3);  // the one dark longest
  const double primaryDark[4] = {0.0, 99.5, 99.9, 99.0};
  EXPECT_EQ(lh::SlotToGiveUp(primaryDark, 100.0), 0);
  const double justTaken[4] = {0.0, 100.0, 100.0, 100.0};  // a base keeps a slot kSlotDark after getting it
  EXPECT_EQ(lh::SlotToGiveUp(justTaken, 100.0 + lh::kSlotDark), 0);
  EXPECT_EQ(lh::SlotToGiveUp(justTaken, 100.1 + lh::kSlotDark), 1);
}

}  // namespace
