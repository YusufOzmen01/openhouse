// Which of a Doorman Dongle's devices is doing worse than the rest (dongle manager, Overview: Health).
//
// Each device is judged against the others on the same dongle, over the last half minute: noise in the room hits all
// of them alike and says nothing about one device. What's kept between sessions is how long a device was on, how much
// of that it did worse, and how often it dropped out and came back: one bad evening behind a sofa isn't a bad tracker,
// a third of all its time is.
#pragma once

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace lh::device_health {

struct Sample {
  std::string id;
  bool active = false;
  double loss = -1;      // % of its polls, last second (-1 unknown)
  int rssi = 0;          // dBm at the dongle, 0 unknown
};

struct History {         // saved
  double onSeconds = 0, worseSeconds = 0;
  double dropouts = 0;   // went quiet and came back within kBack: not turned off by hand
};

enum class State { Off, Measuring, Good, WeakSignal, LosingData, OftenWorse, DropsOut };
inline bool Bad(State s) { return s >= State::WeakSignal; }

constexpr double kAverage = 30;        // s the live values are averaged over
constexpr double kBack = 60;           // s
constexpr int kOthers = 3;             // devices on, at least, to compare
constexpr double kLossOver = 4;        // points over the typical device, and twice its loss
constexpr int kRssiUnder = 10;         // dB under the typical device: the reason is its signal
constexpr double kEnough = 600;        // s on before the history says anything
constexpr double kOften = 0.25;        // share of its time it did worse
constexpr double kDropsPerHour = 3;
constexpr double kKeep = 20 * 3600;    // s of history: then all of it is halved, so a cured device recovers

class Tracker {
 public:
  // One dongle's devices, about once a second.
  void Step(const std::vector<Sample>& devices, double now) {
    std::vector<double> loss, rssi;
    for (const auto& s : devices) {
      Live& l = live_[s.id];
      const double dt = l.at < 0 ? 0 : std::clamp(now - l.at, 0.0, 5.0);
      l.at = now;
      if (s.active != l.active) {
        if (s.active && l.quietSince >= 0 && now - l.quietSince <= kBack) history_[s.id].dropouts += 1;
        if (!s.active) l.quietSince = now;
        l.active = s.active;
        l.measured = 0;                // measured anew: joining loses a few
        l.worse = false;
      }
      if (!s.active || s.loss < 0) continue;
      const double a = std::min(1.0, dt / std::max(1.0, std::min(kAverage, l.measured + dt)));
      l.loss = l.measured <= 0 ? s.loss : l.loss + a * (s.loss - l.loss);
      if (s.rssi) l.rssi = l.measured <= 0 || !l.rssi ? s.rssi : l.rssi + a * (s.rssi - l.rssi);
      l.measured += dt > 0 ? dt : 1e-3;
      History& h = history_[s.id];
      h.onSeconds += dt;
      if (l.worse) h.worseSeconds += dt;
      if (h.onSeconds > kKeep) { h.onSeconds /= 2; h.worseSeconds /= 2; h.dropouts /= 2; }
      if (l.measured >= kAverage / 2) { loss.push_back(l.loss); if (l.rssi) rssi.push_back(l.rssi); }
    }
    const bool enough = int(loss.size()) >= kOthers;
    const double typicalLoss = Median(loss), typicalRssi = Median(rssi);
    for (const auto& s : devices) {
      Live& l = live_[s.id];
      l.compared = enough && l.active && l.measured >= kAverage / 2;
      if (!l.compared) { l.worse = false; continue; }
      const double limit = std::max(typicalLoss * 2, typicalLoss + kLossOver);
      l.worse = l.loss > (l.worse ? limit * 0.75 : limit);   // (a bit lower to clear: no flicker)
      l.weak = l.rssi && typicalRssi && l.rssi < typicalRssi - kRssiUnder;
      l.typical = typicalLoss;
    }
  }

  State Of(const std::string& id) const {
    const auto l = live_.find(id);
    const auto h = history_.find(id);
    if (l != live_.end() && l->second.worse) return l->second.weak ? State::WeakSignal : State::LosingData;
    if (h != history_.end() && h->second.onSeconds >= kEnough) {
      if (h->second.dropouts >= 3 && h->second.dropouts * 3600 / h->second.onSeconds >= kDropsPerHour) return State::DropsOut;
      if (h->second.worseSeconds >= kOften * h->second.onSeconds) return State::OftenWorse;
    }
    if (l == live_.end() || !l->second.active) return State::Off;
    return l->second.compared ? State::Good : State::Measuring;
  }
  double Loss(const std::string& id) const { const auto l = live_.find(id); return l != live_.end() && l->second.measured > 0 ? l->second.loss : -1; }
  double TypicalLoss(const std::string& id) const { const auto l = live_.find(id); return l != live_.end() && l->second.compared ? l->second.typical : -1; }
  History Past(const std::string& id) const { const auto h = history_.find(id); return h == history_.end() ? History{} : h->second; }
  void Restore(const std::string& id, const History& h) { history_[id] = h; }
  void Reset(const std::string& id) { history_.erase(id); live_.erase(id); }

 private:
  struct Live {
    double at = -1, measured = 0, loss = 0, rssi = 0, typical = 0, quietSince = -1;
    bool active = false, compared = false, worse = false, weak = false;
  };
  static double Median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[(v.size() - 1) / 2];
  }
  std::map<std::string, Live> live_;
  std::map<std::string, History> history_;
};

}  // namespace lh::device_health
