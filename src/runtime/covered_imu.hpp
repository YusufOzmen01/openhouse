// Covered IMU engine: a device whose light is gone (under a blanket) keeps a pose from its IMU alone, starting from
// its last pose and the calibration the optical filter learnt (DeviceTracker's SetHoldDark). Self-contained so the
// covered-device bench (tools/covered_bench) runs the very same code on recorded holds.
#pragma once

#include <Eigen/Dense>
#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>
#include <deque>

namespace lh::runtime {

struct CoveredImuParams {
  bool position = true;        // integrate position (false: held where it was, turned by the gyro)
  bool accCal = false;         // the accelerometer fit learnt while lit (DeviceTracker's AccCalStep): worse than the filter's own
  // zero-velocity detector: gyro energy and accelerometer spread over zvTau
  double zvTau = 0.08, zvGyro = 1.0, zvAcc = 0.3;
  // tilt correction toward gravity at zero velocity (not at rest), and the gyro bias learnt from it
  double tiltTau = 3, tiltGate = 0.005, biasTau = 20;
  bool tiltAtZv = true;
  bool startVel = true;     // start from the velocity the light last had
  bool levelStill = true;   // level toward gravity at rest (3 s)
  bool biasStill = true;    // learn the gyro bias at rest
  double biasZvTau = 0, biasZvGyro = 0.03;  // and at quiet zero-velocity moments (window gyro rms below biasZvGyro rad/s); 0 = off
  // motion segments: kept only if they moved more than max(segMin, segK * a_err T^2 / 2)
  double segAerr = 0.3, segK = 0, segMin = 0;
  double fadeAfter = 0.3, fadeTau = 0.2, maxOffset = 0.75;
  // drift removal: velocity leaks to zero (leakV s) and position back to its anchor (leakP s); 0 = off
  double leakV = 0, leakP = 0;
  bool segAnchor = true;  // an accepted segment moves the anchor
  double segMaxT = 1.0;   // a segment longer than this is drift more than motion: back to where it began
  // world-frame acceleration bias learnt at quiet moments of the hold (R f - g up should be 0 there)
  double wbTau = 0, wbGyro = 0.1, wbAcc = 0.1, wbMax = 0.5;
  double overrunTau = 0.1;
  // centered zero-velocity detection: the core runs `center` s behind, deciding zero velocity from samples on both sides
  // (a smoothed detector fires after the stop, when the device moves again); the output is the core carried forward
  // through the newest samples. 0 = off (the causal detector above)
  double center = 0.05;
  // and the window's mean specific force within zvMag of g (a smooth reversal has low spread but isn't at rest), and in the world
  // within zvRes of g up (a steady push sideways keeps the magnitude; looser: calibration leaves up to ~0.2 m/s^2 at rest)
  double zvMag = 0.1, zvRes = 1.5;
  double zvQuiet = 0.08;  // window gyro rms (rad/s) under which the magnitude test is skipped: a small calibration error fails it at rest
  // soft zero velocity: velocity bleeds off over zvSoft s while it lasts, and the segment ends only once it has lasted zvHold s
  // (slow even motion reads like rest; a short false one shouldn't throw the velocity away). 0 = hard
  // 0.1 / 0.4: on the sleep bench set (testers' recordings) a shift that ends at rest is off 6.5 cm, against 13.4 frozen,
  // and in steady motion (the open-desk sets) it ends no further off than frozen.
  double zvSoft = 0.1, zvHold = 0.4;
};

class CoveredImu {
 public:
  struct Start {
    Eigen::Isometry3d worldFromImu = Eigen::Isometry3d::Identity();
    double x[31] = {};                         // the carried filter state (16..30 used: tilt, g, biases, scales, axes)
    Eigen::Vector3d up = Eigen::Vector3d::UnitY();
    bool accCal = false;
    Eigen::Matrix<double, 3, 4> accD = Eigen::Matrix<double, 3, 4>::Zero();
    Eigen::Vector3d velocity = Eigen::Vector3d::Zero();  // world, at the start
  };

