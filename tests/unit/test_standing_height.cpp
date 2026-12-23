#include <gtest/gtest.h>

#include <cmath>

#include "common/standing_height.hpp"

constexpr double kPi = 3.14159265358979;

TEST(StandingHeight, NeedsTwoSecondsUprightAndStill) {
  lh::StandingHeight s;
  double t = 0;
  const double up = 1, tilted = std::cos(15 * kPi / 180);
  auto run = [&](double seconds, auto eye, double upY) {  // 10 Hz, as the hidden overlay polls; the last result
    double r = 0;
    for (const double end = t + seconds; t < end - 1e-9; t += 0.1) r = s.Add(t, eye(t), upY);
    return r;
  };
  auto still = [](double y) { return [y](double tt) { return y + 0.005 * std::sin(tt * 7); }; };
  EXPECT_EQ(run(3, still(1.47), tilted), 0);
  EXPECT_EQ(run(4, [](double tt) { return 1.47 + 0.05 * std::sin(tt * 2 * kPi); }, up), 0);  // a 10 cm bob
  s.Add(t, 0, 0);
  EXPECT_EQ(run(1.5, still(1.40), up), 0);
  s.Add(t, 0, 0);
  EXPECT_EQ(run(1.95, still(1.57), up), 0);
  EXPECT_NEAR(run(0.2, still(1.57), up), 1.57, 0.006);
  EXPECT_NEAR(run(1, still(1.57), up), 1.57, 0.006);  // no latch: the same stance keeps returning it
  s.Add(t, 0, 0);
  EXPECT_EQ(run(1.5, still(1.57), up), 0);
  EXPECT_EQ(s.Add(t, 0, 0), 0);  // a gap
  EXPECT_EQ(s.Add(t + 0.6, 1.57, up), 0);
}
