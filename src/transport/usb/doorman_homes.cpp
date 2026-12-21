#include "doorman_homes.hpp"

#include <algorithm>
#include <cstdio>

namespace lh::usb {
namespace {

bool IsDefaultPolicy(const DoormanChannelPolicy& p) {
  if (p.globalBlacklist != 0) return false;
  for (const auto& [serial, rule] : p.dongles)
    if (rule.mode != DoormanChannelPolicy::Mode::Auto) return false;
  return true;
}

// Split the set bits of `pool` (must have >= minHome bits) into `count` contiguous blocks. Disjoint
// when `count * minHome <= popcount(pool)`; otherwise staggered overlapping blocks of size minHome
// strictly within `pool`.
std::vector<uint16_t> SplitPool(uint16_t pool, int count, int minHome) {
  std::vector<uint16_t> out(size_t(count), 0);
  if (count <= 0) return out;
  std::vector<int> bits;
  for (int k = 0; k < kDoormanChannels; ++k)
    if ((pool >> k) & 1) bits.push_back(k);
  const int n = int(bits.size());
  if (n < minHome) return DoormanHomes(count, minHome <= 4);
  if (count == 1) {
    out[0] = pool;
    return out;
  }
  if (n >= count * minHome) {
    const int base = n / count;
    const int rem = n % count;
    int pos = 0;
    for (int i = 0; i < count; ++i) {
      // Extra channels go to the last dongles, matching DoormanHomes(3) = 5 + 5 + 6.
      const int take = base + (i >= count - rem ? 1 : 0);
      uint16_t m = 0;
      for (int j = 0; j < take; ++j) m = uint16_t(m | (1u << bits[size_t(pos++)]));
      out[size_t(i)] = m;
    }
    return out;
  }
  // Fewer clean channels than minHome * count: stay strictly inside `pool` with staggered minHome-channel blocks.
  const int span = n - minHome;
  for (int i = 0; i < count; ++i) {
    const int start = count > 1 ? (i * span) / (count - 1) : 0;
    uint16_t m = 0;
    for (int j = 0; j < minHome; ++j) m = uint16_t(m | (1u << bits[size_t(start + j)]));
    out[size_t(i)] = m;
  }
  return out;
}

}  // namespace

std::vector<uint16_t> DoormanHomes(int count, bool four) {
  static constexpr uint16_t kTwo[] = {0x00FF, 0xFF00}, kThree[] = {0x001F, 0x03E0, 0xFC00},
                            kFour[] = {0x000F, 0x00F0, 0x0F00, 0xF000};
  std::vector<uint16_t> homes;
  for (int i = 0; i < count; ++i)
    homes.push_back(count == 1 ? 0xFFFF : count == 2 ? kTwo[i] : count == 3 || !four ? kThree[i % 3] : kFour[i % 4]);
  return homes;
}

void DoormanHomePlanner::SetPolicy(const DoormanChannelPolicy& policy) {
  if (policy == policy_) return;
  const bool homeChanged = policy.globalBlacklist != policy_.globalBlacklist || policy.dongles != policy_.dongles ||
                           policy.fourWaySplit != policy_.fourWaySplit;
  policy_ = policy;
  if (homeChanged) policyDirty_ = true;
}

void DoormanHomePlanner::PlanFresh(const std::vector<std::string>& dongles) {
  order_ = dongles;
  dongles_.clear();
  if (dongles.empty()) return;

  if (IsDefaultPolicy(policy_)) {
    const auto homes = DoormanHomes(int(dongles.size()), policy_.fourWaySplit);
    for (size_t i = 0; i < dongles.size(); ++i) {
      Dongle& d = dongles_[dongles[i]];
      d.home = homes[i];
      d.allowed = 0xFFFF;
      d.pinned = false;
    }
    return;
  }

  const uint16_t globalAllowed = uint16_t(0xFFFFu & ~policy_.globalBlacklist);
  const int minHome = MinHome();
  const std::string fewer = "fewer than " + std::to_string(minHome) + " channels";
  const uint16_t fallbackGlobal = DoormanPopcount(globalAllowed) >= minHome ? globalAllowed : uint16_t(0xFFFF);
  if (globalAllowed != fallbackGlobal)
    change_ = "global channel blacklist leaves " + fewer + "; ignoring it";

  uint16_t pinnedUnion = 0;
  std::vector<std::string> unpinned;
  for (const std::string& serial : dongles) {
    Dongle& d = dongles_[serial];
    const auto it = policy_.dongles.find(serial);
    if (it != policy_.dongles.end() && it->second.mode == DoormanChannelPolicy::Mode::Whitelist) {
      if (DoormanPopcount(it->second.mask) >= minHome) {
        d.home = it->second.mask;
        d.allowed = it->second.mask;
        d.pinned = true;
        pinnedUnion = uint16_t(pinnedUnion | d.home);
        continue;
      }
      change_ = serial + " channel whitelist has " + fewer + "; using automatic split";
    }
    if (it != policy_.dongles.end() && it->second.mode == DoormanChannelPolicy::Mode::Blacklist) {
      const uint16_t m = uint16_t(0xFFFFu & ~it->second.mask);
      if (DoormanPopcount(m) >= minHome) {
        d.allowed = m;
      } else {
        d.allowed = fallbackGlobal;
        change_ = serial + " channel blacklist leaves " + fewer + "; ignoring it";
      }
    } else {
      d.allowed = fallbackGlobal;
    }
    d.pinned = false;
    unpinned.push_back(serial);
  }

  if (unpinned.empty()) return;

  // Common fast path: every unpinned dongle shares the same allowed mask.
  const uint16_t firstAllowed = dongles_[unpinned[0]].allowed;
  const bool uniformAllowed = std::all_of(unpinned.begin(), unpinned.end(),
                                          [&](const std::string& s) { return dongles_[s].allowed == firstAllowed; });
  if (uniformAllowed) {
    // Prefer channels not already pinned by whitelisted dongles when enough remain.
    const uint16_t freePool = uint16_t(firstAllowed & ~pinnedUnion);
    const uint16_t pool =
        DoormanPopcount(freePool) >= int(unpinned.size()) * minHome ? freePool : firstAllowed;
    const auto homes = SplitPool(pool, int(unpinned.size()), minHome);
    for (size_t i = 0; i < unpinned.size(); ++i) dongles_[unpinned[i]].home = homes[i];
    return;
  }

  // Heterogeneous per-dongle blacklists: satisfy the most constrained dongles first while avoiding
  // overlap with pinned channels and each other whenever enough allowed channels exist.
  std::vector<size_t> idx(unpinned.size());
  for (size_t i = 0; i < idx.size(); ++i) idx[i] = i;
  std::stable_sort(idx.begin(), idx.end(), [&](size_t a, size_t b) {
    return DoormanPopcount(dongles_[unpinned[a]].allowed) < DoormanPopcount(dongles_[unpinned[b]].allowed);
  });

  std::array<int, kDoormanChannels> used{};
  for (int k = 0; k < kDoormanChannels; ++k)
    if ((pinnedUnion >> k) & 1) used[size_t(k)] = 1;

  // Pass 1: give each unpinned dongle at least minHome from its allowed set,
  // preferring unused channels and channels wanted by the fewest other unpinned dongles.
  for (size_t pos = 0; pos < idx.size(); ++pos) {
    Dongle& d = dongles_[unpinned[idx[pos]]];
    std::vector<int> cand;
    for (int k = 0; k < kDoormanChannels; ++k)
      if ((d.allowed >> k) & 1) cand.push_back(k);
    std::sort(cand.begin(), cand.end(), [&](int a, int b) {
      if (used[size_t(a)] != used[size_t(b)]) return used[size_t(a)] < used[size_t(b)];
      int da = 0, db = 0;
      for (size_t q = pos + 1; q < idx.size(); ++q) {
        const uint16_t al = dongles_[unpinned[idx[q]]].allowed;
        da += (al >> a) & 1;
        db += (al >> b) & 1;
      }
      if (da != db) return da < db;
      return a < b;
    });
    for (int j = 0; j < minHome && j < int(cand.size()); ++j) {
      const int k = cand[size_t(j)];
      d.home = uint16_t(d.home | (1u << k));
      used[size_t(k)]++;
    }
  }

  // Pass 2: distribute remaining unused channels to eligible unpinned dongles with the fewest so far.
  for (int k = 0; k < kDoormanChannels; ++k) {
    if (used[size_t(k)] > 0) continue;
    Dongle* best = nullptr;
    int bestCount = kDoormanChannels + 1;
    for (const std::string& serial : unpinned) {
      Dongle& d = dongles_[serial];
      if (!((d.allowed >> k) & 1)) continue;
      const int c = DoormanPopcount(d.home);
      if (c < bestCount) { bestCount = c; best = &d; }
    }
    if (best) {
      best->home = uint16_t(best->home | (1u << k));
      used[size_t(k)]++;
    }
  }
}

std::vector<uint16_t> DoormanHomePlanner::Homes(const std::vector<std::string>& dongles, double now, bool hold) {
  change_.clear();
  if (dongles != order_ || policyDirty_) {
    const bool wasDirty = policyDirty_;
    policyDirty_ = false;
    PlanFresh(dongles);
    changedAt_ = now;
    if (wasDirty && change_.empty() && !dongles.empty())
      change_ = IsDefaultPolicy(policy_) && !policy_.fourWaySplit ? "channel policy reset to automatic" : "channel policy applied";
  } else if (!hold && dongles.size() >= 2 && now - changedAt_ >= kSwapEvery) {
    int unpinnedCount = 0;
    for (const auto& s : order_) unpinnedCount += !dongles_[s].pinned;
    if (unpinnedCount >= 2 && unpinnedCount <= HomesMax()) Rebalance(now);
  }
  std::vector<uint16_t> out;
  for (const auto& s : order_) out.push_back(dongles_[s].home);
  return out;
}

void DoormanHomePlanner::Observe(const std::string& dongle, uint16_t mask, const std::array<uint8_t, kDoormanChannels>& loss,
                                 double now) {
  const auto it = dongles_.find(dongle);
  if (it == dongles_.end() || now - changedAt_ < kSettle) return;
  Dongle& d = it->second;
  if (!mask || (mask & ~d.home)) return;   // from before its home changed
  for (int k = 0; k < kDoormanChannels; ++k) {
    if (!((d.home >> k) & 1)) continue;
    Channel& c = d.ch[size_t(k)];
    c.off = !((mask >> k) & 1);
    if (c.off) continue;
    c.loss = c.measured ? 0.7 * c.loss + 0.3 * loss[size_t(k)] : loss[size_t(k)];
    c.measured = true;
  }
  ++d.reports;
}

// The lower median (or lower quartile when cleanBaseline is set) of the channels it hops on,
// matching the firmware's baseline rule.
double DoormanHomePlanner::Typical(const Dongle& d) const {
  std::vector<double> v;
  for (int k = 0; k < kDoormanChannels; ++k) {
    const Channel& c = d.ch[size_t(k)];
    if ((d.home >> k) & 1 && c.measured && !c.off) v.push_back(c.loss);
  }
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  return policy_.tuning.lowerQuartile ? v[(v.size() - 1) / 4] : v[(v.size() - 1) / 2];
}

bool DoormanHomePlanner::Good(const Dongle& d, int k, double typical) const {
  const Channel& c = d.ch[size_t(k)];
  return (d.home >> k) & 1 && c.measured && !c.off && c.loss <= typical + double(policy_.tuning.badPct);
}

void DoormanHomePlanner::Rebalance(double now) {
  if (policy_.tuning.lockManual) return;
  struct View { Dongle* d; const std::string* serial; double typical; std::vector<int> good; };
  std::vector<View> views;
  for (const auto& s : order_) {
    Dongle& d = dongles_[s];
    if (d.pinned) continue;
    if (d.reports < kReportsNeeded) return;   // not everyone has measured its home yet
    View v{&d, &s, Typical(d), {}};
    if (v.typical >= double(policy_.tuning.everywherePct)) continue;   // loss everywhere: the link is full, more channels won't help
    for (int k = 0; k < kDoormanChannels; ++k)
      if (Good(d, k, v.typical)) v.good.push_back(k);
    // Best first: what it keeps hopping on are its first kKeep.
    std::sort(v.good.begin(), v.good.end(), [&](int a, int b) { return d.ch[size_t(a)].loss < d.ch[size_t(b)].loss; });
    views.push_back(std::move(v));
  }
  View* needy = nullptr;
  View* donor = nullptr;
  for (auto& v : views) {
    if (int(v.good.size()) < kKeep && (!needy || v.good.size() < needy->good.size())) needy = &v;
    if (int(v.good.size()) > kKeep && (!donor || v.good.size() > donor->good.size())) donor = &v;
  }
  if (!needy || !donor || needy == donor) return;
  // The needy dongle takes the donor's channel at the border between their homes: the border moves, the homes
  // stay blocks apart from each other. Swapping a bad channel back instead put it among the donor's, and dongles
  // side by side deafen each other on neighbouring channels (one's POLL, centimetres away, swamps the other's
  // receiver while it listens for a far device): 00FF/FF00 became 21DD/DE22 that way, at 30-40% loss. Its own
  // bad channels stay in its home; its hopping leaves them out.
  int gift = -1;
  for (int k = 0; k < kDoormanChannels && gift < 0; ++k) {
    if (!((donor->d->home >> k) & 1) || !((needy->d->allowed >> k) & 1)) continue;
    const bool border = (k > 0 && ((needy->d->home >> (k - 1)) & 1)) || (k + 1 < kDoormanChannels && ((needy->d->home >> (k + 1)) & 1));
    if (border) gift = k;
  }
  if (gift < 0) return;
  // the donor keeps kKeep good ones and 5+ channels even with the split on: the planner doesn't know firmware,
  // and a pre-0x003A dongle would refuse a 4-channel home and hop on all 16
  const bool giftGood = std::find(donor->good.begin(), donor->good.end(), gift) != donor->good.end();
  if (int(donor->good.size()) - (giftGood ? 1 : 0) < kKeep || DoormanPopcount(donor->d->home) - 1 < 5) return;
  needy->d->home = uint16_t(needy->d->home | (1u << gift));
  donor->d->home = uint16_t(donor->d->home & ~(1u << gift));
  // What the donor knew about it stays with it unmeasured: a fresh look.
  needy->d->ch[size_t(gift)] = Channel{};
  for (auto& [serial, d] : dongles_) d.reports = 0;
  changedAt_ = now;
  char b[200];
  std::snprintf(b, sizeof b, "%s takes %d MHz from %s (%zu good channels of its own)", needy->serial->c_str(),
                2404 + 5 * gift, donor->serial->c_str(), needy->good.size());
  change_ = b;
}

}  // namespace lh::usb