  explicit CoveredImu(const CoveredImuParams& p = {}) : p_(p) {}

  void Begin(const Start& s) {
    s_ = s;
    pose_ = out_ = s.worldFromImu;
    buf_.clear(); core_ = 0;
    anchor_ = pose_.translation();
    const Eigen::Vector3d aa(s.x[28], s.x[29], s.x[30]);
    imuRot_ = aa.norm() > 1e-12 ? Eigen::AngleAxisd(aa.norm(), aa.normalized()).toRotationMatrix() : Eigen::Matrix3d::Identity();
    bias0_ = bias_ = Eigen::Vector3d(s.x[19], s.x[20], s.x[21]);
    up_ = (p_.accCal && s.accCal) ? Eigen::Vector3d::UnitY() : s.up;
    v_.setZero(); fix_.setZero(); accBias_.setZero(); wBias_.setZero(); fMean_.setZero(); restMean_.setZero();
    if (p_.startVel) { v_ = s.velocity; zv_ = s.velocity.norm() < 0.02; } else zv_ = true;
    moving_ = 0; gyroE_ = accE_ = 0; zvRun_ = 0; restT_ = kUnset; rate_.setZero(); still_ = false; quietSince_ = kUnset; lastT_ = kUnset; haveRestMean_ = false;
  }

  // One IMU sample (device time, raw accelerometer m/s^2, raw gyro rad/s, clip bits ax ay az gx gy gz).
  void Step(double t, const Eigen::Vector3d& accel, const Eigen::Vector3d& gyro, unsigned saturated) {
    if (p_.center <= 0) { CoreStep(t, accel, gyro, saturated, -1); out_ = pose_; return; }
    buf_.push_back({t, accel, gyro, saturated});
    // the core takes every sample that has `center` s of newer ones after it
    while (buf_.size() > core_ && buf_[core_].t <= t - p_.center) {
      const auto& c = buf_[core_];
      double ge = 0, n = 0;
      Eigen::Vector3d fs = Eigen::Vector3d::Zero();
      for (const auto& q : buf_) if (std::abs(q.t - c.t) <= p_.center) { fs += Fb(q.a); ++n; }
      const Eigen::Vector3d fm = fs / std::max(1.0, n);
      double av = 0;
      for (const auto& q : buf_) if (std::abs(q.t - c.t) <= p_.center) { ge += Wb(q.g).squaredNorm(); av += (Fb(q.a) - fm).squaredNorm(); }
      ge /= std::max(1.0, n); av /= std::max(1.0, n);
      lastGe_ = ge;
      CoreStep(c.t, c.a, c.g, c.sat, ge < p_.zvGyro * p_.zvGyro && av < p_.zvAcc * p_.zvAcc && (ge < p_.zvQuiet * p_.zvQuiet || std::abs(fm.norm() - s_.x[18]) < p_.zvMag) && (pose_.linear() * fm - s_.x[18] * up_).norm() < p_.zvRes ? 1 : 0);
      ++core_;
    }
    while (core_ > 0 && buf_.front().t < t - 2 * p_.center - 0.05) { buf_.pop_front(); --core_; }
    // output: the core carried through the samples it hasn't taken yet
    out_ = pose_;
    Eigen::Vector3d v = v_;
    double last = lastT_;
    const double g = s_.x[18];
    for (size_t i = core_; i < buf_.size(); ++i) {
      const auto& q = buf_[i];
      const double dt = last == kUnset ? 0 : q.t - last;
      last = q.t;
      if (dt <= 0 || dt > 0.05) continue;
      if (p_.position && !zv_ && !still_) {
        const Eigen::Vector3d a = out_.linear() * Fb(q.a) - g * up_ - wBias_;
        out_.translation() += v * dt + 0.5 * a * dt * dt;
        v += a * dt;
      }
      const Eigen::Vector3d w = Wb(q.g);
      if (w.norm() > 0 && !still_) out_.rotate(Eigen::AngleAxisd(w.norm() * dt, w.normalized()));
    }
    out_.translation() += fix_;
  }

