// Tests for DirectFilter's correction-rejection diagnostics.
//
// The EKF maths, the limits and their order are covered by the oracle tests; what is
// tested here is the diagnostic layer added on top of RejectCorrection: which limit
// refused a frame, and (for every limit) how far over it the correction was. A log
// that says "rejected" without that cannot tell a threshold problem from a calibration
// problem, which is exactly what it is for.
#include <gtest/gtest.h>

#include <cmath>

#include "lh/angles.hpp"
#include "tracking/direct_filter.hpp"
#include "tracking/lighthouse_direct.hpp"

namespace {

constexpr double kDeg = lh::kRadiansPerDegree;

lh::direct::DirectFilter PreConvergence() {
  lh::direct::DirectFilter f;
  f.updateCount = 0;  // the 10 deg / 0.05 g limits
  return f;
}

lh::direct::Vec Zero() { return lh::direct::Vec::Zero(49); }

TEST(DirectPrediction, MatchesFullJacobianIncludingBaseAndCalibrationCorrelations) {
  using namespace lh::direct;
  for (int n : {31, 37, 43, 49}) {
    for (double dtRot : {0.0, 0.003}) {
      SCOPED_TRACE(::testing::Message() << "n=" << n << " dtRot=" << dtRot);
      DirectFilter f;
      f.n = n;
      f.DefaultState();
      for (int i = 0; i < kStateSize; ++i) {
        f.x[i] += 0.01 * (i + 1);
        for (int j = 0; j < kStateSize; ++j)
          f.P(i, j) = (i == j ? 0.1 : 0.0) + 1e-5 * (i + 1) * (j + 1);
      }
      constexpr double dtPos = 0.002;
      f.ComputeProcessNoise(dtPos);
      Jet state[kStateSize], next[kStateSize];
      for (int i = 0; i < kStateSize; ++i) state[i] = Jet(f.x[i], i);
      StateTimestep(state, dtPos, dtRot, next);
      Mat F(n, n);
      for (int i = 0; i < n; ++i) F.row(i) = next[i].v.head(n).transpose();
      const Mat expected = F * f.P.topLeftCorner(n, n) * F.transpose() + f.Q.topLeftCorner(n, n);
      f.Predict(dtPos, dtRot);
      for (int i = 0; i < kStateSize; ++i) EXPECT_DOUBLE_EQ(f.xLin[i], next[i].a);
      EXPECT_TRUE(f.Ppred.isApprox(expected, 1e-13));
    }
  }
}

TEST(DirectMeasurements, CompactRowsMatchAllFullStateDerivatives) {
  using namespace lh::direct;
  const auto compare = [](const Jet& actual, const Jet& expected) {
    ASSERT_TRUE(std::isfinite(expected.a));
    EXPECT_EQ(actual.a, expected.a);
    for (int i = 0; i < kStateSize; ++i) EXPECT_EQ(actual.v[i], expected.v[i]) << "column " << i;
  };
  for (double perturbation : {0.0, 0.001}) {
    DirectFilter f;
    f.DefaultState();
    f.x[kPos + 2] = -2.0;
    Jet state[kStateSize];
    for (int i = 0; i < kStateSize; ++i) {
      f.x[i] += perturbation * (i + 1);
      state[i] = Jet(f.x[i], i);
    }
    Jet g[3], a[3], fullG[3], fullA[3];
    LinearizeImu(f.x, g, a);
    ImuGyro(state, fullG);
    ImuAccel(state, fullA);
    for (int i = 0; i < 3; ++i) {
      compare(g[i], fullG[i]);
      compare(a[i], fullA[i]);
    }
    compare(LinearizeNormalizer(f.x), QuaternionNormalizer(state));
    const double sensor[3] = {0.02, -0.035, 0.05};
    double cal[14];
    for (int i = 0; i < 14; ++i) cal[i] = 0.0003 * (i + 1);
    for (int alt : {-1, kAltBaseIndex[0], kAltBaseIndex[1], kAltBaseIndex[2]}) {
      const OpticalLinearization optical(f.x, alt);
      for (int model = 1; model <= 5; ++model)
        for (int axis : {0, 1})
          for (double dt : {0.0, 0.003}) {
            SCOPED_TRACE(::testing::Message() << "alt=" << alt << " model=" << model << " axis=" << axis << " dt=" << dt);
            compare(optical.Angle(dt, sensor, axis, cal, model),
                    SensorAngular(state, dt, sensor, axis, cal, alt, model));
          }
    }
  }
}

// Compare the runtime's in-place row compaction with a full-state residual for
// every combination of clipped gyro and accelerometer axes.
TEST(DirectMeasurements, PreservesImuRowOrderAndNoiseForEveryClippingMask) {
  using namespace lh::direct;
  for (uint32_t mask = 0; mask < 64; ++mask) {
    SCOPED_TRACE(mask);
    lh::LighthouseDirect tracker({});
    lh::BaseConfig base;
    base.valid = true; base.serial = 1; base.cal.resize(14);
    tracker.OnBaseConfig(base, {});
    lh::LighthouseDirect::Seed seed;
    seed.base = base.serial; seed.time = 1;
    seed.baseFromImu.translation().z() = -2;
    seed.angularVelocity = Eigen::Vector3d(0.1, -0.3, 0.2);
    seed.tilt = {0.005, -0.004};
    ASSERT_TRUE(tracker.SeedPose(seed));
    const lh::ImuSample sample{1.002, {0.02, 9.79, 0.03}, {0.11, -0.28, 0.19}, mask};
    DirectFilter full = tracker.Filter();
    const double dt = sample.time - seed.time;
    full.ComputeProcessNoise(dt);
    full.Predict(dt, dt);
    std::vector<Residual> rows;
    Vec z(7), noise(7);
    for (int bit : {3, 4, 5, 0, 1, 2}) {
      if (mask & (1u << bit)) continue;
      const auto i = rows.size();
      z[i] = bit >= 3 ? sample.gyro[bit - 3] : sample.accel[bit];
      noise[i] = bit >= 3 ? 1.6e-5 : bit == 2 ? 0.003 : 0.0015;
      rows.push_back({1, {}, [bit](const Jet* x, Jet* out) {
        Jet value[3];
        if (bit >= 3) ImuGyro(x, value);
        else ImuAccel(x, value);
        *out = value[bit % 3];
      }});
    }
    z[rows.size()] = 0;
    noise[rows.size()] = 1e-8;
    rows.push_back({1, {}, [](const Jet* x, Jet* out) { *out = QuaternionNormalizer(x); }});
    if (mask) full.flags |= 0x400;
    full.imuUpdate = true;
    const Mat R = noise.head(rows.size()).asDiagonal();
    ASSERT_TRUE(full.Update(rows, R, z.head(rows.size())));
    tracker.OnImu(sample);
    ASSERT_TRUE(tracker.ProcessImuUntil(sample.time + 1e-5));
    const auto& actual = tracker.Filter();
    EXPECT_EQ(actual.flags, full.flags);
    EXPECT_EQ(actual.rejectCount, full.rejectCount);
    EXPECT_EQ(actual.updateCount, full.updateCount);
    for (int i = 0; i < full.n; ++i) EXPECT_EQ(actual.x[i], full.x[i]);
    EXPECT_EQ(actual.P, full.P);
  }
}

TEST(DirectMeasurements, MatchesDenseJosephUpdateWithCorrelatedNoise) {
  using namespace lh::direct;
  for (int n : {31, 37, 43, 49}) {
    for (int m : {1, 7, 13}) {
      SCOPED_TRACE(::testing::Message() << "n=" << n << " m=" << m);
      DirectFilter f;
      f.n = n;
      f.DefaultState();
      f.InitialCovariance();
      f.ComputeProcessNoise(0.002);
      f.Predict(0.002, 0.002);
      Mat H(m, n);
      std::vector<Jet> rows(m, Jet(0.0));
      for (int i = 0; i < m; ++i)
        for (int j = 0; j < n; ++j)
          H(i, j) = rows[i].v[j] = 0.01 * ((i * 13 + j * 7) % 17 - 8);
      Mat R = Mat::Constant(m, m, 1e-5);
      R.diagonal().array() += 1e-3;
      Mat PHt, S, K;
      PHt.noalias() = f.Ppred * H.transpose();
      S.noalias() = H * PHt + R;
      Eigen::LDLT<Mat> ldlt(S);
      const Mat inv = ldlt.solve(Mat::Identity(m, m));
      K.noalias() = PHt * inv;
      const Mat A = Mat::Identity(n, n) - K * H;
      // Use the original destination shape too. Eigen can evaluate a product
      // differently when constructing a new matrix instead of writing a block.
      Mat expected = f.P;
      expected.topLeftCorner(n, n) = A * f.Ppred * A.transpose() + K * R * K.transpose();
      ASSERT_TRUE(f.UpdateLinearized(rows, R, Vec::Zero(m)));
      EXPECT_EQ((f.P - expected).cwiseAbs().maxCoeff(), 0.0);
    }
  }
}

// Every refusal must leave exactly one reason and, where the limit is a value, the
// value and the limit it was compared with. A stale reason between calls is the
// failure mode this guards: a log would attribute one frame's rejection to the next.
TEST(RejectDiagnostics, AcceptsAGoodCorrectionAndClearsTheReason) {
  auto f = PreConvergence();
  const auto dx = Zero();
  EXPECT_FALSE(f.RejectCorrection(dx));
  EXPECT_EQ(f.lastRejectReason, lh::direct::kRejectNone);
  EXPECT_EQ(f.lastRejectSlot, -1);
  EXPECT_DOUBLE_EQ(f.lastRejectOver, 0.0);
  EXPECT_DOUBLE_EQ(f.lastRejectLimit, 0.0);
}

TEST(RejectDiagnostics, NamesANonFiniteCorrection) {
  auto f = PreConvergence();
  auto dx = Zero();
  dx[0] = std::nan("");
  ASSERT_TRUE(f.RejectCorrection(dx));
  EXPECT_EQ(f.lastRejectReason, lh::direct::kRejectNaN);
  EXPECT_EQ(f.lastRejectSlot, -1);
}

TEST(RejectDiagnostics, ImuRotationReportsTheAngleAndItsLimit) {
  auto f = PreConvergence();
  auto dx = Zero();
  dx[28] = 12.0 * kDeg;
  ASSERT_TRUE(f.RejectCorrection(dx));
  EXPECT_EQ(f.lastRejectReason, lh::direct::kRejectImuRot);
  EXPECT_NEAR(f.lastRejectOver, 12.0 * kDeg, 1e-9);
  EXPECT_NEAR(f.lastRejectLimit, 10.0 * kDeg, 1e-9);
}

TEST(RejectDiagnostics, ImuRotationUsesTheConvergedLimitAfterConvergence) {
  auto f = PreConvergence();
  f.updateCount = 300;  // past 0x105: the converged limits
  auto dx = Zero();
  dx[28] = 3.0 * kDeg;  // under 10 deg, over the converged 2 deg
  ASSERT_TRUE(f.RejectCorrection(dx));
  EXPECT_EQ(f.lastRejectReason, lh::direct::kRejectImuRot);
  EXPECT_NEAR(f.lastRejectOver, 3.0 * kDeg, 1e-9);
  EXPECT_NEAR(f.lastRejectLimit, 2.0 * kDeg, 1e-9);
}

TEST(RejectDiagnostics, GravityMagnitudeReportsTheOffsetAndItsLimit) {
  auto f = PreConvergence();
  auto dx = Zero();
  dx[18] = 0.6;  // m/s^2 off 9.80665
  ASSERT_TRUE(f.RejectCorrection(dx));
  EXPECT_EQ(f.lastRejectReason, lh::direct::kRejectGravMag);
  EXPECT_NEAR(f.lastRejectOver, 0.6, 1e-9);
  EXPECT_NEAR(f.lastRejectLimit, 0.4903325, 1e-9);
}

TEST(RejectDiagnostics, GravityTiltReportsTheTiltAndItsLimit) {
  auto f = PreConvergence();
  f.updateCount = 300;  // below 0xc9 the tilt test is skipped
  auto dx = Zero();
  dx[16] = 0.1;  // ~5.7 deg of tilt
  ASSERT_TRUE(f.RejectCorrection(dx));
  EXPECT_EQ(f.lastRejectReason, lh::direct::kRejectGravTilt);
  EXPECT_NEAR(f.lastRejectOver, 0.1, 1e-9);
  EXPECT_NEAR(f.lastRejectLimit, 0.06981317007977318, 1e-9);
}

TEST(RejectDiagnostics, AngularRateReportsTheRateAndItsLimit) {
  auto f = PreConvergence();
  f.omegaCorrectionLimit2 = 0.01;
  auto dx = Zero();
  dx[13] = 0.2;
  ASSERT_TRUE(f.RejectCorrection(dx));
  EXPECT_EQ(f.lastRejectReason, lh::direct::kRejectOmega);
  EXPECT_NEAR(f.lastRejectOver, 0.2, 1e-9);
  EXPECT_NEAR(f.lastRejectLimit, 0.1, 1e-9);
}

TEST(RejectDiagnostics, AlternateBasePositionReportsTheSlotAndTheDistance) {
  auto f = PreConvergence();
  f.altBaseActive[0] = true;
  auto dx = Zero();
  dx[lh::direct::kAltBaseIndex[0] + 1] = 0.2;  // 20 cm against a 10 cm limit
  ASSERT_TRUE(f.RejectCorrection(dx));
  EXPECT_EQ(f.lastRejectReason, lh::direct::kRejectAltBaseTrans);
  EXPECT_EQ(f.lastRejectSlot, 0);
  EXPECT_NEAR(f.lastRejectOver, 0.2, 1e-9);
  EXPECT_NEAR(f.lastRejectLimit, 0.1, 1e-9);
}

TEST(RejectDiagnostics, AlternateBaseRotationReportsTheSlotAndTheAngle) {
  auto f = PreConvergence();
  f.altBaseActive[0] = true;
  auto dx = Zero();
  dx[lh::direct::kAltBaseIndex[0] + 3] = 2.0 * kDeg;
  ASSERT_TRUE(f.RejectCorrection(dx));
  EXPECT_EQ(f.lastRejectReason, lh::direct::kRejectAltBaseRot);
  EXPECT_EQ(f.lastRejectSlot, 0);
  EXPECT_NEAR(f.lastRejectOver, 2.0 * kDeg, 1e-9);
  EXPECT_NEAR(f.lastRejectLimit, 1.0 * kDeg, 1e-9);
}

// The checks run in a fixed order, and the diagnostic must report the one that actually
// refused the frame, not a later one also over its limit.
TEST(RejectDiagnostics, ReportsTheFirstLimitThatRefusesTheFrame) {
  auto f = PreConvergence();
  f.altBaseActive[0] = true;
  auto dx = Zero();
  dx[28] = 12.0 * kDeg;                         // IMU rotation, checked first
  dx[lh::direct::kAltBaseIndex[0] + 3] = 2.0 * kDeg;  // also over its own limit
  ASSERT_TRUE(f.RejectCorrection(dx));
  EXPECT_EQ(f.lastRejectReason, lh::direct::kRejectImuRot);
  EXPECT_EQ(f.lastRejectSlot, -1);
}

TEST(RejectDiagnostics, ACleanFrameAfterARefusalClearsTheSlotAndTheValue) {
  auto f = PreConvergence();
  f.altBaseActive[0] = true;
  auto dx = Zero();
  dx[lh::direct::kAltBaseIndex[0] + 3] = 2.0 * kDeg;
  ASSERT_TRUE(f.RejectCorrection(dx));
  dx.setZero();
  EXPECT_FALSE(f.RejectCorrection(dx));
  EXPECT_EQ(f.lastRejectReason, lh::direct::kRejectNone);
  EXPECT_EQ(f.lastRejectSlot, -1);
  EXPECT_DOUBLE_EQ(f.lastRejectOver, 0.0);
  EXPECT_DOUBLE_EQ(f.lastRejectLimit, 0.0);
}

// A refused correction has to be printed in the unit its limit is written in: the
// rotation limits are radians in the filter, an alternate base's position is metres.
// Printing 0.03 "deg" for a radian limit - or a radian limit as "cm" - would make the
// number unreadable, which is the whole point of recording it.
TEST(RejectDiagnostics, RefusalUnitsMatchTheLimitTheyWereComparedWith) {
  using lh::direct::RejectUnitsFor;
  const auto imuRot = RejectUnitsFor(lh::direct::kRejectImuRot);
  EXPECT_DOUBLE_EQ(imuRot.scale, lh::kDegreesPerRadian);
  EXPECT_STREQ(imuRot.unit, "deg");
  const auto gravTilt = RejectUnitsFor(lh::direct::kRejectGravTilt);
  EXPECT_STREQ(gravTilt.unit, "deg");
  const auto altRot = RejectUnitsFor(lh::direct::kRejectAltBaseRot);
  EXPECT_STREQ(altRot.unit, "deg");
  const auto altTrans = RejectUnitsFor(lh::direct::kRejectAltBaseTrans);
  EXPECT_DOUBLE_EQ(altTrans.scale, 100.0);
  EXPECT_STREQ(altTrans.unit, "cm");
  const auto gravMag = RejectUnitsFor(lh::direct::kRejectGravMag);
  EXPECT_DOUBLE_EQ(gravMag.scale, 1.0);
  EXPECT_STREQ(gravMag.unit, "m/s2");
  const auto omega = RejectUnitsFor(lh::direct::kRejectOmega);
  EXPECT_DOUBLE_EQ(omega.scale, 1.0);
  EXPECT_STREQ(omega.unit, "rad/s");
}

}  // namespace
