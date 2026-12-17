#include <gtest/gtest.h>

#include <set>
#include <string>

#include "common/finger_calibration.hpp"

namespace {

TEST(FingerCalibration, AdaptiveLearningIsBoundedAndLockable) {
  auto cal = lh::ControllerFingerCalibration::Default();
  lh::FingerLearning learner;
  lh::ControllerInput in;
  in.fingerRing = 0.075;
  auto hold = [&] {
    for (int i = 0; i < 80; ++i) {
      in.hostTime += 0.01;
      learner.Observe(cal, in);
    }
  };
  hold();
  EXPECT_EQ(cal.floorShift[2], 0);
  cal.adaptive = true;
  cal.triggerTouchOnly = cal.ignoreStickTouch = cal.ignorePadTouch = true;
  in.fingerIndex = 0.30;
  hold();
  EXPECT_LT(cal.Apply(in).fingerRing, in.fingerRing);
  EXPECT_EQ(cal.Apply(in).fingerIndex, 0);
  const auto learned = cal.floorShift;
  hold();
  EXPECT_EQ(cal.floorShift, learned);
  cal.locked = true;
  cal = lh::ControllerFingerCalibration::FromJson(cal.ToJson());
  in.fingerRing = 0;
  hold();
  EXPECT_NEAR(cal.floorShift[2], learned[2], 1e-6);
  EXPECT_TRUE(cal.ignoreStickTouch && cal.ignorePadTouch && cal.triggerTouchOnly);
  in.triggerTouch = true;
  EXPECT_EQ(cal.Apply(in).fingerIndex, 1);
}

TEST(FingerCalibration, AdaptiveSeparationOnlyRefinesKnownIsolatedPairs) {
  auto cal = lh::ControllerFingerCalibration::Default();
  cal.adaptive = true;
  cal.spill[1][2] = 0.35;
  lh::FingerLearning learner;
  lh::ControllerInput in;
  in.fingerMiddle = 0.9;
  in.fingerRing = 0.8;
  auto hold = [&] {
    for (int i = 0; i < 70; ++i) {
      in.hostTime += 0.01;
      learner.Observe(cal, in);
    }
  };
  hold();
  EXPECT_EQ(cal.spillShift[1][2], 0);
  in.fingerRing = 0.16;
  in.gripForce = 0.5;
  hold();
  EXPECT_EQ(cal.spillShift[1][2], 0);
  in.gripForce = 0;
  hold();
  EXPECT_LT(cal.spillShift[1][2], 0);
  EXPECT_EQ(cal.spillShift[1][3], 0);
  EXPECT_EQ(cal.spill[1][2], 0.35);
}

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

TEST(FingerCalibration, SeparationPreservesIntentionalCurls) {
  using Cal = lh::ControllerFingerCalibration;
  auto cal = Cal::Default();
  Cal::Poses poses{};
  poses[1] = {0, 0.8, 0.32, 0};
  poses[2] = {0, 0, 0.9, 0.25};
  EXPECT_TRUE(cal.LearnSeparation({}, poses));
  EXPECT_FALSE(cal.IsDefault());
  cal = Cal::FromJson(cal.ToJson());
  lh::ControllerInput in;
  in.fingerMiddle = 0.8;
  in.fingerRing = 0.32;
  EXPECT_NEAR(cal.Apply(in).fingerRing, 0, 1e-6);
  EXPECT_NEAR(cal.Apply(in).fingerMiddle, 0.8, 1e-6);
  in.fingerRing = 0.75;
  EXPECT_GT(cal.Apply(in).fingerRing, 0.5);
  in.fingerRing = in.fingerPinky = in.fingerMiddle = 1;
  EXPECT_EQ(cal.Apply(in).fingerRing, 1);
  EXPECT_EQ(cal.Apply(in).fingerPinky, 1);
  cal.separation = 0;
  in.fingerRing = 0.32;
  EXPECT_NEAR(cal.Apply(in).fingerRing, 0.32, 1e-6);
}

TEST(FingerCalibration, SeparationRejectsAmbiguousCaptures) {
  using Cal = lh::ControllerFingerCalibration;
  auto cal = Cal::Default();
  EXPECT_FALSE(cal.LearnSeparation({}, {}));
  Cal::Poses poses{};
  poses[1] = {0, 0.9, 0.9, 0};
  cal.LearnSeparation({}, poses);
  EXPECT_TRUE(cal.IsDefault());
}

TEST(FingerCalibration, TriggerTouchOnlyIgnoresHoverAndPreservesPull) {
  auto cal = lh::ControllerFingerCalibration::Default();
  EXPECT_FALSE(lh::ControllerFingerCalibration::FromJson(nlohmann::json::object()).triggerTouchOnly);
  cal.triggerTouchOnly = true;
  EXPECT_FALSE(cal.IsDefault());
  cal = lh::ControllerFingerCalibration::FromJson(cal.ToJson());
  lh::ControllerInput in;
  in.fingerIndex = 0.30;
  EXPECT_EQ(cal.Apply(in).fingerIndex, 0);
  in.triggerTouch = true;
  EXPECT_EQ(cal.Apply(in).fingerIndex, 1);
  cal.ignoreTriggerTouch = true;
  EXPECT_EQ(cal.Apply(in).fingerIndex, 0);
  in.trigger = 0.4;
  EXPECT_EQ(cal.Apply(in).fingerIndex, 1);
  EXPECT_EQ(cal.Apply(in).trigger, in.trigger);
  cal.enabled = false;
  EXPECT_EQ(cal.Apply(in).fingerIndex, in.fingerIndex);
}

TEST(FingerCalibration, DefaultPreservesStockInputs) {
  const auto cal = lh::ControllerFingerCalibration::Default();
  EXPECT_TRUE(cal.IsDefault());

  lh::ControllerInput in;
  in.fingerIndex = 0.25;
  in.fingerMiddle = 0.50;
  in.fingerRing = 0.75;
  in.fingerPinky = 1.00;
  in.gripForce = 0.42;
  in.triggerTouch = true;
  in.thumbstickTouch = true;
  in.trackpadTouch = true;
  in.trackpadX = -0.35;
  in.trackpadY = 0.80;
  in.trackpadForce = 0.60;

  const lh::ControllerInput out = cal.Apply(in);
  EXPECT_NEAR(out.fingerIndex, 0.25, 1e-6);
  EXPECT_NEAR(out.fingerMiddle, 0.50, 1e-6);
  EXPECT_NEAR(out.fingerRing, 0.75, 1e-6);
  EXPECT_NEAR(out.fingerPinky, 1.00, 1e-6);
  EXPECT_NEAR(out.gripForce, 0.42, 1e-6);
  EXPECT_TRUE(out.triggerTouch);
  EXPECT_TRUE(out.thumbstickTouch);
  EXPECT_TRUE(out.trackpadTouch);
  EXPECT_DOUBLE_EQ(out.trackpadX, -0.35);
}

TEST(FingerCalibration, RemapsMinMaxCurveAndSuppressesFaultyTouches) {
  lh::ControllerFingerCalibration cal;
  cal.fingers[0].min = 0.20f;
  cal.fingers[0].max = 0.80f;
  cal.fingers[0].curve = 0.50f;
  cal.fingers[3].min = 0.10f;
  cal.fingers[3].max = 0.60f;
  cal.fingers[3].curve = 0.75f;  // boosts early curl
  cal.gripForceMin = 0.10f;
  cal.gripForceMax = 0.60f;
  cal.ignoreStickTouch = true;
  cal.ignorePadTouch = true;
  cal.ignoreTriggerTouch = true;
  EXPECT_FALSE(cal.IsDefault());

  EXPECT_NEAR(cal.RemapFinger(0, 0.15), 0.0, 1e-6);
  EXPECT_NEAR(cal.RemapFinger(0, 0.50), 0.5, 1e-5);
  EXPECT_NEAR(cal.RemapFinger(0, 0.85), 1.0, 1e-6);
  EXPECT_GT(cal.RemapFinger(3, 0.35), 0.55);

  lh::ControllerInput raw;
  raw.fingerIndex = 0.50;
  raw.gripForce = 0.35;
  raw.trigger = 0.0;
  raw.triggerTouch = true;
  raw.thumbstickTouch = true;
  raw.trackpadTouch = true;
  raw.trackpadX = 0.5;
  raw.trackpadY = -0.4;
  raw.trackpadForce = 0.3;

  const lh::ControllerInput out = cal.Apply(raw);
  EXPECT_NEAR(out.fingerIndex, 0.50, 1e-5);
  EXPECT_NEAR(out.gripForce, 0.50, 1e-5);
  EXPECT_FALSE(out.triggerTouch);
  EXPECT_FALSE(out.thumbstickTouch);
  EXPECT_FALSE(out.trackpadTouch);
  EXPECT_DOUBLE_EQ(out.trackpadX, 0.0);
  EXPECT_DOUBLE_EQ(out.trackpadY, 0.0);
  EXPECT_DOUBLE_EQ(out.trackpadForce, 0.0);
}

TEST(FingerCalibration, JsonRoundTripAndSanitize) {
  lh::ControllerFingerCalibration cal;
  cal.fingers[1].min = 0.80f;
  cal.fingers[1].max = 0.30f;  // inverted -> Sanitize fixes
  cal.smoothing = 9999.0f;
  cal.gripTouchThreshold = 0.55f;
  cal.stickDeadzone = 0.18f;
  cal.Sanitize();
  EXPECT_GE(cal.fingers[1].max, cal.fingers[1].min + 0.049f);
  EXPECT_LE(cal.smoothing, 600.0f);

  const nlohmann::json root = {{"fingerCalibration", {{"LHR-00000001", cal.ToJson()}}}};
  const auto parsed = lh::ControllerFingerCalibration::ParseAll(root);
  ASSERT_EQ(parsed.count("LHR-00000001"), 1u);
  EXPECT_EQ(parsed.at("LHR-00000001"), cal);
}

TEST(FingerCalibration, GripLayoutCoversAll32Electrodes) {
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
      "Fingers (left): Calibration saved\r\n";
  lh::FingerDiagState st;
  EXPECT_TRUE(lh::finger_console::ParseControllerAdc(status, &st));
  EXPECT_TRUE(st.haveControllerAdc);
  EXPECT_EQ(st.triggerAdc, 1779);
  EXPECT_EQ(st.fsrTopAdc, 3654);
  EXPECT_EQ(st.fsrGripAdc, 3784);
  EXPECT_EQ(st.stickRawX, 2017);
  EXPECT_EQ(st.stickRawY, 2077);
  EXPECT_EQ(st.lastAction, "Calibration saved");
}

}  // namespace
