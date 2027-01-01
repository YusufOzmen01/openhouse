#include "lighthouse_direct.hpp"
#include <map>

#include <Eigen/Geometry>
#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdio>

#include "lh/angles.hpp"
#include "pose_solver.hpp"
#include "pulse_sorter.hpp"

namespace lh {
namespace {
using namespace direct;

// Each instrument computes all three components together. Emit just the axes
// retained by the saturation checks, in measurement order.
struct ImuAxes {
  int kind;
  int count = 0;
  int axes[3] = {};

  template <typename T>
  void operator()(const T* x, T* out) const {
    T predicted[3];
    if (kind == 0) ImuGyro(x, predicted);
    else ImuAccel(x, predicted);
    for (int i = 0; i < count; ++i) out[i] = predicted[axes[i]];
  }
};

Residual Normalizer() {
  return {1, [](const double* x, double* out) { out[0] = QuaternionNormalizer(x); },
          [](const Jet* x, Jet* out) { out[0] = QuaternionNormalizer(x); }};
}
Eigen::Isometry3d SolverPose(const solver::Pose& p) {
  Eigen::Isometry3d t = Eigen::Isometry3d::Identity();
  t.translation() = Eigen::Vector3d(p.p.data());
  t.linear() = Eigen::Quaterniond(p.q[0], p.q[1], p.q[2], p.q[3]).normalized().toRotationMatrix();
  return t;
}
}  // namespace

LighthouseDirect::LighthouseDirect(TrackedObjectModel model, double opticalTimeout)
    : model_(model.InImuFrame()), opticalTimeout_(opticalTimeout) {
  for (size_t i = 0; i < sensorIndex_.size(); ++i) sensorIndex_[i] = model_.IndexOf(int(i));
  filter_.DefaultState();
  filter_.omegaCorrectionLimit2 = model_.deviceClass == "hmd" ? 304.61741978670864 : 4873.878716587338;
  for (int i = 0; i < 3; ++i) {
    filter_.x[19 + i] = double(float(model_.gyroBias[size_t(i)]));
    filter_.x[22 + i] = double(float(model_.accBias[size_t(i)]));
    filter_.x[25 + i] = double(float(model_.accScale[size_t(i)]));
  }
  for (const auto& a : model_.points) {
    radius_ = std::max(radius_, Eigen::Vector3d(a.data()).norm());
    for (const auto& b : model_.points)
      diameter_ = std::max(diameter_, (Eigen::Vector3d(a.data()) - Eigen::Vector3d(b.data())).norm());
  }
}

void LighthouseDirect::OnBaseConfig(const BaseConfig& config, const BaseDynamicState& dynamic) {
  if (!config.valid || config.serial == 0 || config.cal.size() != 14 || (config.hardwareVersion > 9 && config.model == 1)) return;
  if (!std::all_of(config.cal.begin(), config.cal.end(), [](double v) { return std::isfinite(v); })) return;
  bases_[config.serial] = {config, dynamic};
}

void LighthouseDirect::SetRecordedTilt(uint32_t serial, std::array<double, 2> tilt, double variance) {
  if (serial && std::isfinite(tilt[0]) && std::isfinite(tilt[1]) && std::isfinite(variance) && variance >= 0)
    recordedTilts_[serial] = {tilt, variance};
}

void LighthouseDirect::OnImu(const ImuSample& s) {
  if (!observedTime_ || s.time > *observedTime_) observedTime_ = s.time;
  if (imuDisabled_) return;
  imu_.push_back(s);
  // Bounded pre-bootstrap buffer. Original queue/reset policies are still TODO.
  while (imu_.size() > 2000) imu_.pop_front();
}

int LighthouseDirect::Slot(uint32_t serial) const {
  for (int i = 0; i < 4; ++i) if (serial != 0 && slots_[i] == serial) return i;
  return -1;
}

std::vector<OpticalSample> LighthouseDirect::Gather(const std::vector<OpticalSample>& input) const {
  int counts[2][32]{};
  for (const auto& s : input)
    if (s.sensor >= 0 && s.sensor < 32 && s.axis >= 0 && s.axis < 2) ++counts[s.axis][s.sensor];
  std::vector<OpticalSample> out;
  out.reserve(std::min<size_t>(input.size(), 64));
  for (const auto& s : input) {
    if (s.sensor < 0 || s.sensor >= 32 || s.axis < 0 || s.axis >= 2) continue;
    if (counts[s.axis][s.sensor] != 1 || SensorIndex(s.sensor) < 0) continue;
    if (!(1.0610329539459692e-6 <= s.width && s.width <= 0.00013262911924324613)) continue;
    if (!std::isfinite(s.time) || !std::isfinite(s.angle)) continue;
    out.push_back(s);
  }
  return out;
}

double LighthouseDirect::BaseDistance(const double* state, int slot) const {
  double p[3] = {state[0], state[1], state[2]};
  if (slot > 0) {
    double alt[7], r[3];
    AltBasePose(state, kAltBaseIndex[slot - 1], alt);
    model::QuatRotate(alt + 3, p, r);
    for (int i = 0; i < 3; ++i) p[i] = r[i] + alt[i];
  }
  return std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
}

void LighthouseDirect::FilterOutliers(std::vector<OpticalSample>* samples, double distance) const {
  if (samples->empty()) return;
  const double bound = 2.5 * std::atan2(0.5 * diameter_, std::max(0.0, distance - radius_));
  auto& s = *samples;
  std::sort(s.begin(), s.end(), [](const auto& a, const auto& b) { return a.angle < b.angle; });
  if (s.size() == 2 && bound < s[1].angle - s[0].angle) { s.clear(); return; }
  const double median = s[s.size() / 2].angle;
  while (!s.empty() && bound < s.back().angle - median) s.pop_back();
  const auto first = std::find_if(s.begin(), s.end(), [&](const auto& p) { return median - p.angle < bound; });
  s.erase(s.begin(), first);
}

bool LighthouseDirect::PredictTo(double time) {
  if (time < time_) return false;
  if (imuDisabled_) return true;
  while (!imu_.empty() && imu_.front().time < time) {
    ImuUpdate(imu_.front());
    imu_.pop_front();
  }
  return true;
}

// The filter's own reading of this sample: pushed up hard (kImpactAccel) while it moves down.
bool LighthouseDirect::StopsAFall(const ImuSample& s) const {
  const double* x = filter_.x;
  const auto rotation = [](const Eigen::Vector3d& r) {
    return r.norm() > 1e-12 ? Eigen::AngleAxisd(r.norm(), r.normalized()).toRotationMatrix() : Eigen::Matrix3d(Eigen::Matrix3d::Identity());
  };
  const Eigen::Vector3d gravity = rotation({x[16], 0, x[17]}) * Eigen::Vector3d(0, x[18], 0), up = gravity.normalized();
  const Eigen::Vector3d scaled((s.accel[0] - x[22]) * x[25], (s.accel[1] - x[23]) * x[26], (s.accel[2] - x[24]) * x[27]);
  const Eigen::Vector3d a = Eigen::Quaterniond(x[9], x[10], x[11], x[12]) * (rotation({x[28], x[29], x[30]}).transpose() * scaled) - gravity;
  return Eigen::Vector3d(x[3], x[4], x[5]).dot(up) < 0 && a.dot(up) > kImpactAccel;
}

bool LighthouseDirect::ImuUpdate(const ImuSample& sample) {
  if (!slots_[0]) return false;
  const double dt = sample.time - time_;
  // Not stock: the IMU silent this long (a headset's USB stream stopped ~1 s, now and then) leaves the
  // orientation stale by however far the head turned: gravity then leaked into the acceleration, the
  // velocity grew to 4 m/s, every station's light was refused as contradicting it, and the headset flew
  // off. Reacquired from the light instead (HealthCheck).
  if (dt > kImuGapReset && filter_.updateCount >= 101) imuGap_ = std::max(imuGap_, dt);
  if (!(0 <= dt && dt <= 0.25)) return false;
  auto& residuals = imuResiduals_;
  residuals.clear();
  residuals.reserve(3);
  // Three axes per instrument plus the quaternion normalizer.
  std::array<double, 7> measurements, variances;
  int m = 0;
  filter_.ComputeProcessNoise(dt);
  // Not stock: a saturated accelerometer axis means the device accelerates harder than
  // the IMU can say, by an unknown amount. The prediction is then much less certain than
  // the jerk model thinks, and the gates threw out the light that would correct it: a
  // tracker shaken hard for 7 s (fastmotion4, 70-80 % of samples saturated) flew away 5
  // times; with this, none (fastmotion3: tracking 91 -> 97 %). x10 is the strength: x100
  // was worse on both. Gyro saturation is left alone (it added rotation spikes).
  if (swing_ && (sample.saturated & 0x7)) filter_.Q.topLeftCorner(9, 9) *= kSaturatedJerkScale;
  if (sample.saturated & 0x7) accelClippedAt_ = sample.time;
  if (impactStops_ && (sample.saturated & 0x7) && StopsAFall(sample)) landedAt_ = sample.time;   // for PredictNow
  // Not stock: a device falling when its accelerometer clips was stopped by something (a foot stamping down):
  // the clipped reading says only part of how hard, so the filter kept most of the fall and went on through the
  // floor, 15-60 cm, until the light (2.0 bases: ~60 ms behind) pulled it back over most of a second. Its velocity
  // and acceleration are let go once the clip ends, so the next light sets them (a user's stamping: worst 54 -> 14
  // cm under the floor, none past 15 cm). Swings, shaken devices: no change (their clips are rarely falling ones).
  if (sample.saturated & 0x7) {
    if (!accelClipping_) {
      const double* x = filter_.x;
      const Eigen::Vector3d tilt(x[16], 0, x[17]);
      const Eigen::Vector3d up = tilt.norm() > 1e-12 ? Eigen::Vector3d(Eigen::AngleAxisd(tilt.norm(), tilt.normalized()) * Eigen::Vector3d::UnitY())
                                                     : Eigen::Vector3d::UnitY();
      clipFalling_ = Eigen::Vector3d(x[3], x[4], x[5]).dot(up) < -kClipFallingSpeed;
    }
    accelClipping_ = true;
  } else if (accelClipping_) {
    accelClipping_ = false;
    if (swing_ && clipFalling_)
      for (int i = 3; i < 9; ++i) filter_.P(i, i) += i < 6 ? kClipLetGo * kClipLetGo : 100 * kClipLetGo * kClipLetGo;
  }
  filter_.Predict(dt, dt);
  // Not stock: a saturated axis still says the true value is at least its reading
  // (the range limit), that way. Stock drops it, and the filter, left to the light
  // alone, believed spins of 4500 deg/s (testswing: 27 % of samples saturated).
  // Predicted short of the limit: pulled to it; beyond: nothing to say.
  const bool stockSat = !swing_;
  double predicted[2][3] = {};
  if (sample.saturated && !stockSat) { ImuGyro(filter_.xLin, predicted[0]); ImuAccel(filter_.xLin, predicted[1]); }
  for (int kind = 0; kind < 2; ++kind) {
    ImuAxes active{kind};
    for (int axis = 0; axis < 3; ++axis) {
      const int bit = kind == 0 ? axis + 3 : axis;
      bool bound = false;
      if (sample.saturated & (1u << bit)) {
        if (stockSat) continue;
        const double limit = kind == 0 ? sample.gyro[size_t(axis)] : sample.accel[size_t(axis)];
        if (limit == 0 || predicted[kind][axis] * (limit > 0 ? 1 : -1) >= std::fabs(limit)) continue;
        bound = true;
      }
      active.axes[active.count++] = axis;
      measurements[m] = kind == 0 ? sample.gyro[size_t(axis)] : sample.accel[size_t(axis)];
      variances[m] = bound ? (kind == 0 ? 0.25 : 4.0) : kind == 0 ? 1.6e-5 : (axis == 2 ? 0.003 : 0.0015) * vibrationAccelScale_;
      ++m;
    }
    if (active.count) residuals.push_back({active.count, active, active});
  }
  if (sample.saturated) filter_.flags |= 0x400;
  {
    // Violent: saturated, or near the IMU's limits (Index: 34.9 rad/s, 78 m/s2 per
    // axis). The calibration is held from then until 0.3 s after.
    double g = 0, a = 0;
    for (int i = 0; i < 3; ++i) { g = std::max(g, std::fabs(sample.gyro[size_t(i)])); a = std::max(a, std::fabs(sample.accel[size_t(i)])); }
    if (sample.saturated || g > 25 || a > 60) violentUntil_ = sample.time + 0.3;
    // Not stock: vibration (a controller's haptics held on) shakes some IMUs hard without
    // reaching their limits: the accelerometer jumps 2-4 m/s2 from one sample to the next
    // and its average reads 11-12.5 m/s2, not 9.8. Learned from that, the IMU alignment came
    // out 17-21 deg off within 1.5 s of every reacquire, tracking reset over and over and
    // the controller flew off between. From then until 0.5 s after, gravity and the
    // IMU calibration are held and the accelerometer is trusted 100x less (from the next
    // sample), so the light carries the pose. Vibration is told from a hard swing, which
    // jumps as much per sample, by its roughness: the second difference over the first
    // (both averaged over ~0.25 s) is ~1.9 (the reading flips nearly every sample), a
    // swing's or a stomp's 0.4-1.0. (two controllers' recordings: resets 21/8 and
    // 17 -> 0-1, steps > 5 cm 387/246 and 93 -> 1-43. Held as violent motion instead,
    // frames rejected too: a vibrating pickup in vrchat-01 flew off 4 m. On the jumps
    // alone, without roughness, hard swings jumped twice as often.)
    if (havePrevAccel_ > 1) {
      double d1 = 0, d2 = 0;
      for (int i = 0; i < 3; ++i) {
        const double a = sample.accel[size_t(i)], p = prevAccel_[0][size_t(i)], q = prevAccel_[1][size_t(i)];
        d1 += (a - p) * (a - p);
        d2 += (a - 2 * p + q) * (a - 2 * p + q);
      }
      const double k = std::min(1.0, dt / 0.25);
      accelJitter_ += k * (std::sqrt(d1) - accelJitter_);
      accelRoughness_ += k * (std::sqrt(d2) - accelRoughness_);
      if (accelJitter_ > kVibrationJitter && accelRoughness_ > kVibrationRoughness * accelJitter_)
        vibratingUntil_ = sample.time + 0.5;
    }
    prevAccel_[1] = prevAccel_[0];
    prevAccel_[0] = sample.accel;
    havePrevAccel_ = std::min(havePrevAccel_ + 1, 2);
    const bool vibrating = swing_ && sample.time < vibratingUntil_;
    filter_.holdImuCalibration = vibrating;
    vibrationAccelScale_ = vibrating ? kVibrationAccelScale : 1.0;
    filter_.holdSlowStates = swing_ && sample.time < violentUntil_;
  }
  residuals.push_back(Normalizer());
  measurements[m] = 0; variances[m] = 1e-8;
  ++m;
  Mat& R = imuNoise_;
  R.setZero(m, m);
  for (int i = 0; i < m; ++i) R(i, i) = variances[i];
  filter_.imuUpdate = true;
  const bool updated = filter_.Update(residuals, R, Eigen::Map<Vec>(measurements.data(), m));
  filter_.imuUpdate = false;
  if (!updated) return false;
  // Not stock: blind, the velocity is capped and fades. An IMU clipped by a hard swing (a Vive
  // wand at 2000 deg/s and 8 g in 11 % of its samples) leaves the velocity at 10-17 m/s with
  // no light to correct it, and coasting on that threw the device 2-7 m off, out of bounds,
  // within 0.2-0.5 s. A hand isn't that fast for that long (Beat Saber swings peak at 6-7
  // m/s). From 0.1 s without light (shorter gaps are normal in fast play: capping them made
  // the snap back worse), |v| <= 6 m/s, and it and the acceleration fade with 0.2 s.
  // (wand: fly-aways 3 -> 0; fastmotion*/testswing/spin-01/ms4-01: fly-aways 28 -> 20,
  // jumps > 5 cm 1197 -> 984; fastmotionindex controllers' jumps 296 -> 262; vrchat-01
  // unchanged.)
  if (swing_ && sample.time - lastOpticalTime_ > kBlindAfter && dt > 0) {
    double* v = filter_.x + 3;
    const double speed = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    const double k = (speed > kBlindMaxSpeed ? kBlindMaxSpeed / speed : 1.0) * std::exp(-dt / kBlindFade);
    for (int i = 3; i < 9; ++i) filter_.x[i] *= k;   // velocity and acceleration
  }
  // Not stock: an IMU at rest says the device isn't moving, but a constant velocity doesn't show in it. A
  // foot tracker seen by one 1.0 station (~14 sensor hits) slid at 0.2-0.3 m/s for 16 s while its IMU read
  // still, 5 m away until out of bounds: that station's light alone held its distance poorly. Lit by one
  // station and still for a moment, the velocity and acceleration fade out. (vrchat-01 from 0/60/150 s:
  // out of bounds 87/126/118 -> 65/12/10, jumps > 2 cm 5203/6040/9708 -> 3260/1630/952; with any two
  // stations lit it cost a headset 22 -> 536 jumps, so one station only. fastmotion*, wandfast-01,
  // testswing about unchanged; ms4-01 out of bounds 4 -> 1.)
  int lit = 0;  // stations whose light was used in the last 0.3 s
  for (double used : slotUsed_) lit += used > 0 && sample.time - used < 0.3;
  const bool oneBase = lit <= 1;
  if (swing_ && dt > 0 && oneBase) {
    const auto& g = sample.gyro;
    const auto& a = sample.accel;
    const double turn = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
    const double accel = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    if (turn < kStillGyro && std::fabs(accel - 9.80665) < kStillAccel && !sample.saturated) {
      if (stillSince_ < 0) stillSince_ = sample.time;
      if (sample.time - stillSince_ >= kStillAfter) {
        const double k = std::exp(-dt / kStillFade);
        for (int i = 3; i < 9; ++i) filter_.x[i] *= k;
      }
    } else {
      stillSince_ = -1;
    }
  }
  time_ = sample.time;
  return true;
}

bool LighthouseDirect::CanSwitchPrimary(uint32_t serial) const {
  return calibrationSeen_ && filter_.flags & 0x100;
}

namespace {
// Per-base retry gate for the costly bootstrap fallbacks: due when `wait` has passed
// since `last` (or the clock went back), then doubles `wait` up to `maxWait`.
bool RetryDue(double time, double& last, double& wait, double maxWait) {
  if (wait < 0.25) wait = 0.25;
  if (!(time - last > wait || time < last)) return false;
  last = time;
  wait = std::min(maxWait, wait * 2);
  return true;
}

// 0x35bf00: a primary bootstrap pose (base frame, the base looks down -z) must be
// in front of the base (z <= -0.1 m) and within 7 m (squared distance <= 49).
bool BootstrapPoseInRange(const solver::Pose& pose) {
  const double d2 = pose.p[0] * pose.p[0] + pose.p[1] * pose.p[1] + pose.p[2] * pose.p[2];
  return pose.p[2] <= -0.1 && d2 <= 49.0;
}

// Not in stock: one reflected or partly occluded sensor can keep an otherwise
// good bootstrap from converging forever (live: ~1700 failed attempts with one
// sensor ~2.3 mrad off). When the full set lands on a finite, in-range pose but
// misses the stock convergence test, retry without each sensor in turn and keep
// the best result that converges under the unchanged stock threshold. The
// dropped sensor is removed from `older` too, so the velocity solve matches.
// One solve per sensor (~33 for a headset), so it is rate-limited per base.
solver::Result SolveBootstrap(const TrackedObjectModel& model, const BaseConfig& base,
                              std::vector<OpticalSample>* newer, std::vector<OpticalSample>* older,
                              double time, double& last, double& wait, size_t* tries) {
  solver::Result full = solver::Solve(model, base, *newer);
  if (full.status != 1 || !std::isfinite(full.cost) || !BootstrapPoseInRange(full.pose)) return full;
  std::vector<int> sensors;
  for (const auto& s : *newer)
    if (std::find(sensors.begin(), sensors.end(), s.sensor) == sensors.end()) sensors.push_back(s.sensor);
  if (sensors.size() < 5) return full;  // too few to leave one out safely
  if (!RetryDue(time, last, wait, 2.0)) return full;
  ++*tries;
  solver::Result best;
  int dropped = -1;
  for (int sensor : sensors) {
    std::vector<OpticalSample> subset;
    for (const auto& s : *newer) if (s.sensor != sensor) subset.push_back(s);
    const solver::Result r = solver::Solve(model, base, subset, &full.pose);
    if (r.status == 0 && std::isfinite(r.cost) && BootstrapPoseInRange(r.pose) && (dropped < 0 || r.cost < best.cost)) {
      best = r;
      dropped = sensor;
    }
  }
  if (dropped < 0) return full;
  wait = 0.25;
  auto without = [dropped](std::vector<OpticalSample>* v) {
    v->erase(std::remove_if(v->begin(), v->end(), [dropped](const OpticalSample& s) { return s.sensor == dropped; }), v->end());
  };
  without(newer);
  without(older);
  return best;
}
}  // namespace

bool LighthouseDirect::Bootstrap(const OpticalFrame& frame, const BaseConfig& base) {
  OpticalFrame f = frame;
  f.samples = Gather(frame.samples);
  auto& history = history_[frame.baseSerial];
  history.Append(std::move(f));
  std::vector<OpticalSample> older, newer;
  if (!history.Select(&older, &newer)) return false;
  ++bootstrapAttempts_;
  const double time = newer.front().time + newer.front().width * 0.5;
  if (slots_[0] && CanSwitchPrimary(base.serial)) {
    if (!PredictTo(time)) return false;
    const auto solved = SolveBootstrap(model_, base, &newer, &older, time, lastLeaveOneOut_[base.serial], leaveOneOutWait_[base.serial], &fallbackSolves_);
    if (solved.status != 0 || !std::isfinite(solved.cost) ||
        !std::all_of(solved.pose.p.begin(), solved.pose.p.end(), [](double v) { return std::isfinite(v); }) ||
        !std::all_of(solved.pose.q.begin(), solved.pose.q.end(), [](double v) { return std::isfinite(v); })) return false;
    if (!BootstrapPoseInRange(solved.pose)) return false;
    for (int i = 0; i < 3; ++i) filter_.x[i] = solved.pose.p[size_t(i)];
    for (int i = 0; i < 4; ++i) filter_.x[9 + i] = solved.pose.q[size_t(i)];
    filter_.P.setZero(); filter_.InitialCovariance();
    filter_.flags &= ~8u;
    filter_.rejectCount = 0; filter_.updateCount = 101;
    slots_[0] = base.serial;
    for (int slot = 1; slot < 4; ++slot) {
      slots_[slot] = 0; filter_.altBaseActive[slot - 1] = false;
    }
    filter_.n = 31; calibrationSeen_ = false; ++primarySwitches_;
    time_ = lastOpticalTime_ = time;
    while (!imu_.empty() && imu_.front().time < time) imu_.pop_front();
    return true;
  }
  auto solved = SolveBootstrap(model_, base, &newer, &older, time, lastLeaveOneOut_[base.serial], leaveOneOutWait_[base.serial], &fallbackSolves_);
  // The stock start failed: try every start, backing off from 0.25 s per base (not stock;
  // see solver::SolveMultiStart). An ambiguous fit is not taken.
  if (solved.status == 1 && !slots_[0] && multiStart_) {
    double& wait = multiStartWait_[base.serial];
    // shortcut: each try is 70-140 ms on the USB thread, so a device that never bootstraps
    // (live: an idle original Vive headset) still stalls every device once per 30 s per
    // base; move the solve off the session lock if that hitch matters.
    if (RetryDue(time, lastMultiStart_[base.serial], wait, 30.0)) {
      ++fallbackSolves_;
      bool ambiguous = false;
      std::vector<int> dropped;
      const auto retry = solver::SolveMultiStart(model_, base, newer, &ambiguous, &dropped);
      if (retry.status == 0 && !ambiguous) {
        solved = retry;
        wait = 0.25;
        if (!dropped.empty()) {  // the velocity solve must not see them either
          auto without = [&dropped](std::vector<OpticalSample>* v) {
            v->erase(std::remove_if(v->begin(), v->end(), [&dropped](const OpticalSample& s) {
              return std::find(dropped.begin(), dropped.end(), s.sensor) != dropped.end(); }), v->end());
          };
          without(&newer);
          without(&older);
        }
      }
    }
  }
  if (solved.status != 0 || !std::isfinite(solved.cost) ||
      !std::all_of(solved.pose.p.begin(), solved.pose.p.end(), [](double v) { return std::isfinite(v); }) ||
      !std::all_of(solved.pose.q.begin(), solved.pose.q.end(), [](double v) { return std::isfinite(v); })) {
    return false;
  }
  if (!slots_[0] && !BootstrapPoseInRange(solved.pose)) return false;
  if (slots_[0]) {
    // The original only adds an alternate base via 0x35c330, which requires
    // updateCount > 0x104 (260) and a LighthouseDB sanction. Without the gate the
    // alt slice is seeded far too early and the whole filter diverges.
    if (filter_.updateCount <= 0x104) return false;
    int slot = 1;
    while (slot < 4 && slots_[slot]) ++slot;
    if (slot == 4 || !PredictTo(time)) return false;
    // 0x35c5b0 extrapolates with constant velocity and angular rate only
    // (no acceleration), composing q * exp(0.5 * omega * dt).
    const double* x = filter_.x;
    const double dt = time - time_;
    Eigen::Quaterniond q(x[9], x[10], x[11], x[12]);
    q.normalize();
    const Eigen::Vector3d half = 0.5 * dt * Eigen::Vector3d(x[13], x[14], x[15]);
    const double angle = half.norm();
    Eigen::Quaterniond dq(1, 0, 0, 0);
    if (angle != 0.0) {
      const Eigen::Vector3d v = half * (std::sin(angle) / angle);
      dq = Eigen::Quaterniond(std::cos(angle), v.x(), v.y(), v.z());
    }
    Eigen::Isometry3d current = Eigen::Isometry3d::Identity();
    current.linear() = (q * dq).toRotationMatrix();
    current.translation() = Eigen::Vector3d(x) + dt * Eigen::Vector3d(x + 3);
    const Eigen::Isometry3d transform = SolverPose(solved.pose) * current.inverse();
    const Eigen::AngleAxisd aa(transform.rotation());
    const Eigen::Vector3d rotation = aa.axis() * aa.angle();
    const int idx = kAltBaseIndex[slot - 1];
    for (int i = 0; i < 3; ++i) {
      filter_.x[idx + i] = transform.translation()[i];
      filter_.x[idx + 3 + i] = rotation[i];
    }
    filter_.P.middleRows(idx, 6).setZero(); filter_.P.middleCols(idx, 6).setZero();
    filter_.P.diagonal().segment<3>(idx).setConstant(0.0004);
    filter_.P.diagonal().segment<3>(idx + 3).setConstant(0.0027415567780803775);
    filter_.altBaseActive[slot - 1] = true;
    filter_.altBaseRelearn[slot - 1] = false;
    filter_.n = std::max(filter_.n, idx + 6);
    slots_[slot] = base.serial; ++secondaryBases_;
    slotUsed_[slot] = time;
    return false;  // Added a base, but did not perform a measurement update.
  }
  for (int i = 0; i < 3; ++i) filter_.x[i] = solved.pose.p[size_t(i)];
  for (int i = 0; i < 4; ++i) filter_.x[9 + i] = solved.pose.q[size_t(i)];
  filter_.P.setZero(); filter_.InitialCovariance();
  // 0x350600: interpolate the queued IMU sample at the pose time and correct it
  // with the current gyro bias and the model gyro scale (float math, as original).
  if (!imuDisabled_) {
    for (int i = 0; i < 3; ++i) filter_.P(13 + i, 13 + i) = 1.6e-5;
    if (imu_.size() > 1 && imu_.front().time <= time && time <= imu_.back().time) {
      size_t hi = 1;
      while (hi + 1 < imu_.size() && imu_[hi].time < time) ++hi;
      const auto& a = imu_[hi - 1];
      const auto& b = imu_[hi];
      if (!(a.saturated | b.saturated)) {
        const float f = float((time - a.time) / (b.time - a.time));
        for (int i = 0; i < 3; ++i) {
          const float g = (float(b.gyro[size_t(i)]) - float(a.gyro[size_t(i)])) * f + float(a.gyro[size_t(i)]);
          filter_.x[13 + i] = double((g - float(filter_.x[19 + i])) * float(model_.gyroScale[size_t(i)]));
        }
      }
    }
  }
  const double oldTime = older.front().time + older.front().width * 0.5;
  if (time > oldTime) {
    const auto previous = solver::Solve(model_, base, older, &solved.pose);
    if (previous.status == 0) {
      for (int i = 0; i < 3; ++i) {
        filter_.x[3 + i] = (solved.pose.p[size_t(i)] - previous.pose.p[size_t(i)]) / (time - oldTime);
        filter_.P(3 + i, 3 + i) = 0.0025000000000000005;
      }
    }
  }
  const auto& gravity = bases_.at(base.serial).dynamic.accelDir;
  const Eigen::Vector3d g(gravity[0], gravity[1], gravity[2]);
  if (g.norm() > 0.5) {
    const Eigen::AngleAxisd tilt(Eigen::Quaterniond::FromTwoVectors(Eigen::Vector3d::UnitY(), g));
    filter_.x[16] = tilt.axis().x() * tilt.angle();
    filter_.x[17] = tilt.axis().z() * tilt.angle();
  }
  const auto recorded = recordedTilts_.find(base.serial);
  if (recorded != recordedTilts_.end() && recorded->second.variance < filter_.P(16, 16)) {
    filter_.x[16] = recorded->second.angles[0]; filter_.x[17] = recorded->second.angles[1];
    filter_.P(16, 16) = filter_.P(17, 17) = recorded->second.variance;
  }
  slots_[0] = base.serial; filter_.updateCount = 101; calibrationSeen_ = false;
  time_ = lastOpticalTime_ = time;
  while (!imu_.empty() && imu_.front().time < time) imu_.pop_front();
  return true;
}

// Not stock (rotor_wobble.hpp): what a frame's sorted hits have in common against the predicted state goes
// to their rotor's wobble, as far as the state is known better than the wobble, and comes off the hits.
// z and R are the update's, R already filled in.
//
// The hits' weights stay as they were. At first what was left unsure of the wobble went onto them as scatter
// they share (its variance on every pair of the rotor's rows), which makes a frame's mean count for less:
// by 0.3 mrad while the wobble isn't followed (a fresh pose, thin light), 0.12-0.15 mrad while it is. A
// frame's mean is what holds a pose that little else lights. A 2018 tracker with one rotor's 3-4 sensors a
// frame and a 1.0 station just added had its IMU calibration run off (15 deg) and reset 1 s after its first
// LH1 mode, in 8 replays of 8 with the shared scatter (capped at 0.15 mrad too) and 0 of 9 without. The
// steadiness is all from taking the offset out: still jitter 0.25, 0.23, 0.23 mm (3.0 tracker,
// Knuckles) to 0.16, 0.11, 0.12 with both, 0.17, 0.12, 0.12 without the shared scatter, 0.24, 0.22, 0.21
// with it alone.
void LighthouseDirect::FollowRotorWobble(uint32_t serial, double time, const std::vector<Residual>& residuals,
                                         const std::vector<bool>& sorted, bool referenced, std::vector<double>* z, const Mat& R) {
  std::vector<int> rows;
  for (size_t i = 0; i < sorted.size(); ++i)
    if (sorted[i]) rows.push_back(int(i));
  if (rows.empty()) return;
  // The rotor's wobble already taken off by a device in LH2 mode (kSampleReferenced): nothing to follow. Followed
  // as well, a 2018 tracker lying still had 0.37 mm of still jitter against 0.23 not (0.27 before either), with a
  // follower of their own for such frames too. It starts over where the reference ends.
  if (referenced) {
    wobbles_.erase(serial);
    return;
  }
  RotorWobble& wobble = wobbles_[serial];
  wobble.Predict(time, wobbleSpread_, wobbleMemory_);
  const int n = filter_.n;
  Jet state[kStateSize];
  for (int i = 0; i < kStateSize; ++i) state[i] = Jet(filter_.xLin[i], i);
  std::vector<double> off(rows.size());
  std::vector<Eigen::RowVectorXd> jacobian(rows.size());
  for (size_t k = 0; k < rows.size(); ++k) {
    Jet predicted;
    residuals[size_t(rows[k])].evalJet(state, &predicted);
    off[k] = (*z)[size_t(rows[k])] - predicted.a;
    jacobian[k] = predicted.v.head(n).transpose();
  }
  const std::vector<size_t> common = direct::HitsInCommon(off);
  if (!common.empty()) {
    Eigen::RowVectorXd mean = Eigen::RowVectorXd::Zero(n);
    double sum = 0, scatter = 0;
    for (const size_t k : common) {
      sum += off[k];
      mean += jacobian[k];
      scatter += R(rows[k], rows[k]);
    }
    const double used = double(common.size());
    mean /= used;
    const double pose = (mean * filter_.Ppred.topLeftCorner(n, n) * mean.transpose())(0, 0);
    wobble.Update(sum / used, pose, scatter / (used * used));
  }
  for (const int i : rows) (*z)[size_t(i)] -= wobble.value;
}

bool LighthouseDirect::OpticalUpdate(const OpticalFrame& frame, const BaseConfig& base, int slot, RecoveryEvidence* recovery) {
  return ApplyOpticalResiduals(frame, base, slot, recovery);
}

bool LighthouseDirect::ApplyOpticalResiduals(const OpticalFrame& frame, const BaseConfig& base, int slot, RecoveryEvidence* recovery) {
  double time = std::numeric_limits<double>::infinity();
  for (const auto& s : frame.samples) time = std::min(time, s.time + 0.5 * s.width);
  auto samples = Gather(frame.samples);
  FilterOutliers(&samples, BaseDistance(filter_.x, slot));
  if (samples.empty() || !PredictTo(time)) return false;
  const double dt = std::min(0.25, time - time_);
  filter_.ComputeProcessNoise(dt); filter_.Predict(dt, dt);
  const int alt = slot == 0 ? -1 : kAltBaseIndex[slot - 1];
  std::vector<Residual> residuals;
  std::vector<double> z, facing;
  std::vector<bool> sorted;
  residuals.reserve(samples.size() + 1);
  z.reserve(samples.size() + 1);
  facing.reserve(samples.size());
  sorted.reserve(samples.size());
  bool referenced = false;  // FollowRotorWobble
  // These callbacks run synchronously below. Borrow the model and calibration
  // arrays for the frame instead of copying them into every residual.
  const double* cal = base.cal.data();
  const int baseModel = base.model;
  for (const auto& s : samples) {
    const int idx = SensorIndex(s.sensor);
    const double* point = model_.points[size_t(idx)].data();
    const double offset = s.time + 0.5 * s.width - time;
    const double cos = SensorNormalCosAngle(filter_.xLin, 0.0, point, model_.normals[size_t(idx)].data(), alt);
    if (!(cos >= 0.3)) continue;
    const int axis = s.axis;
    // LH2: a point outside the plane model's domain has no prediction; skip it.
    if (baseModel != 1 && !std::isfinite(SensorAngular(filter_.xLin, offset, point, axis, cal, alt, baseModel)))
      continue;
    const auto angular = [=](const auto* x, auto* r) {
      r[0] = SensorAngular(x, offset, point, axis, cal, alt, baseModel);
    };
    residuals.push_back({1, angular, angular});
    z.push_back(s.angle); facing.push_back(cos);
    sorted.push_back((s.flags2 & kSampleSorted) != 0);
    referenced |= (s.flags2 & kSampleReferenced) != 0;
  }
  // 0x36f740: when every sample fails the facing cutoff it skips the update but
  // still returns PredictTo's result (true); x, P and time are left untouched.
  if (z.empty()) return true;
  const int hits = int(z.size());
  residuals.push_back(Normalizer()); z.push_back(0);
  const int m = int(z.size());
  Mat R = Mat::Zero(m, m);
  R.topLeftCorner(hits, hits).setConstant(1.579136704174297e-10);
  double distance = BaseDistance(filter_.xLin, slot);
  const double inv = distance == 0 ? 1 : 1 / distance;
  const double a = std::atan(inv * 7e-5), b = std::atan(inv * 3e-5);
  const double variance = 1.579136704174297e-10 + 2.2206609902451057e-9 + a * a + b * b + 3.947841760435744e-9;
  for (int i = 0; i < hits; ++i) {
    // Original 0x36f740: for cos < 0.5 add atan()^2; above 0.2 the argument is
    // inv*0.002*3.3333*(0.5-cos), at or below 0.2 it is the constant inv*0.002.
    double grazing = 0;
    if (facing[size_t(i)] < 0.5) {
      const double arg = facing[size_t(i)] > 0.2
                             ? inv * 0.002 * 3.3333333333333335 * (0.5 - facing[size_t(i)])
                             : inv * 0.002;
      grazing = std::atan(arg);
    }
    R(i, i) = variance + grazing * grazing;
    // Not stock (SetMixedLightScatter): light in LH1 mode in a room with both kinds of station.
    if (sorted[size_t(i)]) {
      const double period = frame.averagePeriod > 0 ? frame.averagePeriod : 0.02;
      const double angle = sortedScatter_ * kTwoPi / period;
      R(i, i) += angle * angle;
    } else if (base.model == 1) {
      R(i, i) += lh1Scatter_ * lh1Scatter_;
    }
  }
  R(m - 1, m - 1) = 1e-8;
  if (wobbleSpread_ > 0) FollowRotorWobble(base.serial, time, residuals, sorted, referenced, &z, R);
  // Not stock: right after a reseed (reacquired with a carried calibration, so already
  // at 201 updates) the other bases' light isn't frame-gated: it is what corrects the
  // new pose, and gated, the device tracked from one base on a pose the others never fit
  // until it ran off (fastmotion3 + fastmotion5: fly-aways 6 -> 2; spin-01's jumps > 5 cm
  // 229 -> 258; Beat Saber-like fastmotionindex unchanged). The base it reacquired on
  // stays gated: lifting that too let bad light through (spin-01: 229 -> 344).
  if (imuDisabled_) filter_.holdImuCalibration = true;
  filter_.frameGateOff = slot != 0 && filter_.updateCount < altGateUntil_;
  // Not stock: while the accelerometer clips (and kClippedGateFor after), the prediction falls
  // behind a hard flick by more than the frame gate's 10 cm, and the gate refused the light
  // that would have caught it up: the filter coasted on, ran off and reset. A user's Index
  // controllers clipped at 8 g in 4-9 % of samples, resetting 15 times in 3 minutes; with
  // kClippedGateMove, 5 (fastmotion4 jumps > 5 cm 131 -> 34, fastmotion5 resets 5 -> 3,
  // testswing tracked 29 -> 40 %; wandfast jumps > 5 cm 30 -> 42; fastmotionindex and
  // vrchat-01 unchanged: their accelerometers barely clip). 35 cm gained nothing more and
  // cost jumps; widening it by time refused instead (frames already metres off by then).
  filter_.frameRejectMove = swing_ && time - accelClippedAt_ < kClippedGateFor ? kClippedGateMove : DirectFilter::kFrameRejectMove;
  // Not stock: the frame gate's 10 cm is what one frame can move a device a few ms after the last. After a dark stretch
  // in fast motion (a controller held against another device and shaken: 0.7 s with almost no light) the IMU alone has
  // carried the pose further off than that, and the gate refused every frame that would have caught it up while the
  // pose ran away, until the refused-light reset. The allowance grows with the time since the last light taken, once
  // that is past half a second (against v1.0.5, report replays: resets 21 -> 16; the fast-motion set unchanged.
  // From 0.1 s it did better on the reports, 13, but fast swings' short gaps got through too: fastmotion3 resets
  // 8 -> 13, fastmotion4 coasting 4.8 -> 6.9 %. 0.4 s: 13 but fastmotion3 10; 0.3 s at 0.5 m/s: 16, more coasting).
  // Only the dark counts: with light coming back before that half second and refused, it's the pose that's off, and
  // the reacquire due then finds the right one. A frame that got through the wider gate first called it off, and the
  // wrong pose stayed (upstream issue 354; the pose thrown off in 3024 short dark stretches of the bundled captures:
  // wrong or lost 1863 -> 1758 s).
  const double sinceLight = time - lastOpticalTime_;
  const double dark = refusedSince_ > lastOpticalTime_ ? refusedSince_ - lastOpticalTime_ : sinceLight;
  if (dark > kGapGateAfter) filter_.frameRejectMove = std::max(filter_.frameRejectMove, DirectFilter::kFrameRejectMove + kGapGateGrowth * sinceLight);
  const uint64_t gatedBefore = filter_.gatedRows;
  const bool ok = filter_.Update(residuals, R, Eigen::Map<Vec>(z.data(), m), true);
  filter_.frameGateOff = false;
  if (!ok) {
    const int refused = hits - int(filter_.gatedRows - gatedBefore);
    if (refused >= 4 && refusedSince_ <= lastOpticalTime_) refusedSince_ = time;
    if (recovery) recovery->rejectedRows = refused;
    return false;
  }
  if (recovery) recovery->acceptedRows = hits - int(filter_.gatedRows - gatedBefore);
  if (imuDisabled_) {
    // Without an accelerometer, damp linear acceleration state so alternating rotor sweeps
    // do not ring/overshoot between optical updates.
    for (int i = 6; i < 9; ++i) filter_.x[i] *= 0.5;
  }
  if (hits >= 3) slotUsed_[slot] = time;
  time_ = time;
  const uint64_t before = filter_.updateCount;
  if (hits >= 4) {
    ++filter_.updateCount;
    lastWellLit_ = time;
  }
  if (!imuDisabled_ && before < 201 && filter_.updateCount > 200) {
    // 0x350450: re-seed IMU-parameter variances (diagonal only) at CALIBRATED.
    auto& P = filter_.P;
    P(22, 22) = P(23, 23) = 1.0; P(24, 24) = 4.0;
    for (int i = 25; i < 28; ++i) P(i, i) = 0.0009;
    for (int i = 19; i < 22; ++i) P(i, i) = 0.12184696791468343;
    P(18, 18) = 2.4042596055625e-05;
    for (int i = 28; i < 31; ++i) P(i, i) = 0.0012184696791468343;
  }
  if (hits >= 2) {
    lastOpticalTime_ = time;
    // The recovered "calibrated" boundary is updateCount 200 (0xc8..0xc9 edge).
    if (filter_.updateCount >= 200) calibrationSeen_ = true;
  }
  return true;
}

bool LighthouseDirect::OnFrame(const OpticalFrame& frame) {
  return OnFrame(frame, nullptr);
}

bool LighthouseDirect::OnFrame(const OpticalFrame& frame, RecoveryEvidence* recovery) {
  if (recovery) *recovery = {};
  filter_.flags |= 8;
  const auto base = bases_.find(frame.baseSerial);
  if (base == bases_.end() || !frame.leftSyncIsReal || !frame.rightSyncIsReal) return false;
  const int slot = Slot(frame.baseSerial);
  if (slot >= 0) return OpticalUpdate(frame, base->second.config, slot, recovery);
  if (frame.highFrameJitter) return false;
  return Bootstrap(frame, base->second.config);
}

bool LighthouseDirect::AdvanceInertial(double time) {
  if (!slots_[0] || time <= time_ || time < lastOpticalTime_ + std::max(0.05, 1.1 * sweepInterval_)) return false;
  const double previous = time_;
  PredictTo(time);
  return time_ > previous;
}

std::optional<TrackedPose> LighthouseDirect::Pose() const {
  if (!slots_[0]) return std::nullopt;
  TrackedPose pose;
  pose.time = time_; pose.primaryBase = slots_[0];
  for (int i = 0; i < 3; ++i) {
    pose.pose.position[size_t(i)] = filter_.x[i];
    pose.velocity[size_t(i)] = filter_.x[3 + i];
    pose.angularVelocity[size_t(i)] = filter_.x[13 + i];
  }
  for (int i = 0; i < 4; ++i) pose.pose.orientation[size_t(i)] = filter_.x[9 + i];
  const double age = std::max(time_, observedTime_.value_or(time_)) - lastOpticalTime_;
  pose.status = age > opticalTimeout_ ? TrackingStatus::Lost :
                (age > 0.05 ? TrackingStatus::Inertial : TrackingStatus::Optical);
  pose.opticalUpdates = filter_.updateCount; pose.flags = filter_.flags;
  return pose;
}

LighthouseDirect::Predicted LighthouseDirect::PredictNow() const {
  const double* x = filter_.x;
  Predicted out;
  out.time = time_;
  Eigen::Vector3d p(x[0], x[1], x[2]), v(x[3], x[4], x[5]), w(x[13], x[14], x[15]);
  Eigen::Quaterniond q(x[9], x[10], x[11], x[12]);
  q.normalize();
  if (imuDisabled_) {
    // Advance smoothly to observedTime_ (250 Hz) with damped kinematic extrapolation so
    // UpdateOutput()'s glide smoother runs continuously and SteamVR receives low-offset poses
    // instead of discrete optical bursts with stale poseTimeOffset.
    const double target = observedTime_.value_or(time_);
    const double dt = std::clamp(target - time_, 0.0, 0.08);
    constexpr double kDecayTau = 0.05;
    const double decay = dt > 0 ? std::exp(-dt / kDecayTau) : 1.0;
    const double effDt = dt > 0 ? kDecayTau * (1.0 - decay) : 0.0;
    p += v * effDt;
    const Eigen::Vector3d half = 0.5 * effDt * w;
    const double angle = half.norm();
    if (angle > 0) {
      const Eigen::Vector3d u = half * (std::sin(angle) / angle);
      q = (q * Eigen::Quaterniond(std::cos(angle), u.x(), u.y(), u.z())).normalized();
    }
    v *= decay;
    w *= decay;
    out.time = target > time_ ? target : time_;
    for (int i = 0; i < 3; ++i) { out.p[i] = p[i]; out.v[i] = v[i]; out.w[i] = w[i]; out.a[i] = 0.0; }
    out.q[0] = q.w(); out.q[1] = q.x(); out.q[2] = q.y(); out.q[3] = q.z();
    return out;
  }
  // IMU frame -> body (inverse of the angle-axis x[28..30]), biases, scales, gravity.
  const Eigen::Vector3d imuAA(x[28], x[29], x[30]);
  const Eigen::Matrix3d imuRot = imuAA.norm() > 1e-12 ? Eigen::AngleAxisd(imuAA.norm(), imuAA.normalized()).toRotationMatrix()
                                                         : Eigen::Matrix3d::Identity();
  const Eigen::Vector3d tilt(x[16], 0, x[17]);
  const Eigen::Matrix3d tiltRot = tilt.norm() > 1e-12 ? Eigen::AngleAxisd(tilt.norm(), tilt.normalized()).toRotationMatrix()
                                                       : Eigen::Matrix3d::Identity();
  const Eigen::Vector3d gravity = tiltRot * Eigen::Vector3d(0, x[18], 0);
  double t = time_;
  Eigen::Vector3d lastA(x[6], x[7], x[8]);
  bool landed = false;
  for (const auto& s : imu_) {
    const double dt = s.time - t;
    if (dt <= 0) continue;
    if (dt > 0.05) break;  // a gap: don't integrate across it
    if (!(s.saturated & 0x38)) {
      w = imuRot.transpose() * (Eigen::Vector3d(s.gyro[0], s.gyro[1], s.gyro[2]) - Eigen::Vector3d(x[19], x[20], x[21]));
    }
    // A clipped accelerometer reading is used as it is: it says the device accelerates at
    // least that hard. Replacing the sample with the filter's acceleration (up to 120 ms
    // old) ignored the hard stop at the end of a punch, the hardest acceleration of all,
    // and the output flew on past the stop until the late light pulled it back (a user's
    // Index controller: 10 cm past and back in 65 ms; error while moving p90 96 -> 52 mm).
    Eigen::Vector3d a;
    {
      const Eigen::Vector3d meas(s.accel[0], s.accel[1], s.accel[2]);
      const Eigen::Vector3d scaled((meas[0] - x[22]) * x[25], (meas[1] - x[23]) * x[26], (meas[2] - x[24]) * x[27]);
      a = q * (imuRot.transpose() * scaled) - gravity;
    }
    p += v * dt + 0.5 * a * dt * dt;
    const Eigen::Vector3d before = v;
    v += a * dt;
    // Not stock, trackers only: a landing. A stomp hits ~13 g against the accelerometer's 8 g range for ~16 ms,
    // so the clipped reading takes off only part of the downward speed, and the foot carried on 4-7 cm into the
    // floor until the light (~65 ms late) pulled it back. From a clipped sample pushing up hard (kImpactAccel) while
    // the foot moves down, it sinks no faster than kLandingSink and doesn't rise; sideways motion is kept.
    // Controllers are left out: hands carry on after a clipped flick. A lower threshold catches dance steps.
    // It used to stop dead at that first sample: the rest of the same push, clipped or not, then threw it up, and a
    // real foot sinks on for ~0.1 s (upstream issue 357: 28 of 38 landings over 20 mm too high).
    // Once the filter has taken the landing in (~55 ms), it's no longer among these samples, but the filter still has
    // part of the fall the clipped reading didn't show: the foot sank again, lowest 80-140 ms after it. So for
    // kLandingHold it still sinks no faster than kLandingHoldSink; it may rise. 45 real landings, median largest
    // error: 41 mm stopped dead, 24 without the hold, 17 with it.
    if (impactStops_) {
      const Eigen::Vector3d up = gravity.normalized();
      if (!landed && (s.saturated & 0x7) && before.dot(up) < 0 && a.dot(up) > kImpactAccel) landed = true;
      if (const double u = v.dot(up); !landed && s.time - landedAt_ < kLandingHold && u < -kLandingHoldSink) {
        v += (-kLandingHoldSink - u) * up;
        p += (-kLandingHoldSink - u) * dt * up;   // it began this step falling as fast
      }
      if (landed) {
        const double pushed = std::clamp(v.dot(up), -kLandingSink, 0.0) - v.dot(up);
        v += pushed * up;
        p += 0.5 * pushed * dt * up;   // the way since the last sample too, or each push still lifts it a little
      }
    }
    lastA = a;
    const Eigen::Vector3d half = 0.5 * dt * w;
    const double angle = half.norm();
    Eigen::Quaterniond dq(1, 0, 0, 0);
    if (angle > 0) {
      const Eigen::Vector3d u = half * (std::sin(angle) / angle);
      dq = Eigen::Quaterniond(std::cos(angle), u.x(), u.y(), u.z());
    }
    q = (q * dq).normalized();
    t = s.time;
  }
  out.time = t;
  for (int i = 0; i < 3; ++i) { out.p[i] = p[i]; out.v[i] = v[i]; out.w[i] = w[i]; out.a[i] = lastA[i]; }
  out.q[0] = q.w(); out.q[1] = q.x(); out.q[2] = q.y(); out.q[3] = q.z();
  return out;
}

int LighthouseDirect::ExpectedHits(int sensor, double t, ExpectedHit* out) const {
  // A pose is only worth asking if light has pinned it down lately. A frame of a sensor or two
  // doesn't: on those alone a still headset slid 3 m, refusing what would have held it.
  constexpr double kTooOld = 0.25;
  if (!slots_[0] || observedTime_.value_or(time_) - lastWellLit_ > kTooOld) return 0;
  const int idx = SensorIndex(sensor);
  if (idx < 0) return 0;
  if (expectedFilterTime_ != time_ || (!imu_.empty() && imu_.back().time - expectedTime_ > 0.002)) {
    const Predicted now = PredictNow();
    std::copy(filter_.x, filter_.x + direct::kStateSize, expectedState_);
    for (int i = 0; i < 3; ++i) {
      expectedState_[i] = now.p[i];
      expectedState_[3 + i] = now.v[i];
      expectedState_[6 + i] = now.a[i];
      expectedState_[13 + i] = now.w[i];
    }
    for (int i = 0; i < 4; ++i) expectedState_[9 + i] = now.q[i];
    expectedTime_ = now.time;
    expectedFilterTime_ = time_;
  }
  const double dt = t - expectedTime_;
  if (std::fabs(dt) > 0.1) return 0;
  const auto point = model_.points[size_t(idx)], normal = model_.normals[size_t(idx)];
  // How far the pose may have drifted since light last corrected it: a share of how far it has
  // gone since, as a hard swing runs past what the accelerometer reads.
  constexpr double kShare = 0.5;
  constexpr double kMostWindow = 0.15;  // any wider and a hit often fits more than one station
  const double sinceLight = std::max(0.0, t - time_);
  const double speed = Eigen::Vector3d(expectedState_ + 3).norm();
  const double accel = Eigen::Vector3d(expectedState_ + 6).norm();
  const double adrift = kShare * (speed * sinceLight + 0.5 * accel * sinceLight * sinceLight);
  int n = 0;
  for (int slot = 0; slot < 4; ++slot) {
    if (!slots_[slot]) continue;
    const auto base = bases_.find(slots_[slot]);
    if (base == bases_.end()) continue;
    const int alt = slot == 0 ? -1 : kAltBaseIndex[slot - 1];
    const auto& config = base->second.config;
    const double facing = SensorNormalCosAngle(expectedState_, dt, point.data(), normal.data(), alt);
    double inBase[3];
    SensorInBase(expectedState_, dt, point.data(), alt, inBase);
    const double distance = std::max(0.3, Eigen::Vector3d(inBase).norm());
    for (int axis = 0; axis < 2; ++axis) {
      ExpectedHit& e = out[n++];
      e.base = slots_[slot];
      e.lh2 = config.model != 1;
      e.axis = axis;
      e.angle = SensorAngular(expectedState_, dt, point.data(), axis, config.cal.data(), alt, config.model);
      e.facing = facing > 0 && std::isfinite(e.angle);
      e.window = std::min(kMostWindow, adrift / distance);
    }
  }
  return n;
}

DeviceTrackingInfo LighthouseDirect::Info() const {
  DeviceTrackingInfo info;
  info.configured = true; info.primaryBase = slots_[0];
  info.opticalUpdates = filter_.updateCount; info.bootstrapAttempts = bootstrapAttempts_;
  info.rejectedUpdates = uint64_t(filter_.rejectCount);
  if (auto pose = Pose()) info.status = pose->status;
  return info;
}

std::vector<LighthouseDirect::AltEstimate> LighthouseDirect::AltEstimates() const {
  std::vector<AltEstimate> out;
  for (int slot = 1; slot < 4; ++slot) {
    if (!slots_[slot] || !filter_.altBaseActive[slot - 1]) continue;
    const int idx = kAltBaseIndex[slot - 1];
    double pose[7];
    AltBasePose(filter_.x, idx, pose);
    AltEstimate e;
    e.serial = slots_[slot];
    e.altFromPrimary.linear() = Eigen::Quaterniond(pose[3], pose[4], pose[5], pose[6]).normalized().toRotationMatrix();
    e.altFromPrimary.translation() = Eigen::Vector3d(pose[0], pose[1], pose[2]);
    e.translationVariance = filter_.P.diagonal().segment<3>(idx).sum();
    e.rotationVariance = filter_.P.diagonal().segment<3>(idx + 3).sum();
    out.push_back(e);
  }
  return out;
}

bool LighthouseDirect::SeedPose(const Seed& seed) {
  if (!bases_.count(seed.base)) return false;
  if (seed.carry && !seed.carry->CalibrationHealthy()) return false;
  const Eigen::Quaterniond q(seed.baseFromImu.rotation());
  if (!q.coeffs().allFinite() || !seed.baseFromImu.translation().allFinite()) return false;
  filter_.DefaultState();
  filter_.P.setZero();
  filter_.InitialCovariance();
  if (seed.carry) {
    for (int i = 18; i < 31; ++i) filter_.x[i] = seed.carry->x[i];
    filter_.P.block(18, 18, 13, 13) = seed.carry->P.block(18, 18, 13, 13);
  } else {
    for (int i = 0; i < 3; ++i) {
      filter_.x[19 + i] = double(float(model_.gyroBias[size_t(i)]));
      filter_.x[22 + i] = double(float(model_.accBias[size_t(i)]));
      filter_.x[25 + i] = double(float(model_.accScale[size_t(i)]));
    }
  }
  for (int i = 0; i < 3; ++i) {
    filter_.x[i] = seed.baseFromImu.translation()[i];
    filter_.x[3 + i] = seed.velocity[i];
    filter_.x[13 + i] = seed.angularVelocity[i];
    filter_.P(i, i) = seed.positionVariance;
    filter_.P(3 + i, 3 + i) = seed.velocityVariance;
    if (!imuDisabled_) filter_.P(13 + i, 13 + i) = 1.6e-5;
  }
  filter_.x[9] = q.w(); filter_.x[10] = q.x(); filter_.x[11] = q.y(); filter_.x[12] = q.z();
  for (int i = 9; i < 13; ++i) filter_.P(i, i) = seed.rotationVariance;
  filter_.x[16] = seed.tilt[0]; filter_.x[17] = seed.tilt[1];
  filter_.P(16, 16) = filter_.P(17, 17) = seed.tiltVariance;
  filter_.n = 31; filter_.flags &= ~8u; filter_.rejectCount = 0;
  history_.clear();
  filter_.altBaseActive[0] = filter_.altBaseActive[1] = filter_.altBaseActive[2] = false;
  filter_.updateCount = seed.calibrated ? 201 : 101;
  altGateUntil_ = filter_.updateCount + 100;
  calibrationSeen_ = seed.calibrated;
  slots_[0] = seed.base;
  for (int slot = 1; slot < 4; ++slot) slots_[slot] = 0;
  time_ = lastOpticalTime_ = seed.time;
  lastWellLit_ = seed.time;  // whoever seeded it has just pinned it down
  while (!imu_.empty() && imu_.front().time < seed.time) imu_.pop_front();
  return true;
}

bool LighthouseDirect::AddKnownAltBase(uint32_t serial, const Eigen::Isometry3d& altFromPrimary,
                                       double translationVariance, double rotationVariance, bool lit,
                                       uint32_t* replaced) {
  if (!slots_[0] || Slot(serial) >= 0 || !bases_.count(serial)) return false;
  int slot = 1;
  while (slot < 4 && slots_[slot]) ++slot;
  if (slot == 4) {
    slot = lit ? SlotToGiveUp(slotUsed_, time_) : 0;
    if (slot == 0) return false;
    if (replaced) *replaced = slots_[slot];
    --secondaryBases_;
  }
  const Eigen::AngleAxisd aa(altFromPrimary.rotation());
  const Eigen::Vector3d rotation = aa.axis() * aa.angle();
  const int idx = kAltBaseIndex[slot - 1];
  for (int i = 0; i < 3; ++i) {
    filter_.x[idx + i] = altFromPrimary.translation()[i];
    filter_.x[idx + 3 + i] = rotation[i];
  }
  filter_.P.middleRows(idx, 6).setZero(); filter_.P.middleCols(idx, 6).setZero();
  filter_.P.diagonal().segment<3>(idx).setConstant(std::max(translationVariance / 3, 1e-8));
  filter_.P.diagonal().segment<3>(idx + 3).setConstant(std::max(rotationVariance / 3, 1e-9));
  filter_.altBaseActive[slot - 1] = true;
  filter_.altBaseRelearn[slot - 1] = false;
  filter_.n = std::max(filter_.n, idx + 6);
  slots_[slot] = serial; ++secondaryBases_;
  slotUsed_[slot] = time_;
  return true;
}

bool LighthouseDirect::SetKnownAltBase(uint32_t serial, const Eigen::Isometry3d& altFromPrimary,
                                       double translationVariance, double rotationVariance) {
  const int slot = Slot(serial);
  if (slot <= 0 || !filter_.altBaseActive[slot - 1]) return false;
  const Eigen::AngleAxisd aa(altFromPrimary.rotation());
  const Eigen::Vector3d rotation = aa.axis() * aa.angle();
  const int idx = kAltBaseIndex[slot - 1];
  for (int i = 0; i < 3; ++i) {
    filter_.x[idx + i] = altFromPrimary.translation()[i];
    filter_.x[idx + 3 + i] = rotation[i];
  }
  filter_.P.middleRows(idx, 6).setZero(); filter_.P.middleCols(idx, 6).setZero();
  filter_.P.diagonal().segment<3>(idx).setConstant(std::max(translationVariance / 3, 1e-8));
  filter_.P.diagonal().segment<3>(idx + 3).setConstant(std::max(rotationVariance / 3, 1e-9));
  return true;
}

void LighthouseDirect::SetAltBaseRelearn(uint32_t serial, bool relearn) {
  const int slot = Slot(serial);
  if (slot > 0) filter_.altBaseRelearn[slot - 1] = relearn;
}

std::string LighthouseDirect::HealthCheck(double now) const {
  // 0x358300 with its constants (0x1a99f8, 0x1a9af8, 0x1a9978, 0x351610, 0x1a9688).
  if (filter_.updateCount < 101) return {};
  const double* x = filter_.x;
  char text[160];
  std::string reason;
  if (imuGap_ > 0) {
    std::snprintf(text, sizeof text, "no IMU data for %dms", int(imuGap_ * 1000));
    reason = text;
  } else if (!imuDisabled_ && (std::fabs(x[16]) > 3.9269908169872414 || std::fabs(x[17]) > 3.9269908169872414)) {
    std::snprintf(text, sizeof text, "bad base station orientation ( %.4g, %.4g )", x[16] * kDegreesPerRadian,
                  x[17] * kDegreesPerRadian);
    reason = text;
  } else if (!imuDisabled_ && std::fabs(x[18] - 9.80665) > filter_.gravityTolerance) {
    std::snprintf(text, sizeof text, "unlikely gravity %.3g m/s/s", x[18]);
    reason = text;
  } else if (!imuDisabled_ && x[28] * x[28] + x[29] * x[29] + x[30] * x[30] > 0.06853891945200943) {
    reason = "IMU misalignment unreasonably large";
  } else {
    bool inBounds = false;
    for (int slot = 0; slot < 4 && !inBounds; ++slot) {
      if (!slots_[slot]) continue;
      Eigen::Vector3d p(x[0], x[1], x[2]);
      if (slot > 0 && filter_.altBaseActive[slot - 1]) {
        double alt[7], r[3];
        AltBasePose(x, kAltBaseIndex[slot - 1], alt);
        model::QuatRotate(alt + 3, p.data(), r);
        p = Eigen::Vector3d(r[0] + alt[0], r[1] + alt[1], r[2] + alt[2]);
      }
      inBounds = p.z() <= -0.1 && p.squaredNorm() <= 49.0;
    }
    if (!inBounds) {
      std::snprintf(text, sizeof text, "position out of bounds (%.2f, %.2f, %.2f)", x[0], x[1], x[2]);
      reason = text;
    } else {
      const double w2 = x[13] * x[13] + x[14] * x[14] + x[15] * x[15];
      if (w2 <= filter_.omegaCorrectionLimit2) {
        if (now - lastOpticalTime_ <= 2.0) return {};
        int bases = 0;
        for (uint32_t b : slots_) bases += b != 0;
        if (bases == 1) std::snprintf(text, sizeof text, "no optical samples from base %08X for %dms", slots_[0],
                                      int((now - lastOpticalTime_) * 1000));
        else std::snprintf(text, sizeof text, "no optical samples for %dms", int((now - lastOpticalTime_) * 1000));
        reason = text;
      } else {
        std::snprintf(text, sizeof text, "rotating at %.1f deg/s", std::sqrt(w2) * kDegreesPerRadian);
        reason = text;
      }
    }
  }
  return (filter_.updateCount < 201 ? "Calibration failed: " : "Resetting tracking: ") + reason;
}

}  // namespace lh