  void CoreStep(double t, const Eigen::Vector3d& accel, const Eigen::Vector3d& gyro, unsigned saturated, int zvOverride) {
    const double dt = lastT_ == kUnset ? 0 : t - lastT_;
    lastT_ = t;
    if (dt <= 0 || dt > 0.25 || (saturated & 0x38)) return;
    const auto& x = s_.x;
    const Eigen::Vector3d f0 = imuRot_.transpose() * Eigen::Vector3d((accel[0] - x[22]) * x[25], (accel[1] - x[23]) * x[26], (accel[2] - x[24]) * x[27]);
    const Eigen::Vector3d f = (p_.accCal && s_.accCal ? Eigen::Vector3d(f0 + s_.accD * Eigen::Vector4d(f0.x(), f0.y(), f0.z(), 1.0)) : f0) - accBias_;
    const double g = x[18];
    const Eigen::Vector3d wb = imuRot_.transpose() * (gyro - bias_);
    Rest(t, accel, gyro);
    // zero-velocity detector
    {
      const double k = std::min(1.0, dt / p_.zvTau);
      if (fMean_.squaredNorm() == 0) fMean_ = f;
      fMean_ += k * (f - fMean_);
      gyroE_ += k * (wb.squaredNorm() - gyroE_);
      accE_ += k * ((f - fMean_).squaredNorm() - accE_);
      zv_ = zvOverride >= 0 ? zvOverride != 0 : gyroE_ < p_.zvGyro * p_.zvGyro && accE_ < p_.zvAcc * p_.zvAcc;
    }
    if (fix_.squaredNorm() > 0) {  // a segment's correction goes in over 0.3 s
      const Eigen::Vector3d step = std::min(1.0, dt / 0.3) * fix_;
      pose_.translation() += step;
      fix_ -= step;
    }
    const bool rest = still_ || zv_;
    if (rest) { if (zvRun_ == 0) { vOn_ = v_; mOn_ = moving_; } zvRun_ += dt; } else zvRun_ = 0;
    const bool soft = p_.zvSoft > 0 && !still_ && zvRun_ < p_.zvHold;
    if (rest && soft) {
      v_ *= std::exp(-dt / p_.zvSoft);
      pose_.translation() += v_ * dt;
    }
    if (rest && !soft) {
      if (p_.zvSoft > 0 && moving_ > 0) { v_ = vOn_; moving_ = mOn_; }
      if (moving_ > 0) {
        const Eigen::Vector3d end = pose_.translation() + fix_ - 0.5 * v_ * moving_;
        const double sigma = 0.5 * p_.segAerr * moving_ * moving_;
        const bool keep = moving_ <= p_.segMaxT && (end - segStart_).norm() > std::max(p_.segMin, p_.segK * sigma);
        fix_ = (keep ? end : segStart_) - pose_.translation();
        if (keep && p_.segAnchor) anchor_ = end;
        moving_ = 0;
      }
      v_.setZero();
    }
    if (p_.leakP > 0) {
      const Eigen::Vector3d pull = (1 - std::exp(-dt / p_.leakP)) * (pose_.translation() + fix_ - anchor_);
      pose_.translation() -= pull;
    }
    if (still_ && f.norm() > 0.5 * g) {  // |f| is g at rest: the bias along gravity's axis
      accBias_ += std::min(1.0, dt / 4) * (f.norm() - g) * f.normalized();
      if (accBias_.norm() > 0.3) accBias_ *= 0.3 / accBias_.norm();
    }
    if (p_.wbTau > 0 && (still_ || (gyroE_ < p_.wbGyro * p_.wbGyro && accE_ < p_.wbAcc * p_.wbAcc))) {
      wBias_ += std::min(1.0, dt / p_.wbTau) * (pose_.linear() * f - g * up_ - wBias_);
      if (wBias_.norm() > p_.wbMax) wBias_ *= p_.wbMax / wBias_.norm();
    }
    if (!rest && p_.position) {
      const Eigen::Vector3d a = pose_.linear() * f - g * up_ - wBias_;
      if (moving_ == 0) segStart_ = pose_.translation() + fix_;
      pose_.translation() += v_ * dt + 0.5 * a * dt * dt;
      v_ += a * dt;
      moving_ += dt;
      if (moving_ > p_.fadeAfter) v_ *= std::exp(-dt / p_.fadeTau);
      if (p_.leakV > 0) v_ *= std::exp(-dt / p_.leakV);
      if (p_.overrunTau > 0 && moving_ > p_.segMaxT) {
        const double k = 1 - std::exp(-dt / p_.overrunTau);
        v_ *= 1 - k;
        pose_.translation() += k * (segStart_ - pose_.translation() - fix_);
      }
      const Eigen::Vector3d off = pose_.translation() - anchor_;
      if (off.norm() > p_.maxOffset) pose_.translation() = anchor_ + off * (p_.maxOffset / off.norm());
    }
    if (!still_ && zv_ && p_.biasZvTau > 0 && lastGe_ < p_.biasZvGyro * p_.biasZvGyro) {
      bias_ += std::min(1.0, dt / p_.biasZvTau) * (gyro - bias_);
      constexpr double kBiasMoveZv = 0.3 * 0.017453292519943295;
      const Eigen::Vector3d moved = bias_ - bias0_;
      if (moved.norm() > kBiasMoveZv) bias_ = bias0_ + moved.normalized() * kBiasMoveZv;
    }
    if (still_) {
      constexpr double kBiasMove = 0.2 * 0.017453292519943295;
      if (p_.biasStill) bias_ += std::min(1.0, dt / 10) * (gyro - bias_);
      const Eigen::Vector3d moved = bias_ - bias0_;
      if (moved.norm() > kBiasMove) bias_ = bias0_ + moved.normalized() * kBiasMove;
      if (p_.levelStill) Level(f, g, dt / 3);
    } else {
      if (wb.norm() > 0) pose_.rotate(Eigen::AngleAxisd(wb.norm() * dt, wb.normalized()));
      if (p_.tiltAtZv && zv_ && std::abs(f.norm() - g) < p_.tiltGate * g) {
        const double step = Level(f, g, dt / p_.tiltTau);
        (void)step;
      }
    }
  }

