#include "tracker_group.hpp"

#include <Eigen/Geometry>
#include <algorithm>
#include <cmath>

namespace lh::runtime {
namespace {
using V = Eigen::Vector3d;
using Q = Eigen::Quaterniond;
using Vec = std::array<double, 3>;
constexpr double kFresh = .030, kStale = .050, kFadeEnd = .100, kBeyondFade = .170, kDeliveryTimeout = 1.;
// Twin p99 to sustained agreement or peer loss was 2.926 s.
constexpr double kAgreement = .060, kReturnCap = 3.;
constexpr double kCorrectionStep = .010, kLead = .002;
constexpr double kGateMetres = .03, kGateDegrees = 5;
// No body mount separates two trackers this far (the largest
// session relearn was 47.2 cm), and a first learn needs common rotation.
constexpr double kMaxSeparation = .8, kFirstLearnDegrees = 10;
constexpr double kDegrees = 57.29577951308232;

V Vector(const Vec& a) { return {a[0], a[1], a[2]}; }
Vec Array(const V& a) { return {a.x(), a.y(), a.z()}; }
Q Rotation(const Pose& a) {
  const auto& q = a.orientation;
  return Q(q[0], q[1], q[2], q[3]).normalized();
}
std::array<double, 4> Quaternion(const Q& q) { return {q.w(), q.x(), q.y(), q.z()}; }
Pose Make(const V& p, const Q& q) { return {Array(p), Quaternion(q)}; }
Pose Compose(const Pose& a, const Pose& b) {
  const Q q = Rotation(a);
  return Make(Vector(a.position) + q * Vector(b.position), q * Rotation(b));
}
Pose Relative(const Pose& a, const Pose& b) {
  const Q q = Rotation(a).conjugate();
  return Make(q * (Vector(b.position) - Vector(a.position)), q * Rotation(b));
}
Vec Blend(const Vec& a, const Vec& b, double t) { return Array((1 - t) * Vector(a) + t * Vector(b)); }
Pose Blend(const Pose& a, const Pose& b, double t) {
  return {Blend(a.position, b.position, t), Quaternion(Rotation(a).slerp(t, Rotation(b)))};
}
Pose Predict(const Pose& pose, const Vec& velocity, const Vec& gyro, double dt) {
  const V w = Vector(gyro);
  Q q = Rotation(pose);
  if (w.squaredNorm() > 1e-16) q = Eigen::AngleAxisd(w.norm() * dt, w.normalized()) * q;
  return Make(Vector(pose.position) + dt * Vector(velocity), q);
}
Pose Predict(const DevicePose& p, double dt) {
  return Predict(p.worldFromImu, p.velocity, p.angularVelocity, dt);
}

bool Usable(const DeviceUpdate& u) {
  return u.connected && u.enabled && u.pose.valid && std::isfinite(u.pose.hostTime);
}

bool Near(const Pose& a, const Pose& b, double metres = kGateMetres, double degrees = kGateDegrees) {
  return (Vector(a.position) - Vector(b.position)).norm() <= metres &&
         Rotation(a).angularDistance(Rotation(b)) * kDegrees <= degrees;
}

bool LimitCorrection(Pose& display, const Pose& predicted, double budget) {
  bool limited = false;
  const V delta = Vector(display.position) - Vector(predicted.position);
  if (delta.norm() > 1.5 * budget + 1e-12) {
    display.position = Array(Vector(predicted.position) + 1.5 * budget * delta.normalized());
    limited = true;
  }
  const Q from = Rotation(predicted);
  const Q to = Rotation(display);
  const double angle = from.angularDistance(to);
  if (angle > 300 / kDegrees * budget + 1e-12) {
    display.orientation = Quaternion(from.slerp((300 / kDegrees * budget) / angle, to));
    limited = true;
  }
  return limited;
}

struct Source {
  Source(const DeviceUpdate& u, double now) {
    if (!Usable(u)) return;
    usable = true;
    const auto& p = u.pose;
    timed = p.hostTime <= now + kLead;
    const double delay = std::max(0., now - p.hostTime);
    age = p.lightAge + delay;
    recent = timed && p.state == TrackingState::Tracking && age <= kStale;
    fresh = recent && age <= kFresh;
    lag = delay <= kStale + 1e-9 ? delay : 0;
    pose = Predict(p, lag);
  }
  Pose pose;
  double lag = 0, age = 0;
  bool usable = false, timed = false, recent = false, fresh = false;
};
}  // namespace

bool ModeGlide::Apply(DeviceUpdate& output, double now, bool fused) {
  if (!Usable(output)) {
    active_ = false;
    lastPoll_ = -1;
    return false;
  }
  now = std::max(now, lastPoll_);
  auto& p = output.pose;
  const double lag = std::clamp(now - p.hostTime, 0., kStale);
  Pose display = Predict(p, lag);
  const bool switching = active_ || (lastPoll_ >= 0 && fused != fused_);
  if (switching) {
    const double dt = now - lastPoll_;
    const Pose predicted = Predict(displayed_, velocity_, gyro_, std::min(dt, kStale));
    // Fused was seeded with this history and spends its own budget.
    active_ = !fused && LimitCorrection(display, predicted, std::min(dt, kCorrectionStep));
    if (active_) {
      p.worldFromImu = Predict(display, p.velocity, p.angularVelocity, -lag);
      p.worldFromHead = Compose(p.worldFromImu, p.imuFromHead);
    }
  }
  displayed_ = display;
  velocity_ = p.velocity;
  gyro_ = p.angularVelocity;
  lastPoll_ = now;
  fused_ = fused;
  return switching;
}

void TrackerGroup::EnterFused(const ModeGlide& host) {
  if (host.lastPoll_ < 0) return;
  // Discard the simulated display error. In particular, a fresh conflict
  // on the switch poll must not pull the host toward Shadow's old B pose.
  published_ = host.displayed_;
  velocity_ = host.velocity_;
  gyro_ = host.gyro_;
  visible_ = pending_ = true;
  held_ = false;
}

void TrackerGroup::Relearn() {
  state_.relearning = true;
  stableSince_ = -1;
}

void TrackerGroup::InvalidateCalibration() {
  // Retain the previous estimate only for the large-change evidence
  // threshold. Keep display history for a bounded handback if B was live.
  reconfirming_ |= state_.learned;
  samples_ = 0;
  state_.confirmed = state_.learned = false;
  state_.relearning |= reconfirming_;
  state_.offset = 0;
  freshSince_ = stableSince_ = -1;
  returnedAt_ = agreeSince_ = -1;
}

// Accumulate relative poses only while the entire run stays close to its
// first observation. A spike cannot become the offset or move a running
// threshold. Weight the mean by the host time between polls.
void TrackerGroup::Observe(const Pose& relative, const Pose& a, const Pose& b, double now, double dt) {
  if (stableSince_ < 0 || !Near(relative, anchor_, .015, 2.5)) {
    anchor_ = candidate_ = relative;
    turnFromA_ = a;
    turnFromB_ = b;
    turnA_ = turnB_ = 0;
    stableSince_ = now;
    observations_ = 1;
    return;
  }
  if (dt <= 0) return;
  ++observations_;
  turnA_ = std::max(turnA_, Rotation(a).angularDistance(Rotation(turnFromA_)) * kDegrees);
  turnB_ = std::max(turnB_, Rotation(b).angularDistance(Rotation(turnFromB_)) * kDegrees);
  const double duration = now - stableSince_;
  candidate_ = Blend(candidate_, relative, dt / (duration + .01));
  const bool large = (state_.learned || reconfirming_) && !Near(candidate_, secondaryFromPrimary_);
  if (duration < (large ? 2. : .5) || observations_ < 12) return;
  // Two still trackers, or one on a desk beside a still wearer, hold any
  // relative pose. Never accept an impossible separation. Without an
  // earlier estimate, also require both members to turn together.
  if (Vector(candidate_.position).norm() > kMaxSeparation) return;
  if (NeedsFirstLearn() && std::min(turnA_, turnB_) < kFirstLearnDegrees) return;
  secondaryFromPrimary_ = candidate_;
  state_.shifted = state_.learned || reconfirming_;
  reconfirming_ = false;
  state_.learned = state_.calibratedNow = true;
  state_.relearning = false;
  stableSince_ = -1;
}

// A reset may complete between host polls. Do not let a learned mount
// stand in for fresh paired evidence across a break in B tracking.
void TrackerGroup::CheckSecondary(const DeviceUpdate& secondary, double now) {
  const auto& s = secondary.pose;
  if (!Usable(secondary) || s.state != TrackingState::Tracking || s.hostTime > now + kLead ||
      s.trackingEpoch != secondaryEpoch_ || s.updates < secondaryUpdates_) {
    samples_ = 0;
    state_.confirmed = false;
    paired_ = false;
  }
  secondaryEpoch_ = s.trackingEpoch;
  secondaryUpdates_ = s.updates;
}

DeviceUpdate TrackerGroup::Present(const DeviceUpdate& primary, const DeviceUpdate& secondary, double now,
                                   bool hidesInvalid, bool settled) {
  now = std::max(lastPoll_, now);
  const double elapsed = lastPoll_ < 0 ? 0 : now - lastPoll_;
  lastPoll_ = now;
  const bool gap = elapsed > kStale;
  const double dt = std::min(elapsed, kStale);
  const double budget = std::min(elapsed, kCorrectionStep);
  const auto& p = primary.pose;
  const auto& s = secondary.pose;
  CheckSecondary(secondary, now);
  const Source a(primary, now), b(secondary, now);
  const bool fresh = a.fresh && b.fresh;
  auto& st = state_;
  st.calibratedNow = st.shifted = st.conflict = st.returning = st.waiting = st.returnTimedOut = false;
  st.distance = st.degrees = -1;

  // Updates carries the revision of the actual pose batch. A later room
  // snapshot can neither delay this edge nor restore eligibility.
  const auto revision = std::max(primary.roomRevision, secondary.roomRevision);
  if (revision != revision_) {
    revision_ = revision;
    samples_ = 0;
    st.confirmed = false;
  }

  // A discontinuity at the last pair's boundary is suspect even in
  // recordings without solver events. Compare B with its own motion,
  // never with a dark primary. Do not project across a host gap.
  if (paired_ && !gap && !a.fresh && b.fresh &&
      !Near(b.pose, Predict(pairedB_, pairedVelocity_, pairedGyro_, dt))) {
    samples_ = 0;
    st.confirmed = false;
  }
  paired_ = fresh;
  if (fresh) {
    pairedB_ = b.pose;
    pairedVelocity_ = s.velocity;
    pairedGyro_ = s.angularVelocity;
  }

  // Bridge short intervals between sweeps for learning only. Fit in B's
  // sample frame so spinning a long arm doesn't bias the offset.
  if (gap || !settled || !a.recent || !b.recent) freshSince_ = stableSince_ = -1;
  const auto relative = [&] { return Relative(s.worldFromImu, Predict(p, a.lag - b.lag)); };
  if (settled && fresh) {
    if (freshSince_ < 0) freshSince_ = now;
    if (!st.learned || st.relearning) Observe(relative(), Predict(p, a.lag - b.lag), s.worldFromImu, now, dt);
  }
  if (fresh && p.hostTime > dateA_ && s.hostTime > dateB_) {
    dateA_ = p.hostTime;
    dateB_ = s.hostTime;
    evidence_[2] = evidence_[1];
    evidence_[1] = evidence_[0];
    evidence_[0] = relative();
    samples_ = std::min(samples_ + 1, evidence_.size());
  }
  Pose back;
  Vec velocity{};
  if (st.learned && b.usable) {
    const V arm = Rotation(s.worldFromImu) * Vector(secondaryFromPrimary_.position);
    velocity = Array(Vector(s.velocity) + Vector(s.angularVelocity).cross(arm));
    back = Predict(Compose(s.worldFromImu, secondaryFromPrimary_), velocity, s.angularVelocity, b.lag);
    if (a.usable) {
      st.distance = (Vector(a.pose.position) - Vector(back.position)).norm();
      st.degrees = Rotation(a.pose).angularDistance(Rotation(back)) * kDegrees;
      st.conflict = fresh && (st.distance > kGateMetres || st.degrees > kGateDegrees);
      // Slow slip only inside the mount gate. A larger shift needs Relearn.
      if (fresh) {
        const Pose measured = relative();
        st.conflict |= !Near(measured, secondaryFromPrimary_);
        if (st.conflict) samples_ = 0;
        if (settled && !st.conflict && !st.relearning && !st.calibratedNow && now - freshSince_ >= .5) {
          secondaryFromPrimary_ = Blend(secondaryFromPrimary_, measured, -std::expm1(-dt / 5));
        }
        st.confirmed = samples_ == evidence_.size() && std::all_of(evidence_.begin(), evidence_.end(),
            [&](const Pose& sample) { return Near(sample, secondaryFromPrimary_); });
      }
    }
    st.offset = Vector(secondaryFromPrimary_.position).norm();
  }

  // The only carrier decision. Report delay or an early date never starts
  // a failover while A is Tracking: A's own pose, stopped at its 50 ms
  // projection, stayed closer than any spare-derived pose on a recorded chest pair. Only a
  // date as far off as the 1 s delivery timeout, which every delivery stall
  // reaches, makes A invalid. The filter leaves Tracking only after 250 ms
  // without light, so also end the fade at 170 ms light age. A coasting pose
  // may keep receiving hits without moving, so time the coast as well.
  if (!a.usable || p.state == TrackingState::Tracking) coastSince_ = -1;
  else if (coastSince_ < 0) coastSince_ = now;
  const bool dark = p.lightAge > kBeyondFade || (coastSince_ >= 0 && now - coastSince_ > kStale);
  const bool wasB = st.secondary != 0;
  const bool outage = !a.usable || std::abs(now - p.hostTime) >= kDeliveryTimeout || dark;
  // Only an existing failover may keep B while A is fresh. Bridge short
  // gaps in A's sweeps on B, but require uninterrupted evidence to release.
  if (!wasB || !b.fresh || outage) returnedAt_ = -1;
  if (returnedAt_ < 0 || gap || !fresh || st.conflict) agreeSince_ = -1;
  if (st.confirmed && wasB && fresh) {
    if (returnedAt_ < 0) returnedAt_ = now;
    if (!st.conflict && agreeSince_ < 0) agreeSince_ = now;
  }
  // A sweep gap breaks agreement, but the ownership clock keeps running.
  if (st.confirmed && returnedAt_ >= 0) {
    const bool agreed = agreeSince_ >= 0 && now - agreeSince_ + 1e-9 >= kAgreement;
    st.returnTimedOut = !agreed && now - returnedAt_ + 1e-9 >= kReturnCap;
    st.waiting = fresh && !agreed && !st.returnTimedOut;
  }
  const bool useB = st.confirmed && b.fresh && !st.returnTimedOut &&
                    (outage || (wasB && !a.fresh) || st.waiting);
  st.primary = !useB && a.usable ? 1 : 0;
  st.secondary = useB ? 1 : 0;
  DeviceUpdate out = primary;
  auto& result = out.pose;
  if (!useB && !a.usable) {
    if (st.learned) {
      // A connected peer with a working clock keeps the group present
      // during joint darkness. Never take motion from that dark peer.
      out.connected |= secondary.connected && secondary.enabled &&
                       s.hostTime <= now + kLead && s.hostTime > now - kFadeEnd;
      result.state = TrackingState::Lost;
      result.result = TrackingResult::RunningOutOfRange;
    }
    result.valid = false;
    result.hostTime = now;
    if (hiddenSince_ < 0) hiddenSince_ = now;
    held_ = out.connected && (held_ || visible_);
    visible_ = pending_ = false;
    returnedAt_ = agreeSince_ = -1;
    return out;
  }

  const bool stop = !useB && (!a.timed || now - p.hostTime >= kStale - 1e-9);
  if (useB) {
    out.connected = result.valid = true;
    result.state = s.state;
    result.result = s.result;
    result.hostTime = s.hostTime;
    result.velocity = velocity;
    result.angularVelocity = s.angularVelocity;
    result.acceleration = s.acceleration;
  } else if (stop) {
    // Don't let a host extrapolate over a broken date. A repeated
    // measurement stops at its bounded projection, without rewinding.
    result.velocity = result.angularVelocity = result.acceleration = {};
  }
  if (!a.fresh && result.hostTime > now) result.hostTime = now;
  const bool repeated = visible_ && stop && !wasB && p.hostTime == lastDate_;
  const bool crossed = repeated && a.timed && !stopped_;
  Pose target = useB ? back : a.pose;
  if (repeated) target = crossed ? Predict(p, kStale) : lastTarget_;
  Pose display = target;
  const double motion = crossed ? std::clamp(lastDate_ + kStale - (now - elapsed), 0., dt)
                                : repeated ? 0. : dt;
  const Pose predicted = Predict(published_, velocity_, gyro_, motion);
  // The cap switches the motion source. It never grants a larger step.
  bool limited = false;
  if (held_) {
    const Pose& start = hidesInvalid ? published_ : lastSample_;
    const bool reanchor = hidesInvalid && hiddenSince_ >= 0 && now - hiddenSince_ + 1e-9 >= .5 &&
                          fresh && st.learned && !st.conflict &&
                          (Vector(start.position) - Vector(target.position)).norm() > .450;
    if (!reanchor) {
      display = start;
      limited = true;
    }
  } else if (visible_ && (useB || pending_ || (!a.fresh && (stop || stopped_)))) {
    // A single host-time budget includes the switch, glide and any
    // catch-up from late reports. Never grant a new budget on a duplicate.
    limited = LimitCorrection(display, predicted, budget);
  }
  hiddenSince_ = -1;
  held_ = false;
  visible_ = true;
  st.returning = limited || st.waiting;
  pending_ = useB || st.returning;
  lastTarget_ = target;
  lastDate_ = useB ? s.hostTime : p.hostTime;
  // Bad dates must not grant host prediction. Distinct IMU reports
  // can still describe the motion between host polls.
  const bool untimed = stop && !repeated && (!a.timed || p.hostTime <= now - kFadeEnd);
  velocity_ = untimed ? p.velocity : result.velocity;
  gyro_ = untimed ? p.angularVelocity : result.angularVelocity;
  stopped_ = stop;
  published_ = display;
  // Keep the actual sample date. Undo only our own display projection.
  // Pure A never makes a round trip through quaternion math.
  if (useB || st.returning || stop) {
    result.worldFromImu = Predict(display, result.velocity, result.angularVelocity, -(useB ? b.lag : a.lag));
    result.worldFromHead = Compose(result.worldFromImu, p.imuFromHead);
  }
  lastSample_ = result.worldFromImu;
  return out;
}

}  // namespace lh::runtime
