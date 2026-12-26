// Which radio channels each Doorman Dongle hops on, when several run side by side or when the
// user restricts noisy channels.
//
// Two dongles a meter apart drown each other out on a shared channel, so each gets channels of
// its own (a "home", dongle cmd 0x36): fixed blocks to start (DoormanHomes), then adjusted to
// what the dongles measure. Each dongle reports its loss per channel (cmd 0x27) and switches bad
// channels off itself; a dongle left with fewer good channels than it hops on (4) takes a good
// spare from the dongle with the most and gives back its worst. Homes keep their size (the
// firmware's minimum: 8 before 0x0030, 5 before 0x003A, 4 from it).
//
// Users may also configure a global blacklist or per-dongle blacklist/whitelist
// (lh::DoormanChannelPolicy, persisted in settings.json "doormanChannels"). Excluded channels are
// kept out of the dongle's home permanently; whitelisted dongles stay pinned to their chosen mask.
//
// A channel is judged against its dongle's own typical channel, as the firmware does: a dongle
// whose devices are far away loses more everywhere, which isn't the channels' fault.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "lh/session.hpp"

namespace lh::usb {

constexpr int kDoormanChannels = 16;
constexpr int kDoormanMinHomeChannels = 4;   // firmware HOME_MIN_SIZE (cmd 0x36, fw 0x003A+)
// The smallest home a dongle with firmware `fw` takes (cmd 0x36 from 0x002F).
inline int DoormanMinHomeChannels(int fw) { return fw < 0x0030 ? 8 : fw < 0x003A ? 5 : kDoormanMinHomeChannels; }

inline int DoormanHopFreqMHz(int k) { return 2404 + 5 * k; }
inline int DoormanPopcount(uint16_t mask) {
  int n = 0;
  for (int k = 0; k < kDoormanChannels; ++k) n += (mask >> k) & 1;
  return n;
}

// The starting split for `count` dongles, in serial order. One: all 16. Two: the lower and upper
// 8. Three: 5 + 5 + 6 in blocks. More: the three-way split again, shared; with `four` (opt-in,
// DoormanChannelPolicy::fourWaySplit) four get 4 each and more share that split.
std::vector<uint16_t> DoormanHomes(int count, bool four);

// The user restricts no channels (then dongles that can share them out themselves do: link.c home_split).
inline bool DoormanChannelsAutomatic(const DoormanChannelPolicy& p) {
  if (p.globalBlacklist != 0) return false;
  for (const auto& [serial, rule] : p.dongles)
    if (rule.mode != DoormanChannelPolicy::Mode::Auto) return false;
  return true;
}

class DoormanHomePlanner {
 public:
  // Tuning, as the dongle firmware's (link.c): a channel more than kBadPoints over the dongle's
  // typical one is bad; at kEverywherePercent typical loss the link is full, not the channels.
  static constexpr int kKeep = 4;
  static constexpr double kBadPoints = 8, kEverywherePercent = 20;
  static constexpr double kSwapEvery = 30;     // s between changes
  static constexpr double kSettle = 6;         // s after a change before reports count (a new round)
  static constexpr int kReportsNeeded = 3;     // per dongle since the last change

  // User channel policy (default: empty, all 16 channels available). Changing it replans on the
  // next Homes() call.
  void SetPolicy(const DoormanChannelPolicy& policy);
  const DoormanChannelPolicy& Policy() const { return policy_; }
  // The smallest home it hands out, and how many dongles get homes of their own (more share and the
  // driver warns): 4 and 4 with the four-way split, 5 and 3 without.
  int MinHome() const { return policy_.fourWaySplit ? kDoormanMinHomeChannels : 5; }
  int HomesMax() const { return policy_.fourWaySplit ? 4 : 3; }

  // Each dongle's home now, for `dongles` (serials, in the order homes are handed out). A new set
  // of dongles or a policy change replans from scratch.
  std::vector<uint16_t> Homes(const std::vector<std::string>& dongles, double now);
  // A channel report: the mask the dongle hops on and its loss % per channel over its last 2 s
  // round (channels it didn't poll read 0: only those in `mask` count).
  void Observe(const std::string& dongle, uint16_t mask, const std::array<uint8_t, kDoormanChannels>& loss, double now);
  // What the last Homes() call changed ("" nothing), for the log.
  const std::string& Change() const { return change_; }

 private:
  struct Channel {
    double loss = 0;
    bool measured = false;
    bool off = false;   // in its home, switched off by the dongle: it found it bad
  };
  struct Dongle {
    uint16_t home = 0;
    uint16_t allowed = 0xFFFF;   // channels this dongle may use under the current policy
    bool pinned = false;         // whitelist: stays on its mask, excluded from Rebalance()
    std::array<Channel, kDoormanChannels> ch{};
    int reports = 0;    // since the last change
  };
  void PlanFresh(const std::vector<std::string>& dongles);
  double Typical(const Dongle& d) const;
  bool Good(const Dongle& d, int k, double typical) const;
  void Rebalance(double now);

  DoormanChannelPolicy policy_;
  bool policyDirty_ = false;
  std::vector<std::string> order_;
  std::map<std::string, Dongle> dongles_;
  double changedAt_ = -1e300;
  std::string change_;
};

}  // namespace lh::usb
