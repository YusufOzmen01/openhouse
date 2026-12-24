#include <gtest/gtest.h>

#include <set>
#include <string>

#include "common/index_workarounds.hpp"
#include "common/finger_console.hpp"

namespace {

TEST(FingerConsole, ReadsSplitNormalizedAndCalibratedFrames) {
  std::string buf = "Fingers Nor";
  std::array<int, 42> pads{};
  EXPECT_EQ(lh::finger_console::ConsumePadBlocks(buf, &pads), 0);
  buf += "m:\r\n";
  for (int i = 0; i < 42; ++i) buf += " 12";
  buf += "\r\nFingers Cal:\r\n";
  for (int i = 0; i < 42; ++i) buf += " -3";
  buf += "\r\n";
  EXPECT_EQ(lh::finger_console::ConsumePadBlocks(buf, &pads), 2);
  EXPECT_EQ(pads[41], -3);
}

TEST(IndexWorkarounds, TouchOnlyKeepsAnalogAndOtherFingers) {
  lh::ControllerInput in;
  in.fingerIndex = .3;
  in.fingerRing = .65;
  lh::IndexWorkarounds c;
  c.Apply(in);
  EXPECT_EQ(in.fingerIndex, .3);
  c.triggerTouchOnly = true;
  c.Apply(in);
  EXPECT_EQ(in.fingerIndex, 0);
  in.triggerTouch = true;
  c.Apply(in);
  EXPECT_EQ(in.fingerIndex, 1);
  c.ignoreTriggerTouch = true;
  c.Apply(in);
  EXPECT_FALSE(in.triggerTouch);
  EXPECT_EQ(in.fingerIndex, 0);
  in.trigger = .4;
  c.Apply(in);
  EXPECT_EQ(in.fingerIndex, 1);
  EXPECT_EQ(in.trigger, .4);
  EXPECT_EQ(in.fingerRing, .65);
}

TEST(IndexWorkarounds, KeepsClicksAndBoundsPressure) {
  lh::ControllerInput in;
  in.thumbstickTouch = in.trackpadTouch = true;
  in.trackpadForce = 1;
  in.gripForce = .5;
  lh::IndexWorkarounds c;
  c.ignorePadTouch = c.ignoreStickTouch = true;
  c.gripForceMin = .25f;
  c.gripForceMax = .75f;
  c.Apply(in);
  EXPECT_FALSE(in.thumbstickTouch || in.trackpadTouch);
  EXPECT_EQ(in.trackpadForce, 0);
  EXPECT_EQ(in.gripForce, .5);
  in.trackpadClick = in.thumbstickClick = true;
  in.gripForce = .1;
  c.Apply(in);
  EXPECT_TRUE(in.trackpadTouch && in.thumbstickTouch);
  EXPECT_EQ(in.gripForce, 0);
  EXPECT_EQ(lh::IndexWorkarounds::FromJson(c.ToJson()), c);
}

TEST(IndexWorkarounds, IgnoresTrackingAndScopesOverridesBySerial) {
  nlohmann::json settings;
  settings["fingerCalibration"]["left"] = {{"adaptive",true},{"triggerTouchOnly",true}};
  settings["fingerCalibration"]["right"] = {{"smoothing",60}};
  auto p = lh::IndexWorkarounds::ParseAll(settings);
  ASSERT_EQ(p.size(), 1u);
  EXPECT_TRUE(p.at("left").triggerTouchOnly);
  settings["indexWorkarounds"]["left"] = nlohmann::json::object();
  EXPECT_TRUE(lh::IndexWorkarounds::ParseAll(settings).empty());
}
TEST(IndexWorkarounds, ScalesEachFingerAndPreservesTouchOverride) {
  lh::IndexWorkarounds c;
  c.startPct = {35, 10, 25, 0};
  c.fullPct = {85, 90, 75, 100};
  c.gripTouchPct = 42;
  EXPECT_EQ(lh::IndexWorkarounds::FromJson(c.ToJson()), c);
  lh::ControllerInput in;
  in.fingerIndex = .3;
  in.fingerMiddle = .5;
  in.fingerRing = .8;
  in.fingerPinky = .17;
  c.Apply(in);
  EXPECT_EQ(in.fingerIndex, 0);
  EXPECT_DOUBLE_EQ(in.fingerMiddle, .5);
  EXPECT_EQ(in.fingerRing, 1);
  EXPECT_EQ(in.fingerPinky, .17);
  in.fingerIndex = .60;
  c.Apply(in);
  EXPECT_DOUBLE_EQ(in.fingerIndex, .5);
  c.triggerTouchOnly = true;
  in.fingerIndex = .9;
  c.Apply(in);
  EXPECT_EQ(in.fingerIndex, 0);
  in.triggerTouch = true;
  c.Apply(in);
  EXPECT_EQ(in.fingerIndex, 1);
}

TEST(IndexWorkarounds, BoundsInvalidRangesAndDefaultsOldProfiles) {
  auto c = lh::IndexWorkarounds::FromJson({{"startPct", {110, -1, 50, nullptr}},
                                            {"fullPct", {10, 150, 40, "bad"}}, {"gripTouchPct", 120}});
  EXPECT_EQ(c.startPct, (std::array<int, 4>{95, 0, 50, 0}));
  EXPECT_EQ(c.fullPct, (std::array<int, 4>{100, 100, 55, 100}));
  EXPECT_EQ(c.gripTouchPct, 99);
  EXPECT_EQ(lh::IndexWorkarounds::FromJson({{"startPct", {20, 30}}}), lh::IndexWorkarounds{});
}

TEST(IndexWorkarounds, GripLayoutCoversAll32Electrodes) {
  std::set<int> left, right;
  for (int r = 0; r < lh::CapsensePadLayout::kGripRows; ++r) {
    for (int c = 0; c < lh::CapsensePadLayout::kGripCols; ++c) {
      left.insert(lh::CapsensePadLayout::GripChannel(false, r, c));
      right.insert(lh::CapsensePadLayout::GripChannel(true, r, c));
    }
  }
  ASSERT_EQ(left.size(), 32u);
  ASSERT_EQ(right.size(), 32u);
  EXPECT_EQ(*left.begin(), 0);
  EXPECT_EQ(*left.rbegin(), 31);
  EXPECT_EQ(left, right);
}

TEST(FingerConsole, ParsesChunked42PadBlocksAndControllerAdc) {
  const std::string block =
      "# 0:11:54.239 Fingers Raw:\r\n"
      "   1   0   0   0   0   0  14   4\r\n"
      "   0   0   0   0   0   0   0   0\r\n"
      "   1   0   5   0   0   0   0   0\r\n"
      " 255   0   0   0   1   0   0   0\r\n"
      "   0   0   0   0   0   0   0   0\r\n"
      "   0  -7\r\n";

  // Feed in two partial chunks split mid-number ("-7").
  std::string buf = block.substr(0, block.size() - 3);
  std::array<int, 42> pads{};
  EXPECT_EQ(lh::finger_console::ConsumePadBlocks(buf, &pads), 0);
  buf += block.substr(block.size() - 3);
  EXPECT_EQ(lh::finger_console::ConsumePadBlocks(buf, &pads), 1);
  EXPECT_EQ(pads[0], 1);
  EXPECT_EQ(pads[6], 14);
  EXPECT_EQ(pads[24], 255);
  EXPECT_EQ(pads[41], -7);

  const std::string status =
      "0:10:50.420 trigger analog   = 1779\r\n"
      "0:10:50.422 fsr top analog   = 3654\r\n"
      "0:10:50.423 fsr grip analog  = 3784\r\n"
      "0:10:50.426 thumbstick: 2017, 2077\r\n"
      "\r\n";
  lh::FingerDiagState st;
  EXPECT_TRUE(lh::finger_console::ParseControllerAdc(status, &st));
  EXPECT_TRUE(st.haveControllerAdc);
  EXPECT_EQ(st.triggerAdc, 1779);
  EXPECT_EQ(st.fsrTopAdc, 3654);
  EXPECT_EQ(st.fsrGripAdc, 3784);
  EXPECT_EQ(st.stickRawX, 2017);
  EXPECT_EQ(st.stickRawY, 2077);

}

}  // namespace
