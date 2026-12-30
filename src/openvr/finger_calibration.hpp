#pragma once
#include <algorithm>
#include <cmath>
#include <string_view>
#include "runtime/finger_reports.hpp"
#include "finger_calibration_protocol.hpp"

namespace lh::openvr {

using FingerValues = std::array<double, 4>;

inline bool UnitReading(double x) { return std::isfinite(x) && x >= 0 && x <= 1; }

struct FingerProfile {
  FingerValues open{}, rest{}, closed{};
  bool operator==(const FingerProfile&) const = default;

  int InvalidFinger(const FingerValues& width = {}) const {
    for (int i = 0; i < 4; ++i)
      if (!UnitReading(open[i]) || !UnitReading(rest[i]) || !UnitReading(closed[i]) ||
          !UnitReading(width[i]) || width[i] > .060000001 ||
          closed[i] - open[i] + 1e-9 < std::max(.20, 5 * width[i]) ||
          rest[i] < open[i] - .060000001 || rest[i] > closed[i] + .060000001) return i;
    return -1;
  }

  std::array<float, 4> Targets(FingerValues p) const {
    std::array<float, 4> result;
    for (int i = 0; i < 4; ++i)
      result[i] = UnitReading(p[i]) ? float(std::clamp((p[i] - open[i]) / (closed[i] - open[i]), 0., 1.)) : 0;
    return result;
  }
};

// Steps 0..2 measure rest, closed, open (in that order). One natural curl per finger from an open hand; each
// curl is followed by an extension/return hold. Neighbor motion is not a failure.
struct FingerCalibration {
  static constexpr int kVerified = finger_calibration_protocol::kVerified;
  FingerProfile candidate;
  FingerValues widths{}, openWidth{}, raw{};
  // Drumming observations are a fit hint only, never persisted as endpoints.
  FingerValues prepLow{1,1,1,1}, prepHigh{};
  size_t prepCount = 0;
  bool preparation = true;
  std::array<float, 4> initial{}, baseline{};
  float peak = 0.f;
  // Verification only: never feed these values back into calibrated endpoints or the solver.
  std::array<float, 4> excursion{};
  std::array<FingerValues, 4> coupling{};
  const char* pendingError = "sparse";
  int pendingFinger = -1;
  int step = 0, failedFinger = -1;
  unsigned neighbours = 0;
  const char* error = "";
  bool baselineReady = false;
  bool measuring = false, haveRaw = false, preview = false, ignoreTriggerTouch = false;
  size_t count = 0;
  double start = 0, first = 0, last = 0, rawTime = 0;
  uint64_t sequence = 0;
  std::array<FingerValues, 1024> samples;
  std::array<double, 1024> times{};

  void Begin(double now) {
    measuring = true;
    error = "";
    failedFinger = -1;
    count = 0;
    baseline = initial;
    preparation = false;
    baselineReady = step < 3 || step >= kVerified ||
        !finger_calibration_protocol::Curl(step) ||
        baseline[finger_calibration_protocol::Finger(step)] <= .45f;
    pendingError = "sparse";
    pendingFinger = -1;
    start = now;
  }

  void Reject(const char* reason, int finger = -1) {
    error = reason;
    failedFinger = finger;
    measuring = false;
  }

  void Tick(double now) {
    if (measuring && now - start >= 4) Reject(pendingError, pendingFinger);
  }

  bool Receive(const runtime::FingerReport& r) {
    if (!std::isfinite(r.time) || r.time < last) return false;
    last = r.time;
    if (r.sequence && r.sequence <= sequence) return true;
    if (r.sequence) {
      sequence = r.sequence;
      raw = r.proximity;
      rawTime = r.time;
      haveRaw = std::all_of(raw.begin(), raw.end(), UnitReading);
      if (preparation && step == 0 && haveRaw) {
        ++prepCount;
        for (int i = 0; i < 4; ++i) {
          prepLow[i] = std::min(prepLow[i], raw[i]);
          prepHigh[i] = std::max(prepHigh[i], raw[i]);
        }
      }
    }
    // Only reference poses use a blind settling period. Verification begins with
    // the movement cue, so early real reports are not lost on quiet controllers.
    if (!measuring || r.time < start || (step < 3 && r.time - start < .3 - 1e-9)) return true;
    if (r.time - start > 4) Reject(pendingError, pendingFinger);
    else if (r.triggerUnknown || !UnitReading(r.trigger)) Reject("trigger");
    else if (r.trigger > .05 || r.click) InvalidPose("trigger");
    else if (r.sequence) {
      // Only A1 reports refresh trigger touch and grip force.
      if (step == 2 && r.triggerTouch && !ignoreTriggerTouch) Reject("trigger");
      else if (!UnitReading(r.grip)) Reject("grip");
      else if (r.grip > .35) InvalidPose("grip");
      else if (!haveRaw || count == samples.size()) Reject("invalid");
      else {
        times[count] = r.time;
        samples[count++] = raw;
        // A sparse verification can use two independent, agreeing observations
        // separated by half a second; reference endpoints still require five.
        const size_t minimum = step < 3 ? 5 : 2;
        if (count >= minimum && r.time - times[0] >= .5 - 1e-9) {
          // Use the most recent window spanning at least half a second, retaining
          // enough distinct reports. Never synthesize samples from cached state.
          size_t from = 0;
          // Preserve the old first stable reference window; only slide if
          // an earlier reference window failed to settle. Verification always slides.
          if (step >= 3 || std::string_view(pendingError) == "unstable")
            while (count - from > minimum && r.time - times[from+1] >= .5 - 1e-9) ++from;
          if (from) {
            std::move(samples.begin()+from, samples.begin()+count, samples.begin());
            std::move(times.begin()+from, times.begin()+count, times.begin());
            count -= from;
          }
          first = times[0];
          Finish();
        }
      }
    }
    return true;
  }