  const Eigen::Isometry3d& Pose() const { return out_; }
  Eigen::Vector3d Velocity() const { return v_; }
  // Light got through (DeviceTracker's leaked-light path): move a fraction k of the way to where it puts the device.
  void Correct(const Eigen::Isometry3d& target, double k) {
    const Eigen::Vector3d dp = k * (target.translation() - out_.translation());
    pose_.translation() += dp; out_.translation() += dp; anchor_ += dp; segStart_ += dp;
    const Eigen::Quaterniond qo(out_.rotation()), qt(target.rotation());
    const Eigen::Quaterniond dq = qo.slerp(k, qt) * qo.conjugate();
    pose_.linear() = dq * pose_.linear(); out_.linear() = dq * out_.linear();
  }
  bool Still() const { return still_; }
  bool Zv() const { return zv_; }
  double Moving() const { return moving_; }
  double GyroE() const { return std::sqrt(gyroE_); }
  double AccE() const { return std::sqrt(accE_); }

 private:
  struct Raw { double t; Eigen::Vector3d a, g; unsigned sat; };
  Eigen::Vector3d Fb(const Eigen::Vector3d& accel) const {
    const auto& x = s_.x;
    const Eigen::Vector3d f0 = imuRot_.transpose() * Eigen::Vector3d((accel[0] - x[22]) * x[25], (accel[1] - x[23]) * x[26], (accel[2] - x[24]) * x[27]);
    return (p_.accCal && s_.accCal ? Eigen::Vector3d(f0 + s_.accD * Eigen::Vector4d(f0.x(), f0.y(), f0.z(), 1.0)) : f0) - accBias_;
  }
  Eigen::Vector3d Wb(const Eigen::Vector3d& gyro) const { return imuRot_.transpose() * (gyro - bias_); }
  // Turn toward gravity by a fraction k of the tilt (heading kept); at zero velocity also learn the gyro bias.
  double Level(const Eigen::Vector3d& f, double g, double k) {
    (void)g;
    const Eigen::Vector3d up = pose_.linear() * f.normalized(), axis = up.cross(up_);
    if (axis.norm() < 1e-12) return 0;
    const double step = std::min(1.0, k) * std::atan2(axis.norm(), up.dot(up_));
    pose_.linear() = Eigen::AngleAxisd(step, axis.normalized()).toRotationMatrix() * pose_.linear();
    if (!still_ && lastDt_ > 0) {}
    return step;
  }
  // DeviceTracker::TrackStillness with the hold's bias: still after 0.5 s of quiet.
  void Rest(double t, const Eigen::Vector3d& accel, const Eigen::Vector3d& gyro) {
    constexpr double kGyro = 0.015, kAccel = 0.04, kSettle = 0.5;
    const double w = (gyro - bias_).norm();
    // a steady turn slower than the threshold is a slow turn, not rest: the mean rate over 0.5 s over 0.3 deg/s
    const double dt = restT_ == kUnset ? 0 : t - restT_;
    restT_ = t;
    rate_ += std::min(1.0, dt / 0.5) * (gyro - bias_ - rate_);
    const bool turning = rate_.norm() > 0.3 * 0.017453292519943295;
    if (!haveRestMean_) { restMean_ = accel; haveRestMean_ = true; }
    const double a = (accel - restMean_).norm();
    restMean_ += 0.05 * (accel - restMean_);
    const bool quiet = w < kGyro && a < kAccel && !turning, moving = w > 2 * kGyro || a > 2 * kAccel || turning;
    if (moving) { quietSince_ = kUnset; still_ = false; }
    else if (quiet && quietSince_ == kUnset) quietSince_ = t;
    if (quietSince_ != kUnset && t - quietSince_ > kSettle) still_ = true;
  }

