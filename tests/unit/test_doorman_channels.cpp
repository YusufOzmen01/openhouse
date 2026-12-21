#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <array>
#include <vector>

#include "common/doorman_channel_settings.hpp"

namespace {

using namespace lh::doorman_channels;

TEST(DoormanChannelSettings, MHzMaskRoundTripAndValidation) {
  EXPECT_EQ(HopFreqMHz(0), 2404);
  EXPECT_EQ(HopFreqMHz(15), 2479);
  EXPECT_EQ(HopIndexForMHz(2404), 0);
  EXPECT_EQ(HopIndexForMHz(2439), 7);
  EXPECT_EQ(HopIndexForMHz(2479), 15);
  EXPECT_EQ(HopIndexForMHz(2400), -1);
  EXPECT_EQ(HopIndexForMHz(2405), -1);
  EXPECT_EQ(HopIndexForMHz(2484), -1);

  const nlohmann::json arr = {2404, 2409, 2412, 2479, "bad", 9999};
  const uint16_t mask = MaskFromMHzArray(arr);
  EXPECT_EQ(mask, uint16_t((1u << 0) | (1u << 1) | (1u << 15)));
  EXPECT_EQ(Popcount16(mask), 3);
  EXPECT_EQ(MHzArrayFromMask(mask), (nlohmann::json{2404, 2409, 2479}));
}

TEST(DoormanChannelSettings, StableReceiverOptInRoundTrip) {
  lh::DoormanChannelPolicy policy;
  nlohmann::json settings;
  EXPECT_FALSE(ParsePolicy(settings).stableMultiReceiver);
  policy.stableMultiReceiver = true;
  WritePolicy(settings, policy);
  EXPECT_EQ(ParsePolicy(settings), policy);
  settings["doormanChannels"]["stableMultiReceiver"] = "true";
  EXPECT_FALSE(ParsePolicy(settings).stableMultiReceiver);
  WritePolicy(settings, {});
  EXPECT_FALSE(settings.contains("doormanChannels"));
}

TEST(DoormanChannelSettings, PolicyJsonRoundTripAndCleanup) {
  lh::DoormanChannelPolicy p;
  p.globalBlacklist = uint16_t((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3));
  p.dongles["OHDG-AAA"] = {lh::DoormanChannelPolicy::Mode::Whitelist, 0xFC00};
  p.dongles["OHDG-BBB"] = {lh::DoormanChannelPolicy::Mode::Blacklist, 0x00F0};
  p.tuning.badPct = 4;
  p.tuning.minOn = 6;
  p.tuning.everywherePct = 28;
  p.tuning.lowerQuartile = true;
  p.tuning.lockManual = true;
  p.fourWaySplit = true;

  nlohmann::json settings = {{"positionSmoothingMs", 60}};
  WritePolicy(settings, p);
  ASSERT_TRUE(settings.contains("doormanChannels"));
  ASSERT_TRUE(settings["doormanChannels"].contains("tuning"));
  EXPECT_EQ(settings["positionSmoothingMs"], 60);

  const lh::DoormanChannelPolicy parsed = ParsePolicy(settings);
  EXPECT_EQ(parsed, p);

  // Resetting to default policy removes the "doormanChannels" key cleanly.
  WritePolicy(settings, {});
  EXPECT_FALSE(settings.contains("doormanChannels"));
  EXPECT_EQ(settings["positionSmoothingMs"], 60);
}

TEST(DoormanChannelSettings, HopTuningClampingAndDefaultCleanup) {
  nlohmann::json j = {
      {"doormanChannels",
       {{"tuning",
         {{"badLossDelta", 1},
          {"minChannels", 2},
          {"everywhereLoss", 99},
          {"cleanBaseline", true},
          {"lockManual", false}}}}}};
  const lh::DoormanChannelPolicy clampedLow = ParsePolicy(j);
  EXPECT_EQ(clampedLow.tuning.badPct, 2);
  EXPECT_EQ(clampedLow.tuning.minOn, 3);
  EXPECT_EQ(clampedLow.tuning.everywherePct, 50);
  EXPECT_TRUE(clampedLow.tuning.lowerQuartile);
  EXPECT_FALSE(clampedLow.tuning.lockManual);

  j["doormanChannels"]["tuning"] = {
      {"badLossDelta", 80}, {"minChannels", 0}, {"everywhereLoss", 3}, {"cleanBaseline", false}, {"lockManual", true}};
  const lh::DoormanChannelPolicy clampedHigh = ParsePolicy(j);
  EXPECT_EQ(clampedHigh.tuning.badPct, 25);
  EXPECT_EQ(clampedHigh.tuning.minOn, 0);
  EXPECT_EQ(clampedHigh.tuning.everywherePct, 10);
  EXPECT_FALSE(clampedHigh.tuning.lowerQuartile);
  EXPECT_TRUE(clampedHigh.tuning.lockManual);

  // Tuning-only policy writes only non-default tuning keys, and clears when reset to defaults.
  lh::DoormanChannelPolicy onlyTuning;
  onlyTuning.tuning.badPct = 5;
  nlohmann::json out = nlohmann::json::object();
  WritePolicy(out, onlyTuning);
  ASSERT_TRUE(out.contains("doormanChannels"));
  EXPECT_EQ(out["doormanChannels"]["tuning"], (nlohmann::json{{"badLossDelta", 5}}));
  onlyTuning.tuning = {};
  WritePolicy(out, onlyTuning);
  EXPECT_FALSE(out.contains("doormanChannels"));
}

TEST(DoormanChannelRf, EvaluateHopRfGradingAndWindow) {
  std::vector<uint8_t> peak(80, 92);
  std::vector<uint8_t> avg(80, 92);
  std::vector<uint8_t> busy(80, 0);

  // Hop 0 (2404 MHz, center=4, bins 3..5): quiet -> Clean.
  const HopRfInfo h0 = EvaluateHopRf(0, peak, avg, busy);
  EXPECT_TRUE(h0.valid);
  EXPECT_EQ(h0.peakDbm, -92);
  EXPECT_EQ(h0.avgDbm, -92);
  EXPECT_EQ(h0.busyPct, 0);
  EXPECT_EQ(h0.grade, 0);
  EXPECT_STREQ(CongestionWord(h0.grade), "Clean");

  // Hop 1 (2409 MHz, center=9): bin 9 at -78 dBm, 20% busy -> Fair.
  peak[9] = 78;
  avg[9] = 84;
  busy[9] = 20;
  const HopRfInfo h1 = EvaluateHopRf(1, peak, avg, busy);
  EXPECT_EQ(h1.peakDbm, -78);
  EXPECT_EQ(h1.busyPct, 20);
  EXPECT_EQ(h1.grade, 1);
  EXPECT_STREQ(CongestionWord(h1.grade), "Fair");

  // Hop 2 (2414 MHz, center=14): interference at center+1 (bin 15) at -66 dBm -> Busy.
  peak[15] = 66;
  busy[15] = 40;
  const HopRfInfo h2 = EvaluateHopRf(2, peak, avg, busy);
  EXPECT_EQ(h2.peakDbm, -66);
  EXPECT_EQ(h2.busyPct, 40);
  EXPECT_EQ(h2.grade, 2);
  EXPECT_STREQ(CongestionWord(h2.grade), "Busy");

  // Hop 3 (2419 MHz, center=19): strong Wi-Fi at -52 dBm, 80% busy -> Crowded.
  peak[19] = 52;
  busy[19] = 80;
  const HopRfInfo h3 = EvaluateHopRf(3, peak, avg, busy);
  EXPECT_EQ(h3.peakDbm, -52);
  EXPECT_EQ(h3.busyPct, 80);
  EXPECT_EQ(h3.grade, 3);
  EXPECT_STREQ(CongestionWord(h3.grade), "Crowded");

  // Missing bins (0xFF) produce invalid HopRfInfo.
  peak[23] = peak[24] = peak[25] = 0xFF;
  EXPECT_FALSE(EvaluateHopRf(4, peak, avg, busy).valid);
}

TEST(DoormanChannelRf, PickCleanChannelsFromRfAndMinKeepFloor) {
  std::array<HopRfInfo, kHopCount> rf{};
  for (int k = 0; k < kHopCount; ++k) {
    rf[size_t(k)].valid = true;
    rf[size_t(k)].grade = k < 6 ? 3 : 0;
    rf[size_t(k)].score = k < 6 ? 85 : 10;
  }
  // 10 clean channels -> picks all 10 clean ones and drops the 6 crowded ones.
  EXPECT_EQ(PickCleanChannelsFromRf(rf, 6), 0xFFC0);

  // When almost the entire band is Busy/Crowded, keeps the `minKeep` cleanest channels.
  for (int k = 0; k < kHopCount; ++k) {
    rf[size_t(k)].grade = (k >= 13) ? 1 : 3;
    rf[size_t(k)].score = 100 - k * 5;  // higher k is cleaner
  }
  const uint16_t best6 = PickCleanChannelsFromRf(rf, 6);
  EXPECT_EQ(Popcount16(best6), 6);
  EXPECT_EQ(best6, 0xFC00);

  // Floor is always at least kMinHomeChannels (5), even if caller passes a smaller minKeep.
  const uint16_t bestFloor = PickCleanChannelsFromRf(rf, 2);
  EXPECT_EQ(Popcount16(bestFloor), kMinHomeChannels);
  EXPECT_EQ(bestFloor, 0xF800);
}

TEST(DoormanChannelRf, BlockHighLossChannelsDropsWorstAndRespectsFloor) {
  std::array<float, kHopCount> avg{};
  std::array<uint16_t, kHopCount> cnt{};
  avg.fill(2.0f);
  cnt.fill(10);
  avg[0] = 25.0f;
  avg[1] = 18.0f;
  avg[2] = 12.0f;
  avg[3] = 10.0f;
  avg[4] = 35.0f;
  cnt[4] = 2;  // too few samples (< 3): must not be blocked yet

  const uint16_t masked = BlockHighLossChannels(0xFFFF, avg, cnt, 8.0f, 6);
  EXPECT_EQ(masked, uint16_t(0xFFFFu & ~0x000Fu));

  // If 14 channels are above threshold, drop worst-first down to minKeep (clamped >= 5).
  for (int k = 0; k < kHopCount; ++k) {
    avg[size_t(k)] = 10.0f + float(k);
    cnt[size_t(k)] = 10;
  }
  const uint16_t floored = BlockHighLossChannels(0xFFFF, avg, cnt, 8.0f, 3);
  EXPECT_EQ(Popcount16(floored), kMinHomeChannels);
  EXPECT_EQ(floored, 0x001F);  // lowest-loss 5 channels survive
}

TEST(DoormanChannelDiagnostics, WiFiHintsAndCombinedScoring) {
  EXPECT_STREQ(WiFiChannelHint(0), "Wi-Fi 1");
  EXPECT_STREQ(WiFiChannelHint(3), "Wi-Fi 1");
  EXPECT_STREQ(WiFiChannelHint(4), "-");
  EXPECT_STREQ(WiFiChannelHint(6), "Wi-Fi 6");
  EXPECT_STREQ(WiFiChannelHint(9), "-");
  EXPECT_STREQ(WiFiChannelHint(11), "Wi-Fi 11");
  EXPECT_STREQ(WiFiChannelHint(15), "-");

  // Empty input -> invalid
  EXPECT_FALSE(EvaluateChannelDiag({}).valid);

  // RF-only mode matches HopRfInfo grade directly
  ChannelDiagInput rfOnly;
  rfOnly.rf.valid = true;
  rfOnly.rf.score = 78;
  rfOnly.rf.grade = 3;
  const ChannelDiagSummary rfRes = EvaluateChannelDiag(rfOnly);
  EXPECT_TRUE(rfRes.valid);
  EXPECT_EQ(rfRes.grade, 3);
  EXPECT_TRUE(rfRes.recommendBlock);

  // Real tracking with low measured loss ONLY because firmware kept auto-dropping it -> flagged Busy/Crowded
  ChannelDiagInput autoDropped;
  autoDropped.avgLossPct = 2.0f;
  autoDropped.peakLossPct = 10;
  autoDropped.lossSamples = 15;
  autoDropped.autoDropEvents = 3;
  autoDropped.autoDropSec = 45;
  autoDropped.sessionSec = 60;
  const ChannelDiagSummary dropRes = EvaluateChannelDiag(autoDropped);
  EXPECT_TRUE(dropRes.valid);
  EXPECT_GE(dropRes.grade, 2);
  EXPECT_TRUE(dropRes.recommendBlock);

  // Clean real tracking + clean RF -> Clean (keep)
  ChannelDiagInput clean;
  clean.rf.valid = true;
  clean.rf.score = 6;
  clean.rf.grade = 0;
  clean.avgLossPct = 0.5f;
  clean.peakLossPct = 2;
  clean.lossSamples = 60;
  clean.sessionSec = 60;
  const ChannelDiagSummary cleanRes = EvaluateChannelDiag(clean);
  EXPECT_TRUE(cleanRes.valid);
  EXPECT_EQ(cleanRes.grade, 0);
  EXPECT_FALSE(cleanRes.recommendBlock);
}

TEST(DoormanChannelDiagnostics, PickRecommendedMaskPreservesUntestedAndRespectsFloor) {
  std::array<ChannelDiagSummary, kHopCount> sum{};
  for (int k = 0; k < kHopCount; ++k) {
    sum[size_t(k)].valid = true;
    sum[size_t(k)].score = k < 4 ? 75 : 8;
    sum[size_t(k)].grade = k < 4 ? 3 : 0;
    sum[size_t(k)].recommendBlock = k < 4;
  }
  // Channel 15 was already blocked and untested (!valid): must stay blocked while blocking 0..3
  sum[15].valid = false;
  const uint16_t cur = uint16_t(0xFFFFu & ~(1u << 15));
  const uint16_t picked = PickRecommendedMaskFromDiag(sum, cur, 6);
  EXPECT_EQ(picked, uint16_t(0xFFFFu & ~((1u << 15) | 0x000Fu)));

  // When all 16 channels are recommended to block, keep the 6 lowest-score channels
  for (int k = 0; k < kHopCount; ++k) {
    sum[size_t(k)].valid = true;
    sum[size_t(k)].score = 40 + k * 3;  // lower k is cleaner
    sum[size_t(k)].grade = 3;
    sum[size_t(k)].recommendBlock = true;
  }
  const uint16_t floored = PickRecommendedMaskFromDiag(sum, 0xFFFF, 6);
  EXPECT_EQ(Popcount16(floored), 6);
  EXPECT_EQ(floored, 0x003F);
}

}  // namespace
