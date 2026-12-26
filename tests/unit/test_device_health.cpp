#include <gtest/gtest.h>

#include "common/device_health.hpp"

namespace {

using namespace lh::device_health;

struct Dongle {
  Tracker t;
  double now = 0;
  void Run(double seconds, std::vector<Sample> s) {
    for (double end = now + seconds; now < end; now += 1) t.Step(s, now);
  }
};

TEST(DeviceHealth, OneDeviceWorseThanTheRestIsNamedWithTheReason) {
  Dongle d;
  d.Run(60, {{"a", true, 2, -40}, {"b", true, 3, -42}, {"c", true, 9, -44}, {"d", true, 12, -60}, {"e", true, 2, -41}});
  EXPECT_EQ(d.t.Of("a"), State::Good);
  EXPECT_EQ(d.t.Of("b"), State::Good);
  EXPECT_EQ(d.t.Of("c"), State::LosingData);
  EXPECT_EQ(d.t.Of("d"), State::WeakSignal);
}

TEST(DeviceHealth, NoiseThatHitsAllOfThemBlamesNone) {
  Dongle d;
  d.Run(60, {{"a", true, 20, -40}, {"b", true, 25, -42}, {"c", true, 28, -44}, {"d", true, 18, -41}});
  for (const char* id : {"a", "b", "c", "d"}) EXPECT_EQ(d.t.Of(id), State::Good) << id;
}

TEST(DeviceHealth, AShortBurstIsNotABadDevice) {
  Dongle d;
  d.Run(60, {{"a", true, 2, -40}, {"b", true, 2, -40}, {"c", true, 2, -40}});
  d.Run(2, {{"a", true, 2, -40}, {"b", true, 2, -40}, {"c", true, 30, -40}});
  EXPECT_EQ(d.t.Of("c"), State::Good);
}

TEST(DeviceHealth, TooFewToCompare) {
  Dongle d;
  d.Run(60, {{"a", true, 2, -40}, {"b", true, 40, -80}});
  EXPECT_EQ(d.t.Of("a"), State::Measuring);
  EXPECT_EQ(d.t.Of("b"), State::Measuring);
  EXPECT_EQ(d.t.Of("nobody"), State::Off);
}

TEST(DeviceHealth, OftenWorseIsRememberedAcrossSessionsAndRecovers) {
  const std::vector<Sample> fine = {{"a", true, 2, -40}, {"b", true, 2, -40}, {"c", true, 2, -40}};
  Dongle d;
  d.Run(400, {{"a", true, 2, -40}, {"b", true, 2, -40}, {"c", true, 15, -40}});
  d.Run(400, fine);
  EXPECT_EQ(d.t.Of("c"), State::OftenWorse);
  EXPECT_EQ(d.t.Of("a"), State::Good);
  Dongle next;                                     // the app started again
  next.t.Restore("c", d.t.Past("c"));
  EXPECT_EQ(next.t.Of("c"), State::OftenWorse);     // off, still named
  next.Run(3600, fine);
  EXPECT_EQ(next.t.Of("c"), State::Good);
  next.t.Restore("c", d.t.Past("c"));
  next.t.Reset("c");
  EXPECT_EQ(next.t.Past("c").onSeconds, 0);
}

TEST(DeviceHealth, DroppingOutCountsTurningItOffDoesNot) {
  const Sample a{"a", true, 2, -40}, b{"b", true, 2, -40}, c{"c", true, 2, -40}, gone{"c", false, -1, 0};
  Dongle d;
  for (int i = 0; i < 4; ++i) { d.Run(200, {a, b, c}); d.Run(5, {a, b, gone}); }
  d.Run(30, {a, b, c});
  EXPECT_EQ(d.t.Past("c").dropouts, 4);
  EXPECT_EQ(d.t.Of("c"), State::DropsOut);
  Dongle off;
  for (int i = 0; i < 4; ++i) { off.Run(200, {a, b, c}); off.Run(300, {a, b, gone}); }
  off.Run(30, {a, b, c});
  EXPECT_EQ(off.t.Past("c").dropouts, 0);
  EXPECT_EQ(off.t.Of("c"), State::Good);
}

}  // namespace