  CoveredImuParams p_;
  Start s_;
  Eigen::Isometry3d pose_ = Eigen::Isometry3d::Identity();
  static constexpr double kUnset = -1e300;  // no time yet (device clocks can be negative)
  Eigen::Matrix3d imuRot_ = Eigen::Matrix3d::Identity();
  Eigen::Vector3d anchor_ = Eigen::Vector3d::Zero(), up_ = Eigen::Vector3d::UnitY();
  Eigen::Vector3d bias0_ = Eigen::Vector3d::Zero(), bias_ = Eigen::Vector3d::Zero(), accBias_ = Eigen::Vector3d::Zero();
  Eigen::Vector3d v_ = Eigen::Vector3d::Zero(), fix_ = Eigen::Vector3d::Zero(), segStart_ = Eigen::Vector3d::Zero();
  Eigen::Vector3d fMean_ = Eigen::Vector3d::Zero(), restMean_ = Eigen::Vector3d::Zero(), wBias_ = Eigen::Vector3d::Zero();
  double moving_ = 0, gyroE_ = 0, accE_ = 0, quietSince_ = kUnset, lastT_ = kUnset, lastDt_ = 0;
  bool zv_ = true, still_ = false, haveRestMean_ = false;
  double zvRun_ = 0, mOn_ = 0, lastGe_ = 1, restT_ = kUnset;
  Eigen::Vector3d rate_ = Eigen::Vector3d::Zero();
  Eigen::Vector3d vOn_ = Eigen::Vector3d::Zero();
  std::deque<Raw> buf_;
  size_t core_ = 0;
  Eigen::Isometry3d out_ = Eigen::Isometry3d::Identity();
};

}  // namespace lh::runtime
