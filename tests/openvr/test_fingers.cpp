#include <gtest/gtest.h>
#include "openvr/controller_inputs.hpp"
#include "openvr/finger_setup.hpp"
#include "finger_state.hpp"
#include "openvr/hand_skeleton.hpp"

using namespace lh::openvr;

namespace {
const FingerProfile profile{{.1,.2,.3,.4}, {.4,.4,.5,.6}, {.8,.7,.8,.9}};

TEST(Fingers, Mapping) {
  EXPECT_EQ(profile.InvalidFinger(), -1);
  EXPECT_EQ(profile.InvalidFinger({0, .07, 0, 0}), 1);
  FingerProfile p = profile;
  p.closed[2] = .5;
  EXPECT_EQ(p.InvalidFinger(), -1);
  EXPECT_EQ(p.InvalidFinger({0, 0, .05, 0}), 2);
  p.closed[2] = .2;
  EXPECT_EQ(p.InvalidFinger(), 2);
  for (int i = 0; i < 4; ++i) {
    auto raw = profile.open;
    float last = 0;
    for (int j = 0; j <= 100; ++j) {
      raw[i] = j / 100.;
      auto curl = profile.Targets(raw);
      EXPECT_GE(curl[i], last);
      EXPECT_LE(curl[i], 1);
      EXPECT_EQ(curl[(i+1)%4], 0);
      last = curl[i];
    }
    EXPECT_EQ(last, 1);
  }
}

TEST(Fingers, Persistence) {
  namespace fs = std::filesystem;
  const auto dir = fs::temp_directory_path() / ("lh-fingers-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  auto path = dir / "index_fingers.json";
  EXPECT_TRUE(ReadFingerProfiles(path).profiles.empty());
  auto other = profile;
  other.open[1] = .1;
  auto edit = [&](FingerEdit request) { return ReadFingerProfiles(path, &request); };
  auto a = std::async(std::launch::async, edit, FingerEdit{"A", {}, profile});
  auto b = std::async(std::launch::async, edit, FingerEdit{"B", {}, other});
  ASSERT_TRUE(a.get().committed);
  ASSERT_TRUE(b.get().committed);
  auto restarted = ReadFingerProfiles(path).profiles;
  EXPECT_EQ(restarted.at("A"), profile);
  EXPECT_EQ(restarted.at("B"), other);
  EXPECT_FALSE(edit({"B", {}, profile}).committed);
  EXPECT_FALSE(edit({"B", profile, {}}).committed);
  EXPECT_FALSE(edit({"B", profile, profile}).committed);
  EXPECT_EQ(ReadFingerProfiles(path).profiles.at("B"), other);
  EXPECT_TRUE(edit({"B", other, {}}).committed);
  fs::create_directory(dir / "index_fingers.json.tmp");
  EXPECT_THROW(edit({"A", profile, {}}), std::exception);
  EXPECT_EQ(ReadFingerProfiles(path).profiles.at("A"), profile);
  fs::remove(dir / "index_fingers.json.tmp");
  auto read = [&] {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  const auto valid = read() + " \t\r\n";
  std::ofstream(path, std::ios::binary) << valid;
  EXPECT_EQ(ReadFingerProfiles(path).profiles.at("A"), profile);
  const auto entry = nlohmann::json::parse(valid)["controllers"]["A"].dump();
  for (const std::string& bad : std::vector<std::string>{
           "{", "{}", "null", R"({"version":2,"controllers":{}})", R"({"version":1,"controllers":{"A":{"open":[]}}})",
           R"({"version":1,"controllers":{"B":)" + entry + R"(},"controllers":{"A":)" + entry + "}}",
           R"({"version":1,"controllers":{"A":)" + entry + R"(,"\u0041":)" + entry + "}}",
           R"({"version":1,"controllers":{"A":{"open":[],)" + entry.substr(1) + "}}",
           valid + '\0', valid + '\0' + "damaged"}) {
    std::ofstream(path, std::ios::binary) << bad;
    EXPECT_THROW(ReadFingerProfiles(path), std::exception);
    EXPECT_EQ(read(), bad);
    EXPECT_THROW(edit({"A", profile, other}), std::exception);
    EXPECT_EQ(read(), bad);
    EXPECT_THROW(edit({"A", profile, {}}), std::exception);
    EXPECT_EQ(read(), bad);
  }
  fs::remove_all(dir);
}

TEST(Fingers, SensorOverridesAreOptionalAndIndependent) {
  namespace fs = std::filesystem;
  const auto dir = fs::temp_directory_path() / ("lh-overrides-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto path = dir / "index_fingers.json";
  FingerEdit cal{"A", {}, profile};
  ASSERT_TRUE(ReadFingerProfiles(path, &cal).committed);
  FingerOverrides rescue{true,true,true,true,.2f};
  FingerEdit overrideA{"A", {}, {}, FingerOverrideChange{{},rescue}};
  FingerEdit overrideB{"B", {}, {}, FingerOverrideChange{{},rescue}};
  ASSERT_TRUE(ReadFingerProfiles(path, &overrideA).committed);
  ASSERT_TRUE(ReadFingerProfiles(path, &overrideB).committed); // no calibration required
  auto loaded = ReadFingerProfiles(path);
  EXPECT_EQ(loaded.profiles.at("A"), profile);
  EXPECT_EQ(loaded.overrides.at("A"), rescue);
  EXPECT_EQ(loaded.overrides.at("B"), rescue);
  EXPECT_FALSE(ReadFingerProfiles(path, &overrideA).committed); // stale edit
  FingerEdit resetCal{"A", profile, {}};
  ASSERT_TRUE(ReadFingerProfiles(path, &resetCal).committed);
  EXPECT_EQ(ReadFingerProfiles(path).overrides.at("A"), rescue);
  FingerEdit resetOverride{"A", {}, {}, FingerOverrideChange{rescue,{}}};
  ASSERT_TRUE(ReadFingerProfiles(path, &resetOverride).committed);
  EXPECT_TRUE(OverridesFor(ReadFingerProfiles(path).overrides,"A").Default());
  EXPECT_EQ(ReadFingerProfiles(path).overrides.at("B"), rescue);
  EXPECT_FALSE(ParseFingerOverrides({{"ignoreTriggerTouch",1}}));
  EXPECT_FALSE(ParseFingerOverrides({{"stickDeadzone",2}}));
  EXPECT_EQ(ParseFingerOverrides(FingerOverridesJson(rescue)), rescue);
  fs::remove_all(dir);
}

TEST(Fingers, IndividualTouchOverridesRetainAnalogAndClickInputs) {
  lh::ControllerInput raw;
  raw.triggerTouch = raw.thumbstickTouch = raw.trackpadTouch = true;
  raw.trigger = .02; raw.gripForce = .8; raw.trackpadForce = .3;
  raw.thumbstickX = .4; raw.trackpadX = .25;
  raw.fingerIndex = .3; raw.fingerMiddle = .4; raw.fingerRing = .5; raw.fingerPinky = .6;
  raw.aTouch = true;
  auto in = raw;
  FingerOverrides{}.ApplyTouches(in);
  EXPECT_TRUE(in.triggerTouch && in.thumbstickTouch && in.trackpadTouch);
  FingerOverrides{false,true,false,false}.ApplyTouches(in);
  EXPECT_FALSE(in.triggerTouch);
  EXPECT_TRUE(in.thumbstickTouch && in.trackpadTouch);
  FingerOverrides{false,false,true,false}.ApplyTouches(in);
  EXPECT_FALSE(in.thumbstickTouch);
  EXPECT_TRUE(in.trackpadTouch);
  FingerOverrides{false,false,false,true}.ApplyTouches(in);
  EXPECT_FALSE(in.trackpadTouch);
  EXPECT_EQ(in.trigger,raw.trigger);
  EXPECT_EQ(in.gripForce,raw.gripForce);
  EXPECT_EQ(in.trackpadForce,raw.trackpadForce);
  EXPECT_EQ(in.thumbstickX,raw.thumbstickX);
  EXPECT_EQ(in.trackpadX,raw.trackpadX);
  EXPECT_EQ(in.fingerIndex,raw.fingerIndex);
  EXPECT_EQ(in.fingerMiddle,raw.fingerMiddle);
  EXPECT_EQ(in.fingerRing,raw.fingerRing);
  EXPECT_EQ(in.fingerPinky,raw.fingerPinky);
  EXPECT_TRUE(in.aTouch);
  in.trigger=.5; in.thumbstickClick=in.trackpadClick=true;
  FingerOverrides{false,true,true,true}.ApplyTouches(in);
  EXPECT_TRUE(in.triggerTouch && in.thumbstickTouch && in.trackpadTouch);
}

TEST(Fingers, OverlayCapabilitiesAndMalformedOverridesWithoutPoseAssets) {
  using openhouse::viewer::FingerState;
  FingerSetup setup;
  auto status = setup.Status("A", 0, true, false);
  auto state = FingerState::Parse(status);
  ASSERT_TRUE(state);
  EXPECT_TRUE(state->naturalWorkflow);
  EXPECT_FALSE(state->sensorOverrides);
  status.erase("workflow");
  state = FingerState::Parse(status);
  ASSERT_TRUE(state);
  EXPECT_FALSE(state->naturalWorkflow);
  EXPECT_TRUE(state->saved);
  status["workflow"] = finger_calibration_protocol::kWorkflow;
  status["sensorOverrides"] = FingerOverridesJson({true,true,true,true,.2f});
  state = FingerState::Parse(status);
  ASSERT_TRUE(state);
  ASSERT_TRUE(state->sensorOverrides);
  EXPECT_TRUE(state->sensorOverrides->triggerTouchOnly);
  EXPECT_FLOAT_EQ(state->sensorOverrides->stickDeadzone,.2f);
  status["sensorOverrides"]["ignorePadTouch"] = "true";
  EXPECT_FALSE(FingerState::Parse(status));
}

TEST(Fingers, TouchActionOverridesAreIndependentWithoutPoseAssets) {
  struct Mock : ControllerInputs {
    std::array<double, InputCount> output{};
    Mock() {
      auto axis = [&](Input i, const char* path) { handles_[i] = i + 1; paths_[i] = path; };
      auto button = [&](Input i, const char* path) { isBool_[i] = true; axis(i, path); };
      CreateIndexInputs(button, axis, axis);
    }
    vr::EVRInputError UpdateBooleanComponent(vr::VRInputComponentHandle_t h, bool value, double) {
      output[h - 1] = value; return vr::VRInputError_None;
    }
    vr::EVRInputError UpdateScalarComponent(vr::VRInputComponentHandle_t h, float value, double) {
      output[h - 1] = value; return vr::VRInputError_None;
    }
  };
  using C = ControllerInputs;
  lh::ControllerInput raw;
  raw.triggerTouch = raw.thumbstickTouch = raw.trackpadTouch = raw.aTouch = raw.bTouch = true;
  raw.trigger = .02; raw.thumbstickX = .5; raw.thumbstickY = -.2;
  raw.trackpadX = -.25; raw.trackpadY = .4; raw.trackpadForce = .5; raw.gripForce = .7;
  raw.fingerIndex = .3; raw.fingerMiddle = .4; raw.fingerRing = .5; raw.fingerPinky = .6;
  auto send = [&](Mock& host, const lh::ControllerInput& in) {
    host.SendInputs(in, &host, 0, "A", [](const std::string& msg) { ADD_FAILURE() << msg; }, [](const auto&) {});
  };
  Mock baseline, changed;
  send(baseline, raw);
  for (unsigned mask = 0; mask < 16; ++mask) {
    auto in = raw;
    FingerOverrides{bool(mask&8),bool(mask&1),bool(mask&2),bool(mask&4)}.ApplyTouches(in);
    send(changed,in);
    EXPECT_EQ(changed.output[C::TriggerTouch], !(mask&1));
    EXPECT_EQ(changed.output[C::StickTouch], !(mask&2));
    EXPECT_EQ(changed.output[C::PadTouch], !(mask&4));
    for (int i = 0; i < C::InputCount; ++i)
      if (i != C::TriggerTouch && i != C::StickTouch && i != C::PadTouch)
        EXPECT_EQ(changed.output[i],baseline.output[i]) << "action " << i << " mask " << mask;
  }
  send(changed,raw);
  EXPECT_EQ(changed.output,baseline.output);
}

TEST(Fingers, TriggerAndGripActionsStayRaw) {
  struct Mock : ControllerInputs {
    std::map<std::string, bool> buttons;
    std::map<std::string, float> axes;
    Mock() {
      auto axis = [&](Input i, const char* path) { handles_[i] = i + 1; paths_[i] = path; };
      auto button = [&](Input i, const char* path) { isBool_[i] = true; axis(i, path); };
      CreateIndexInputs(button, axis, axis);
    }
    vr::EVRInputError UpdateBooleanComponent(vr::VRInputComponentHandle_t h, bool value, double) {
      buttons[paths_[h - 1]] = value;
      return vr::VRInputError_None;
    }
    vr::EVRInputError UpdateScalarComponent(vr::VRInputComponentHandle_t h, float value, double) {
      axes[paths_[h - 1]] = value;
      return vr::VRInputError_None;
    }
  };
  const auto file = std::getenv("LH_HAND_POSES");
  if (!file) GTEST_SKIP();
  for (bool calibrated : {false, true}) {
    Mock host;
    HandSkeleton hand;
    std::string error;
    ASSERT_TRUE(hand.Load(file, false, &error)) << error;
    hand.SetExperimental(true);
    if (calibrated) hand.SetProfile(profile);
    auto check = [&](double pinky, double trigger, bool touch, bool click, double force, float grip, bool held) {
      lh::ControllerInput raw;
      raw.fingerMiddle = .70;
      raw.fingerRing = .65;
      raw.fingerPinky = pinky;
      raw.trigger = trigger;
      raw.triggerTouch = touch;
      raw.triggerClick = click;
      raw.gripForce = force;
      host.SendInputs(raw, &host, 0, "A", [](const std::string& msg) { ADD_FAILURE() << msg; },
                      [&](const auto& input) { hand.Update(input, .01); });
      EXPECT_EQ(hand.FilteredCurl(1) == 1.f, calibrated);
      EXPECT_FLOAT_EQ(host.axes.at("/input/trigger/value"), trigger);
      EXPECT_EQ(host.buttons.at("/input/trigger/touch"), touch);
      EXPECT_EQ(host.buttons.at("/input/trigger/click"), click);
      EXPECT_FLOAT_EQ(host.axes.at("/input/grip/force"), force);
      EXPECT_FLOAT_EQ(host.axes.at("/input/grip/value"), grip);
      EXPECT_EQ(host.buttons.at("/input/grip/touch"), held);
    };
    // Mean raw curl 0.69 and 0.71, then force dominates without a grip touch.
    check(.72, .25, true, false, .15, .69f, false);
    check(.78, .95, true, true, .3, .71f, true);
    check(.72, 0, false, false, .9, .9f, false);
  }
}

TEST(Fingers, ProfileAndDisabledEquivalence) {
  const auto file = std::getenv("LH_HAND_POSES");
  if (!file) GTEST_SKIP();
  for (bool left : {true, false}) {
    HandSkeleton hand, stock;
    std::string error;
    ASSERT_TRUE(hand.Load(file, left, &error));
    ASSERT_TRUE(stock.Load(file, left, &error));
    hand.SetProfile(profile);
    lh::ControllerInput in;
    in.fingerIndex = .1;
    in.fingerMiddle = .7;
    in.fingerRing = .3;
    in.fingerPinky = .65;
    for (int i = 0; i < 40; ++i) {
      in.trigger = in.gripForce = i / 40.;
      in.aTouch = i < 20;
      hand.Update(in, .01);
      stock.Update(in, .01);
      for (bool held : {true, false}) {
        auto a = hand.Current(held), b = stock.Current(held);
        EXPECT_EQ(std::memcmp(a.data(), b.data(), sizeof a), 0);
      }
    }
    hand.SetExperimental(true);
    stock.SetExperimental(true);
    for (bool closed : {false, true}) {
      const auto& endpoint = closed ? profile.closed : profile.open;
      lh::ControllerInput sample;
      sample.fingerIndex = endpoint[0];
      sample.fingerMiddle = endpoint[1];
      sample.fingerRing = endpoint[2];
      sample.fingerPinky = endpoint[3];
      for (double travel : {0., .05, .25, .5, 1.}) {
        sample.trigger = travel;
        sample.gripForce = 1 - travel;
        sample.thumbstickTouch = travel < .5;
        sample.trackpadTouch = !sample.thumbstickTouch;
        auto mapped = sample;
        // Both calibrated and default open hands have zero approach.
        mapped.fingerIndex = closed ? 1 : 0;
        mapped.fingerMiddle = mapped.fingerRing = mapped.fingerPinky = closed ? 1 : 0;
        for (bool held : {true, false}) {
          auto a = hand.Evaluate(sample, held), b = stock.Evaluate(mapped, held);
          EXPECT_EQ(std::memcmp(a.data(), b.data(), sizeof a), 0)
              << "left=" << left << " held=" << held << " closed=" << closed << " trigger=" << travel;
          if (!closed && travel == 0) {
            const auto unmapped = stock.Evaluate(sample, held);
            EXPECT_NE(std::memcmp(a.data(), unmapped.data(), sizeof a), 0);
          }
        }
      }
    }
    in.trigger = in.gripForce = 0;
    hand.Update(in, .01);
    EXPECT_FLOAT_EQ(hand.FilteredCurl(0), 0);
    EXPECT_FLOAT_EQ(hand.FilteredCurl(1), 1);
    EXPECT_FLOAT_EQ(hand.FilteredCurl(2), 0);
    EXPECT_FLOAT_EQ(hand.FilteredCurl(3), .5);
    EXPECT_EQ(hand.IndexApproach(), 0);
    in.fingerIndex = .8;
    hand.SetProfile(profile, true);  // reconnect with the same mapping
    hand.Update(in, .01);
    EXPECT_FLOAT_EQ(hand.FilteredCurl(0), 1);
    hand.SetProfile({});
    hand.Update(in, .01);
    EXPECT_GT(hand.FilteredCurl(1), .8); // no one-frame mapping snap
    for (int i = 0; i < 100; ++i) hand.Update(in, .01);
    EXPECT_LT(hand.FilteredCurl(1), .8);
  }
}

TEST(Fingers, CalibratedIndexApproachAndTipSpacing) {
  const auto file = std::getenv("LH_HAND_POSES");
  if (!file) GTEST_SKIP();
  const FingerProfile narrow{{}, {.10, .5, .5, .5}, {.20, 1, 1, 1}};
  ASSERT_EQ(narrow.InvalidFinger(), -1);
  for (bool left : {false, true}) {
    HandSkeleton hand;
    std::string error;
    ASSERT_TRUE(hand.Load(file, left, &error)) << error;
    hand.SetExperimental(true);
    hand.SetProfile(narrow);
    Eigen::Vector3f across[2];
    auto check = [&](double raw, double curl) {
      SCOPED_TRACE(::testing::Message() << "left=" << left << " raw=" << raw);
      lh::ControllerInput input;
      input.fingerIndex = raw;
      for (int k = 0; k < 40; ++k) hand.Update(input, .25);
      EXPECT_NEAR(hand.FilteredCurl(0), curl, 1e-5);
      if (raw <= .012) { EXPECT_EQ(hand.IndexApproach(), 0); }
      if (raw >= .115) { EXPECT_EQ(hand.IndexApproach(), 1); }
      for (bool held : {false, true}) {
        SCOPED_TRACE(held);
        HandSkeleton::Joints joints;
        const auto bones = hand.Current(held, &joints);
        auto point = [&](int i) { return Eigen::Vector3f(joints[i].data()); };
        // A curled index leaves the open fingertip plane. Measure across the open knuckles.
        if (raw == 0) across[held] = (point(21) - point(6)).normalized();
        for (int tip = 9; tip < 24; tip += 5) {
          const Eigen::Vector3f gap = point(tip + 5) - point(tip);
          EXPECT_GT(across[held].dot(gap), .008f) << tip;
          EXPECT_GT(gap.norm(), tip == 9 ? .030f : .025f) << tip;
        }

      }
    };
    for (int p = 0; p <= 51; ++p) check(p / 255., p / 51.);
    check(.012, .06);
    check(.115, .575);
    check(.12, .60);
  }
}

TEST(Fingers, VerifyNaturalCurlsAndRejectTriggerOnlyChanges) {
  FingerCalibration c{};
  c.candidate = profile;
  c.step = 3;
  lh::runtime::FingerReport r{};
  auto hold = [&](FingerValues p) {
    c.Begin(r.time);
    r.proximity = p;
    for (int i = 0; i < 5; ++i) {
      r.time += .3;
      ++r.sequence;
      ASSERT_TRUE(c.Receive(r));
    }
    if (c.measuring) c.Tick(c.start + 4);
    r.time = std::max(r.time, c.start + 4);
  };
  // Wrong finger and whole-fist movement must not pass.
  hold({.1, .7, .3, .4});
  EXPECT_STREQ(c.error, "curl");
  hold(profile.closed);
  EXPECT_STREQ(c.error, "wholeHand");
  EXPECT_EQ(c.neighbours, 0u);
  hold({.8, .5, .3, .4}); // index curl, substantial middle movement
  EXPECT_EQ(c.neighbours, 0u); // diagnostic is available after return
  hold({.6, .2, .3, .4});
  EXPECT_STREQ(c.error, "return");
  hold({.1, .5, .3, .4});
  EXPECT_EQ(c.step, 5); // next finger need not relax during index return
  EXPECT_EQ(c.neighbours, 2u);
  hold({.1, .7, .3, .4}); // middle was not yet relaxed
  EXPECT_STREQ(c.error, "open");
  hold({.1, .25, .3, .4}); // establish a fresh relaxed middle baseline
  EXPECT_STREQ(c.error, "curl");
  hold({.1, .7, .65, .4}); // middle curl with substantial ring movement
  hold(profile.open);
  EXPECT_EQ(c.step, 7);
  hold({.1, .7, .8, .9}); // ring curl: both neighbors fully curl too
  hold(profile.open);
  EXPECT_EQ(c.step, 9);
  hold({.1, .2, .7, .9});
  hold(profile.open);
  EXPECT_EQ(c.step, FingerCalibration::kVerified);
  c.Begin(r.time);
  r.time += .4;
  r.sequence = 0;
  r.trigger = .06;
  ASSERT_TRUE(c.Receive(r));
  EXPECT_STREQ(c.error, "trigger");
  c.Begin(r.time);
  r.time += .4;
  r.trigger = .05;
  r.click = true;
  ASSERT_TRUE(c.Receive(r));
  EXPECT_STREQ(c.error, "trigger");
  c.Begin(r.time);
  r.time += .4;
  r.sequence = c.sequence + 1;
  r.click = false;
  r.grip = .36;
  ASSERT_TRUE(c.Receive(r));
  EXPECT_STREQ(c.error, "grip");
}

TEST(Fingers, NaturalNeighborMotionDuringVerificationIsNotAnUnstableHold) {
  FingerCalibration c{};
  c.candidate = profile;
  c.step = 7; // ring curl from open
  lh::runtime::FingerReport r{};
  auto capture = [&](bool unstableRing) {
    c.Begin(r.time);
    for (int i = 0; i < 5; ++i) {
      r.time = c.start + .3 + .125*i;
      ++r.sequence;
      r.proximity = {.1, i%2 ? .4 : .7, unstableRing && i%2 ? .5 : .8, i%2 ? .5 : .9};
      ASSERT_TRUE(c.Receive(r));
    }
  };
  capture(true);
  EXPECT_TRUE(c.measuring);
  c.Tick(c.start + 4);
  EXPECT_EQ(c.step, 7);
  EXPECT_STREQ(c.error,"unstable");
  EXPECT_EQ(c.failedFinger, 2);
  capture(false);
  EXPECT_EQ(c.step, 8);
  EXPECT_GT(c.excursion[1], 0.f);
}

TEST(Fingers, SparseVerificationUsesOneCycleWithoutCachedSamples) {
  FingerCalibration c{};
  c.candidate = profile;
  c.step = 3;
  lh::runtime::FingerReport r{};
  auto observe = [&](double t, FingerValues p, bool fresh = true) {
    r.time = t; r.proximity = p;
    if (fresh) ++r.sequence;
    ASSERT_TRUE(c.Receive(r));
  };
  c.Begin(0);
  auto weak = profile.open; weak[0] += .175; weak[1] += .10; // normalized rise .25
  observe(.05, weak); // arrives before the old blind settling period
  observe(.60, weak, false);
  EXPECT_EQ(c.count, 1u);
  EXPECT_EQ(c.step, 3);
  observe(.65, weak);
  ASSERT_EQ(c.step, 4);
  c.Begin(.7);
  observe(.8, profile.open);
  observe(1.4, profile.open);
  ASSERT_EQ(c.step, 5);
  EXPECT_NEAR(c.coupling[0][0], 1, 1e-6);
  EXPECT_NEAR(c.coupling[0][1], .2/.25, 1e-6);
  EXPECT_EQ(c.neighbours, 2u);
  EXPECT_EQ(c.candidate, profile);
}

TEST(Fingers, ChangedGripNaturalCycleKeepsConfirmedBaselineAndEndpoints) {
  FingerCalibration c{};
  const FingerProfile changed{{.18,.22,.26,.33},{.30,.40,.48,.60},{.78,.75,.84,.93}};
  lh::runtime::FingerReport r{};
  auto report = [&](FingerValues pose, double dt = .125) {
    r.time += dt; ++r.sequence; r.proximity = pose;
    ASSERT_TRUE(c.Receive(r));
  };
  // Drumming does not become an endpoint, despite larger excursions.
  for (int i = 0; i < 6; ++i) report(i%2 ? FingerValues{.95,.95,.95,.95} : FingerValues{.02,.04,.05,.06});
  EXPECT_EQ(c.prepCount, 6u);
  auto hold = [&](FingerValues pose) {
    c.Begin(r.time);
    for (int i = 0; i < 6; ++i) report(pose, .3);
  };
  hold(changed.rest); hold(changed.closed); hold(changed.open);
  ASSERT_EQ(c.step, 3);
  EXPECT_EQ(c.candidate, changed);
  for (int f = 0; f < 4; ++f) {
    auto pose = changed.open;
    pose[f] += (changed.closed[f]-changed.open[f]) * .25;
    if (f > 0) pose[f-1] += (changed.closed[f-1]-changed.open[f-1]) * .22;
    if (f < 3) pose[f+1] += (changed.closed[f+1]-changed.open[f+1]) * .22;
    if (f == 2) pose[0] += (changed.closed[0]-changed.open[0]) * .19;
    // A late sample near the open position must not redefine the baseline.
    c.Begin(r.time);
    auto transitional = changed.open;
    transitional[f] += (changed.closed[f]-changed.open[f]) * .09;
    report(transitional, .05);
    for (int j = 0; j < 5; ++j) report(pose, .25);
    ASSERT_EQ(c.step, 4 + 2*f);
    hold(changed.open);
    ASSERT_EQ(c.step, 5 + 2*f);
  }
  EXPECT_EQ(c.candidate, changed);
}

TEST(Fingers, NextFingerNeedsVerifiedRelaxationNotSingleSample) {
  FingerCalibration c{}; c.candidate = profile; c.step = 5; c.initial[1] = .7f;
  lh::runtime::FingerReport r{}; r.proximity = profile.open;
  c.Begin(0);
  r.time = .1; r.sequence = 1; ASSERT_TRUE(c.Receive(r));
  EXPECT_FALSE(c.baselineReady);
  r.time = .7; r.sequence = 2; ASSERT_TRUE(c.Receive(r));
  EXPECT_TRUE(c.baselineReady);
  EXPECT_EQ(c.step, 5);
  r.proximity[1] += .2;
  r.time = .8; r.sequence = 3; ASSERT_TRUE(c.Receive(r));
  r.time = 1.4; r.sequence = 4; ASSERT_TRUE(c.Receive(r));
  EXPECT_EQ(c.step,6);
}

TEST(Fingers, WeakCurlDoesNotPassSingleCycle) {
  FingerCalibration c{}; c.candidate = profile; c.step = 3;
  lh::runtime::FingerReport r{};
  auto hold = [&](FingerValues p) {
    c.Begin(r.time);
    for (int i = 0; i < 3; ++i) {
      ++r.sequence; r.time += .3; r.proximity = p; ASSERT_TRUE(c.Receive(r));
    }
    if (c.measuring) c.Tick(c.start + 4);
    r.time = std::max(r.time, c.start + 4);
  };
  auto weak = profile.open; weak[0] += .7*.19;
  hold(weak);
  ASSERT_EQ(c.step, 3);
  EXPECT_STREQ(c.error,"curl");
  auto strong = profile.open; strong[0] += .7*.35;
  hold(strong); hold(profile.open);
  EXPECT_EQ(c.step, 5);
  EXPECT_EQ(c.candidate, profile);
}

TEST(Fingers, StableLowerIndexReturnRequestsOpenReferenceWithoutChangingProfile) {
  FingerCalibration c{}; c.candidate = profile; c.step = 3;
  c.candidate.open[0] = .18; c.candidate.closed[0] = .88;
  const auto original = c.candidate;
  lh::runtime::FingerReport r{};
  auto hold = [&](FingerValues p) {
    c.Begin(r.time);
    for (int i = 0; i < 6; ++i) {
      ++r.sequence; r.time += .3; r.proximity = p; ASSERT_TRUE(c.Receive(r));
    }
  };
  auto curled = original.open; curled[0] += .35;
  auto relaxed = original.open; relaxed[0] = .09;
  hold(curled); hold(relaxed);
  ASSERT_EQ(c.step, 2);
  EXPECT_STREQ(c.error,"openReference");
  EXPECT_EQ(c.candidate, original);
  hold(relaxed);
  EXPECT_EQ(c.step, 3);
  EXPECT_DOUBLE_EQ(c.candidate.open[0], .09);
  EXPECT_EQ(c.candidate.closed, original.closed);
}

TEST(Fingers, TransientGripAndTriggerDoNotContaminateVerification) {
  FingerCalibration c{}; c.candidate = profile; c.step = 3;
  lh::runtime::FingerReport r{}; r.proximity = profile.open; r.proximity[0] = .7;
  c.Begin(0);
  r.time = .05; r.sequence = 1; r.grip = .4; ASSERT_TRUE(c.Receive(r));
  EXPECT_TRUE(c.measuring); EXPECT_EQ(c.count,0u);
  r.time = .1; r.sequence = 2; r.grip = 0; r.trigger = .10; ASSERT_TRUE(c.Receive(r));
  EXPECT_EQ(c.count,0u);
  r.trigger = 0;
  r.time = .2; r.sequence = 3; ASSERT_TRUE(c.Receive(r));
  r.time = .8; r.sequence = 4; ASSERT_TRUE(c.Receive(r));
  EXPECT_EQ(c.step,4);
  c.Begin(1);
  r.time = 1.1; r.sequence = 5; r.grip = .5; ASSERT_TRUE(c.Receive(r));
  c.Tick(5); EXPECT_STREQ(c.error,"grip"); EXPECT_EQ(c.step,4);
}

TEST(Fingers, VerificationWaitsForStableWindowAndRejectsSparseReferences) {
  FingerCalibration c{};
  c.candidate = profile;
  c.step = 3;
  lh::runtime::FingerReport r{};
  auto send = [&](double t, double index) {
    r.time = t; ++r.sequence; r.proximity = profile.open; r.proximity[0] = index;
    ASSERT_TRUE(c.Receive(r));
  };
  c.Begin(0);
  send(.1, .45); send(.7, .65);
  EXPECT_TRUE(c.measuring);
  send(.8, .75); send(1.4, .75);
  EXPECT_EQ(c.step, 4);
  c.Begin(1.5);
  send(1.6, .1);
  c.Tick(5.5);
  EXPECT_STREQ(c.error, "sparse");
  EXPECT_EQ(c.step, 4);
  c.step = 0;
  c.Begin(6);
  send(6.4, .4); send(7.0, .4);
  c.Tick(10);
  EXPECT_STREQ(c.error, "sparse");
  EXPECT_EQ(c.step, 0);
}

TEST(Fingers, ButtonAfterSettlingDoesNotRecheckCachedA1) {
  for (bool touch : {false, true}) {
    FingerCalibration c{};
    c.step = 2;
    c.candidate.closed.fill(.8);
    c.candidate.rest.fill(.2);
    c.Begin(0);
    lh::runtime::FingerReport r{};
    r.time = .28;
    r.sequence = 1;
    r.triggerTouch = touch;
    r.grip = touch ? 0 : .36;
    ASSERT_TRUE(c.Receive(r));
    r.time = .31;
    r.sequence = 0;
    ASSERT_TRUE(c.Receive(r));
    EXPECT_TRUE(c.measuring);
    EXPECT_EQ(c.count, 0u);
    for (int i = 0; i < 5; ++i) {
      lh::runtime::FingerReport good{};
      good.sequence = i + 2;
      good.time = .35 + .125 * i;
      ASSERT_TRUE(c.Receive(good));
    }
    EXPECT_EQ(c.count, 5u);
    EXPECT_EQ(c.step, 3);

    c.step = 2;
    c.candidate.closed.fill(.8);
    c.candidate.rest.fill(.2);
    c.Begin(1);
    r.time = 1.31;
    r.sequence = 7;
    ASSERT_TRUE(c.Receive(r));
    EXPECT_STREQ(c.error, touch ? "trigger" : "grip");
  }
}

struct Source : lh::runtime::FingerSource {
  bool attached = true, ready = true;
  uint64_t epoch = 1;
  lh::runtime::FingerBatch pending{};
  lh::runtime::FingerConnection Fingers(const std::string&) const override { return {epoch, attached, attached && ready}; }
  std::vector<lh::DeviceUpdate> UpdatesWithFingers(std::vector<lh::runtime::FingerConnection>*) const override { return {}; }
  bool SelectFingers(const std::string& id, uint64_t expected) override {
    return id.empty() || (attached && ready && expected == epoch);
  }
  bool TakeFingers(const std::string&, lh::runtime::FingerBatch& batch) override {
    batch = pending;
    pending.count = 0;
    return attached;
  }
};

TEST(Fingers, SensorOverrideCommandRequiresCurrentIdentityAndIdleSetup) {
  namespace fs = std::filesystem;
  const auto dir = fs::temp_directory_path() / ("lh-override-command-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  Source source;
  FingerSetup setup;
  FingerFrame frame{1,1};
  auto j = nlohmann::json{{"serial","A"},{"action","overrides"},{"generation",setup.generation},
                         {"epoch",source.epoch},{"value",{{"ignoreTriggerTouch",true}}}};
  auto command = [&] { return setup.Command(j,1,1,1,true,source,dir/"index_fingers.json",{},frame,source.Fingers("A"),true); };
  j["epoch"] = source.epoch + 1;
  EXPECT_FALSE(command());
  j["epoch"] = source.epoch;
  source.ready = false;
  EXPECT_FALSE(command());
  source.ready = true;
  j["value"]["ignoreTriggerTouch"] = 1;
  EXPECT_FALSE(command());
  j["value"]["ignoreTriggerTouch"] = true;
  setup.client = 2;
  EXPECT_FALSE(command());
  setup.client = 0;
  ASSERT_TRUE(command());
  auto result = setup.write.get();
  ASSERT_TRUE(result.committed);
  EXPECT_TRUE(result.overrides.at("A").ignoreTriggerTouch);
  fs::remove_all(dir);
}

TEST(Fingers, CommandsAreBoundToTheDisplayedAttachment) {
  Source source;
  FingerSetup setup;
  FingerProfiles profiles{{"A", profile}};
  FingerFrame frame{1, 0};
  auto connection = source.Fingers("A");
  auto command = [&](const nlohmann::json& request) {
    return setup.Command(request, 1, 0, 0, true, source, {}, profiles, frame, connection, true);
  };
  nlohmann::json request{{"serial", "A"}, {"generation", setup.generation}, {"workflow", finger_calibration_protocol::kWorkflow}};
  ++source.epoch;
  for (auto action : {"start", "reset"}) {
    request["action"] = action;
    request["epoch"] = connection.epoch;
    EXPECT_FALSE(command(request));  // Driver snapshot predates reconnect.
    connection = source.Fingers("A");
    EXPECT_FALSE(command(request));  // Only the overlay still has the previous attachment.
    request.erase("epoch");
    EXPECT_FALSE(command(request));
    for (const auto& bad : nlohmann::json::array({nullptr, -1, 2.0, true, "2", UINT64_MAX})) {
      request["epoch"] = bad;
      EXPECT_FALSE(command(request));
    }
    EXPECT_FALSE(setup.write.valid());
    EXPECT_FALSE(setup.client);
    ++source.epoch;
  }
  connection = source.Fingers("A");
  request["action"] = "start";
  request["epoch"] = connection.epoch;
  request.erase("workflow");
  EXPECT_FALSE(command(request));
  request["workflow"] = 1;
  EXPECT_FALSE(command(request));
  request["workflow"] = finger_calibration_protocol::kWorkflow;
  ASSERT_TRUE(command(request));
  request["action"] = "cancel";
  request["serial"] = nullptr;
  EXPECT_EQ(FingerSetup::CommandSerial(request), nullptr);
  EXPECT_FALSE(command(request));
  request["generation"] = setup.generation;
  EXPECT_FALSE(command(request));
  EXPECT_EQ(setup.client, 1u);
  EXPECT_EQ(setup.serial, "A");
}

TEST(Fingers, LegacyDiagnosticFieldDoesNotAffectLivePreview) {
  using State = openhouse::viewer::FingerState;
  FingerSetup setup;
  auto status = setup.Status("A", 0, false, false);
  status["frame"] = {{"sequence",1u},{"age",0.0},{"mode","experimental"},
      {"joints",State::Joints{}},{"curl",std::array<float,4>{.1,.2,.3,.4}},
      {"splay",std::array<float,4>{}}};
  ASSERT_TRUE(State::Parse(status));
  status["frame"]["sensors"] = {{"touch",-1}};
  auto state = State::Parse(status);
  ASSERT_TRUE(state);
  EXPECT_EQ(state->sequence, 1u);
}

TEST(Fingers, MatchedOverlayWireStartAndExplicitRejections) {
  Source source;
  FingerSetup setup;
  FingerFrame frame{1, 1};
  std::string error;
  auto status = nlohmann::json::parse(setup.Status("A", 1, false, false, frame).dump());
  status["epoch"] = source.epoch;
  auto ui = openhouse::viewer::FingerState::Parse(status);
  ASSERT_TRUE(ui);
  ASSERT_TRUE(ui->naturalWorkflow);
  nlohmann::json wire{{"cmd","fingerCalibration"},{"type","command"},{"id",1},
      {"action","start"},{"serial","A"},{"workflow",finger_calibration_protocol::kWorkflow},{"generation",ui->generation},{"epoch",ui->epoch},{"step",-1}};
  auto send = [&](bool enabled, double now) {
    error.clear();
    return setup.Command(nlohmann::json::parse(wire.dump()), 1, now, now, enabled,
        source, {}, {}, frame, source.Fingers("A"), true, {}, &error);
  };
  wire.erase("workflow");
  EXPECT_FALSE(send(true, 1));
  EXPECT_EQ(error, "Driver and overlay calibration workflows do not match.");
  wire["workflow"] = 2;
  EXPECT_FALSE(send(true, 1));
  EXPECT_EQ(error, "Driver and overlay calibration workflows do not match.");
  wire["workflow"] = finger_calibration_protocol::kWorkflow;
  EXPECT_FALSE(send(false, 1));
  EXPECT_EQ(error, "Experimental finger tracking is disabled.");
  EXPECT_FALSE(send(true, 1.26));
  EXPECT_EQ(error, "Free-hand skeleton frame is stale; retry with a live preview.");
  ASSERT_TRUE(send(true, 1));
  EXPECT_TRUE(error.empty());
  EXPECT_EQ(setup.client, 1u);
  EXPECT_EQ(setup.generation, ui->generation + 1);
}

TEST(Fingers, PreviewExpiresWithoutSubmittedFramesDespiteKeepAlive) {
  for (bool initialSuccess : {false, true}) {
    Source source;
    FingerSetup setup;
    FingerFrame frame{1, 0};
    auto command = [&](const char* action, double now) {
      return setup.Command({{"serial","A"},{"action",action},{"workflow",finger_calibration_protocol::kWorkflow},{"epoch",source.epoch},{"generation",setup.generation},
                            {"step",unsigned(setup.hold.step)}}, 1, now, now, true, source, {}, {}, frame, source.Fingers("A"), true);
    };
    ASSERT_TRUE(command("start", 0));
    setup.hold.step = FingerCalibration::kVerified;
    ASSERT_TRUE(command("preview", 0));
    double last = 0;
    if (initialSuccess) {
      last = .375;
      frame.Submit(last, true, true);
      setup.Poll(source, last, last, {}, frame);
      ASSERT_EQ(setup.Status("A", last, false, false, frame)["preview"], true);
    }
    for (double elapsed : {.125, .375, .5}) {
      const double now = last + elapsed;
      frame.Submit(now, true, false);
      ASSERT_TRUE(command("keepAlive", now));
      setup.Poll(source, now, now, {}, frame);
      if (elapsed < .5) EXPECT_EQ(setup.Status("A", now, false, false, frame)["previewPending"], true);
    }
    EXPECT_FALSE(setup.client);
    EXPECT_FALSE(setup.hold.preview);
    EXPECT_FALSE(command("save", last + .5));
  }
}

TEST(Fingers, DelayedBatchDoesNotExtendHoldOrRefreshRawMeters) {
  Source source;
  FingerSetup setup;
  FingerFrame frame;
  setup.serial = "A";
  setup.client = 1;
  setup.hold.Begin(0);
  const lh::runtime::FingerTrigger released{.travelUnknown = false, .clickUnknown = false};
  for (int i = 0; i < 4; ++i) source.pending.Push({}, released, i+1, .3 + i*.02);
  setup.Poll(source, .36, .36, {}, frame);
  source.pending.Push({}, released, 5, .4);
  setup.Poll(source, .95, .95, {}, frame);
  EXPECT_EQ(setup.hold.count, 5u);
  EXPECT_TRUE(setup.hold.measuring);
  EXPECT_FALSE(setup.Status("A", .95, false, false).contains("raw"));
  source.pending.Push({}, released, 6, .81);
  setup.Poll(source, 1, 1, {}, frame);
  EXPECT_EQ(setup.hold.step, 1);
}

TEST(Fingers, RawMetersRequireRecentDistinctA1Reports) {
  FingerSetup setup;
  setup.serial = "A";
  setup.client = 1;
  lh::runtime::FingerReport r{};
  r.sequence = 1;
  ASSERT_TRUE(setup.hold.Receive(r));
  EXPECT_EQ(setup.Status("A", .25, false, false)["raw"].get<FingerValues>(), FingerValues{});
  r.time = .25;
  ASSERT_TRUE(setup.hold.Receive(r));  // duplicate
  r.sequence = 0;
  r.trigger = .1;
  r.time = .3;
  ASSERT_TRUE(setup.hold.Receive(r));
  EXPECT_FALSE(setup.Status("A", .3, false, false).contains("raw"));
  r.sequence = 2;
  ASSERT_TRUE(setup.hold.Receive(r));
  EXPECT_EQ(setup.Status("A", .3, false, false)["raw"].get<FingerValues>(), FingerValues{});
}

TEST(Fingers, LeaseAndTransitions) {
  Source source;
  FingerSetup setup;
  FingerProfiles profiles;
  FingerFrame frame{1, 1};
  auto command = [&](const char* action, uint64_t client = 1, uint64_t generation = 0) {
    return setup.Command({{"action", action}, {"workflow", finger_calibration_protocol::kWorkflow}, {"serial", "A"}, {"epoch", source.epoch},
                          {"generation", generation ? generation : setup.generation},
                          {"step", unsigned(setup.hold.step)}}, client, 1, 1, true, source, {}, profiles, frame, source.Fingers("A"), true);
  };
  for (int step = 0; step <= FingerCalibration::kVerified; ++step) {
    ASSERT_TRUE(command("start"));
    EXPECT_FALSE(command("start", 2));
    EXPECT_FALSE(command("capture", 2));
    EXPECT_FALSE(command("preview"));
    EXPECT_FALSE(command("save"));
    EXPECT_FALSE(command("cancel", 1, setup.generation-1));
    setup.hold.step = step;
    EXPECT_TRUE(command("cancel"));
    EXPECT_FALSE(setup.client);
  }
  ASSERT_TRUE(command("start"));
  ASSERT_TRUE(command("capture"));
  EXPECT_FALSE(command("capture"));
  EXPECT_TRUE(command("retry"));
  EXPECT_FALSE(setup.hold.measuring);
  setup.hold.step = 1;
  const auto old = setup.generation;
  ASSERT_TRUE(setup.Command({{"action","retry"},{"serial","A"},{"generation",old},{"step",0u}},
                            1, 1, 1, true, source, {}, profiles, frame, source.Fingers("A"), true));
  EXPECT_EQ(setup.hold.step, 0);
  EXPECT_FALSE(command("capture", 1, old));
  setup.hold.step = FingerCalibration::kVerified;
  ASSERT_TRUE(command("preview"));
  frame.Submit(2, true, true);
  setup.Poll(source, 2, 4, profiles, frame);
  EXPECT_FALSE(setup.client);
  EXPECT_FALSE(setup.hold.preview);
  EXPECT_FALSE(command("start"));
  frame.Submit(1, true, true);
  ASSERT_TRUE(command("start"));
  source.attached = false;
  setup.Poll(source, 2, 2, profiles, frame);
  EXPECT_FALSE(setup.client);
}

TEST(Fingers, OnlyAcceptedRestartsRenewTheLease) {
  Source source;
  FingerSetup setup;
  FingerFrame frame{1, 10};
  auto command = [&](const char* action, double clock, uint64_t client = 1, unsigned step = 0) {
    return setup.Command({{"action", action}, {"workflow", finger_calibration_protocol::kWorkflow}, {"serial", "A"}, {"epoch", source.epoch},
                          {"generation", setup.generation}, {"step", step}},
                         client, 10 + clock, clock, true, source, {}, {}, frame, source.Fingers("A"), true);
  };
  ASSERT_TRUE(command("start", 0));
  for (double clock : {.8, 1.6, 2.4}) ASSERT_TRUE(command("retry", clock));
  setup.Poll(source, 13.1, 3.1, {}, frame);
  ASSERT_EQ(setup.client, 1u);
  EXPECT_FALSE(command("retry", 3.2, 2));
  EXPECT_FALSE(command("retry", 4, 1, 1));
  setup.Poll(source, 15.39, 5.39, {}, frame);
  EXPECT_EQ(setup.client, 1u);
  EXPECT_FALSE(command("retry", 5.4));
  setup.Poll(source, 15.4, 5.4, {}, frame);
  EXPECT_EQ(setup.client, 0u);
}

TEST(Fingers, PreviewChangesTheSubmittedHandAndCancelRestoresTheSavedMapping) {
  const auto file = std::getenv("LH_HAND_POSES");
  if (!file) GTEST_SKIP();
  HandSkeleton hand;
  std::string error;
  ASSERT_TRUE(hand.Load(file, false, &error)) << error;
  hand.SetExperimental(true);
  Source source;
  FingerSetup setup;
  FingerProfiles profiles{{"A", profile}};
  FingerFrame frame;
  frame.SetProfile(profiles.at("A"));
  auto command = [&](const char* action, uint64_t client = 1) {
    return setup.Command({{"action", action}, {"workflow", finger_calibration_protocol::kWorkflow}, {"serial", "A"}, {"epoch", source.epoch},
                          {"generation", setup.generation}, {"step", unsigned(setup.hold.step)}},
                         client, 1, 1, true, source, {}, profiles, frame, source.Fingers("A"), true);
  };
  auto submit = [&](float expected) {
    frame.Apply(hand, source.Fingers("A").ready);
    lh::ControllerInput in;
    in.fingerIndex = .4;
    for (int i = 0; i < 150; ++i) hand.Update(in, .01);
    HandSkeleton::Joints joints{};
    hand.Current(false, frame.wantJoints ? &joints : nullptr);
    frame.Submit(1, frame.wantJoints, true);
    EXPECT_FALSE(frame.wantJoints);
    EXPECT_NEAR(hand.FilteredCurl(0), expected, 1e-5);
    return joints[9];  // Free-hand index tip.
  };
  frame.wantJoints = true;
  const auto saved = submit(3.f / 7);
  ASSERT_TRUE(command("start"));
  setup.hold.step = FingerCalibration::kVerified;
  setup.hold.candidate = profile;
  setup.hold.candidate.open[0] = .4;
  // Preview arrives between telemetry ticks, after the last request was consumed.
  ASSERT_TRUE(command("preview"));
  EXPECT_FALSE(frame.Fresh(1));
  EXPECT_FALSE(command("save"));
  ASSERT_TRUE(frame.wantJoints);
  EXPECT_NE(submit(0), saved);
  EXPECT_TRUE(setup.Status("A", 1, true, false, frame)["preview"].get<bool>());
  EXPECT_FALSE(command("save", 2));
  EXPECT_FALSE(command("cancel", 2));
  ASSERT_TRUE(command("cancel"));
  EXPECT_FALSE(frame.Fresh(1));
  frame.wantJoints = true;
  EXPECT_EQ(submit(3.f / 7), saved);
}

TEST(Fingers, CaptureThroughSaveAndReset) {
  namespace fs = std::filesystem;
  auto dir = fs::temp_directory_path() / ("lh-setup-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  auto path = dir / "index_fingers.json";
  Source source;
  FingerSetup setup;
  FingerProfiles profiles;
  lh::runtime::FingerReport r{};
  FingerFrame frame{1, 0};
  bool active = true;
  auto command = [&](const char* action, uint64_t epoch = 0) {
    return setup.Command({{"action",action},{"workflow",finger_calibration_protocol::kWorkflow},{"generation",setup.generation},{"serial","B"},{"epoch",epoch ? epoch : source.epoch},
                          {"step",unsigned(setup.hold.step)}},
                         1, r.time, r.time, true, source, path, profiles, frame, source.Fingers("B"), active);
  };
  ASSERT_TRUE(command("start"));
  for (int step = 0; step < FingerCalibration::kVerified; ++step) {
    ASSERT_EQ(setup.hold.step, step);
    ASSERT_TRUE(command("keepAlive"));
    ASSERT_TRUE(command("capture"));
    r.proximity = step == 0 ? profile.rest : step == 1 ? profile.closed : profile.open;
    if (step >= 3 && step % 2) r.proximity[finger_calibration_protocol::Finger(step)] = profile.closed[finger_calibration_protocol::Finger(step)];
    for (int i = 0; i < 6; ++i) {
      r.time += .2;
      ++r.sequence;
      source.pending.reports[source.pending.count++] = r;
    }
    setup.Poll(source, r.time, r.time, profiles, frame);
  }
  frame.Submit(r.time, true, true);
  ASSERT_TRUE(command("preview"));
  ASSERT_TRUE(profiles.empty());
  auto status = [&] { return setup.Status("B", r.time, false, false, frame); };
  EXPECT_FALSE(command("save"));
  EXPECT_EQ(status()["previewPending"], true);
  frame.Submit(r.time, true, false);
  EXPECT_FALSE(command("save"));
  frame.Submit(r.time, true, true);
  EXPECT_EQ(status()["preview"], true);
  frame.Submit(r.time, false, false);
  EXPECT_EQ(status()["preview"], false);
  EXPECT_FALSE(command("save"));
  frame.Submit(r.time, true, true);
  fs::create_directories(dir);
  lh::platform::ProcessLock lock;
  ASSERT_TRUE(lock.Acquire(std::chrono::milliseconds(100), path));
  ASSERT_TRUE(command("save"));
  EXPECT_EQ(setup.write.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
  EXPECT_FALSE(command("save"));
  EXPECT_FALSE(command("retry"));
  EXPECT_TRUE(command("keepAlive"));
  EXPECT_FALSE(fs::exists(path));
  lock.Release();
  auto saved = setup.write.get();
  ASSERT_TRUE(saved.committed);
  profiles = saved.profiles;
  setup.Cancel(source, profiles, &frame);
  EXPECT_EQ(ReadFingerProfiles(path).profiles.at("B"), profile);
  EXPECT_FALSE(command("save"));

  // Replacing a calibrated profile also needs an actual frame with the new mapping.
  frame.Submit(r.time, true, true);
  ASSERT_TRUE(command("start"));
  setup.hold.step = FingerCalibration::kVerified;
  setup.hold.candidate = profile;
  setup.hold.candidate.open[0] = 0;
  ASSERT_TRUE(command("preview"));
  EXPECT_FALSE(command("save"));
  frame.Submit(r.time, true, true);
  ASSERT_TRUE(lock.Acquire(std::chrono::milliseconds(100), path));
  ASSERT_TRUE(command("save"));
  setup.Poll(source, r.time, r.time + 3, profiles, frame);
  lock.Release();
  EXPECT_THROW(setup.write.get(), std::exception);
  EXPECT_EQ(ReadFingerProfiles(path).profiles.at("B"), profile);
  // The host declined activation. Only Reset is allowed, even before the first A1.
  active = false;
  frame.Submit(r.time, true, true);
  EXPECT_FALSE(command("start"));
  source.ready = false;
  frame.Reset();
  const auto stale = source.epoch++;
  EXPECT_FALSE(command("reset", stale));
  source.attached = false;
  EXPECT_FALSE(command("reset"));
  source.attached = true;
  fs::create_directory(dir / "index_fingers.json.tmp");
  ASSERT_TRUE(command("reset"));
  EXPECT_THROW(setup.write.get(), std::exception);
  EXPECT_EQ(ReadFingerProfiles(path).profiles.at("B"), profile);
  fs::remove(dir / "index_fingers.json.tmp");
  ASSERT_TRUE(command("reset"));
  EXPECT_TRUE(setup.write.get().committed);
  EXPECT_TRUE(ReadFingerProfiles(path).profiles.empty());
  fs::remove_all(dir);
}

TEST(Fingers, OverlayStateAndCommandRecovery) {
  using namespace openhouse::viewer;
  FingerSetup setup;
  auto disconnected = setup.Status("A", 0, true, false);
  disconnected["attached"] = false;
  EXPECT_FALSE(FingerState::Parse(disconnected)->identityUnconfirmed);
  disconnected["identityUnconfirmed"] = true;
  auto uncertain = FingerState::Parse(disconnected);
  ASSERT_TRUE(uncertain);
  EXPECT_TRUE(uncertain->identityUnconfirmed);
  EXPECT_FALSE(uncertain->attached);
  disconnected["attached"] = true;
  EXPECT_FALSE(FingerState::Parse(disconnected));
  disconnected["identityUnconfirmed"] = "true";
  EXPECT_FALSE(FingerState::Parse(disconnected));
  setup.serial = "A";
  setup.client = 1;
  auto json = setup.Status("A", 0, true, false);
  for (auto [field, high] : {std::pair{"step", FingerCalibration::kVerified}, {"count", 1024}, {"failedFinger", 3}, {"neighbours", 15}}) {
    auto bad = json;
    bad[field] = high;
    EXPECT_TRUE(FingerState::Parse(bad));
    for (const auto& n : nlohmann::json::array({-2, high + 1, 0.5, 1e100, 4294967296ULL, UINT64_MAX, true})) {
      bad[field] = n;
      EXPECT_FALSE(FingerState::Parse(bad)) << field << " " << n;
    }
  }
  auto state = *FingerState::Parse(json);
  EXPECT_TRUE(state.Left("left_hand"));
  EXPECT_FALSE(state.Left("right_hand"));
  for (bool left : {true, false}) {
    json["left"] = left;
    auto swapped = FingerState::Parse(json);
    ASSERT_TRUE(swapped);
    EXPECT_EQ(swapped->Left(left ? "right_hand" : "left_hand"), left);
  }
  EXPECT_FALSE(state.Ended(state.generation, 0, false));
  auto idle = state;
  idle.step = -1;
  EXPECT_FALSE(idle.Ended(idle.generation + 1, 0, false));  // Reply before status.
  EXPECT_FALSE(idle.Ended(idle.generation, 0, true));      // Status before reply.
  EXPECT_TRUE(idle.Ended(idle.generation, 0, false));
  ++idle.generation;
  EXPECT_TRUE(idle.Ended(state.generation, .05, false));
  EXPECT_FALSE(idle.Ended(state.generation, .3, false));
  state.age = .125;
  EXPECT_FALSE(state.Stale(.125));
  EXPECT_TRUE(state.Stale(.126));
  EXPECT_TRUE(state.Stale(-.1));
  state.busy = false;
  FingerReset reset{"A", state.generation, 42, state.epoch};
  EXPECT_TRUE(reset.Matches("A", state, 42));
  EXPECT_FALSE(reset.Matches("B", state, 42));
  EXPECT_FALSE(reset.Matches("A", state, 43));
  state.attached = false;
  EXPECT_FALSE(reset.Matches("A", state, 42));
  state.attached = true;
  ++state.generation;
  EXPECT_FALSE(reset.Matches("A", state, 42));
  FingerGuide guide;
  guide.Follow(state, 10, 10);
  guide.Follow(state, 12, 12);
  EXPECT_FALSE(guide.CaptureDue(14, false));
  EXPECT_FALSE(guide.CaptureDue(15, true));
  EXPECT_TRUE(guide.CaptureDue(15, false));
  EXPECT_TRUE(guide.KeepAfterRejection("capture", 15, 15));
  EXPECT_FALSE(guide.CaptureDue(16, false));
  EXPECT_TRUE(guide.CaptureDue(17, false));
  state.step = 1;
  guide.Follow(state, 18, 18);
  EXPECT_EQ(guide.cue, 20);
  EXPECT_TRUE(guide.KeepAfterRejection("retry", 18, 18));
  EXPECT_FALSE(guide.KeepAfterRejection("start", 18, 18));
  guide.previewRequested = true;
  EXPECT_TRUE(guide.KeepAfterRejection("preview", 18, 18));
  EXPECT_FALSE(guide.previewRequested);
}

TEST(Fingers, IgnoreRepliesAfterTimeoutOrCompletion) {
  using openhouse::viewer::IsPendingReply;
  uint64_t pending = 41;
  EXPECT_TRUE(IsPendingReply(41, pending, false));
  EXPECT_FALSE(IsPendingReply(40, pending, false));  // heartbeat
  pending = 0;  // save or reset timed out, or its first reply was handled
  EXPECT_FALSE(IsPendingReply(41, pending, false));
  EXPECT_FALSE(IsPendingReply(0, pending, false));
  EXPECT_FALSE(IsPendingReply(41, 42, false));
  EXPECT_TRUE(IsPendingReply(43, 42, true));  // another pending command
}

TEST(Fingers, FailedSaveKeepsErrorUntilDraftConfirmedActive) {
  using namespace openhouse::viewer;
  FingerState preview, ended;
  preview.step = FingerCalibration::kVerified;
  preview.preview = true;
  ended.generation = preview.generation + 1;
  for (bool statusFirst : {true, false}) {
    FingerGuide guide;
    if (statusFirst) EXPECT_FALSE(ended.Ended(preview.generation, 0, true));
    ASSERT_TRUE(guide.KeepAfterRejection("save", 10, 4));
    if (!statusFirst) guide.Follow(preview, 10.01, 3.99);
    ASSERT_TRUE(ended.Ended(preview.generation, 0, false));
    EXPECT_TRUE(guide.rejectedSave);
    guide.Restart();
    EXPECT_FALSE(guide.rejectedSave);
  }
  FingerGuide retry;
  ASSERT_TRUE(retry.KeepAfterRejection("save", 10, 4));
  retry.Follow(preview, 10.1, 4.05);
  EXPECT_FALSE(retry.rejectedSave);  // A later interruption should be reported normally.
}

TEST(Fingers, HideCancelsDraftAcrossReopen) {
  openhouse::viewer::FingerGuide guide;
  EXPECT_TRUE(guide.CancelOnExit(true, true, false));
  for (bool restart : {false, true}) {
    EXPECT_FALSE(guide.CancelOnExit(true, true, true));
    EXPECT_FALSE(guide.CancelOnExit(false, true, true));
    if (restart) guide.Restart();  // start/retry reply advances the generation
    EXPECT_TRUE(guide.CancelOnExit(false, true, false));
    EXPECT_FALSE(guide.CancelOnExit(false, false, false));
  }
  EXPECT_FALSE(guide.CancelOnExit(true, true, true));
  EXPECT_FALSE(guide.CancelOnExit(false, false, false));  // save/reset completed
  EXPECT_FALSE(guide.CancelOnExit(false, true, false));
}

TEST(Fingers, ProjectedFingerLifts) {
  using openhouse::viewer::FingerState;
  const auto file = std::getenv("LH_HAND_POSES");
  if (!file) GTEST_SKIP();
  std::array<std::array<float, 2>, 4> right;
  for (bool left : {false, true}) {
    HandSkeleton hand;
    std::string error;
    ASSERT_TRUE(hand.Load(file, left, &error));
    hand.SetExperimental(true);
    auto pose = [&](int lift) {
      lh::ControllerInput in;
      in.fingerIndex = lift != 0;
      in.fingerMiddle = lift != 1;
      in.fingerRing = lift != 2;
      in.fingerPinky = lift != 3;
      for (int i = 0; i < 100; ++i) hand.Update(in, .01);
      HandSkeleton::Joints joints;
      hand.Current(false, &joints);
      return joints;
    };
    const auto closed = pose(-1);
    for (int lift = 0; lift < 4; ++lift) {
      const auto raised = pose(lift);
      for (int i = 0; i < 4; ++i) {
        auto tip = [&](float t) { return FingerState::Project(closed, raised, 9 + 5*i, t, left); };
        const auto a = tip(0), b = tip(1), mid = tip(.5f);
        for (int k = 0; k < 1; ++k) EXPECT_NEAR(mid[k], (a[k]+b[k])*.5f, 1e-5);
        if (i != lift) {
          EXPECT_NEAR(a[1], b[1], .05);
          continue;
        }
        EXPECT_LT(b[1], a[1] - .1);
        if (!left) right[i] = b;
        else {
          EXPECT_NEAR(b[0], -right[i][0], 1e-5);
          EXPECT_NEAR(b[1], right[i][1], 1e-5);
        }
      }
    }
  }
  EXPECT_LT(right[0][0], right[3][0]);
}

TEST(Fingers, ActivePreviewBelongsOnlyToTheMatchingDraft) {
  using openhouse::viewer::FingerState;
  FingerSetup setup;
  setup.serial = "A";
  setup.client = 1;
  setup.hold.step = FingerCalibration::kVerified;
  setup.hold.preview = true;
  for (bool saved : {false, true}) {
    auto preview = setup.Status("A", 0, saved, false, {1, 0});
    preview["frame"] = {{"sequence", 1u}, {"age", 0}, {"mode", "calibrated"}, {"curl", FingerValues{}},
                        {"splay", FingerValues{}}, {"joints", FingerState::Joints{}}};
    auto visible = FingerState::Parse(preview);
    ASSERT_TRUE(visible && visible->preview && visible->busy);
    EXPECT_TRUE(visible->OwnsDraft("A", "A", setup.generation));
    EXPECT_FALSE(visible->OwnsDraft("A", "", setup.generation));
    EXPECT_FALSE(visible->OwnsDraft("A", "B", setup.generation));
    EXPECT_FALSE(visible->OwnsDraft("A", "A", setup.generation - 1));
  }
}

TEST(Fingers, TelemetryGeometryAndMalformedFrames) {
  using openhouse::viewer::FingerState;
  EXPECT_FALSE(FingerState::Parse({}));
  const auto file = std::getenv("LH_HAND_POSES");
  if (!file) GTEST_SKIP();
  FingerSetup setup;
  auto status = setup.Status("A", 0, false, false);
  EXPECT_EQ(FingerState::Parse(status)->sequence, 0u);
  for (bool left : {true, false}) {
    HandSkeleton hand;
    std::string error;
    ASSERT_TRUE(hand.Load(file, left, &error));
    hand.SetExperimental(true);
    lh::ControllerInput in;
    in.trigger = .6;
    in.aTouch = true;
    hand.Update(in, .01);
    HandSkeleton::Joints joints;
    auto bones = hand.Current(false, &joints);
    auto& frame = status["frame"];
    frame = {{"sequence", 1u}, {"age", .05}, {"mode", "experimental"}, {"curl", FingerValues{}},
             {"splay", FingerValues{}}, {"joints", joints}};
    auto decoded = FingerState::Parse(nlohmann::json::parse(status.dump()));
    ASSERT_TRUE(decoded);
    for (int i = 0; i < 5; ++i)
      for (int k = 0; k < 3; ++k)
        EXPECT_NEAR(decoded->joints[4+5*i][k], bones[26+i].position.v[k] - bones[1].position.v[k], 1e-6);
    frame["joints"][0] = {1, 2};
    EXPECT_FALSE(FingerState::Parse(status));
    frame["joints"] = joints;
    frame["curl"][0] = nullptr;
    EXPECT_FALSE(FingerState::Parse(status));
  }
}
}  // namespace