 private:
  void InvalidPose(const char* reason) {
    // Movement immediately after the cue may briefly touch the trigger or
    // squeeze the grip. Discard that entire window; never accept it as data.
    if (step < 3 || step >= kVerified) Reject(reason);
    else {
      count = 0;
      Wait(reason, -1);
    }
  }

  void Wait(const char* reason, int finger) {
    pendingError = reason;
    pendingFinger = finger;
  }

  void Finish() {
    if (step >= kVerified) return Reject("invalid");
    FingerValues median, variation;
    std::array<double, 1024> values;
    auto percentile = [&](double fraction) {
      const double index = fraction * (count - 1);
      return std::lerp(values[size_t(index)], values[size_t(std::ceil(index))], index - std::floor(index));
    };
    for (int i = 0; i < 4; ++i) {
      for (size_t j = 0; j < count; ++j) values[j] = samples[j][i];
      std::sort(values.begin(), values.begin() + count);
      median[i] = percentile(.5);
      variation[i] = count == 2 ? values[1] - values[0] : percentile(.9) - percentile(.1);
      // Endpoint measurements need all channels stable. During verification,
      // only the highlighted finger must be stable; adjacent fingers may move.
      if (variation[i] > .060000001 && (step < 3 || i == finger_calibration_protocol::Finger(step)))
        return Wait("unstable", i);
    }
    if (step < 3) {
      auto next = widths;
      for (int i = 0; i < 4; ++i) next[i] = std::max(next[i], variation[i]);
      if (step == 0) candidate.rest = median;
      if (step == 1) candidate.closed = median;
      if (step == 2) {
        candidate.open = median;
        int bad = candidate.InvalidFinger(next);
        if (bad >= 0) {
          const bool hadRange = prepCount >= 5 &&
              prepHigh[bad] - prepLow[bad] >= .20 &&
              prepHigh[bad] - prepLow[bad] > candidate.closed[bad] - candidate.open[bad] + .08;
          return Reject(hadRange ? "reference" : "range", bad);
        }
        openWidth = variation;
        initial = candidate.Targets(candidate.open);
        coupling = {};
        neighbours = 0;
      }
      if (step != 2) widths = next; // keep rest/closed noise for a targeted open recapture
    } else {
      const int finger = finger_calibration_protocol::Finger(step);
      const auto curl = candidate.Targets(median);
      const double span = candidate.closed[finger] - candidate.open[finger];
      // Signal must exceed both the input's quantization and measured open noise.
      // Keep calibration endpoints independent of verification.
      const float noise = float(std::max(3. / 255., 2 * openWidth[finger]) / span);
      const float minRise = std::max(.23f, noise);
      const float minFall = std::max(.18f, noise);
      const float returnTolerance = std::clamp(std::max(.20f, noise), .20f, .30f);
      if (finger_calibration_protocol::Curl(step)) {
        // Use the previous confirmed relaxed pose. If that finger was still
        // curled, require a stable window, never a single transitional reading.
        // A confirmed lower relaxed pose may also refine the start.
        if (!baselineReady || curl[finger] + .07f < baseline[finger]) {
          if (curl[finger] <= .45f) {
            baseline = initial = curl;
            baselineReady = true;
            count = 0;
            return Wait("curl", finger);
          }
          return Wait("open", finger);
        }
        const float rise = curl[finger] - baseline[finger];
        if (rise < minRise - 1e-6f) return Wait("curl", finger);
        bool wholeHand = true, indistinguishable = true;
        for (int i = 0; i < 4; ++i) {
          if (i == finger) continue;
          const float movement = curl[i] - baseline[i];
          wholeHand &= movement >= std::max(.30f, .75f * rise) - 1e-6f;
          indistinguishable &= movement >= std::max(.18f, .90f * rise) - 1e-6f;
        }
        if (wholeHand || indistinguishable) return Wait("wholeHand", finger);
        for (int i = 0; i < 4; ++i) excursion[i] = curl[i] - baseline[i];
        peak = curl[finger];
        initial = baseline;
      } else {
        const float fall = peak - curl[finger];
        if (fall < minFall - 1e-6f ||
            curl[finger] > std::min(.45f, initial[finger] + returnTolerance) + 1e-6f)
          return Wait("return", finger);
        initial = curl;
        // A stable lower index return is independent evidence that the open
        // reference was too high. Re-measure it; never silently change mapping.
        const double floorMargin = std::max(.04, 2 * openWidth[finger]);
        if (finger == 0 && median[finger] < candidate.open[finger] - floorMargin) {
          step = 2;
          return Reject("openReference", finger);
        }
        for (int i = 0; i < 4; ++i) {
          coupling[finger][i] = excursion[i] / excursion[finger];
          if (std::abs(i - finger) == 1 && std::abs(coupling[finger][i]) > .5)
            neighbours |= 1u << i;
        }
        ++step;
        measuring = false;
        return;
      }
    }
    measuring = false;
    ++step;
  }
};

}  // namespace lh::openvr
