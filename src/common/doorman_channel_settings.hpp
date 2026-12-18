// Shared JSON persistence for Doorman Dongle channel policies (settings.json "doormanChannels").
// Used by both the OpenVR driver (hot-reloaded every second) and Doorman Dongle Manager.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "lh/session.hpp"
#include "platform/platform.hpp"

namespace lh::doorman_channels {

constexpr int kHopCount = 16;
constexpr int kMinHomeChannels = 5;  // firmware HOME_MIN_SIZE (cmd 0x36, fw 0x0030+)

inline int HopFreqMHz(int k) { return 2404 + 5 * k; }

inline int HopIndexForMHz(int mhz) {
  if (mhz < 2404 || mhz > 2479) return -1;
  const int off = mhz - 2404;
  return (off % 5 == 0) ? off / 5 : -1;
}

inline int Popcount16(uint16_t mask) {
  int n = 0;
  for (int k = 0; k < kHopCount; ++k) n += (mask >> k) & 1;
  return n;
}

inline uint16_t MaskFromMHzArray(const nlohmann::json& arr) {
  if (!arr.is_array()) return 0;
  uint16_t mask = 0;
  for (const auto& v : arr) {
    if (!v.is_number_integer()) continue;
    const int k = HopIndexForMHz(v.get<int>());
    if (k >= 0) mask = uint16_t(mask | (1u << k));
  }
  return mask;
}

inline nlohmann::json MHzArrayFromMask(uint16_t mask) {
  nlohmann::json arr = nlohmann::json::array();
  for (int k = 0; k < kHopCount; ++k)
    if ((mask >> k) & 1) arr.push_back(HopFreqMHz(k));
  return arr;
}

inline DoormanChannelPolicy ParsePolicy(const nlohmann::json& settings) {
  DoormanChannelPolicy policy;
  if (!settings.is_object()) return policy;
  const auto it = settings.find("doormanChannels");
  if (it == settings.end() || !it->is_object()) return policy;
  const nlohmann::json& c = *it;
  if (const auto bl = c.find("blacklist"); bl != c.end()) policy.globalBlacklist = MaskFromMHzArray(*bl);
  if (const auto fw = c.find("fourWaySplit"); fw != c.end() && fw->is_boolean()) policy.fourWaySplit = fw->get<bool>();
  if (const auto stable = c.find("stableMultiReceiver"); stable != c.end() && stable->is_boolean())
    policy.stableMultiReceiver = stable->get<bool>();
  if (const auto t = c.find("tuning"); t != c.end() && t->is_object()) {
    auto clampInt = [&](const char* key, int lo, int hi, int fallback) -> uint8_t {
      const auto jt = t->find(key);
      if (jt == t->end() || !jt->is_number_integer()) return uint8_t(fallback);
      return uint8_t(std::clamp(jt->get<int>(), lo, hi));
    };
    policy.tuning.badPct = clampInt("badLossDelta", 2, 25, 8);
    if (const auto mn = t->find("minChannels"); mn != t->end() && mn->is_number_integer()) {
      const int v = mn->get<int>();
      policy.tuning.minOn = v <= 0 ? 0 : uint8_t(std::clamp(v, 3, kHopCount));
    }
    policy.tuning.everywherePct = clampInt("everywhereLoss", 10, 50, 20);
    if (const auto cb = t->find("cleanBaseline"); cb != t->end() && cb->is_boolean())
      policy.tuning.lowerQuartile = cb->get<bool>();
    if (const auto lm = t->find("lockManual"); lm != t->end() && lm->is_boolean())
      policy.tuning.lockManual = lm->get<bool>();
  }
  if (const auto ds = c.find("dongles"); ds != c.end() && ds->is_object()) {
    for (const auto& [serial, entry] : ds->items()) {
      if (!entry.is_object() || serial.empty()) continue;
      DoormanChannelPolicy::DongleRule rule;
      const std::string mode = entry.value("mode", std::string("auto"));
      if (mode == "whitelist") {
        rule.mode = DoormanChannelPolicy::Mode::Whitelist;
        if (const auto ch = entry.find("channels"); ch != entry.end()) rule.mask = MaskFromMHzArray(*ch);
      } else if (mode == "blacklist") {
        rule.mode = DoormanChannelPolicy::Mode::Blacklist;
        if (const auto ch = entry.find("channels"); ch != entry.end()) rule.mask = MaskFromMHzArray(*ch);
        else if (const auto bl = entry.find("blacklist"); bl != entry.end()) rule.mask = MaskFromMHzArray(*bl);
      } else {
        continue;
      }
      policy.dongles[serial] = rule;
    }
  }
  return policy;
}

inline bool IsDefaultPolicy(const DoormanChannelPolicy& policy) {
  if (policy.globalBlacklist != 0 || policy.fourWaySplit || policy.stableMultiReceiver) return false;
  if (policy.tuning != DoormanChannelPolicy::HopTuning{}) return false;
  for (const auto& [serial, rule] : policy.dongles)
    if (rule.mode != DoormanChannelPolicy::Mode::Auto) return false;
  return true;
}

inline void WritePolicy(nlohmann::json& settings, const DoormanChannelPolicy& policy) {
  if (!settings.is_object()) settings = nlohmann::json::object();
  if (IsDefaultPolicy(policy)) {
    settings.erase("doormanChannels");
    return;
  }
  nlohmann::json obj = nlohmann::json::object();
  if (policy.globalBlacklist != 0) obj["blacklist"] = MHzArrayFromMask(policy.globalBlacklist);
  if (policy.stableMultiReceiver) obj["stableMultiReceiver"] = true;
  if (policy.fourWaySplit) obj["fourWaySplit"] = true;
  if (policy.tuning != DoormanChannelPolicy::HopTuning{}) {
    nlohmann::json t = nlohmann::json::object();
    const auto& tu = policy.tuning;
    if (tu.badPct != 8) t["badLossDelta"] = int(tu.badPct);
    if (tu.minOn != 0) t["minChannels"] = int(tu.minOn);
    if (tu.everywherePct != 20) t["everywhereLoss"] = int(tu.everywherePct);
    if (tu.lowerQuartile) t["cleanBaseline"] = true;
    if (tu.lockManual) t["lockManual"] = true;
    if (!t.empty()) obj["tuning"] = std::move(t);
  }
  nlohmann::json dongles = nlohmann::json::object();
  for (const auto& [serial, rule] : policy.dongles) {
    if (serial.empty() || rule.mode == DoormanChannelPolicy::Mode::Auto) continue;
    const char* mode = rule.mode == DoormanChannelPolicy::Mode::Whitelist ? "whitelist" : "blacklist";
    dongles[serial] = {{"mode", mode}, {"channels", MHzArrayFromMask(rule.mask)}};
  }
  if (!dongles.empty()) obj["dongles"] = std::move(dongles);
  settings["doormanChannels"] = std::move(obj);
}

inline std::filesystem::path DriverSettingsPath() {
  return platform::FsPath(platform::ConfigDirectory() + "/settings.json");
}

inline DoormanChannelPolicy LoadPolicyFromSettings() {
  std::ifstream in(DriverSettingsPath());
  if (!in) return {};
  const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
  return ParsePolicy(j);
}

// Atomically updates "doormanChannels" inside settings.json without touching unrelated settings.
inline bool SavePolicyToSettings(const DoormanChannelPolicy& policy, std::string* error = nullptr) {
  try {
    const auto path = DriverSettingsPath();
    nlohmann::json j = nlohmann::json::object();
    {
      std::ifstream in(path);
      if (in) {
        j = nlohmann::json::parse(in, nullptr, false);
        if (!j.is_object()) {
          if (error) *error = "settings.json isn't valid JSON";
          return false;
        }
      }
    }
    WritePolicy(j, policy);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    auto temp = path;
    temp += ".tmp";
    {
      std::ofstream out(temp);
      out << j.dump(2) << "\n";
      out.close();
      if (!out) {
        if (error) *error = "couldn't write settings.json.tmp";
        return false;
      }
    }
    platform::ReplaceFile(temp, path);
    return true;
  } catch (const std::exception& e) {
    if (error) *error = e.what();
    return false;
  }
}

// Per-hop-channel 2.4 GHz RF congestion metrics derived from the dongle's own cmd 0x22 RSSI scan.
struct HopRfInfo {
  bool valid = false;
  int peakDbm = -100;   // strongest RF in [freq-1, freq+1] MHz
  int avgDbm = -100;    // average RF in [freq-1, freq+1] MHz
  int busyPct = 0;      // max % of scan passes stronger than -75 dBm in [freq-1, freq+1]
  int score = 0;        // 0 (cleanest) .. 100 (most crowded)
  int grade = 0;        // 0 = Clean, 1 = Fair, 2 = Busy, 3 = Crowded
};

inline const char* CongestionWord(int grade) {
  switch (grade) {
    case 0: return "Clean";
    case 1: return "Fair";
    case 2: return "Busy";
    default: return "Crowded";
  }
}

inline HopRfInfo EvaluateHopRf(int hopIndex, const std::vector<uint8_t>& peak, const std::vector<uint8_t>& avg,
                               const std::vector<uint8_t>& busyPct) {
  HopRfInfo out;
  if (hopIndex < 0 || hopIndex >= kHopCount || peak.empty()) return out;
  const int center = 4 + 5 * hopIndex;  // offset from 2400 MHz (4..79)
  int bestPeakMag = 255;
  int avgSum = 0, avgCnt = 0;
  int maxBusy = 0;
  for (int m = std::max(0, center - 1); m <= std::min(int(peak.size()) - 1, center + 1); ++m) {
    if (peak[size_t(m)] != 0xFF) {
      out.valid = true;
      if (peak[size_t(m)] < bestPeakMag) bestPeakMag = peak[size_t(m)];
    }
    if (size_t(m) < avg.size() && avg[size_t(m)] != 0xFF) {
      avgSum += avg[size_t(m)];
      ++avgCnt;
    }
    if (size_t(m) < busyPct.size()) maxBusy = std::max(maxBusy, int(busyPct[size_t(m)]));
  }
  if (!out.valid) return out;
  out.peakDbm = -bestPeakMag;
  out.avgDbm = avgCnt > 0 ? -((avgSum + avgCnt / 2) / avgCnt) : out.peakDbm;
  out.busyPct = maxBusy;
  const double peakNorm = std::clamp((double(out.peakDbm) + 95.0) / 45.0, 0.0, 1.0);
  const double busyNorm = std::clamp(double(out.busyPct) / 100.0, 0.0, 1.0);
  out.score = int(peakNorm * 60.0 + busyNorm * 40.0 + 0.5);
  if (out.peakDbm > -60 || out.busyPct >= 65) out.grade = 3;
  else if (out.peakDbm > -72 || out.busyPct >= 35) out.grade = 2;
  else if (out.peakDbm > -82 || out.busyPct >= 15) out.grade = 1;
  else out.grade = 0;
  return out;
}

// Suggests a clean allowed channel mask from dongle RF scan results: drops Busy/Crowded hops
// while keeping at least `minKeep` (clamped >= kMinHomeChannels) of the cleanest channels.
inline uint16_t PickCleanChannelsFromRf(const std::array<HopRfInfo, kHopCount>& rf, int minKeep = 6) {
  minKeep = std::clamp(minKeep, kMinHomeChannels, kHopCount);
  uint16_t clean = 0;
  for (int k = 0; k < kHopCount; ++k)
    if (!rf[size_t(k)].valid || rf[size_t(k)].grade < 2) clean = uint16_t(clean | (1u << k));
  if (Popcount16(clean) >= minKeep) return clean;
  std::array<int, kHopCount> order{};
  for (int k = 0; k < kHopCount; ++k) order[size_t(k)] = k;
  std::sort(order.begin(), order.end(), [&](int a, int b) {
    if (rf[size_t(a)].score != rf[size_t(b)].score) return rf[size_t(a)].score < rf[size_t(b)].score;
    return a < b;
  });
  uint16_t out = 0;
  for (int i = 0; i < minKeep; ++i) out = uint16_t(out | (1u << order[size_t(i)]));
  return out;
}

// Drops channels in `currentAllowed` whose rolling average loss exceeds `thresholdPct` (worst first),
// stopping before fewer than `minKeep` (clamped >= kMinHomeChannels) remain.
inline uint16_t BlockHighLossChannels(uint16_t currentAllowed, const std::array<float, kHopCount>& avgLoss,
                                      const std::array<uint16_t, kHopCount>& counts, float thresholdPct,
                                      int minKeep = 6) {
  minKeep = std::clamp(minKeep, kMinHomeChannels, kHopCount);
  uint16_t mask = currentAllowed;
  while (Popcount16(mask) > minKeep) {
    int worst = -1;
    for (int k = 0; k < kHopCount; ++k) {
      if (!((mask >> k) & 1) || counts[size_t(k)] < 3 || avgLoss[size_t(k)] <= thresholdPct) continue;
      if (worst < 0 || avgLoss[size_t(k)] > avgLoss[size_t(worst)]) worst = k;
    }
    if (worst < 0) break;
    mask = uint16_t(mask & ~(1u << worst));
  }
  return mask;
}

// Standard 20 MHz 2.4 GHz Wi-Fi channel overlapping Doorman hop k (2404 + 5*k MHz), or "-" for gap channels.
inline const char* WiFiChannelHint(int hopIndex) {
  if (hopIndex >= 0 && hopIndex <= 3) return "Wi-Fi 1";
  if (hopIndex >= 5 && hopIndex <= 8) return "Wi-Fi 6";
  if (hopIndex >= 10 && hopIndex <= 13) return "Wi-Fi 11";
  return "-";
}

struct ChannelDiagInput {
  HopRfInfo rf;
  float avgLossPct = 0.f;
  int peakLossPct = 0;
  int lossSamples = 0;
  int autoDropEvents = 0;
  int autoDropSec = 0;
  int sessionSec = 0;
};

struct ChannelDiagSummary {
  bool valid = false;
  bool hasRf = false;
  bool hasLoss = false;
  bool hasAutoDrop = false;
  int score = 0;           // 0 (cleanest) .. 100 (most congested)
  int grade = 0;           // 0 = Clean, 1 = Fair, 2 = Busy, 3 = Crowded
  bool recommendBlock = false;
};

// Combines dongle RF scan congestion, real tracking packet loss, and firmware adaptive auto-drop
// history collected during a continuous diagnostic session into a per-channel congestion grade.
inline ChannelDiagSummary EvaluateChannelDiag(const ChannelDiagInput& in) {
  ChannelDiagSummary out;
  out.hasRf = in.rf.valid;
  out.hasLoss = in.lossSamples > 0;
  out.hasAutoDrop = in.autoDropEvents > 0 || in.autoDropSec > 0;
  const bool hasReal = out.hasLoss || out.hasAutoDrop;
  if (!out.hasRf && !hasReal) return out;
  out.valid = true;

  if (!hasReal) {
    out.score = std::clamp(in.rf.score, 0, 100);
    out.grade = std::clamp(in.rf.grade, 0, 3);
    out.recommendBlock = out.grade >= 2;
    return out;
  }

  const double avgPart = out.hasLoss ? std::clamp(double(in.avgLossPct) / 15.0 * 60.0, 0.0, 60.0) : 0.0;
  const double peakPart = out.hasLoss ? std::clamp(double(in.peakLossPct) / 30.0 * 15.0, 0.0, 15.0) : 0.0;
  const double denom = double(std::max(1, in.sessionSec));
  const double dropRatio = std::clamp(double(in.autoDropSec) / denom, 0.0, 1.0);
  const double dropPart = std::clamp(double(in.autoDropEvents) * 14.0 + dropRatio * 55.0, 0.0, 50.0);
  const double realScore = std::clamp(avgPart + peakPart + dropPart, 0.0, 100.0);

  if (out.hasRf) {
    const int blended = int(0.65 * realScore + 0.35 * double(in.rf.score) + 0.5);
    const int floorReal = int(realScore * 0.85 + 0.5);
    const int floorRf = int(double(in.rf.score) * 0.75 + 0.5);
    out.score = std::clamp(std::max({blended, floorReal, floorRf}), 0, 100);
  } else {
    out.score = std::clamp(int(realScore + 0.5), 0, 100);
  }

  if (out.score >= 60 || (out.hasLoss && in.avgLossPct >= 14.0f) || in.autoDropEvents >= 3 || dropRatio >= 0.40) {
    out.grade = 3;
  } else if (out.score >= 35 || (out.hasLoss && in.avgLossPct >= 7.0f) || in.autoDropEvents >= 2 || dropRatio >= 0.20) {
    out.grade = 2;
  } else if (out.score >= 15 || (out.hasLoss && in.avgLossPct >= 3.0f) || in.autoDropEvents >= 1) {
    out.grade = 1;
  } else {
    out.grade = 0;
  }
  if (out.hasRf && in.rf.grade == 3 && out.grade < 2) out.grade = 2;
  out.recommendBlock = out.grade >= 2;
  return out;
}

// Builds a recommended allowed channel mask from a diagnostic summary: blocks Busy/Crowded channels
// while preserving untested channels' current state and keeping at least `minKeep` cleanest channels.
inline uint16_t PickRecommendedMaskFromDiag(const std::array<ChannelDiagSummary, kHopCount>& diag,
                                            uint16_t currentAllowed, int minKeep = 6) {
  minKeep = std::clamp(minKeep, kMinHomeChannels, kHopCount);
  uint16_t out = 0;
  for (int k = 0; k < kHopCount; ++k) {
    const bool allow = diag[size_t(k)].valid ? !diag[size_t(k)].recommendBlock : (((currentAllowed >> k) & 1) != 0);
    if (allow) out = uint16_t(out | (1u << k));
  }
  if (Popcount16(out) >= minKeep) return out;
  std::vector<int> blocked;
  for (int k = 0; k < kHopCount; ++k)
    if (!((out >> k) & 1)) blocked.push_back(k);
  std::sort(blocked.begin(), blocked.end(), [&](int a, int b) {
    const int sa = diag[size_t(a)].valid ? diag[size_t(a)].score : 50;
    const int sb = diag[size_t(b)].valid ? diag[size_t(b)].score : 50;
    if (sa != sb) return sa < sb;
    const bool aa = ((currentAllowed >> a) & 1) != 0;
    const bool ab = ((currentAllowed >> b) & 1) != 0;
    if (aa != ab) return aa;
    return a < b;
  });
  for (int k : blocked) {
    if (Popcount16(out) >= minKeep) break;
    out = uint16_t(out | (1u << k));
  }
  return out;
}

}  // namespace lh::doorman_channels
