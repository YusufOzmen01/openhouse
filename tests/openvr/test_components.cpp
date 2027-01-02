#include "common/test_paths.hpp"
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <Eigen/Geometry>
#include <gtest/gtest.h>
#include "openvr/background_writer.hpp"
#include "openvr/hand_skeleton.hpp"
#include "openvr/raw_alignment.hpp"
#include "openvr/settings_cache.hpp"
#include "openvr/steam_rooms.hpp"
#include "openvr/vrchat_calibration.hpp"
#include "openvr/tracker_roles.hpp"
#include "report/tracker_assignments.hpp"
#include "runtime/room_map.hpp"
#include <fstream>
#include <set>
#include <sstream>
#include "openvr/room_publisher.hpp"
#ifdef _WIN32
#include <windows.h>
#undef SendMessage  // IVRMailbox::SendMessage, below
#elif defined(__linux__)
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#endif
#include "openvr/host_frame.hpp"
#include "openvr/haptic_routing.hpp"
#include "openvr/lost_hold.hpp"
#include "openvr/telemetry_server.hpp"
#include "openvr/watchdog.hpp"
#include "openvr/device_abi.hpp"
#include "openvr/stock_hmd.hpp"
#include "openvr/pairing_mailbox.hpp"
#include "lh/angles.hpp"
#include "lh/session.hpp"
#include <cstring>
#include <deque>
#include "common/net.hpp"
#include "lh/log_level.hpp"
#include <chrono>
#include <nlohmann/json.hpp>
#include <thread>
#include "platform/platform.hpp"
#include "transport/usb/haptics.hpp"
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>

TEST(Haptics, MatchesStockEncoding) {
  // Captured from stock on SteamVR Identify (duration 0, 200 Hz, amplitude 0.125):
  // ff 8f 08 00 f4 01 f4 01 01 00 ff.
  const auto identify = lh::usb::HapticReport(200, .125, 0);
  const std::array<uint8_t, 11> captured{0xff, 0x8f, 0x08, 0x00, 0xf4, 0x01, 0xf4, 0x01, 0x01, 0x00, 0xff};
  for (size_t i = 0; i < captured.size(); ++i) EXPECT_EQ(identify[i], captured[i]) << i;
  // 0x3f4e50, regular pulse: period 5 ms <= 7.998 ms, so on = a*(T/2 - 80us) + 80us.
  const auto r = lh::usb::HapticReport(200, .5, .1);
  EXPECT_NEAR(r[4] + 256 * r[5], 1290, 1);
  EXPECT_NEAR(r[6] + 256 * r[7], 3710, 1);
  EXPECT_EQ(r[8] + 256 * r[9], 20);
  const auto stop = lh::usb::HapticReport(0, 0, 0);
  EXPECT_EQ(stop[4] + stop[5] + stop[6] + stop[7] + stop[8] + stop[9], 0);
  const auto invalid = lh::usb::HapticReport(NAN, 1, 1);
  EXPECT_EQ(invalid[6] + invalid[7] + invalid[8] + invalid[9], 0);
  const auto bounded = lh::usb::HapticReport(1e9, 1e9, 1e9);  // stock caps at 300 us x 33333
  EXPECT_EQ(bounded[8] + 256 * bounded[9], 0x8235);
}

TEST(DeviceCommands, PowerOffWireFormat) {
  const auto report = lh::usb::PowerOffReport();
  EXPECT_EQ(report.size(), 64u);
  EXPECT_EQ(report[0], 0xff); EXPECT_EQ(report[1], 0x9f); EXPECT_EQ(report[2], 4);
  EXPECT_EQ(std::string(report.begin() + 3, report.begin() + 7), "off!");
  for (size_t i = 7; i < report.size(); ++i) EXPECT_EQ(report[i], 0);
}

// As stock and lighthouse_console send it to a quiet dongle: report ff, opcode a1, no data.
TEST(DeviceCommands, ReceiverKeepaliveWireFormat) {
  const auto report = lh::usb::ReceiverKeepaliveReport();
  EXPECT_EQ(report.size(), 64u);
  EXPECT_EQ(report[0], 0xff);
  EXPECT_EQ(report[1], 0xa1);
  for (size_t i = 2; i < report.size(); ++i) EXPECT_EQ(report[i], 0);
}

TEST(DeviceCommands, RoutesModernAndLegacyHapticsWithoutBroadcast) {
  vr::VREvent_t e{}; e.eventType = vr::VREvent_Input_HapticVibration;
  e.trackedDeviceIndex = vr::k_unTrackedDeviceIndexInvalid;
  e.data.hapticVibration.containerHandle = 100;
  e.data.hapticVibration.componentHandle = 200;
  EXPECT_TRUE(lh::openvr::MatchesHaptic(e, 2, 100, 200));
  e.data.hapticVibration.containerHandle = 0;
  EXPECT_TRUE(lh::openvr::MatchesHaptic(e, 2, 100, 200));
  e.data.hapticVibration.componentHandle = 0;
  EXPECT_FALSE(lh::openvr::MatchesHaptic(e, 2, 100, 200));
  e.trackedDeviceIndex = 2;
  EXPECT_TRUE(lh::openvr::MatchesHaptic(e, 2, 100, 200));
  EXPECT_FALSE(lh::openvr::MatchesHaptic(e, 3, 101, 201));
  e.data.hapticVibration.componentHandle = 999;
  EXPECT_FALSE(lh::openvr::MatchesHaptic(e, 2, 100, 200));
}

// Monado's steamvr_lh (ControllerDevice::set_output): the device Activate(n)'d gets
// container n + 1 from TrackedDeviceToPropertyContainer, but its haptic events carry
// container n and device index n - 1. The component handle is what identifies it.
TEST(DeviceCommands, RoutesMonadoHapticsByComponent) {
  vr::VREvent_t e{}; e.eventType = vr::VREvent_Input_HapticVibration;
  const uint32_t first = 1, second = 2;  // Activate(device_idx + 1)
  e.trackedDeviceIndex = second - 1;
  e.data.hapticVibration.containerHandle = second;      // Monado's container_handle
  e.data.hapticVibration.componentHandle = 0x2000000a;  // second's /output/haptic
  EXPECT_TRUE(lh::openvr::MatchesHaptic(e, second, second + 1, 0x2000000a));
  // the first device's container is the event's: it must still not vibrate
  EXPECT_FALSE(lh::openvr::MatchesHaptic(e, first, first + 1, 0x20000005));
  EXPECT_FALSE(lh::openvr::MatchesHaptic(e, first, second, 0x20000005));
}

namespace {
// Model-space (root-relative) joint positions and rotations, OpenVR's parent chain.
std::array<Eigen::Isometry3f, 26> Globals(const lh::openvr::HandSkeleton::Bones& b) {
  static constexpr int parent[26] = {-1,0,1,2,3,4,1,6,7,8,9,1,11,12,13,14,1,16,17,18,19,1,21,22,23,24};
  std::array<Eigen::Isometry3f, 26> g;
  for (int i = 0; i < 26; ++i) {
    Eigen::Isometry3f local = Eigen::Isometry3f::Identity();
    local.linear() = Eigen::Quaternionf(b[i].orientation.w, b[i].orientation.x, b[i].orientation.y, b[i].orientation.z).toRotationMatrix();
    local.translation() = Eigen::Vector3f(b[i].position.v[0], b[i].position.v[1], b[i].position.v[2]);
    g[i] = parent[i] < 0 ? local : g[parent[i]] * local;
  }
  return g;
}
float Deg(const vr::VRBoneTransform_t& b) { return 2 * std::acos(std::min(1.f, std::abs(b.orientation.w))) * 57.29578f; }
}  // namespace

TEST(Skeleton, ValidArticulationAndOpenVRLeftHand) {
  const char* file = std::getenv("LH_HAND_POSES");
  if (!file) GTEST_SKIP() << "set LH_HAND_POSES to Valve's installed vr_glove_right_poses.glb";
  lh::openvr::HandSkeleton right, left;
  std::string error;
  ASSERT_TRUE(right.Load(file, false, &error)) << error;
  ASSERT_TRUE(left.Load(file, true, &error)) << error;
  lh::ControllerInput input;
  const auto open = right.Evaluate(input, true);
  input.fingerIndex = .9; input.fingerMiddle = .8; input.fingerRing = .7; input.fingerPinky = .6;
  input.aTouch = true; input.bTouch = true;
  for (bool controller : {true, false}) {
    const auto r = right.Evaluate(input, controller), l = left.Evaluate(input, controller);
    const auto gr = Globals(r), gl = Globals(l);
    bool moved = false, thumb = false;
    for (int i = 0; i < 31; ++i) {
      const auto& q = r[i].orientation;
      EXPECT_NEAR(q.w*q.w + q.x*q.x + q.y*q.y + q.z*q.z, 1, 1e-5);
      if (i > 6 && std::abs(q.z - open[i].orientation.z) > .01) moved = true;
      if (i >= 3 && i <= 4 && std::abs(q.z - open[i].orientation.z) > .01) thumb = true;
    }
    EXPECT_TRUE(moved);
    EXPECT_TRUE(thumb) << "a touched face button curls the thumb";
    for (int i = 0; i < 26; ++i) {
      // The hands are mirror images in model space...
      EXPECT_NEAR(gl[i].translation().x(), -gr[i].translation().x(), 1e-5) << i;
      EXPECT_NEAR(gl[i].translation().y(), gr[i].translation().y(), 1e-5) << i;
      EXPECT_NEAR(gl[i].translation().z(), gr[i].translation().z(), 1e-5) << i;
      // ...with OpenVR's bone frames: inside a finger the left bone has the right one's
      // rotation and the negated offset (Valve's reference left/right open hands).
      const bool inFinger = i >= 3 && i != 6 && i != 11 && i != 16 && i != 21;
      if (inFinger) {
        for (int k = 0; k < 3; ++k) EXPECT_NEAR(l[i].position.v[k], -r[i].position.v[k], 1e-5) << i;
        EXPECT_NEAR(std::abs(l[i].orientation.w * r[i].orientation.w + l[i].orientation.x * r[i].orientation.x +
                             l[i].orientation.y * r[i].orientation.y + l[i].orientation.z * r[i].orientation.z), 1, 1e-5) << i;
      }
    }
    // Aux bones sit on the fingertips they summarize.
    for (int f = 0; f < 5; ++f)
      EXPECT_LT((Eigen::Vector3f(l[26 + f].position.v) - gl[f == 0 ? 5 : 10 + (f - 1) * 5].translation()).norm(), 1e-5);
  }
  // Without the controller (all Monado reads): a full grip closes every finger into
  // a fist, the index included; with it, the fingers wrap the handle.
  input = {};
  input.fingerIndex = input.fingerMiddle = input.fingerRing = input.fingerPinky = 1;
  input.trigger = 1;
  const auto fist = right.Evaluate(input, false);
  const auto openHand = right.Evaluate(lh::ControllerInput{}, false);
  for (int f = 0; f < 4; ++f) {
    float bend = 0;
    for (int k = 7; k <= 9; ++k) bend += Deg(fist[size_t(k + 5 * f)]);
    EXPECT_GT(bend, 150) << "finger " << f << " closes";
    EXPECT_LT(bend, 300) << "finger " << f << " stays a fist";
  }
  EXPECT_GT(Deg(fist[8]), Deg(openHand[8]) + 40) << "the index closes all the way";
}

// The thumb has its own pose for what it rests on, as the stock Index hand: A, B,
// both, the stick (by deflection) and the pad (by position), in both motion ranges.
TEST(Skeleton, ThumbFollowsWhatItTouchesSmoothly) {
  const char* file = std::getenv("LH_HAND_POSES");
  if (!file) GTEST_SKIP() << "set LH_HAND_POSES to Valve's installed vr_glove_right_poses.glb";
  lh::openvr::HandSkeleton hand;
  std::string error;
  ASSERT_TRUE(hand.Load(file, false, &error)) << error;
  auto tip = [](const lh::openvr::HandSkeleton::Bones& b) { return Eigen::Vector3f(b[26].position.v); };
  for (bool controller : {true, false}) {
    std::vector<std::pair<std::string, lh::ControllerInput>> cases;
    lh::ControllerInput in;
    cases.push_back({"rest", in});
    in = {}; in.aClick = in.aTouch = true; cases.push_back({"A pressed", in});
    in = {}; in.bClick = in.bTouch = true; cases.push_back({"B pressed", in});
    in = {}; in.thumbstickTouch = true; cases.push_back({"stick", in});
    in.thumbstickX = 1; cases.push_back({"stick right", in});
    in = {}; in.trackpadTouch = true; in.trackpadY = 1; cases.push_back({"pad top", in});
    in.trackpadY = -1; cases.push_back({"pad bottom", in});
    std::vector<Eigen::Vector3f> tips;
    for (const auto& [name, input] : cases) tips.push_back(tip(hand.Evaluate(input, controller)));
    for (size_t i = 0; i < tips.size(); ++i)
      for (size_t k = i + 1; k < tips.size(); ++k) {
        if (!controller && (cases[i].first == "A pressed" || cases[i].first == "B pressed") &&
            (cases[k].first == "A pressed" || cases[k].first == "B pressed")) continue;  // both curl onto the buttons
        if (!controller && cases[i].first == "rest" && cases[k].first == "pad top") continue;  // stock: the pad's top is the rest pose
        EXPECT_GT((tips[i] - tips[k]).norm(), 0.002f) << (controller ? "with" : "without") << " controller: "
                                                      << cases[i].first << " vs " << cases[k].first;
      }
  }
  // Moving from the stick to the pad fades: no frame jumps the thumb tip by > 1 cm.
  lh::openvr::HandSkeleton live = hand;
  lh::ControllerInput in;
  in.thumbstickTouch = true;
  for (int i = 0; i < 100; ++i) live.Update(in, 0.005);
  for (bool controller : {true, false}) {
    lh::openvr::HandSkeleton step = live;
    lh::ControllerInput pad;
    pad.trackpadTouch = true; pad.trackpadY = -1;
    Eigen::Vector3f last = tip(step.Current(controller));
    float largest = 0;
    for (int i = 0; i < 200; ++i) {
      step.Update(pad, 0.005);
      const Eigen::Vector3f now = tip(step.Current(controller));
      largest = std::max(largest, (now - last).norm());
      last = now;
    }
    EXPECT_LT(largest, 0.01f) << (controller ? "with" : "without") << " controller";
    EXPECT_LT((last - tip(hand.Evaluate(pad, controller))).norm(), 1e-4f) << "settles on the pad pose";
  }
  live.Update(in, 0.005);
  EXPECT_FALSE(hand.Load("/nonexistent.glb", false, &error));
}

// lighthousedb.json still levels the room the way the stock driver last saw the origin (a
// base since moved: 40 deg off); our room is level (RoomMap::LevelOrigin). The host frame
// keeps SteamVR's origin and yaw but comes out level.
TEST(RawAlignment, TakesTheLevelFromOurRoomNotAStaleDatabase) {
  const auto path = (std::filesystem::temp_directory_path() / ("lh-test-rawalign-" + std::to_string(lh::platform::ProcessId()) + ".json")).string();
  {
    std::ofstream f(path);
    f << R"({"known_universes": [{"id": "77", "tilt": {"pitch": 0.698, "roll": 0.0},
             "base_stations": [{"base_serial_number": 1,
               "target_pose": {"pose": [0, 0, 0, 1, 0, 0, 0], "variance": 0}}]}],
           "base_stations": [{"config": {"serialNumber": 1, "baseCalibration": [0,0,0,0,0,0,0,0,0,0,0,0,0,0]},
             "dynamic_states": [{"dynamic_state": {"reset_count": 1}}]}]})";
  }
  lh::openvr::RawAlignment alignment;
  std::string error;
  ASSERT_TRUE(alignment.Load(path, &error)) << error;
  std::filesystem::remove(path);
  // our room: the origin levelled by its accelerometer, which says it's upright
  lh::SessionSnapshot snapshot;
  lh::BaseStationState base;
  base.id = 1; base.known = base.seen = base.origin = true;
  base.worldFromBase.orientation = {1, 0, 0, 0};
  snapshot.bases.push_back(base);
  ASSERT_TRUE(alignment.Update(snapshot));
  const Eigen::Isometry3d raw = alignment.RawFromWorld();
  EXPECT_NEAR((raw.rotation() * Eigen::Vector3d::UnitY()).y(), 1.0, 1e-9);  // level
  EXPECT_LT(raw.translation().norm(), 1e-9);                                 // SteamVR's origin
  // yaw: the smallest turn from SteamVR's frame, so a horizontal heading stays put
  const Eigen::Vector3d heading = raw.rotation() * Eigen::Vector3d::UnitX();
  EXPECT_NEAR(heading.y(), 0.0, 1e-9);
  EXPECT_EQ(alignment.RoomId(), "steamvr-77");
}

// A small disagreement with lighthousedb.json's level (the stock driver's estimate from Valve's
// accelerometers, maybe years old: 2 deg here; 1.4-1.9 deg in a user's universe, the view leaning
// one way facing forward and the other turned around). Until our room's level settles, SteamVR's
// frame is kept as it is; then it glides to our level about SteamVR's origin (the floor there
// stays) and is held: our room re-levelling afterwards changes nothing in the host frame.
TEST(RawAlignment, LevelsSmallDifferencesOnceOurLevelSettlesAndNeverDrifts) {
  const auto path = (std::filesystem::temp_directory_path() / ("lh-test-rawalign2-" + std::to_string(lh::platform::ProcessId()) + ".json")).string();
  {
    std::ofstream f(path);
    f << R"({"known_universes": [{"id": "77", "tilt": {"pitch": 0.035, "roll": 0.0},
             "base_stations": [{"base_serial_number": 1,
               "target_pose": {"pose": [0, 0, 0, 1, 1, 2, 3], "variance": 0}}]}],
           "base_stations": [{"config": {"serialNumber": 1, "baseCalibration": [0,0,0,0,0,0,0,0,0,0,0,0,0,0]},
             "dynamic_states": [{"dynamic_state": {"reset_count": 1}}]}]})";
  }
  lh::openvr::RawAlignment alignment;
  std::string error;
  ASSERT_TRUE(alignment.Load(path, &error)) << error;
  std::filesystem::remove(path);
  lh::SessionSnapshot snapshot;
  lh::BaseStationState base;
  base.id = 1; base.known = base.seen = base.origin = true;
  base.worldFromBase.orientation = {1, 0, 0, 0};
  snapshot.bases.push_back(base);
  const auto tilt = [&] { return std::acos(std::clamp((alignment.RawFromWorld().rotation() * Eigen::Vector3d::UnitY()).y(), -1.0, 1.0)); };
  ASSERT_TRUE(alignment.Update(snapshot));
  const Eigen::Isometry3d steam = alignment.RawFromWorld();
  EXPECT_GT(tilt(), 0.03) << "SteamVR's 2 deg tilt, while our level isn't known";
  EXPECT_LT(alignment.LevelTrimDegrees(), 0);
  const Eigen::Vector3d originInWorld = steam.inverse() * Eigen::Vector3d::Zero();
  // our level settles: the frame glides to it, never by more than 0.5 deg/s
  snapshot.levelSettled = true;
  double last = tilt();
  for (int i = 1; i <= 100; ++i) {
    snapshot.hostTime = 0.1 * i;
    ASSERT_TRUE(alignment.Update(snapshot));
    EXPECT_LE(std::abs(tilt() - last), 0.5 * 0.0175 * 0.1 + 1e-9);
    last = tilt();
  }
  EXPECT_NEAR(alignment.LevelTrimDegrees(), 2.0, 0.1);
  EXPECT_LT(tilt(), 1e-6) << "level";
  EXPECT_LT((alignment.RawFromWorld() * originInWorld).norm(), 1e-9) << "SteamVR's origin (the floor there) stays";
  const Eigen::Vector3d heading = alignment.RawFromWorld().rotation() * Eigen::Vector3d::UnitX();
  EXPECT_NEAR(std::atan2(-heading.z(), heading.x()), 0.0, 1e-3) << "SteamVR's heading kept";
  // then our room re-levels by 1 deg: the anchor's raw pose, and every device's, stay
  const Eigen::Isometry3d anchorRaw = alignment.RawFromWorld();
  const Eigen::Quaterniond turn(Eigen::AngleAxisd(0.017, Eigen::Vector3d::UnitX()));
  snapshot.bases[0].worldFromBase.orientation = {turn.w(), turn.x(), turn.y(), turn.z()};
  snapshot.hostTime += 0.1;
  ASSERT_TRUE(alignment.Update(snapshot));
  EXPECT_TRUE((alignment.RawFromWorld() * Eigen::Isometry3d(turn)).isApprox(anchorRaw, 1e-9));
}

// A room reset makes a new room with its own level: the frame is levelled to it again, not left with the
// trim decided against the old room (the view stayed tilted until SteamVR restarted).
TEST(RawAlignment, LevelsAgainAfterARoomReset) {
  const auto path = (std::filesystem::temp_directory_path() / ("lh-test-rawalign4-" + std::to_string(lh::platform::ProcessId()) + ".json")).string();
  {
    std::ofstream f(path);
    f << R"({"known_universes": [{"id": "77", "tilt": {"pitch": 0.035, "roll": 0.0},
             "base_stations": [{"base_serial_number": 1,
               "target_pose": {"pose": [0, 0, 0, 1, 1, 2, 3], "variance": 0}}]}],
           "base_stations": [{"config": {"serialNumber": 1, "baseCalibration": [0,0,0,0,0,0,0,0,0,0,0,0,0,0]},
             "dynamic_states": [{"dynamic_state": {"reset_count": 1}}]}]})";
  }
  lh::openvr::RawAlignment alignment;
  std::string error;
  ASSERT_TRUE(alignment.Load(path, &error)) << error;
  std::filesystem::remove(path);
  lh::SessionSnapshot snapshot;
  snapshot.roomId = "room-a";
  lh::BaseStationState base;
  base.id = 1; base.known = base.seen = base.origin = true;
  base.worldFromBase.orientation = {1, 0, 0, 0};
  snapshot.bases.push_back(base);
  snapshot.levelSettled = true;
  const auto tilt = [&] { return std::acos(std::clamp((alignment.RawFromWorld().rotation() * Eigen::Vector3d::UnitY()).y(), -1.0, 1.0)); };
  for (int i = 0; i <= 100; ++i) { snapshot.hostTime = 0.1 * i; ASSERT_TRUE(alignment.Update(snapshot)); }
  ASSERT_LT(tilt(), 1e-6);
  // reset: a new room, whose level puts the same base 1.5 deg differently; still learning its level
  snapshot.roomId = "room-b";
  snapshot.levelSettled = false;
  const Eigen::Quaterniond turn(Eigen::AngleAxisd(0.026, Eigen::Vector3d::UnitZ()));
  snapshot.bases[0].worldFromBase.orientation = {turn.w(), turn.x(), turn.y(), turn.z()};
  for (int i = 0; i < 50; ++i) { snapshot.hostTime += 0.1; ASSERT_TRUE(alignment.Update(snapshot)); }
  EXPECT_GT(tilt(), 0.02) << "the old room's trim, until the new level settles";
  snapshot.levelSettled = true;
  for (int i = 0; i < 100; ++i) { snapshot.hostTime += 0.1; ASSERT_TRUE(alignment.Update(snapshot)); }
  EXPECT_LT(tilt(), 1e-6) << "levelled to the new room";
  EXPECT_EQ(alignment.LevelTrimDecisions(), 2);
}

// A level read at a passing moment (after a room reset: 16.5 deg, while the new room agreed with the old one to
// 0.4 deg) isn't glided to: a large trim waits for a second look that agrees.
TEST(RawAlignment, ALargeLevelIsTakenOnlyWhenASecondLookAgrees) {
  const auto path = (std::filesystem::temp_directory_path() / ("lh-test-rawalign5-" + std::to_string(lh::platform::ProcessId()) + ".json")).string();
  {
    std::ofstream f(path);
    f << R"({"known_universes": [{"id": "77", "tilt": {"pitch": 0.0, "roll": 0.0},
             "base_stations": [{"base_serial_number": 1,
               "target_pose": {"pose": [0, 0, 0, 1, 1, 2, 3], "variance": 0}}]}],
           "base_stations": [{"config": {"serialNumber": 1, "baseCalibration": [0,0,0,0,0,0,0,0,0,0,0,0,0,0]},
             "dynamic_states": [{"dynamic_state": {"reset_count": 1}}]}]})";
  }
  lh::openvr::RawAlignment alignment;
  std::string error;
  ASSERT_TRUE(alignment.Load(path, &error)) << error;
  std::filesystem::remove(path);
  lh::SessionSnapshot snapshot;
  snapshot.roomId = "room-a";
  lh::BaseStationState base;
  base.id = 1; base.known = base.seen = base.origin = true;
  base.worldFromBase.orientation = {1, 0, 0, 0};
  snapshot.bases.push_back(base);
  snapshot.levelSettled = true;
  const auto tilt = [&] { return std::acos(std::clamp((alignment.RawFromWorld().rotation() * Eigen::Vector3d::UnitY()).y(), -1.0, 1.0)); };
  for (int i = 0; i <= 50; ++i) { snapshot.hostTime = 0.1 * i; ASSERT_TRUE(alignment.Update(snapshot)); }
  ASSERT_LT(tilt(), 1e-6);
  // reset: the new room settles while, for a moment, its origin reads 16 deg off; then it agrees again
  snapshot.roomId = "room-b";
  const Eigen::Quaterniond off(Eigen::AngleAxisd(0.28, Eigen::Vector3d::UnitZ()));
  snapshot.bases[0].worldFromBase.orientation = {off.w(), off.x(), off.y(), off.z()};
  snapshot.hostTime += 0.1;
  ASSERT_TRUE(alignment.Update(snapshot));
  snapshot.bases[0].worldFromBase.orientation = {1, 0, 0, 0};
  double worst = 0;
  for (int i = 0; i < 300; ++i) {
    snapshot.hostTime += 0.1;
    ASSERT_TRUE(alignment.Update(snapshot));
    worst = std::max(worst, tilt());
  }
  EXPECT_LT(worst, 1e-6) << "never tilted toward the passing 16 deg";
  EXPECT_NEAR(alignment.LevelTrimDegrees(), 0.0, 1e-6);
  // a large difference that lasts is taken (a base moved since SteamVR saw it), once confirmed
  snapshot.roomId = "room-c";
  const Eigen::Quaterniond moved(Eigen::AngleAxisd(0.07, Eigen::Vector3d::UnitZ()));
  snapshot.bases[0].worldFromBase.orientation = {moved.w(), moved.x(), moved.y(), moved.z()};
  for (int i = 0; i < 300; ++i) { snapshot.hostTime += 0.1; ASSERT_TRUE(alignment.Update(snapshot)); }
  EXPECT_NEAR(alignment.LevelTrimDegrees(), 4.01, 0.05);
  EXPECT_LT(tilt(), 1e-6);
}

// openhouse-level: the frame takes our room's level on the next update, before our level has settled;
// once it settles, the frame glides to the settled level and holds it.
TEST(RawAlignment, LevelNowTakesOurLevelAtOnce) {
  const auto path = (std::filesystem::temp_directory_path() / ("lh-test-rawalign7-" + std::to_string(lh::platform::ProcessId()) + ".json")).string();
  {
    std::ofstream f(path);
    f << R"({"known_universes": [{"id": "77", "tilt": {"pitch": 0.035, "roll": 0.0},
             "base_stations": [{"base_serial_number": 1,
               "target_pose": {"pose": [0, 0, 0, 1, 1, 2, 3], "variance": 0}}]}],
           "base_stations": [{"config": {"serialNumber": 1, "baseCalibration": [0,0,0,0,0,0,0,0,0,0,0,0,0,0]},
             "dynamic_states": [{"dynamic_state": {"reset_count": 1}}]}]})";
  }
  lh::openvr::RawAlignment alignment;
  std::string error;
  ASSERT_TRUE(alignment.Load(path, &error)) << error;
  std::filesystem::remove(path);
  EXPECT_FALSE(alignment.LevelNow()) << "no anchor yet";
  lh::SessionSnapshot snapshot;
  lh::BaseStationState base;
  base.id = 1; base.known = base.seen = base.origin = true;
  base.worldFromBase.orientation = {1, 0, 0, 0};
  snapshot.bases.push_back(base);
  const auto tilt = [&] { return std::acos(std::clamp((alignment.RawFromWorld().rotation() * Eigen::Vector3d::UnitY()).y(), -1.0, 1.0)); };
  ASSERT_TRUE(alignment.Update(snapshot));
  ASSERT_GT(tilt(), 0.03);
  const Eigen::Vector3d originInWorld = alignment.RawFromWorld().inverse() * Eigen::Vector3d::Zero();
  ASSERT_TRUE(alignment.LevelNow());
  snapshot.hostTime = 0.1;
  ASSERT_TRUE(alignment.Update(snapshot));
  EXPECT_LT(tilt(), 1e-6);
  EXPECT_LT((alignment.RawFromWorld() * originInWorld).norm(), 1e-9) << "about SteamVR's origin, like the trim";
  // our level settles 1 deg away from the accelerometer's
  snapshot.levelSettled = true;
  const Eigen::Quaterniond relevel(Eigen::AngleAxisd(0.0175, Eigen::Vector3d::UnitX()));
  snapshot.bases[0].worldFromBase.orientation = {relevel.w(), relevel.x(), relevel.y(), relevel.z()};
  for (int i = 2; i <= 300; ++i) { snapshot.hostTime = 0.1 * i; ASSERT_TRUE(alignment.Update(snapshot)); }
  EXPECT_LT(tilt(), 1e-6);
  EXPECT_EQ(alignment.LevelTrimDecisions(), 2);
  // pressed again with the level settled: held from then on
  ASSERT_TRUE(alignment.LevelNow());
  for (int i = 301; i <= 400; ++i) { snapshot.hostTime = 0.1 * i; ASSERT_TRUE(alignment.Update(snapshot)); }
  EXPECT_LT(tilt(), 1e-6);
  EXPECT_EQ(alignment.LevelTrimDecisions(), 3);
}

// A room whose level never settles still gets SteamVR's frame levelled, after a wait.
TEST(RawAlignment, LevelsAfterAWaitWhenOurLevelNeverSettles) {
  const auto path = (std::filesystem::temp_directory_path() / ("lh-test-rawalign3-" + std::to_string(lh::platform::ProcessId()) + ".json")).string();
  {
    std::ofstream f(path);
    f << R"({"known_universes": [{"id": "77", "tilt": {"pitch": 0.035, "roll": 0.0},
             "base_stations": [{"base_serial_number": 1,
               "target_pose": {"pose": [0, 0, 0, 1, 0, 0, 0], "variance": 0}}]}],
           "base_stations": [{"config": {"serialNumber": 1, "baseCalibration": [0,0,0,0,0,0,0,0,0,0,0,0,0,0]},
             "dynamic_states": [{"dynamic_state": {"reset_count": 1}}]}]})";
  }
  lh::openvr::RawAlignment alignment;
  std::string error;
  ASSERT_TRUE(alignment.Load(path, &error)) << error;
  std::filesystem::remove(path);
  lh::SessionSnapshot snapshot;
  lh::BaseStationState base;
  base.id = 1; base.known = base.seen = base.origin = true;
  base.worldFromBase.orientation = {1, 0, 0, 0};
  snapshot.bases.push_back(base);
  for (int i = 0; i <= 1190; ++i) { snapshot.hostTime = 0.1 * i; ASSERT_TRUE(alignment.Update(snapshot)); }
  EXPECT_LT(alignment.LevelTrimDegrees(), 0) << "still waiting at 119 s";
  for (int i = 1191; i <= 1300; ++i) { snapshot.hostTime = 0.1 * i; ASSERT_TRUE(alignment.Update(snapshot)); }
  EXPECT_GT(alignment.LevelTrimDegrees(), 1.9);
  EXPECT_NEAR((alignment.RawFromWorld().rotation() * Eigen::Vector3d::UnitY()).y(), 1.0, 1e-9);
}

TEST(RawAlignment, PreservesHostFrameAcrossRoomRebuild) {
  const std::string file = TestCapture("session-20261016-142931Z-147083/lighthousedb.json");
  if (!std::filesystem::exists(file)) GTEST_SKIP();
  lh::openvr::RawAlignment alignment;
  std::string error;
  ASSERT_TRUE(alignment.Load(file, &error)) << error;
  lh::SessionSnapshot snapshot;
  lh::BaseStationState base;
  base.id = 0xA101B835; base.known = base.seen = base.origin = true;
  base.worldFromBase.orientation = {1, 0, 0, 0};
  snapshot.bases.push_back(base);
  ASSERT_TRUE(alignment.Update(snapshot));
  const Eigen::Isometry3d original = alignment.RawFromWorld();
  snapshot.bases[0].worldFromBase.position = {1, 2, 3};
  ASSERT_TRUE(alignment.Update(snapshot));
  const auto fixed = alignment.RawFromWorld() * Eigen::Vector3d(1, 2, 3);
  EXPECT_LT((fixed - original.translation()).norm(), 1e-9);
  EXPECT_EQ(alignment.RoomId(), "steamvr-1770781428");
  snapshot.bases.clear();
  EXPECT_FALSE(alignment.Update(snapshot));
  EXPECT_TRUE(alignment.RoomId().empty());
}

#if defined(__linux__) || defined(_WIN32)
// What a reader (an alignment tool) sees: the room under its published name, same layout on
// Linux and Windows, with a live beat until the driver closes it.
TEST(RoomPublisher, PublishesTheRoomWhereReadersLookForIt) {
  lh::SessionSnapshot snapshot;
  snapshot.roomId = "room-test";
  lh::BaseStationState base;
  base.serial = "LHB-A101B835"; base.id = 0xA101B835; base.known = base.seen = base.origin = true;
  base.worldFromBase.orientation = {1, 0, 0, 0};
  base.worldFromBase.position = {1, 2, 3};
  snapshot.bases.push_back(base);
  lh::openvr::RoomPublisher publisher;
  publisher.Publish(snapshot, Eigen::Isometry3d::Identity(), 0);
#ifdef _WIN32
  HANDLE mapping = OpenFileMappingA(FILE_MAP_READ, FALSE, OPENHOUSE_ROOM_WIN32_NAME);
  ASSERT_NE(mapping, nullptr);
  const auto* room = static_cast<const openhouse_room*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(openhouse_room)));
  const int pid = int(GetCurrentProcessId());
#else
  const std::string path = OPENHOUSE_ROOM_PATH_PREFIX + std::to_string(unsigned(getuid()));
  const int fd = shm_open(path.c_str(), O_RDONLY, 0);
  ASSERT_GE(fd, 0);
  void* m = mmap(nullptr, sizeof(openhouse_room), PROT_READ, MAP_SHARED, fd, 0);
  close(fd);
  ASSERT_NE(m, MAP_FAILED);
  const auto* room = static_cast<const openhouse_room*>(m);
  const int pid = int(getpid());
#endif
  ASSERT_NE(room, nullptr);
  EXPECT_EQ(room->magic, OPENHOUSE_ROOM_MAGIC);
  EXPECT_EQ(room->version, uint32_t(OPENHOUSE_ROOM_VERSION));
  EXPECT_EQ(room->pid, pid);
  EXPECT_EQ(room->seq % 2, 0u);
  EXPECT_GT(room->beat, 0);
  EXPECT_STREQ(room->room, "room-test");
  ASSERT_EQ(room->count, 1);
  EXPECT_STREQ(room->bases[0].serial, "LHB-A101B835");
  EXPECT_EQ(room->bases[0].origin, 1);
  EXPECT_DOUBLE_EQ(room->bases[0].p[2], 3);
  publisher.Close();
  EXPECT_EQ(room->beat, 0);  // still mapped here: readers see the driver left
#ifdef _WIN32
  UnmapViewOfFile(room);
  CloseHandle(mapping);
#else
  munmap(m, sizeof(openhouse_room));
#endif
}
#endif

TEST(RoomPublisher, SettlesAfterTheRoomStopsMovingAndBumpsTheEpochOnARealChange) {
  using lh::openvr::RoomSettle;
  RoomSettle s;
  Eigen::Isometry3d a = Eigen::Isometry3d::Identity(), b = Eigen::Isometry3d::Identity();
  b.translation() = Eigen::Vector3d(3, 0, 1);
  auto room = [&](double sigmaB) {
    return std::vector<RoomSettle::Base>{{"LHB-A", true, true, a, 0, false, true},
                                         {"LHB-B", true, true, b, sigmaB, false, sigmaB <= RoomSettle::kMaxSigma}};
  };
  double t = 0;
  EXPECT_FALSE(s.Update({{"LHB-A", true, true, a, 0, false, true}, {"LHB-B", true, false, b, 0, false, true}}, t));  // B not placed
  for (; t < 2.9; t += 0.25) EXPECT_FALSE(s.Update(room(0.001), t)) << t;
  for (; t < 8; t += 0.25) {  // B moves 2.4 cm per second: never still
    b.translation().x() += 0.006;
    EXPECT_FALSE(s.Update(room(0.001), t)) << t;
  }
  const double stop = t;
  for (; t < stop + 2.6; t += 0.25) EXPECT_FALSE(s.Update(room(0.001), t));
  bool settled = false;
  for (; t < stop + 4; t += 0.25) settled = s.Update(room(0.001), t);
  EXPECT_TRUE(settled);
  EXPECT_EQ(s.epoch(), 1u);
  // Jitter under 5 mm keeps it settled; an uncertain base unsettles it, the same room again keeps the epoch.
  b.translation().x() += 0.001;
  EXPECT_TRUE(s.Update(room(0.001), t += 0.25));
  EXPECT_FALSE(s.Update(room(0.02), t += 0.25));
  for (int i = 0; i < 16; ++i) settled = s.Update(room(0.001), t += 0.25);
  EXPECT_TRUE(settled);
  EXPECT_EQ(s.epoch(), 1u);
  // A base moved 5 cm: a new epoch once it is settled again.
  b.translation().z() += 0.05;
  EXPECT_FALSE(s.Update(room(0.001), t += 0.25));
  for (int i = 0; i < 16; ++i) settled = s.Update(room(0.001), t += 0.25);
  EXPECT_TRUE(settled);
  EXPECT_EQ(s.epoch(), 2u);
}

// A room that stopped moving isn't published as settled until its level has settled too (SteamVR's
// frame is levelled to it then): a tool aligning once it's settled never sees it tilt afterwards.
TEST(RoomPublisher, NotSettledUntilTheLevelIs) {
  lh::SessionSnapshot snapshot;
  snapshot.roomId = "room-test";
  lh::BaseStationState base;
  base.serial = "LHB-A101B835"; base.id = 0xA101B835; base.known = base.seen = base.origin = base.learned = true;
  base.worldFromBase.orientation = {1, 0, 0, 0};
  snapshot.bases.push_back(base);
  lh::openvr::RoomPublisher publisher;
  double t = 0;
  for (; t < 5; t += 0.25) publisher.Publish(snapshot, Eigen::Isometry3d::Identity(), t);
  EXPECT_FALSE(publisher.Settled()) << "still, but its level isn't settled";
  EXPECT_NE(publisher.TakeLog().find("waiting for its level"), std::string::npos);
  snapshot.levelSettled = true;
  publisher.Publish(snapshot, Eigen::Isometry3d::Identity(), t);
  EXPECT_TRUE(publisher.Settled());
  publisher.Close();
}

TEST(HostFrame, RawHeadNeedsMotionAfterEachFirstValidPose) {
  lh::openvr::RawHeadMotion motion;
  auto head = Eigen::Isometry3d::Identity();
  head.translation().y() = 1.65;
  for (int i = 0; i <= 20; ++i) EXPECT_FALSE(motion.Update(head, i * 0.05));
  head.translation().x() += 0.001;
  EXPECT_TRUE(motion.Update(head, 1.1));
  EXPECT_TRUE(motion.Update(head, 1.2));
  EXPECT_FALSE(motion.Update(std::nullopt, 1.3));
  head.translation().x() += 0.001;
  EXPECT_FALSE(motion.Update(head, 1.4));
  head.translation().x() += 0.001;
  EXPECT_TRUE(motion.Update(head, 1.5));
  EXPECT_FALSE(motion.Update(head, 2.5));
}

TEST(HostFrame, PinsTheOriginAcrossRelevelsAndSessions) {
  const std::string path = (std::filesystem::temp_directory_path() / "lh_hostframe_test.json").string();
  std::filesystem::remove(path);
  auto snapshot = [](double tiltDeg) {
    lh::SessionSnapshot s;
    s.roomId = "room-1";
    lh::BaseStationState o;
    o.serial = "LHB-00000001"; o.origin = o.known = o.seen = true;
    const Eigen::Quaterniond q(Eigen::AngleAxisd(tiltDeg * lh::kRadiansPerDegree, Eigen::Vector3d::UnitX()) *
                               Eigen::AngleAxisd(0.6, Eigen::Vector3d::UnitY()));
    o.worldFromBase.orientation = {q.w(), q.x(), q.y(), q.z()};
    o.worldFromBase.position = {0, 0, 0};
    s.bases.push_back(o);
    return s;
  };
  auto originInHost = [](const lh::SessionSnapshot& s, const Eigen::Isometry3d& rawFromWorld) {
    const auto& p = s.bases[0].worldFromBase;
    Eigen::Isometry3d w = Eigen::Isometry3d::Identity();
    w.linear() = Eigen::Quaterniond(p.orientation[0], p.orientation[1], p.orientation[2], p.orientation[3]).toRotationMatrix();
    return rawFromWorld * w;
  };
  Eigen::Isometry3d anchored;
  {
    lh::openvr::HostFrame h;
    h.Load(path);
    double t = 0;
    for (; t < 2.9; t += 0.25) { h.Update(snapshot(0), t); EXPECT_FALSE(h.Anchored()); }
    for (; t < 3.6; t += 0.25) h.Update(snapshot(0), t);
    ASSERT_TRUE(h.Anchored());
    anchored = originInHost(snapshot(0), h.Update(snapshot(0), t));
    // The room re-levels 2.5 deg inside: the host still sees the origin where it was,
    // heading the same way; and the host frame stays level (no tilt, only a turn about
    // the vertical): its tilt is the room's own, now the better level.
    const auto turned = snapshot(2.5);
    const Eigen::Isometry3d raw = h.Update(turned, t + 1);
    EXPECT_TRUE(originInHost(turned, raw).translation().isApprox(anchored.translation(), 1e-9));
    EXPECT_NEAR((raw.linear() * Eigen::Vector3d::UnitY()).y(), 1.0, 1e-12);
    const Eigen::Vector3d f0 = -anchored.linear().col(2), f1 = -originInHost(turned, raw).linear().col(2);
    EXPECT_NEAR(std::atan2(f0.x(), f0.z()), std::atan2(f1.x(), f1.z()), 1e-9);
    // However far off the anchor's tilt is (a remounted origin, re-levelled 51 deg),
    // the host frame stays level.
    const Eigen::Isometry3d tilted = h.Update(snapshot(51), t + 2);
    EXPECT_NEAR((tilted.linear() * Eigen::Vector3d::UnitY()).y(), 1.0, 1e-12);
  }
  // The next session: the room's level differs again; the origin is at once where it
  // was, heading the same way.
  lh::openvr::HostFrame again;
  again.Load(path);
  const auto other = snapshot(-1.7);
  EXPECT_TRUE(originInHost(other, again.Update(other, 0)).translation().isApprox(anchored.translation(), 1e-6));
  EXPECT_TRUE(again.Anchored());
  std::filesystem::remove(path);
}

// Without the controller (what Monado and xrizer show): a lifted thumb rises to the
// open hand's thumb instead of staying on the last button, and moving between buttons,
// with the moment of nothing touched in between, glides instead of snapping.
TEST(Skeleton, ThumbReleasesAndGlidesBetweenButtons) {
  const char* file = std::getenv("LH_HAND_POSES");
  if (!file) GTEST_SKIP() << "set LH_HAND_POSES to Valve's installed vr_glove_right_poses.glb";
  lh::openvr::HandSkeleton hand;
  std::string error;
  ASSERT_TRUE(hand.Load(file, false, &error)) << error;
  auto tip = [](const lh::openvr::HandSkeleton::Bones& b) { return Eigen::Vector3f(b[26].position.v); };
  const lh::ControllerInput none;
  lh::ControllerInput a, stick;
  a.aTouch = true;
  stick.thumbstickTouch = true; stick.thumbstickX = 1;
  const Eigen::Vector3f rest = tip(hand.Evaluate(none, false)), onA = tip(hand.Evaluate(a, false));
  ASSERT_GT((rest - onA).norm(), 0.01f);
  // Lifted, the thumb is the open hand's (raised), not the one lying on the controller.
  lh::ControllerInput pad;
  pad.trackpadTouch = true; pad.trackpadY = 1;  // stock: the pad's top is the thumb's resting pose
  EXPECT_GT((rest - tip(hand.Evaluate(pad, false))).norm(), 0.01f) << "lifted thumb doesn't rise";
  // On A, then lifted: raised within a second.
  for (int i = 0; i < 200; ++i) hand.Update(a, 0.005);
  EXPECT_LT((tip(hand.Current(false)) - onA).norm(), 1e-3f);
  for (int i = 0; i < 200; ++i) hand.Update(none, 0.005);
  EXPECT_LT((tip(hand.Current(false)) - rest).norm(), 2e-3f) << "the thumb stays on A after letting go";
  // A -> 30 ms of nothing -> the stick: no 5 ms step moves the tip by more than 1 cm.
  for (int i = 0; i < 200; ++i) hand.Update(a, 0.005);
  Eigen::Vector3f last = tip(hand.Current(false));
  float largest = 0;
  for (int i = 0; i < 200; ++i) {
    hand.Update(i < 6 ? none : stick, 0.005);
    const Eigen::Vector3f now = tip(hand.Current(false));
    largest = std::max(largest, (now - last).norm());
    last = now;
  }
  EXPECT_LT(largest, 0.01f) << "the thumb snapped";
  EXPECT_LT((last - tip(hand.Evaluate(stick, false))).norm(), 2e-3f) << "settles on the stick";
}

TEST(Telemetry, HeadposeRequiresParentHelloAndCurrentRegistration) {
  lh::openvr::HeadposePeer peer;
  const nlohmann::json hello{{"type", "hello"}, {"protocol", 1}, {"pid", 42}, {"name", "openhouse"}};
  const nlohmann::json state{{"type", "state"}, {"settings", {{"headposeSerials", {"LHR-A", "Maker", ""}}}}};
  EXPECT_FALSE(peer.Accept(state, 42));
  EXPECT_FALSE(peer.Accept(hello, 43));
  for (const auto key : {"name", "protocol", "pid"}) {
    auto bad = hello;
    bad.erase(key);
    EXPECT_FALSE(peer.Accept(bad, 42));
  }
  EXPECT_FALSE(peer.hello);
  EXPECT_TRUE(peer.keys.empty());
  ASSERT_TRUE(peer.Accept(hello, 42));
  ASSERT_TRUE(peer.Accept(state, 42));
  EXPECT_EQ(peer.keys, (std::set<std::string>{"\"LHR-A\":", "\"Maker\":"}));
  EXPECT_TRUE(peer.Accept({{"type", "state"}}, 42));
  EXPECT_TRUE(peer.keys.empty());
}

TEST(Telemetry, LegacyParentCanOnlyAlignItsLiveRadioDevices) {
  lh::openvr::HeadposePeer peer;
  const nlohmann::json hello{{"type", "hello"}, {"protocol", 1}, {"pid", 42}, {"name", "openhouse"}};
  const nlohmann::json device{{"serial", "LHR-0123ABCD"}, {"enabled", true}, {"connected", true}, {"state", "tracking"}};
  nlohmann::json state{{"type", "state"}, {"settings", {{"live", true}}}, {"devices", {device}}};
  auto& devices = state["devices"];
  const nlohmann::json invalid{{"connected", false}, {"enabled", false}, {"state", "disconnected"}};
  for (const auto& [field, value] : invalid.items()) {
    auto other = device;
    other["serial"] = "LHR-11111111";
    other[field] = value;
    devices.push_back(other);
  }
  for (const auto serial : {"unrelated", "LHR-ZZZZZZZZ", "LHR-12345678other"}) {
    auto other = device;
    other["serial"] = serial;
    devices.push_back(other);
  }
  EXPECT_FALSE(peer.Accept(state, 42));
  EXPECT_TRUE(peer.keys.empty());
  ASSERT_TRUE(peer.Accept(hello, 42));
  ASSERT_TRUE(peer.Accept(state, 42));
  EXPECT_EQ(peer.keys, (std::set<std::string>{"\"LHR-0123ABCD\":"}));
  state["settings"]["live"] = false;
  ASSERT_TRUE(peer.Accept(state, 42));
  EXPECT_TRUE(peer.keys.empty());
  state["settings"]["live"] = true;
  for (const auto& ids : {nlohmann::json::array(), nlohmann::json("invalid"), nlohmann::json(nullptr)}) {
    state["settings"]["headposeSerials"] = ids;
    ASSERT_TRUE(peer.Accept(state, 42));
    EXPECT_TRUE(peer.keys.empty());
  }
  state["settings"].erase("headposeSerials");
  ASSERT_TRUE(peer.Accept(state, 42));  // a modern parent can withdraw its list
  EXPECT_TRUE(peer.keys.empty());
  peer = {};
  ASSERT_TRUE(peer.Accept(hello, 42));
  state["settings"]["roleDetection"] = {{"status", "idle"}};
  ASSERT_TRUE(peer.Accept(state, 42));
  EXPECT_TRUE(peer.keys.empty());
}

TEST(Telemetry, ServesHelloBacklogStateAndLogsOnLoopback) {
  lh::openvr::TelemetryServer server;
  const int port = 36840 + 100 + int(lh::platform::ProcessId() % 500);
  std::string error;
  ASSERT_TRUE(server.Start(port, "truncated-host\xc3", &error)) << error;
  server.Log(1.0, lh::LogLevel::Warn, "LHR-1", "before the client");
  lh::net::Socket s = lh::net::kInvalid;
  for (int i = 0; i < 50 && s == lh::net::kInvalid; ++i) {
    s = lh::net::ConnectLoopback(port);
    if (s == lh::net::kInvalid) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  ASSERT_NE(s, lh::net::kInvalid);
  auto readLines = [&](int want) {
    std::vector<nlohmann::json> out;
    std::string buf;
    for (int i = 0; i < 1000 && int(out.size()) < want; ++i) {
      char chunk[65536];
      const long n = lh::net::RecvSome(s, chunk, sizeof chunk);
      if (n > 0) buf.append(chunk, size_t(n));
      for (size_t nl; (nl = buf.find('\n')) != std::string::npos; buf.erase(0, nl + 1)) out.push_back(nlohmann::json::parse(buf.substr(0, nl)));
      if (n <= 0 && int(out.size()) < want) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return out;
  };
  auto first = readLines(2);
  ASSERT_GE(first.size(), 2u);
  EXPECT_EQ(first[0]["type"], "hello");
  EXPECT_EQ(first[0]["host"], "truncated-host\xef\xbf\xbd");
  EXPECT_EQ(first[1]["type"], "log");
  EXPECT_EQ(first[1]["level"], "WARN");
  EXPECT_EQ(first[1]["text"], "before the client");
  lh::SessionSnapshot snapshot;
  lh::BaseStationState base;
  base.serial = "LHB-D7B1AD76";
  base.seen = base.known = true;
  base.channel = "3";
  base.positionVariance = 0.017 * 0.017;
  base.sigma = 0.017;
  snapshot.bases.push_back(base);
  snapshot.roomId = "steamvr-1";
  // Doorman slots: a main with repeater 0 in use, and a repeater of it plugged in here too.
  std::vector<lh::Session::Receiver> receivers(2);
  receivers[0].serial = "OHDG-A/0"; receivers[0].slot = 0; receivers[0].lossPercent = 10;
  receivers[0].viaRepeaterPerSec = 40; receivers[0].viaRepeaterPercent = 4.4; receivers[0].lossAlonePercent = 15;
  receivers[1].serial = "OHDG-B/0"; receivers[1].slot = 0;
  std::vector<lh::DoormanRepeaterStatus> dongles(2);
  dongles[0].serial = "OHDG-A"; dongles[0].role = 0; dongles[0].mask = 1; dongles[0].netBase = 0x21436587;
  dongles[0].repeaters = {{0, true, 0.1, 60, 55}};
  dongles[1].serial = "OHDG-B"; dongles[1].role = 1; dongles[1].mainBase = 0x21436587; dongles[1].mainSerial = "OHDG-A";
  dongles[1].following = true; dongles[1].heardPerSec[2] = 100; dongles[1].heardRssi[2] = -62;
  snapshot.devices.emplace_back().info.serial = "A";
  snapshot.devices.emplace_back().info.serial = "next-tick";
  lh::DeviceUpdate disabled;
  disabled.serial = "A";
  disabled.enabled = false;
  lh::DeviceUpdate arrived;
  arrived.serial = "B";  // not registered in the slower snapshot yet
  server.SetSettings({{"trackerRoles", {{"B", "waist"}}}});
  server.SetSettings(nullptr);  // ignore a malformed replacement
  auto session = lh::runtime::DriverSession::Create({}, {});
  session->SetDeviceImuDisabled("B", true);
  session->SetDeviceHoldCovered("B", false);
  server.PublishState(2.0, snapshot, {disabled, arrived}, receivers, {false, 3, 0.005}, dongles, *session);
  server.Log(2.1, lh::LogLevel::Debug, "", "[multi] chatter");
  auto next = readLines(2);
  ASSERT_GE(next.size(), 2u);
  EXPECT_EQ(next[0]["type"], "state");
  ASSERT_EQ(next[0]["devices"].size(), 2u);
  EXPECT_EQ(next[0]["devices"][0]["enabled"], false);
  EXPECT_EQ(next[0]["devices"][1]["serial"], "B");
  EXPECT_EQ(next[0]["devices"][1]["imuDisabled"], true);
  EXPECT_EQ(next[0]["devices"][1]["holdCovered"], false);
  EXPECT_EQ(next[0]["settings"]["trackerRoles"]["B"], "waist");
  EXPECT_EQ(next[0]["room"]["epoch"], 3);
  EXPECT_FALSE(next[0]["room"]["settled"].get<bool>());
  EXPECT_NEAR(next[0]["bases"][0]["sigma"].get<double>(), 0.017, 1e-9);
  EXPECT_EQ(next[0]["bases"][0]["channel"], "3");
  const auto& rx = next[0]["receivers"];
  EXPECT_EQ(rx[0]["lossAlone"], 15);
  EXPECT_EQ(rx[0]["viaRepeater"], 40);
  EXPECT_FALSE(rx[1].contains("viaRepeater"));
  const auto& dj = next[0]["dongles"];
  ASSERT_EQ(dj.size(), 2u);
  EXPECT_EQ(dj[0]["serial"], "OHDG-A");
  EXPECT_EQ(dj[0]["role"], "main");
  EXPECT_EQ(dj[0]["netBase"], "21436587");
  EXPECT_EQ(dj[0]["repeaters"][0]["answersPerSec"], 55);
  EXPECT_EQ(dj[1]["role"], "repeater");
  EXPECT_EQ(dj[1]["main"], "OHDG-A");
  EXPECT_EQ(dj[1]["heard"], nlohmann::json::parse(R"([{"slot":2,"perSec":100.0,"rssi":-62}])"));
  EXPECT_EQ(next[1]["level"], "DEBUG");

  // The server reads commands on the same pass that sends this log. Leave the command queued at Stop.
  const std::string command = "{\"type\":\"command\",\"cmd\":\"detectRoles\"}\n";
  ASSERT_EQ(lh::net::SendSome(s, command.data(), command.size()), long(command.size()));
  server.Log(2.2, lh::LogLevel::Info, "", "before restart");
  ASSERT_EQ(readLines(1).size(), 1u);
  lh::net::Close(s);
  s = lh::net::ConnectLoopback(port);
  ASSERT_NE(s, lh::net::kInvalid);
  const auto reconnect = readLines(4);
  ASSERT_EQ(reconnect.size(), 4u);
  EXPECT_EQ(reconnect.back()["text"], "before restart");
  lh::net::Close(s);
  server.Stop();

  ASSERT_TRUE(server.Start(port, "second-host", &error)) << error;
  EXPECT_TRUE(server.TakeCommands().empty());
  s = lh::net::ConnectLoopback(port);
  ASSERT_NE(s, lh::net::kInvalid);
  server.Log(3, lh::LogLevel::Info, "", "current");
  const auto again = readLines(2);
  ASSERT_EQ(again.size(), 2u);
  EXPECT_EQ(again.front()["type"], "hello");
  EXPECT_EQ(again.front()["host"], "second-host");
  EXPECT_EQ(again.back()["text"], "current");
  server.PublishState(3.0, {}, {}, {}, {}, {}, *session);
  const auto fresh = readLines(1);
  ASSERT_EQ(fresh.size(), 1u);
  EXPECT_EQ(fresh.front()["settings"], nlohmann::json::object());

  std::string burst;
  for (size_t i = 0; i <= server.kMaxPending; ++i) burst += command;
  ASSERT_EQ(lh::net::SendSome(s, burst.data(), burst.size()), long(burst.size()));
  char byte;
  long received = 0;
  for (int i = 0; i < 100 && received == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    received = lh::net::RecvSome(s, &byte, 1);
  }
  EXPECT_LT(received, 0);
  EXPECT_EQ(server.TakeCommands().size(), server.kMaxPending);
  lh::net::Close(s);

  for (int i = 0; i < 9; ++i) server.Log(4, lh::LogLevel::Info, "", std::string(1 << 20, 'x'));
  server.Log(5, lh::LogLevel::Info, "", "newest");
  s = lh::net::ConnectLoopback(port);
  ASSERT_NE(s, lh::net::kInvalid);
  const auto recent = readLines(9);  // hello, seven full lines and the last small line
  ASSERT_EQ(recent.size(), 9u);
  EXPECT_EQ(recent.front()["host"], "second-host");
  EXPECT_EQ(recent.back()["text"], "newest");

  const std::string prefix(60 << 10, 'x'), suffix = std::string(5 << 10, 'y') + "\n";
  ASSERT_EQ(lh::net::SendSome(s, prefix.data(), prefix.size()), long(prefix.size()));
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  ASSERT_EQ(lh::net::SendSome(s, suffix.data(), suffix.size()), long(suffix.size()));
  for (int i = 0; i < 100 && lh::net::RecvSome(s, &byte, 1) == 0; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  EXPECT_LT(lh::net::RecvSome(s, &byte, 1), 0);
  EXPECT_TRUE(server.TakeCommands().empty());
  lh::net::Close(s);
  server.Stop();
}

#ifdef __linux__
TEST(Telemetry, HelpersDoNotInheritLoopbackSockets) {
  const auto listener = lh::net::ListenLoopback(0);
  ASSERT_NE(listener, lh::net::kInvalid);
  sockaddr_in address{};
  socklen_t size = sizeof address;
  ASSERT_EQ(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size), 0);
  const auto client = lh::net::ConnectLoopback(ntohs(address.sin_port));
  ASSERT_NE(client, lh::net::kInvalid);
  pollfd incoming{int(listener), POLLIN, 0};
  ASSERT_EQ(poll(&incoming, 1, 1000), 1);
  const auto peer = lh::net::Accept(listener);
  ASSERT_NE(peer, lh::net::kInvalid);
  for (auto socket : {listener, client, peer}) {
    EXPECT_EQ(fcntl(socket, F_GETFD), FD_CLOEXEC);
    lh::net::Close(socket);
  }
}
#endif

TEST(LogLevels, ClassifiesAndParses) {
  EXPECT_EQ(lh::ClassifyLog("LHR-1: [multi] multi: base X at relative slot 3"), lh::LogLevel::Debug);
  EXPECT_EQ(lh::ClassifyLog("LHR-1: Resetting tracking: no optical samples for 2000ms"), lh::LogLevel::Warn);
  EXPECT_EQ(lh::ClassifyLog("cannot open capture /x"), lh::LogLevel::Error);
  EXPECT_EQ(lh::ClassifyLog("LHR-1 activated as tracker"), lh::LogLevel::Info);
  lh::LogLevel l = lh::LogLevel::Info;
  EXPECT_TRUE(lh::ParseLogLevel("DEBUG", &l));
  EXPECT_EQ(l, lh::LogLevel::Debug);
  EXPECT_TRUE(lh::ParseLogLevel("warning", &l));
  EXPECT_EQ(l, lh::LogLevel::Warn);
  EXPECT_FALSE(lh::ParseLogLevel("loud", &l));
  EXPECT_STREQ(lh::LogLevelName(lh::LogLevel::Error), "ERR");
}

// SteamVR's rooms: our room written into lighthousedb.json as a universe of its own,
// beside SteamVR's (kept as they were), placed where the host frame has its bases; never
// taken back as one of SteamVR's (import or alignment).
TEST(SteamRooms, WritesOurUniverseAndLeavesSteamVRsAlone) {
  const auto dir = std::filesystem::temp_directory_path() / ("lh-test-steamrooms-" + std::to_string(lh::platform::ProcessId()));
  std::filesystem::create_directories(dir);
  const std::string path = (dir / "lighthousedb.json").string();
  const std::string steamUniverse = R"({"id": "77", "tilt": {"pitch": 0.0, "roll": 0.0},
             "base_stations": [{"base_serial_number": 1,
               "target_pose": {"pose": [0, 0, 0, 1, 0, 0, 0], "target_serial_number": 0, "variance": 0}}]})";
  {
    std::ofstream f(path);
    f << R"({"revision": 4, "known_objects": [], "known_universes": [)" << steamUniverse << R"(],
           "base_stations": [{"config": {"serialNumber": 2, "baseCalibration": [0,0,0,0,0,0,0,0,0,0,0,0,0,0]},
             "dynamic_states": [{"dynamic_state": {"reset_count": 1}}]}]})";
  }
  lh::openvr::UniverseBase base;
  base.serial = 2;
  base.rawFromBase = Eigen::Translation3d(1, 2, 3) * Eigen::AngleAxisd(0.5, Eigen::Vector3d::UnitY());
  base.variance = 1e-6;
  std::string error;
  ASSERT_TRUE(lh::openvr::WriteUniverse(path, "1794426234", {base}, &error)) << error;
  base.rawFromBase = Eigen::Translation3d(1, 2, 4) * Eigen::AngleAxisd(0.5, Eigen::Vector3d::UnitY());
  ASSERT_TRUE(lh::openvr::WriteUniverse(path, "1794426234", {base}, &error)) << error;  // rewritten, not added
  EXPECT_FALSE(lh::openvr::WriteUniverse(path, "77", {base}, &error)) << "SteamVR's own universe is never rewritten";
  EXPECT_TRUE(std::filesystem::exists(path + ".openhouse-backup"));

  std::ifstream in(path);
  const auto j = nlohmann::json::parse(in);
  in.close();  // Windows can't remove an open file
  ASSERT_EQ(j.at("known_universes").size(), 2u);
  EXPECT_EQ(j.at("known_universes")[0], nlohmann::json::parse(steamUniverse));
  EXPECT_EQ(j.at("revision"), 6);
  // Read back the way the stock driver's format is read: the base where we had it.
  lh::runtime::RoomMap all;
  nlohmann::json ours = j;
  ours["known_universes"][1].erase("openhouse");
  ASSERT_TRUE(all.ImportSteamDatabase(ours.dump(), &error)) << error;
  lh::BaseConfig config; config.valid = true; config.serial = 2; config.cal.assign(14, 0.0);
  all.OnBaseSeen(config, {});
  ASSERT_NE(all.Base(2), nullptr);
  EXPECT_TRUE(all.Base(2)->worldFromBase.isApprox(base.rawFromBase, 1e-9));
  // Ours is neither imported nor aligned to.
  lh::runtime::RoomMap imported;
  std::ostringstream text; text << std::ifstream(path).rdbuf();
  ASSERT_TRUE(imported.ImportSteamDatabase(text.str(), &error)) << error;
  imported.OnBaseSeen(config, {});
  EXPECT_EQ(imported.Base(2), nullptr);
  const auto foreign = nlohmann::json::parse(lh::openvr::ForeignUniverses(text.str(), {"77", "1794426234"}));
  ASSERT_EQ(foreign.at("known_universes").size(), 1u);
  EXPECT_EQ(foreign.at("known_universes")[0].at("id"), "77");
  EXPECT_TRUE(nlohmann::json::parse(lh::openvr::ForeignUniverses(text.str(), {})).at("known_universes").empty());
  std::filesystem::remove_all(dir);
}

TEST(SteamRooms, ReadsChaperoneUniverses) {
  const auto path = (std::filesystem::temp_directory_path() / ("lh-test-vrchap-" + std::to_string(lh::platform::ProcessId()) + ".vrchap")).string();
  { std::ofstream f(path); f << R"({"universes": [{"universeID": "1770781428"}, {"universeID": 42}], "version": 5})"; }
  EXPECT_EQ(lh::openvr::ChaperoneUniverses(path), (std::set<std::string>{"1770781428", "42"}));
  std::filesystem::remove(path);
  EXPECT_TRUE(lh::openvr::ChaperoneUniverses(path).empty());
}

TEST(SteamRooms, KeepsTheLastUniverseBetweenSessions) {
  const auto dir = std::filesystem::temp_directory_path() / ("lh-test-lastroom-" + std::to_string(lh::platform::ProcessId()));
  const auto path = (dir / "lastroom.json").string();
  EXPECT_EQ(lh::openvr::LoadLastUniverse(path), 0u);  // none yet
  ASSERT_TRUE(lh::openvr::SaveLastUniverse(path, 1797728826));
  EXPECT_EQ(lh::openvr::LoadLastUniverse(path), 1797728826u);
  ASSERT_TRUE(lh::openvr::SaveLastUniverse(path, 42));  // moved to another room
  EXPECT_EQ(lh::openvr::LoadLastUniverse(path), 42u);
  { std::ofstream f(path); f << "{not json"; }
  EXPECT_EQ(lh::openvr::LoadLastUniverse(path), 0u);
  { std::ofstream f(path); f << R"({"universe": "42"})"; }
  EXPECT_EQ(lh::openvr::LoadLastUniverse(path), 0u);
  std::filesystem::remove_all(dir);
}

// A tracker or controller on a charging cable shows up on USB while off, so plugging it in doesn't
// start SteamVR; a headset (the Bigscreen Beyond is the same 28de:2300 as a Vive tracker) or a device SteamVR
// has no config for does. Configs as SteamVR caches them (config/lighthouse/<serial>/config.json).
TEST(Watchdog, APluggedInTrackerOrControllerIsCharging) {
  using lh::openvr::WiredPlugInWakes;
  EXPECT_FALSE(WiredPlugInWakes(R"({"device_class": "generic_tracker", "model_number": "VIVE Tracker 3.0 MV"})"));
  EXPECT_FALSE(WiredPlugInWakes(R"({"device_class": "controller", "model_number": "Knuckles Left"})"));
  EXPECT_TRUE(WiredPlugInWakes(R"({"manufacturer": "Bigscreen", "model_number": "Beyond", "device_class": "hmd"})"));
  EXPECT_TRUE(WiredPlugInWakes(""));                         // never seen by SteamVR
  EXPECT_TRUE(WiredPlugInWakes("{not json"));                // unreadable
  EXPECT_TRUE(WiredPlugInWakes(R"({"model_number": "x"})"));  // no class
  EXPECT_TRUE(WiredPlugInWakes(R"({"device_class": 3})"));
}

// SteamVR's pairing menu, as its page (pairing.js) talks to the "lighthouse_pairing" mailbox.
#undef SendMessage  // <windows.h> renames it (IVRMailbox was declared without it)
#include "fake_mailbox.hpp"
namespace {
struct FakeContext : vr::IVRDriverContext {
  lh::openvr::IVRMailbox* mailbox;
  explicit FakeContext(lh::openvr::IVRMailbox* m) : mailbox(m) {}
  void* GetGenericInterface(const char* version, vr::EVRInitError* error) override {
    if (error) *error = vr::VRInitError_None;
    return std::strcmp(version, lh::openvr::kMailboxVersion) == 0 ? mailbox : nullptr;
  }
  vr::DriverHandle_t GetDriverHandle() override { return 0; }
};

// Only the receivers and their pairing mode.
struct PairingSession : lh::Session {
  std::vector<Receiver> receivers;
  std::vector<std::pair<std::string, double>> pairing;  // SetPairing calls
  bool Start(std::string*) override { return true; }
  void Stop() override {}
  bool Running() const override { return true; }
  bool Finished() const override { return false; }
  lh::SessionSnapshot Snapshot() const override { return {}; }
  std::vector<lh::DeviceUpdate> Updates() const override { return {}; }
  double HostNow() const override { return 0; }
  std::vector<lh::SessionEvent> PollEvents() override { return {}; }
  void SetDeviceEnabled(const std::string&, bool) override {}
  void SetDeviceImuDisabled(const std::string&, bool) override {}
  void SetOutputTuning(double, double, bool) override {}
  void SetMixedLight(const lh::MixedLightOptions&) override {}
  std::vector<Receiver> Receivers() const override { return receivers; }
  bool SetReceiverName(const std::string&, const std::string&) override { return false; }
  bool SetPairing(const std::string& receiver, double seconds) override {
    pairing.emplace_back(receiver, seconds);
    return true;
  }
  bool HasBluetoothRadio() const override { return false; }
  bool SetBluetoothRadio(bool) override { return false; }
  std::optional<bool> BluetoothRadioOn() override { return std::nullopt; }
  bool SetCapture(const std::string&) override { return false; }
  bool Haptic(const std::string&, double, double, double) override { return false; }
  bool PowerOff(const std::string&) override { return false; }
  void ResetRoom() override {}
  uint64_t RoomResets() const override { return 0; }
  bool SaveRoom(std::string*) override { return true; }
};

std::string StartPairing(const std::string& receiver, double seconds) {
  return nlohmann::json{{"type", "start_pairing"}, {"returnAddress", "pairing_ui/page"}, {"serial", receiver},
                        {"timeoutSeconds", seconds}}
      .dump();
}
}  // namespace

// The page sends start_pairing again every 5 s while it waits. That keeps the pairing going,
// as in stock: the receiver is re-armed and nothing is answered. "canceled" would show the page
// a paired device (it takes it like "success"), and the restart then timed out.
TEST(PairingMailbox, SteamVRsKeepAliveKeepsThePairingGoing) {
  FakeMailbox mailbox;
  FakeContext context(&mailbox);
  PairingSession session;
  session.receivers = {{"DA9B68FD61", ""}};
  lh::openvr::PairingMailbox pairing;
  ASSERT_TRUE(pairing.Open(&context, nullptr));

  mailbox.inbox.push_back(StartPairing("DA9B68FD61", 10));
  pairing.Poll(session, "");
  mailbox.inbox.push_back(StartPairing("DA9B68FD61", 10));
  pairing.Poll(session, "");
  ASSERT_EQ(session.pairing.size(), 2u);  // re-armed
  EXPECT_EQ(session.pairing[1], std::make_pair(std::string("DA9B68FD61"), 10.0));
  EXPECT_TRUE(mailbox.Results().empty());

  session.receivers = {{"DA9B68FD61", "LHR-12CB1821"}};
  pairing.Poll(session, "");
  ASSERT_EQ(mailbox.Results(), std::vector<std::string>{"success"});
  EXPECT_EQ(mailbox.sent.back().value("connectedSerial", ""), "LHR-12CB1821");
}

// Each keep-alive moves the deadline; without one the pairing times out.
TEST(PairingMailbox, AKeepAliveMovesTheDeadline) {
  FakeMailbox mailbox;
  FakeContext context(&mailbox);
  PairingSession session;
  session.receivers = {{"DA9B68FD61", ""}};
  lh::openvr::PairingMailbox pairing;
  ASSERT_TRUE(pairing.Open(&context, nullptr));

  mailbox.inbox.push_back(StartPairing("DA9B68FD61", 0.05));
  mailbox.inbox.push_back(StartPairing("DA9B68FD61", 600));
  pairing.Poll(session, "");
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  pairing.Poll(session, "");
  EXPECT_TRUE(mailbox.Results().empty());

  mailbox.inbox.push_back(nlohmann::json{{"type", "stop_pairing"}, {"returnAddress", "pairing_ui/page"},
                                         {"serial", "DA9B68FD61"}}.dump());
  pairing.Poll(session, "");
  EXPECT_EQ(session.pairing.back(), std::make_pair(std::string("DA9B68FD61"), 0.0));
  EXPECT_EQ(mailbox.Results(), std::vector<std::string>{"canceled"});

  mailbox.inbox.push_back(StartPairing("DA9B68FD61", 0.05));
  pairing.Poll(session, "");
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  pairing.Poll(session, "");
  EXPECT_EQ(mailbox.Results(), (std::vector<std::string>{"canceled", "timeout"}));
}

// A keep-alive doesn't restart the pairing: a device that replaced the one on the receiver
// when the pairing started is still taken as paired.
TEST(PairingMailbox, AKeepAliveKeepsWhatWasOnTheReceiver) {
  FakeMailbox mailbox;
  FakeContext context(&mailbox);
  PairingSession session;
  session.receivers = {{"DA9B68FD61", "LHR-529CFBB5"}};
  lh::openvr::PairingMailbox pairing;
  ASSERT_TRUE(pairing.Open(&context, nullptr));

  mailbox.inbox.push_back(StartPairing("DA9B68FD61", 10));
  pairing.Poll(session, "");
  EXPECT_TRUE(mailbox.Results().empty());

  session.receivers = {{"DA9B68FD61", "LHR-12CB1821"}};
  mailbox.inbox.push_back(StartPairing("DA9B68FD61", 10));
  pairing.Poll(session, "");
  ASSERT_EQ(mailbox.Results(), std::vector<std::string>{"success"});
  EXPECT_EQ(mailbox.sent.back().value("connectedSerial", ""), "LHR-12CB1821");
}

namespace {
// One of our devices, with a pose to recognize.
struct PoseDevice : vr::ITrackedDeviceServerDriver {
  vr::DriverPose_t pose{};
  vr::EVRInitError Activate(uint32_t) override { return vr::VRInitError_None; }
  void Deactivate() override {}
  void EnterStandby() override {}
  void* GetComponent(const char*) override { return nullptr; }
  void DebugRequest(const char*, char* response, uint32_t size) override {
    if (size) response[0] = 0;
  }
  vr::DriverPose_t GetPose() override { return pose; }
};

// A pointer as another binary hands it over: the optimizer may not lean on what it was cast from
// (calling through a reinterpret_cast to an unrelated class is only well-defined across binaries).
template <class T>
T* Opaque(T* p) {
#if defined(__GNUC__)
  asm volatile("" : "+r"(p));
#endif
  return p;
}

// A device as MSVC builds it: slot 5 (GetPose) takes `this` first and the result pointer second.
struct MsvcBuiltDevice {
  void** vtable;
  vr::DriverPose_t pose;
};
vr::DriverPose_t* MsvcBuiltGetPose(MsvcBuiltDevice* self, vr::DriverPose_t* out) {
  *out = self->pose;
  return out;
}
}  // namespace

// Other drivers, built with MSVC, call GetPose on our devices: Bigscreen's eye tracking driver does
// on the headset, and a MinGW build's GetPose took its result buffer for the device and crashed
// vrserver. What the host is given must take the result pointer after `this`, as MSVC passes it.
TEST(DeviceAbi, GetPoseInTheHostsOrder) {
  PoseDevice device;
  device.pose.vecPosition[0] = 1.5;
  device.pose.poseIsValid = true;
  lh::openvr::DeviceForHost forHost(&device);
  vr::ITrackedDeviceServerDriver* host = Opaque(forHost.Host());
  if constexpr (lh::openvr::kMsvcGetPoseOrder) {
    // What MSVC code does for host->GetPose(): slot 5, `this` first, the result pointer second.
    using MsvcGetPose = vr::DriverPose_t* (*)(void* self, vr::DriverPose_t* out);
    void** vtable = *reinterpret_cast<void***>(host);
    vr::DriverPose_t out;
    std::memset(&out, 0xcc, sizeof out);  // an MSVC debug build's uninitialized stack
    vr::DriverPose_t* returned = reinterpret_cast<MsvcGetPose>(vtable[5])(host, &out);
    EXPECT_EQ(returned, &out);
    EXPECT_EQ(out.vecPosition[0], 1.5);
    EXPECT_TRUE(out.poseIsValid);
    // The other slots still reach the device.
    EXPECT_EQ(host->Activate(3), vr::VRInitError_None);
  } else {
    EXPECT_EQ(host, &device);  // same compiler as the host: the device itself
  }
}

// The stock headset we wrap is the stock driver's, built with MSVC: we call its GetPose its way.
TEST(DeviceAbi, GetPoseOfAnotherDriversDevice) {
  if constexpr (!lh::openvr::kMsvcGetPoseOrder) GTEST_SKIP() << "built with the host's compiler";
  void* vtable[6] = {nullptr, nullptr, nullptr, nullptr, nullptr, reinterpret_cast<void*>(&MsvcBuiltGetPose)};
  MsvcBuiltDevice device{vtable, {}};
  device.pose.vecPosition[2] = -0.25;
  device.pose.result = vr::TrackingResult_Running_OK;
  const vr::DriverPose_t pose = lh::openvr::GetPoseFromOtherDriver(
      Opaque(reinterpret_cast<vr::ITrackedDeviceServerDriver*>(&device)));
  EXPECT_EQ(pose.vecPosition[2], -0.25);
  EXPECT_EQ(pose.result, vr::TrackingResult_Running_OK);
}

// The headset's GetPose returns the pose our driver published for it once there is one (other
// drivers ask: Bigscreen's eye tracking; the stock driver's own is a placeholder), and never one
// from before an activation or after a deactivation.
TEST(PublishedPose, OnlyWhileActiveAndOnlyOncePublished) {
  lh::openvr::PublishedPose published;
  vr::DriverPose_t pose{};
  pose.qRotation = pose.qWorldFromDriverRotation = pose.qDriverFromHeadRotation = {1, 0, 0, 0};
  pose.vecPosition[1] = 1.7;
  pose.poseIsValid = true;
  pose.deviceIsConnected = true;
  const auto stock = [] {  // the stock driver's placeholder
    vr::DriverPose_t p{};
    p.vecPosition[2] = -2;
    p.result = vr::TrackingResult_Calibrating_InProgress;
    return p;
  };
  // What GetPose returns: ours (true) or the stock driver's (false).
  const auto ours = [&] {
    const vr::DriverPose_t p = published.Get(stock);
    EXPECT_EQ(p.poseIsValid, p.vecPosition[1] == 1.7);
    return p.vecPosition[1] == 1.7;
  };

  published.Publish(pose);  // not activated yet
  EXPECT_FALSE(ours());
  published.SetActive(true);
  EXPECT_FALSE(ours());  // nothing published since: the stock driver's
  published.Publish(pose);
  EXPECT_TRUE(ours());

  published.SetActive(false);  // deactivated: that pose isn't the device's any more
  EXPECT_FALSE(ours());
  published.Publish(pose);  // one late publish from our thread
  EXPECT_FALSE(ours());

  published.SetActive(true);  // activated again: nothing until we publish
  EXPECT_FALSE(ours());
}

// What other drivers get from the headset's GetPose: the same head pose, with qRotation the head's
// rotation (Bigscreen's eye tracking driver reads only that) and no head offset left to apply.
TEST(PublishedPose, InHeadFrameKeepsTheHeadPose) {
  using Eigen::Quaterniond;
  using Eigen::Vector3d;
  vr::DriverPose_t p{};
  const Quaterniond imu = Quaterniond(0.4, -0.3, 0.8, 0.2).normalized();
  const Quaterniond imuFromHead = Quaterniond(0.0, 0.0, 0.995134, 0.09853).normalized();  // a Beyond's
  const Vector3d position(0.3, 1.6, -0.4), offset(0.01, 0.05, 0.08), spin(0.5, -2.0, 0.25);  // spin: IMU frame
  p.qRotation = {imu.w(), imu.x(), imu.y(), imu.z()};
  p.qDriverFromHeadRotation = {imuFromHead.w(), imuFromHead.x(), imuFromHead.y(), imuFromHead.z()};
  p.qWorldFromDriverRotation = {1, 0, 0, 0};
  for (int i = 0; i < 3; ++i) {
    p.vecPosition[i] = position[i];
    p.vecDriverFromHeadTranslation[i] = offset[i];
    p.vecAngularVelocity[i] = spin[i];
  }
  p.poseIsValid = true;
  p.result = vr::TrackingResult_Running_OK;

  const vr::DriverPose_t h = lh::openvr::InHeadFrame(p);
  const Quaterniond head(h.qRotation.w, h.qRotation.x, h.qRotation.y, h.qRotation.z);
  EXPECT_LT(head.angularDistance(imu * imuFromHead), 1e-9);
  EXPECT_EQ(h.qDriverFromHeadRotation.w, 1);
  EXPECT_EQ(h.qDriverFromHeadRotation.x, 0);
  const Vector3d headPosition = position + imu * offset;
  for (int i = 0; i < 3; ++i) {
    EXPECT_NEAR(h.vecPosition[i], headPosition[i], 1e-12);
    EXPECT_EQ(h.vecDriverFromHeadTranslation[i], 0);
  }
  // The same spin, seen from the head frame; the head's origin moves with it.
  const Vector3d headSpin = imuFromHead.conjugate() * spin;
  const Vector3d swing = (imu * spin).cross(imu * offset);
  for (int i = 0; i < 3; ++i) {
    EXPECT_NEAR(h.vecAngularVelocity[i], headSpin[i], 1e-12);
    EXPECT_NEAR(h.vecVelocity[i], swing[i], 1e-12);
  }
  EXPECT_TRUE(h.poseIsValid);
  EXPECT_EQ(h.result, vr::TrackingResult_Running_OK);
  // A nod (about the head's +X) turns qRotation about the head's +X, not the IMU's.
  const Quaterniond nod(Eigen::AngleAxisd(0.3, Vector3d::UnitX()));
  vr::DriverPose_t q = p;
  const Quaterniond nodded = imu * imuFromHead * nod * imuFromHead.conjugate();
  q.qRotation = {nodded.w(), nodded.x(), nodded.y(), nodded.z()};
  const vr::DriverPose_t hn = lh::openvr::InHeadFrame(q);
  const Quaterniond turn = head.conjugate() * Quaterniond(hn.qRotation.w, hn.qRotation.x, hn.qRotation.y, hn.qRotation.z);
  EXPECT_LT(turn.angularDistance(nod), 1e-9);
}

// The headset's GetPose asks the stock driver only until ours publishes, and never after cleanup:
// the stock driver's device may be gone by then, while other drivers' threads still call it.
TEST(PublishedPose, NeverAsksTheStockDriverAfterClose) {
  lh::openvr::PublishedPose published;
  int stockCalls = 0;
  const auto stock = [&stockCalls] {
    ++stockCalls;
    vr::DriverPose_t p{};
    p.result = vr::TrackingResult_Calibrating_InProgress;  // the stock driver's placeholder
    return p;
  };
  EXPECT_EQ(published.Get(stock).result, vr::TrackingResult_Calibrating_InProgress);
  EXPECT_EQ(stockCalls, 1);

  vr::DriverPose_t pose{};
  pose.qRotation = pose.qWorldFromDriverRotation = pose.qDriverFromHeadRotation = {1, 0, 0, 0};
  pose.poseIsValid = pose.deviceIsConnected = true;
  pose.result = vr::TrackingResult_Running_OK;
  published.SetActive(true);
  published.Publish(pose);
  EXPECT_TRUE(published.Get(stock).poseIsValid);
  EXPECT_EQ(stockCalls, 1);

  published.Close();
  const vr::DriverPose_t closed = published.Get(stock);
  EXPECT_FALSE(closed.poseIsValid);
  EXPECT_FALSE(closed.deviceIsConnected);
  EXPECT_EQ(closed.qRotation.w, 1);
  published.SetActive(true);  // a late activation doesn't open it again
  published.Publish(pose);
  EXPECT_FALSE(published.Get(stock).poseIsValid);
  EXPECT_EQ(stockCalls, 1);
}

// Cleanup closes it before the stock provider's Cleanup; a GetPose already inside the stock driver
// finishes first.
TEST(PublishedPose, CloseWaitsForACallInTheStockDriver) {
  lh::openvr::PublishedPose published;
  std::atomic<bool> inside{false}, left{false};
  std::thread caller([&] {
    published.Get([&] {
      inside = true;
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      left = true;
      return vr::DriverPose_t{};
    });
  });
  while (!inside) std::this_thread::yield();
  published.Close();
  EXPECT_TRUE(left);
  caller.join();
}

// The open hand without the controller settles by how the controller is held, as stock's does (its
// rest pose blends hand_right_poses frames 0, 8 and 9 by the hand's tilt): turned palm up and palm
// down, the open hand differs, and held one way it settles over a fraction of a second, not at once.
TEST(Skeleton, OpenHandRestsByHowTheControllerIsHeld) {
  const char* file = std::getenv("LH_HAND_POSES");
  if (!file) GTEST_SKIP() << "set LH_HAND_POSES to Valve's installed vr_glove_right_poses.glb";
  lh::openvr::HandSkeleton h;
  std::string error;
  ASSERT_TRUE(h.Load(file, false, &error)) << error;
  if (!error.empty()) GTEST_SKIP() << error;   // no shared hand animations: no rest poses
  const lh::ControllerInput open{};
  const auto settled = [&](const Eigen::Quaterniond& q) {
    h.SetOrientation({q.w(), q.x(), q.y(), q.z()});
    for (int i = 0; i < 100; ++i) h.Update(open, 0.02);
    return h.Current(false);
  };
  const auto spread = [](const lh::openvr::HandSkeleton::Bones& a, const lh::openvr::HandSkeleton::Bones& b) {
    double worst = 0;
    for (int i = 1; i < 26; ++i) {
      const Eigen::Quaterniond qa(a[i].orientation.w, a[i].orientation.x, a[i].orientation.y, a[i].orientation.z);
      const Eigen::Quaterniond qb(b[i].orientation.w, b[i].orientation.x, b[i].orientation.y, b[i].orientation.z);
      worst = std::max(worst, qa.angularDistance(qb));
    }
    return worst * lh::kDegreesPerRadian;
  };
  const auto level = settled(Eigen::Quaterniond::Identity());
  const auto up = settled(Eigen::Quaterniond(Eigen::AngleAxisd(std::numbers::pi / 2, Eigen::Vector3d::UnitX())));
  const auto rolled = settled(Eigen::Quaterniond(Eigen::AngleAxisd(std::numbers::pi / 2, Eigen::Vector3d::UnitZ())));
  EXPECT_GT(spread(level, up), 2.0);
  EXPECT_GT(spread(level, rolled), 2.0);
  // One step after turning: still close to where it was (a spring, not a jump).
  h.SetOrientation({1, 0, 0, 0});
  h.Update(open, 0.011);
  EXPECT_LT(spread(h.Current(false), rolled), spread(level, rolled) * 0.7);
  for (const auto& b : rolled)
    for (float v : {b.orientation.w, b.orientation.x, b.orientation.y, b.orientation.z}) EXPECT_TRUE(std::isfinite(v));
}

// Stick drift holds the thumb on the stick only without a deadzone (the stock logic): past
// one, an untouched stick has to move further than it, radially.
TEST(HandSkeletonTest, ThumbOnStickHonoursDeadzone) {
  using H = lh::openvr::HandSkeleton;
  lh::ControllerInput in;
  EXPECT_FALSE(H::ThumbOnStick(in, 0));
  EXPECT_FALSE(H::ThumbOnStick(in, 0.2f));
  in.thumbstickX = 0.01;  // drift
  EXPECT_TRUE(H::ThumbOnStick(in, 0));
  EXPECT_FALSE(H::ThumbOnStick(in, 0.2f));
  in.thumbstickX = 0.15; in.thumbstickY = 0.15;  // 0.21 radially, each axis under 0.2
  EXPECT_TRUE(H::ThumbOnStick(in, 0.2f));
  EXPECT_FALSE(H::ThumbOnStick(in, 0.25f));
  in.thumbstickX = in.thumbstickY = 0;
  in.thumbstickTouch = true;  // the touch sensor always counts
  EXPECT_TRUE(H::ThumbOnStick(in, 0.5f));
  in.thumbstickTouch = false; in.thumbstickClick = true;
  EXPECT_TRUE(H::ThumbOnStick(in, 0.5f));
}

// The skeleton never runs without a deadzone: none set (or 0) still lifts a drifting thumb.
TEST(HandSkeletonTest, StickDeadzoneHasAMinimum) {
  lh::openvr::HandSkeleton hand;
  EXPECT_FLOAT_EQ(hand.StickDeadzone(), lh::openvr::HandSkeleton::kMinStickDeadzone);
  hand.SetStickDeadzone(0);
  EXPECT_FLOAT_EQ(hand.StickDeadzone(), lh::openvr::HandSkeleton::kMinStickDeadzone);
  hand.SetStickDeadzone(0.35f);
  EXPECT_FLOAT_EQ(hand.StickDeadzone(), 0.35f);
  hand.SetStickDeadzone(2);
  EXPECT_FLOAT_EQ(hand.StickDeadzone(), 0.95f);
}

// Pushed right, the thumb tip goes right (the hand's +x). It went left (reported live).
TEST(HandSkeletonTest, StickRightMovesThumbRight) {
  const char* file = std::getenv("LH_HAND_POSES");
  if (!file) GTEST_SKIP() << "set LH_HAND_POSES to Valve's installed vr_glove_right_poses.glb";
  lh::openvr::HandSkeleton hand;
  std::string error;
  ASSERT_TRUE(hand.Load(file, false, &error)) << error;
  auto tipX = [&](float x, bool controller) {
    lh::ControllerInput in;
    in.thumbstickTouch = true; in.thumbstickX = x;
    return hand.Evaluate(in, controller)[26].position.v[0];
  };
  for (bool controller : {true, false})
    EXPECT_GT(tipX(1, controller) - tipX(-1, controller), 0.005f) << (controller ? "with" : "without") << " controller";
}

// The experimental hand: open neighbours fan apart (the index one way, the pinky the other), a fist
// doesn't, a pointing index stays beside its curled neighbour; the stock hand doesn't splay at all.
TEST(HandSkeletonTest, ExperimentalFingersSplay) {
  const char* file = std::getenv("LH_HAND_POSES");
  if (!file) GTEST_SKIP() << "set LH_HAND_POSES to Valve's installed vr_glove_right_poses.glb";
  lh::openvr::HandSkeleton hand;
  std::string error;
  ASSERT_TRUE(hand.Load(file, false, &error)) << error;
  hand.SetExperimental(true);
  auto settle = [&](double i, double m, double r, double p) {
    lh::ControllerInput in;
    in.fingerIndex = i; in.fingerMiddle = m; in.fingerRing = r; in.fingerPinky = p;
    for (int k = 0; k < 400; ++k) hand.Update(in, 0.011);
  };
  settle(0, 0, 0, 0);
  EXPECT_LT(hand.Splay(0), -0.05f);
  EXPECT_GT(hand.Splay(3), 0.1f);
  settle(1, 1, 1, 1);
  for (int f = 0; f < 4; ++f) EXPECT_NEAR(hand.Splay(f), 0, 0.01) << f;
  settle(0, 1, 1, 1);
  EXPECT_GT(hand.Splay(0), -0.03f);  // pointing: straight
  // every bone stays a unit rotation, with and without the controller
  for (bool controller : {true, false})
    for (const auto& b : hand.Current(controller)) {
      const auto& q = b.orientation;
      EXPECT_NEAR(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z, 1, 1e-3);
    }
}

// settings.json "lostGraceMs": a lost controller or tracker stays valid on SteamVR that long (a wand
// that reacquires in 46 ms no longer blinks out), then is hidden; with 0 (the default) at once.
// Elsewhere, with "hideLostDevices" off, and the headset, it is always held.
TEST(LostHold, SteamVrHidesOnlyAfterTheGrace) {
  using lh::openvr::LostPoseValid;
  EXPECT_FALSE(LostPoseValid(false, true, 0.0, 0.0));  // off
  EXPECT_TRUE(LostPoseValid(false, true, 0.0, 0.15));
  EXPECT_TRUE(LostPoseValid(false, true, 0.1, 0.15));
  EXPECT_FALSE(LostPoseValid(false, true, 0.15, 0.15));
  EXPECT_TRUE(LostPoseValid(true, true, 5.0, 0.0));   // the headset
  EXPECT_TRUE(LostPoseValid(false, false, 5.0, 0.0));  // Monado, WiVRn, or hideLostDevices off
}

// Wired headsets are found from what the system knows of the USB devices, not by asking them.
TEST(StockHmd, FindsTheHeadsetAmongUsbDevices) {
  using lh::openvr::HeadsetIn;
  using Presence = lh::openvr::StockHmd::Presence;
  const auto device = [](uint16_t pid, const wchar_t* serial, const wchar_t* product) {
    lh::usb::HidEntry e;
    e.vid = 0x28de;
    e.pid = pid;
    e.serial = serial;
    e.product = product;
    return e;
  };
  std::string which;
  std::vector<std::string> maybe;
  EXPECT_EQ(HeadsetIn({}, &which, &maybe), Presence::No);
  // Dongles and a controller on a cable: no headset, nothing to ask.
  std::vector<lh::usb::HidEntry> devices = {device(0x2101, L"D0NGLE0001", L"Watchman Dongle"), device(0x2102, L"D0NGLE0002-1YX", L"Valve VR Radio"),
                                            device(0x2300, L"LHR-00000001", L"Valve Index Controller")};
  EXPECT_EQ(HeadsetIn(devices, &which, &maybe), Presence::No);
  EXPECT_TRUE(which.empty());
  EXPECT_TRUE(maybe.empty());
  // A Beyond calls itself a Tundra Tracker: its config tells. Listed once, however many interfaces it has.
  devices.push_back(device(0x2300, L"LHR-00000002", L"Tundra Tracker"));
  devices.push_back(device(0x2300, L"LHR-00000002", L"Tundra Tracker"));
  EXPECT_EQ(HeadsetIn(devices, &which, &maybe), Presence::Maybe);
  EXPECT_EQ(which, "28de:2300 Tundra Tracker");
  EXPECT_EQ(maybe, std::vector<std::string>{"LHR-00000002"});
  // No name or serial known: still a maybe, with nothing to look up.
  maybe.clear();
  EXPECT_EQ(HeadsetIn({device(0x2300, L"", L"")}, nullptr, &maybe), Presence::Maybe);
  EXPECT_TRUE(maybe.empty());
  devices.push_back(device(0x2000, L"LHR-00000003", L"Index HMD"));
  EXPECT_EQ(HeadsetIn(devices, &which, &maybe), Presence::Yes);
  EXPECT_EQ(which, "28de:2000 Index HMD");
  EXPECT_EQ(maybe, std::vector<std::string>{"LHR-00000002"});
  EXPECT_EQ(HeadsetIn(devices, nullptr, nullptr), Presence::Yes);
}

// VRChat's IK debug log, as it writes it: the moment the pose is confirmed, the slots, the real height.
TEST(VrchatCalibration, ReadsTheLog) {
  using namespace lh::openvr;
  VrchatCalibration c;
  EXPECT_FALSE(ParseVrchatLine("2026.12.18 19:03:11 Debug      -  [Behaviour] OnPlayerJoined", c));
  EXPECT_TRUE(ParseVrchatLine("2026.12.18 19:03:11 Debug      -  [VRCTrackingManager] [IK Debug Log] Calibrating trackers...", c));
  EXPECT_TRUE(c.calibrating);
  EXPECT_TRUE(ParseVrchatLine("2026.12.18 19:03:11 Debug      -  [VRCTrackingSteam] [IK Debug Log] [Steam] Avatar calibration for tracker: "
                              "LHR-1D16CE29 as 13 (primary)", c));
  EXPECT_TRUE(ParseVrchatLine("2026.12.18 19:03:11 Debug      -  [VRCTrackingSteam] [IK Debug Log] [Steam] Avatar calibration for tracker: "
                              "LHR-1417B19F as 11 (primary)", c));
  EXPECT_EQ(c.slots.at("LHR-1D16CE29"), 13);
  EXPECT_EQ(VrchatSlotRole(13), lh::BodyRole::Waist);
  EXPECT_EQ(VrchatSlotRole(11), lh::BodyRole::LeftFoot);
  EXPECT_EQ(VrchatSlotRole(12), lh::BodyRole::RightFoot);
  EXPECT_FALSE(VrchatSlotRole(22));
  EXPECT_TRUE(ParseVrchatLine("2026.12.18 19:03:11 Debug      -  [VRCTrackingManager] [IK Debug Log] Changed player height... "
                              "tracking scale:0.7169475 eye height:1.645867", c));
  EXPECT_NEAR(c.eyeHeight, 1.645867, 1e-6);
}

// Read pre-watch logs from the end even when their library appears late.
TEST(VrchatCalibration, FollowsTheNewestLog) {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "lh_vrchat_log_test";
  fs::remove_all(dir);
  const auto home = dir / u8"\u304b\u3082\u308a\u30fc";
  fs::create_directories(home);
#ifdef _WIN32
  const auto previous = lh::platform::Env("USERPROFILE");
  ASSERT_EQ(_wputenv_s(L"USERPROFILE", home.c_str()), 0);
  const fs::path logs = home / "AppData" / "LocalLow" / "VRChat" / "VRChat";
#else
  const auto previous = lh::platform::Env("HOME");
  ASSERT_EQ(setenv("HOME", home.c_str(), 1), 0);
  fs::create_directories(home / ".local/share/Steam/steamapps/libraryfolders.vdf");
  const auto apps = home / ".steam/steam/steamapps";
  const auto library = dir / "second library";
  fs::create_directories(apps);
  std::ofstream(apps / "libraryfolders.vdf") << R"("libraryfolders" { "0" { "path" "/missing" } "1" { "path" ")"
                                             << library.string() << R"(" } })";
  const fs::path logs = library / "steamapps/compatdata/438100/pfx/drive_c/users/steamuser/AppData/LocalLow/VRChat/VRChat";
#endif
  lh::openvr::VrchatLogWatcher split, whole, emptyDir, late;
  EXPECT_FALSE(late.Poll(0).confirmed);
  EXPECT_FALSE(split.Poll(0).calibrating);
  EXPECT_FALSE(whole.Poll(0).calibrating);
  EXPECT_FALSE(split.Found());
  fs::create_directories(logs);
  EXPECT_FALSE(emptyDir.Poll(0).calibrating);
  EXPECT_TRUE(emptyDir.Found());
  const auto file = logs / "output_log_2026-12-18_18-54-07.txt";
  {
    std::ofstream old(file);
    old << "x [IK Debug Log] Changed player height... tracking scale:1 eye height:1.70\n";
    old << "x [IK Debug Log] Calibrating trackers...\n";
    old << "x [IK Debug Log] [Steam] Avatar calibration for tracker: A as 20 (primary)\n";
  }
  EXPECT_TRUE(split.Poll(1).calibrating);
  std::ofstream(file, std::ios::app) << "x [IK Debug Log] Restore tracking...\n";
  for (auto* watcher : {&split, &whole, &emptyDir}) {
    const auto event = watcher->Poll(1.5);
    EXPECT_TRUE(event.confirmed);
    EXPECT_EQ(event.slots, (std::map<std::string, int>{{"A", 20}}));
    EXPECT_FALSE(watcher->Poll(2).confirmed);
  }
  lh::openvr::VrchatLogWatcher startup;
  const auto initial = startup.Poll(0);
  fs::last_write_time(file, fs::file_time_type::clock::now() - std::chrono::hours(1));
  for (const auto& event : {initial, late.Poll(1)}) {
    EXPECT_FALSE(event.calibrating);
    EXPECT_FALSE(event.confirmed);
    EXPECT_TRUE(event.slots.empty());
    EXPECT_NEAR(event.eyeHeight, 1.70, 1e-9);
  }
  {
    std::ofstream more(file, std::ios::app);
    more << "x [IK Debug Log] Calibrating trackers...\n";
    more << "x [IK Debug Log] [Steam] Avatar calibration for tracker: LHR-0AC3E7C8 as 12 (primary)\n";
    more << "x [IK Debug Log] [Steam] Avatar calibration for tracker: A as 20 (primary)\n";
    more << "x [IK Debug Log] [Steam] Avatar calibration for tracker: C as 21 (primary)\n";
  }
  auto e = late.Poll(2);
  EXPECT_TRUE(e.calibrating);
  EXPECT_FALSE(e.confirmed);
  EXPECT_TRUE(e.slots.empty());
  {
    // confirmed: the parts again, then tracking restored
    std::ofstream more(file, std::ios::app);
    more << "x [IK Debug Log] [Steam] Avatar calibration for tracker: LHR-0AC3E7C8 as 11 (primary)\n";
    more << "x [IK Debug Log] [Steam] Avatar calibration for tracker: B as 20 (primary)\n";
    more << "x [IK Debug Log] Restore tracking...\n";
  }
  e = late.Poll(3);
  EXPECT_TRUE(e.confirmed);
  EXPECT_EQ(e.slots, (std::map<std::string, int>{{"LHR-0AC3E7C8", 11}, {"B", 20}, {"C", 21}}));

  // A newer log disappears after the original has received ordinary writes.
  std::ofstream(file, std::ios::app) << "ordinary log line\n";
  EXPECT_FALSE(late.Poll(4).confirmed);
  // Hiding and restoring a log must not replay its previous confirmation.
  const auto hidden = logs / "hidden.txt";
  fs::rename(file, hidden);
  EXPECT_FALSE(late.Poll(4.1).confirmed);
  fs::rename(hidden, file);
  EXPECT_FALSE(late.Poll(4.2).confirmed);
  std::ofstream(file, std::ios::app) << "x [IK Debug Log] Calibrating trackers...\n"
                                    << "x [IK Debug Log] Restore tracking...\n";
  EXPECT_TRUE(late.Poll(4.3).confirmed);
  std::ofstream(file, std::ios::app) << "x [IK Debug Log] Calibrating trackers...\nx [IK Debug Log] Restore track";
  EXPECT_TRUE(late.Poll(4.4).calibrating);
  fs::rename(file, hidden);
  late.Poll(4.5);
  std::ofstream(hidden, std::ios::app) << "ing...\nx [IK Debug Log] Restore tracking...\n";
  fs::rename(hidden, file);
  EXPECT_FALSE(late.Poll(4.6).confirmed);
  fs::rename(file, hidden);
  late.Poll(4.7);
  std::ofstream(file) << "x [IK Debug Log] Calibrating trackers...\n"
                      << "x [IK Debug Log] Restore tracking...\n" << std::string(fs::file_size(hidden), '\n');
  EXPECT_TRUE(late.Poll(4.8).confirmed);  // different prefix at the same path
  fs::remove(hidden);
  const auto newer = logs / "output_log_newer.txt";
  std::ofstream(newer) << "x [IK Debug Log] Changed player height... eye height:1.62\n"
                       << "x [IK Debug Log] Calibrating trackers...\n"
                       << "x [IK Debug Log] Restore track";
  fs::last_write_time(newer, fs::file_time_type::clock::now() + std::chrono::hours(1));
  e = late.Poll(5);
  EXPECT_TRUE(e.calibrating);
  EXPECT_NEAR(e.eyeHeight, 1.62, 1e-9);
  fs::remove(newer);
  std::ofstream(file, std::ios::app) << "ing...\nx [IK Debug Log] Restore tracking...\n";
  e = late.Poll(6);
  EXPECT_FALSE(e.calibrating);
  EXPECT_FALSE(e.confirmed);
  EXPECT_TRUE(e.slots.empty());
  EXPECT_EQ(e.eyeHeight, 0);

  std::ofstream(file, std::ios::app) << "x [IK Debug Log] Calibrating trackers...\n"
                                    << "x [IK Debug Log] Avatar calibration for tracker: D as 13 (primary)\n"
                                    << "x [IK Debug Log] Restore tracking...\n";
  e = late.Poll(7);
  EXPECT_TRUE(e.confirmed);
  EXPECT_EQ(e.slots, (std::map<std::string, int>{{"D", 13}}));
  EXPECT_FALSE(late.Poll(8).confirmed);
  std::ofstream(file) << "x [IK Debug Log] Changed player height... eye height:1.67\n";
  EXPECT_NEAR(late.Poll(9).eyeHeight, 1.67, 1e-9);

  // On re-enable, only the newest height matters, but both logs have a history to skip.
  const auto older = logs / "output_log_older.txt";
  std::ofstream(older) << "x [IK Debug Log] Changed player height... eye height:1.50\n"
                       << "x [IK Debug Log] Calibrating trackers...\n"
                       << "x [IK Debug Log] Avatar calibration for tracker: OLD as 13 (primary)\n"
                       << "x [IK Debug Log] Restore tracking...\n";
  const auto now = fs::file_time_type::clock::now();
  fs::last_write_time(older, now - std::chrono::hours(1));
  late = {};
  EXPECT_NEAR(late.Poll(10).eyeHeight, 1.67, 1e-9);
  std::ofstream(older, std::ios::app) << "ordinary log line\n";
  fs::last_write_time(older, now + std::chrono::seconds(10));
  e = late.Poll(11);
  EXPECT_FALSE(e.calibrating);
  EXPECT_FALSE(e.confirmed);
  EXPECT_EQ(e.eyeHeight, 0);

  // The non-newest cursor needs a boundary even if no append has been read yet.
  const auto skipped = logs / "output_log_skipped.txt";
  std::ofstream(skipped) << std::string(256, 'X');
  fs::last_write_time(skipped, now - std::chrono::hours(3));
  lh::openvr::VrchatLogWatcher replacedEarly;
  EXPECT_FALSE(replacedEarly.Poll(0).confirmed);
  std::ofstream(skipped) << "[IK Debug Log] Calibrating trackers...\n[IK Debug Log] Restore tracking...\n"
                         << std::string(300, 'Y');
  EXPECT_TRUE(replacedEarly.Poll(1).confirmed);
  fs::remove(skipped);

  // Each log can have a calibration and an unfinished line at the same time.
  std::ofstream(older, std::ios::app) << "x [IK Debug Log] Calibrating trackers...\n"
                                     << "x [IK Debug Log] Avatar calibration for tracker: A as 11 (primary)\n"
                                     << "x [IK Debug Log] Restore track";
  fs::last_write_time(older, now + std::chrono::seconds(20));
  EXPECT_TRUE(late.Poll(12).calibrating);
  std::ofstream(file, std::ios::app) << "ing...\nx [IK Debug Log] Calibrating trackers...\n"
                                    << "x [IK Debug Log] Avatar calibration for tracker: B as 12 (pri";
  fs::last_write_time(file, now + std::chrono::seconds(30));
  e = late.Poll(13);
  EXPECT_FALSE(e.confirmed);
  EXPECT_TRUE(e.calibrating);
  std::ofstream(older, std::ios::app) << "ing...\n";
  fs::last_write_time(older, now + std::chrono::seconds(40));
  e = late.Poll(14);
  EXPECT_TRUE(e.confirmed);
  EXPECT_EQ(e.slots, (std::map<std::string, int>{{"A", 11}}));
  std::ofstream(file, std::ios::app) << "mary)\nx [IK Debug Log] Restore tracking...\n";
  fs::last_write_time(file, now + std::chrono::seconds(50));
  e = late.Poll(15);
  EXPECT_TRUE(e.confirmed);
  EXPECT_EQ(e.slots, (std::map<std::string, int>{{"B", 12}}));
  EXPECT_FALSE(late.Poll(16).confirmed);

  // A large append and an unterminated confirmation span another log rotation.
  {
    std::ofstream more(file, std::ios::binary | std::ios::app);
    more << "[IK Debug Log] Calibrating trackers...\r\n";
    const std::string noise(512, 'x');
    for (int i = 0; i < 8192; ++i) more << noise << "\r\n";
    more << "[IK Debug Log] Avatar calibration for tracker: C as 13 (primary)\r\n"
         << "[IK Debug Log] Restore tracking...";
  }
  fs::last_write_time(file, now + std::chrono::seconds(60));
  e = late.Poll(17);
  EXPECT_TRUE(e.calibrating);
  EXPECT_FALSE(e.confirmed);
  EXPECT_FALSE(late.Poll(18).confirmed);
  std::ofstream(older, std::ios::app) << "[IK Debug Log] Restore tracking...\n";
  fs::last_write_time(older, now + std::chrono::seconds(70));
  EXPECT_FALSE(late.Poll(19).confirmed);
  std::ofstream(file, std::ios::app) << "\n";
  fs::last_write_time(file, now + std::chrono::seconds(80));
  e = late.Poll(20);
  EXPECT_TRUE(e.confirmed);
  EXPECT_EQ(e.slots, (std::map<std::string, int>{{"C", 13}}));

  // A replacement can be longer than the consumed lines but shorter than the unfinished tail.
  const auto replaced = logs / "output_log_replaced.txt";
  std::ofstream(replaced) << "[IK Debug Log] Calibrating trackers...\n" << std::string(1024, 'x');
  fs::last_write_time(replaced, now + std::chrono::seconds(90));
  EXPECT_TRUE(late.Poll(21).calibrating);
  std::ofstream(replaced) << "[IK Debug Log] Changed player height... eye height:1.61\n"
                          << "[IK Debug Log] Restore tracking...\n";
  fs::last_write_time(replaced, now + std::chrono::seconds(100));
  e = late.Poll(22);
  EXPECT_NEAR(e.eyeHeight, 1.61, 1e-9);
  EXPECT_FALSE(e.confirmed);

  for (int slot : {11, 12}) {
    std::ofstream(replaced) << "[IK Debug Log] Calibrating trackers...\n"
        << "[IK Debug Log] Avatar calibration for tracker: R as " << slot << " (primary)\n"
        << "[IK Debug Log] Restore tracking...\n";
    fs::last_write_time(replaced, now + std::chrono::seconds(100 + slot * 2));
    EXPECT_EQ(late.Poll(22).slots["R"], slot);
    fs::last_write_time(replaced, now + std::chrono::seconds(101 + slot * 2));
    EXPECT_FALSE(late.Poll(22).confirmed);
  }

  // Consume simultaneous appends, including on filesystems with coarse timestamps.
  const auto append = [&](const auto& path, const char* serial, int seconds) {
    std::ofstream(path, std::ios::app) << "[IK Debug Log] Calibrating trackers...\n"
        << "[IK Debug Log] Avatar calibration for tracker: " << serial << " as 13 (primary)\n"
        << "[IK Debug Log] Restore tracking...\n";
    fs::last_write_time(path, now + std::chrono::seconds(seconds));
  };
  for (int tie : {0, 1}) {
    append(file, "A", 101 + tie);
    append(older, "B", 102);
    EXPECT_TRUE(late.Poll(23).slots.count("B"));
    fs::remove(older);
    EXPECT_FALSE(late.Poll(24).confirmed);
    append(file, "C", 103);
    EXPECT_TRUE(late.Poll(25).slots.count("C"));
    std::ofstream(older) << "\n";
    late.Poll(26);
  }
  std::ofstream(file, std::ios::app) << std::string(100000, 'x') << "[IK Debug Log] Calibrating trackers...\n";
  EXPECT_FALSE(late.Poll(27).calibrating);

  // A vanished path can be reused for a longer log, without inheriting a pending calibration.
  std::ofstream(older, std::ios::app) << "[IK Debug Log] Calibrating trackers...\n";
  EXPECT_TRUE(late.Poll(28).calibrating);
  const auto size = fs::file_size(older);
  fs::remove(older);
  late.Poll(29);
  std::ofstream(older) << std::string(size, '\n') << "[IK Debug Log] Restore tracking...\n";
  EXPECT_FALSE(late.Poll(30).confirmed);
  std::ofstream(older, std::ios::app) << "[IK Debug Log] Calibrating trackers...\n";
  EXPECT_TRUE(late.Poll(30.1).calibrating);
  const auto previousSize = fs::file_size(older);
  std::ofstream(older) << std::string(previousSize, '\n') << "[IK Debug Log] Restore tracking...\n";
  EXPECT_FALSE(late.Poll(30.2).confirmed);

#ifndef _WIN32
  // A temporarily unreadable append keeps its place in history. Confirmation and height advance independently.
  const auto deny = [&](bool blocked) {
    fs::permissions(file, fs::perms::owner_read, blocked ? fs::perm_options::remove : fs::perm_options::add);
    return !std::ifstream(file);
  };
  if (deny(true)) {
    std::ofstream(file, std::ios::app) << "[IK Debug Log] Changed player height... eye height:1.64\n";
    append(file, "DELAYED", 104);
    append(older, "NEW", 105);
    EXPECT_TRUE(late.Poll(31).slots.count("NEW"));
    deny(false);
    e = late.Poll(32);
    EXPECT_FALSE(e.confirmed);
    EXPECT_NEAR(e.eyeHeight, 1.64, 1e-9);

    deny(true);
    std::ofstream(file, std::ios::app) << "[IK Debug Log] Changed player height... eye height:1.60\n";
    append(file, "OLDER", 106);
    std::ofstream(older, std::ios::app) << "[IK Debug Log] Changed player height... eye height:1.70\n";
    append(older, "NEWEST", 107);
    EXPECT_NEAR(late.Poll(33).eyeHeight, 1.70, 1e-9);
    deny(false);
    append(file, "LATER", 104);  // fresh bytes after the failed prefix, with a reordered clock
    e = late.Poll(34);
    EXPECT_EQ(e.eyeHeight, 0);
    EXPECT_TRUE(e.slots.count("LATER"));

    // Unrelated bytes appended to A after B must not make A's earlier events newer.
    for (bool newestFirst : {false, true}) {
      const auto restrict = [&](const auto& path, bool block) {
        fs::permissions(path, fs::perms::owner_read, block ? fs::perm_options::remove : fs::perm_options::add);
      };
      restrict(file, true);
      restrict(older, true);
      // Force both retry histories past their cap before the competing confirmations.
      for (int tick = 0; tick < 160; ++tick) {
        std::ofstream(file, std::ios::app) << "noise\n";
        std::ofstream(older, std::ios::app) << "noise\n";
        late.Poll(34);
      }
      std::ofstream(file, std::ios::app) << "[IK Debug Log] Changed player height... eye height:1.51\n";
      append(file, "FIRST", 100);
      late.Poll(34.1);
      std::ofstream(older, std::ios::app) << "[IK Debug Log] Changed player height... eye height:1.61\n";
      append(older, "SECOND", 100);
      late.Poll(34.2);
      std::ofstream(file, std::ios::app) << "noise\n";
      late.Poll(34.3);
      restrict(newestFirst ? older : file, false);
      e = late.Poll(34.4);
      EXPECT_TRUE(e.slots.count(newestFirst ? "SECOND" : "FIRST"));
      EXPECT_NEAR(e.eyeHeight, newestFirst ? 1.61 : 1.51, 1e-9);
      restrict(newestFirst ? file : older, false);
      e = late.Poll(34.5);
      EXPECT_EQ(e.confirmed, !newestFirst);
      if (!newestFirst) EXPECT_TRUE(e.slots.count("SECOND"));
      EXPECT_NEAR(e.eyeHeight, newestFirst ? 0 : 1.61, 1e-9);
      std::ofstream(file, std::ios::app) << "[IK Debug Log] Changed player height... eye height:1.71\n";
      append(file, "FRESH", 99);
      e = late.Poll(34.6);
      EXPECT_TRUE(e.slots.count("FRESH"));
      EXPECT_NEAR(e.eyeHeight, 1.71, 1e-9);
    }

    // An hour of growth at two polls per second. Each kind of event supersedes a different prefix.
    deny(true);
    append(file, "TOO_EARLY", 108);
    std::ofstream(file, std::ios::app) << "[IK Debug Log] Changed player height... eye height:1.50\n";
    for (int tick = 0; tick < 7200; ++tick) {
      std::ofstream(file, std::ios::app) << "still writing\n";
      if (tick == 100)
        std::ofstream(older, std::ios::app) << "[IK Debug Log] Changed player height... eye height:1.72\n";
      if (tick == 200)
        std::ofstream(file, std::ios::app) << "[IK Debug Log] Changed player height... eye height:1.68\n";
      if (tick == 6000) append(older, "ACTIVE", 109);
      e = late.Poll(35 + tick * 0.5);
      ASSERT_EQ(e.confirmed, tick == 6000);
      ASSERT_EQ(e.eyeHeight, tick == 100 ? 1.72 : 0.0);
    }
    deny(false);
    e = late.Poll(3635);
    EXPECT_FALSE(e.confirmed);
    EXPECT_NEAR(e.eyeHeight, 1.68, 1e-9);
    append(file, "RECOVERED", 108);
    EXPECT_TRUE(late.Poll(3636).slots.count("RECOVERED"));

    // Rewinding a replaced file must not revive the stale part of a delayed read.
    std::ofstream(file, std::ios::app) << "[IK Debug Log] Calibrating trackers...\n";
    EXPECT_TRUE(late.Poll(3637).calibrating);
    deny(true);
    const auto before = fs::file_size(file);
    std::ofstream(file) << std::string(before, '\n');
    append(file, "REPLACEMENT", 110);
    append(older, "CURRENT", 111);
    EXPECT_TRUE(late.Poll(3638).slots.count("CURRENT"));
    deny(false);
    std::ofstream(file, std::ios::app) << "ordinary line\n";
    EXPECT_FALSE(late.Poll(3639).confirmed);
  }
  deny(false);
#ifdef __linux__
  // A previously unindexed Proton library can hold a session from before opt-in.
  const auto external = dir / "external";
  const auto extraLogs = external / fs::relative(logs, library);
  fs::create_directories(extraLogs);
  const auto historical = extraLogs / "output_log_existing.txt";
  append(historical, "HISTORY", 120);
  lh::openvr::VrchatLogWatcher discovery;
  EXPECT_FALSE(discovery.Poll(0).confirmed);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  std::ofstream(apps / "libraryfolders.vdf", std::ios::app) << "\n\"path\" \"" << external.string() << "\"\n";
  fs::permissions(extraLogs, fs::perms::owner_exec);
  if (::access(extraLogs.c_str(), R_OK) != 0) {
    EXPECT_THROW(discovery.Poll(10), fs::filesystem_error);
  }
  fs::permissions(extraLogs, fs::perms::owner_all);
  std::ofstream(historical, std::ios::app) << "ordinary line\n";
  EXPECT_FALSE(discovery.Poll(11).confirmed);
  append(historical, "CURRENT", 121);
  EXPECT_TRUE(discovery.Poll(12).slots.count("CURRENT"));
  append(extraLogs / "output_log_new.txt", "NEW", 122);
  EXPECT_TRUE(discovery.Poll(13).slots.count("NEW"));
  fs::remove_all(external);
#endif
#endif

  lh::openvr::VrchatMonitor monitor;
  auto poll = [&](double now) {
    for (int i = 0; i < 2000; ++i) {
      if (auto result = monitor.Tick(now)) return *result;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ADD_FAILURE() << "no poll result";
    return lh::openvr::VrchatMonitor::Result{};
  };
  const auto bad = logs / "output_log_unreadable.txt";
  fs::create_directory(bad);  // cannot establish its offset
  EXPECT_TRUE(poll(0).failed);
  EXPECT_FALSE(monitor.Ready());
  fs::remove(bad);
  EXPECT_FALSE(monitor.Tick(0.49));
  EXPECT_TRUE(poll(0.5).found);
  EXPECT_TRUE(monitor.Ready());
  auto confirm = [&] {
    std::ofstream(replaced, std::ios::app) << "[IK Debug Log] Calibrating trackers...\n"
                                         << "[IK Debug Log] Restore tracking...\n";
    fs::last_write_time(replaced, now + std::chrono::seconds(110));
  };
  confirm();
  EXPECT_FALSE(monitor.Tick(1));
  monitor.Reset();  // opt out and back in with a result outstanding
  EXPECT_FALSE(monitor.Ready());
  EXPECT_FALSE(poll(1).event.confirmed);
  EXPECT_TRUE(monitor.Ready());
  confirm();
  EXPECT_TRUE(poll(1.5).event.confirmed);
  EXPECT_FALSE(poll(2).event.confirmed);
  {
    // As VRChat writes it, open all along: Windows' directory listing keeps the size from before.
    std::ofstream open(replaced, std::ios::app);
    open << "[IK Debug Log] Calibrating trackers...\n[IK Debug Log] Restore tracking...\n" << std::flush;
    EXPECT_TRUE(poll(2.5).event.confirmed);
  }
  // A large, unterminated sparse append must not delay shutdown.
  fs::resize_file(file, 64u << 20);
  EXPECT_FALSE(monitor.Tick(3));
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  const auto stopping = std::chrono::steady_clock::now();
  monitor.Stop();
  EXPECT_LT(std::chrono::steady_clock::now() - stopping, std::chrono::seconds(2));
#ifdef _WIN32
  _wputenv_s(L"USERPROFILE", lh::platform::ToWide(previous).c_str());
#else
  if (previous.empty()) unsetenv("HOME");
  else setenv("HOME", previous.c_str(), 1);
#endif
  fs::remove_all(dir);
}

TEST(TrackerRoles, ReportIsASnapshotOfEffectiveAssignments) {
  using lh::report::TrackerAssignments;
  const std::set<std::string> present{"A", "B", "C", "D", "E", "F", "G", "H"};
  nlohmann::json settings = {
      {"trackerRoles", {{"A", "waist"}, {"B", "chest"}, {"C", "left foot"}, {"D", "right foot"},
                        {"E", "left knee"}, {"offline", "right knee"}}},
      {"trackerRoleSources", {{"A", "Manual"}, {"B", "VRChat"}, {"C", "SteamVR"}, {"D", "Standable"},
                              {"E", "Detected"}, {"F", "Manual"}, {"G", "Manual"}}},
      {"bodyRoles", {{"G", {{"role", "waist"}, {"unusedBy", "A"}}}}}};
  const auto summary = TrackerAssignments(present, settings, "sampling");
  settings["trackerRoles"]["A"] = "right knee";
  std::istringstream in(summary);
  std::string words;
  for (std::string word; in >> word;) words += word + " ";
  EXPECT_EQ(words, "Tracker assignments Detection status: Sampling Serial Role Source "
                   "A Waist Manual B Chest VRChat C Left foot SteamVR D Right foot Standable E Left knee Detected "
                   "F No role Manual G Conflict Manual Waist assigned to A H Unassigned ");
  EXPECT_NE(TrackerAssignments({"G"}, settings, "idle").find("stale"), std::string::npos);
  EXPECT_NE(TrackerAssignments(present, settings, "").find("Unavailable"), std::string::npos);
  settings.erase("trackerRoleSources");
  EXPECT_NE(TrackerAssignments(present, settings, "complete").find("Unavailable"), std::string::npos);
}

TEST(TrackerRoles, SteamAssignments) {
  using lh::openvr::SteamTrackerRole;
  using R = lh::BodyRole;
  EXPECT_EQ(SteamTrackerRole("TrackerRole_LeftWrist"), R::LeftHand);
  EXPECT_EQ(SteamTrackerRole("TrackerRole_RightAnkle"), R::RightFoot);
  EXPECT_EQ(SteamTrackerRole("TrackerRole_RightKnee"), R::RightKnee);
  EXPECT_EQ(SteamTrackerRole("TrackerRole_LeftElbow"), R::LeftElbow);
  EXPECT_EQ(SteamTrackerRole("TrackerRole_Waist"), R::Waist);
  EXPECT_EQ(SteamTrackerRole("TrackerRole_Camera"), R::None);
  EXPECT_EQ(SteamTrackerRole(""), R::None);
}

TEST(TrackerRoles, ArrivalWaitsForTheRegistrationBatchBeforeDisplacingAnOwner) {
  using namespace lh::runtime;
  using R = lh::BodyRole;
  const BodyRoles legs{{"W", R::Waist}, {"L", R::LeftFoot}, {"R", R::RightFoot}};
  auto session = lh::Session::Create();
  session->SetBodyRoles(legs);
  session->LoadBodyCalibration(R"({"waist":"W","legs":{
    "L":{"shinAxis":[0,1,0],"thigh":0.45,"shin":0.45},
    "R":{"shinAxis":[0,1,0],"thigh":0.45,"shin":0.45}}})");
  ASSERT_FALSE(session->BodyCalibration().empty());
  std::map<R, std::string> owners{{R::Waist, "W"}};
  std::map<std::string, std::string> hosts{{"W","W"}, {"L","L"}, {"R","R"}, {"A",""}};
  const auto resolve = [&](const BodyRoles& manual, const BodyRoles& steam) {
    const auto eligible = lh::openvr::AssignableTrackers(hosts, manual);
    return ResolveBodyRoles(eligible, owners, manual, {}, steam, lh::openvr::RadioRoles({{"A", R::Waist}}, hosts), legs);
  };
  const auto pending = resolve({}, {});
  EXPECT_EQ(pending.roles, legs);
  EXPECT_LT(pending.sources.size(), hosts.size());
  session->SetBodyRoles(pending.roles);
  EXPECT_EQ(resolve({{"A", R::None}}, {}).sources.at("A"), RoleSource::Manual);
  EXPECT_EQ(resolve({{"A", R::Chest}}, {}).roles.at("A"), R::Chest);
  hosts["A"] = "A";
  const auto registered = resolve({}, {{"A", R::Chest}});
  EXPECT_EQ(registered.roles.at("A"), R::Chest);
  EXPECT_EQ(registered.roles.at("W"), R::Waist);
  session->SetBodyRoles(registered.roles);
  EXPECT_FALSE(session->BodyCalibration().empty());
}

TEST(TrackerRoles, RegisteredSerialAndRadioFallback) {
  using namespace lh::runtime;
  using lh::openvr::RadioRoles;
  using R = lh::BodyRole;
  const std::map<std::string, std::string> hosts{{"LHR-A", "MAKER-01"}, {"LHR-B", "MAKER-02"}, {"LHR-C", "LHR-C"}};
  const auto vrchat = RadioRoles({{"MAKER-01", R::Waist}, {"LHR-A", R::Chest}}, hosts);
  const auto standable = RadioRoles({{"LHR-A", R::LeftFoot}, {"MAKER-02", R::RightFoot}, {"LHR-C", R::Chest}}, hosts);
  EXPECT_EQ(vrchat, (BodyRoles{{"LHR-A", R::Waist}}));
  EXPECT_EQ(standable, (BodyRoles{{"LHR-A", R::LeftFoot}, {"LHR-B", R::RightFoot}, {"LHR-C", R::Chest}}));
  std::map<R, std::string> owners;
  const auto resolved = ResolveBodyRoles({"LHR-A", "LHR-B"}, owners, {{"LHR-A", R::LeftKnee}}, vrchat, {}, standable, {});
  EXPECT_EQ(resolved.roles, (BodyRoles{{"LHR-A", R::LeftKnee}, {"LHR-B", R::RightFoot}}));
  EXPECT_EQ(RadioRoles({{"MAKER-01", R::Waist}}, {{"LHR-A", "MAKER-01"}, {"MAKER-01", "OTHER"}}),
            (BodyRoles{{"MAKER-01", R::Waist}}));
}

// Anonymized fields from XPC's Standable 3.1.0 Beta 3 profile and VRChat IK debug lines.
TEST(TrackerRoles, StandableAndVrchat) {
  using namespace lh::openvr;
  using R = lh::BodyRole;
  const auto path = std::filesystem::temp_directory_path() / "lh_test_dm_devices.json";
  std::filesystem::remove(path);
  StandableProfile profile;
  profile.path = path;
  profile.Poll();
  EXPECT_TRUE(profile.roles.empty());
  for (const char* invalid : {"{", "[]", "null", R"({"tracker":{"role":"3","deviceType":0,"id":"tracker"}})"}) {
    std::ofstream(path) << invalid;
    profile.Poll();
    EXPECT_TRUE(profile.roles.empty());
  }
  std::ofstream(path) << R"({
    "LHR-A":{"deviceType":0,"id":"LHR-A","lockRole":false,"role":3},
    "LHR-B":{"deviceType":0,"id":"LHR-B","role":9},
    "LHR-C":{"deviceType":0,"id":"LHR-C","role":10},
    "LHR-D":{"deviceType":0,"id":"LHR-D","role":7},
    "LHR-E":{"deviceType":0,"id":"LHR-E","role":15},
    "LHR-F":{"deviceType":0,"id":"LHR-F","role":13},
    "LHR-G":{"deviceType":0,"id":"LHR-G","role":5},
    "LHR-H":{"deviceType":0,"id":"LHR-H","role":2},
    "unknown":{"deviceType":0,"id":"unknown","role":32},
    "controller":{"deviceType":3,"id":"controller","role":5},
    "headset":{"deviceType":1,"id":"headset","role":2},
    "proxy":{"deviceType":0,"id":"LHR-A","role":3},
    "bad":false
  })";
  const lh::runtime::BodyRoles expected{{"LHR-A", R::Waist}, {"LHR-B", R::LeftFoot}, {"LHR-C", R::RightElbow},
      {"LHR-D", R::LeftKnee}, {"LHR-E", R::RightFoot}, {"LHR-F", R::RightKnee}, {"LHR-G", R::LeftElbow}, {"LHR-H", R::Chest}};
  profile.Poll();
  EXPECT_EQ(profile.roles, expected);
  for (const char* invalid : {"", "{", "[]", "null"}) {
    std::ofstream(path) << invalid;
    profile.Poll();
    EXPECT_EQ(profile.roles, expected);
  }
  std::filesystem::remove(path);
  const auto now = StandableProfile::Clock::now();
  profile.Poll(nullptr, now);
  profile.Poll(nullptr, now + std::chrono::milliseconds(5));
  EXPECT_EQ(profile.roles, expected);
  std::ofstream(path) << R"({"L":{"id":"L","deviceType":0,"role":4},"R":{"id":"R","deviceType":0,"role":11}})";
  std::atomic<bool> stopped{true};
  profile.Poll(&stopped);
  EXPECT_EQ(profile.roles, expected);
  profile.Poll();
  EXPECT_EQ(profile.roles, (lh::runtime::BodyRoles{{"L", R::LeftElbow}, {"R", R::RightElbow}}));
  std::filesystem::remove(path);
  profile.Poll(nullptr, now + std::chrono::seconds(1));
  EXPECT_FALSE(profile.roles.empty());
  profile.Poll(nullptr, now + std::chrono::seconds(2));
  EXPECT_TRUE(profile.roles.empty());
  VrchatCalibration event;
  for (const char* assignment : {"LHR-A as 13", "LHR-B as 11", "LHR-C as 19", "LHR-D as 20",
                                 "LHR-E as 12", "LHR-F as 21", "LHR-G as 18", "LHR-H as 24"})
    ASSERT_TRUE(ParseVrchatLine(std::string("[IK Debug Log] [Steam] Avatar calibration for tracker: ") + assignment + " (primary)", event));
  EXPECT_FALSE(ParseVrchatLine("[IK Debug Log] [Steam] Avatar calibration for tracker: LHR-G as 22 (secondary)", event));
  for (const auto& [serial, role] : expected) EXPECT_EQ(VrchatSlotRole(event.slots.at(serial)), role);
}

// SteamVR's driver looks up every base a universe names in the file's own base_stations list, and throws the whole
// file away when one isn't there (upstream issue 320).
TEST(SteamRooms, NamesOnlyBasesSteamVRLists) {
  const auto dir = std::filesystem::temp_directory_path() / ("lh-test-steamlist-" + std::to_string(lh::platform::ProcessId()));
  std::filesystem::create_directories(dir);
  const std::string path = (dir / "lighthousedb.json").string();
  const auto write = [&](const std::string& universes) {
    std::ofstream(path) << R"({"revision": 4, "known_objects": [], "known_universes": [)" << universes << R"(], "base_stations": [
        {"config": {"serialNumber": 2, "baseCalibration": [0,0,0,0,0,0,0,0,0,0,0,0,0,0]},
         "dynamic_states": [{"dynamic_state": {"reset_count": 1}}]}]})";
  };
  const auto read = [&] { std::ifstream in(path); return nlohmann::json::parse(in); };
  write("");
  lh::openvr::UniverseBase listed, unlisted;
  listed.serial = 2;
  unlisted.serial = 3;
  std::string error;
  ASSERT_TRUE(lh::openvr::WriteUniverse(path, "55", {unlisted}, &error)) << error;
  EXPECT_TRUE(read().at("known_universes").empty()) << "none of its bases listed: no universe";
  ASSERT_TRUE(lh::openvr::WriteUniverse(path, "1794426234", {listed, unlisted}, &error)) << error;
  auto j = read();
  ASSERT_EQ(j.at("known_universes").size(), 1u);
  ASSERT_EQ(j.at("known_universes")[0].at("base_stations").size(), 1u);
  EXPECT_EQ(j.at("known_universes")[0].at("base_stations")[0].at("base_serial_number"), 2);

  // What an older version wrote is put right; SteamVR's own universes stay as they are, whatever they name.
  const std::string steam = R"({"id": "77", "base_stations": [{"base_serial_number": 9}]})";
  write(steam + R"(, {"id": "1", "openhouse": true, "base_stations": [{"base_serial_number": 2}, {"base_serial_number": 3}]},
                     {"id": "2", "openhouse": true, "base_stations": [{"base_serial_number": 3}]})");
  EXPECT_EQ(lh::openvr::RemoveUnlistedBases(path, &error), 2) << error;
  j = read();
  ASSERT_EQ(j.at("known_universes").size(), 2u);
  EXPECT_EQ(j.at("known_universes")[0], nlohmann::json::parse(steam));
  EXPECT_EQ(j.at("known_universes")[1].at("base_stations"), nlohmann::json::parse(R"([{"base_serial_number": 2}])"));
  EXPECT_EQ(j.at("revision"), 5);
  EXPECT_EQ(lh::openvr::RemoveUnlistedBases(path, &error), 0);
  EXPECT_EQ(read().at("revision"), 5) << "nothing to do: not written";
  std::filesystem::remove_all(dir);
}

// A room whose bases SteamVR doesn't list yet is written once it does, and again when it lists more of them, without
// a restart and without touching the file in between (upstream issue 320).
TEST(SteamRooms, WritesTheUniverseOnceSteamVRListsItsBases) {
  const auto dir = std::filesystem::temp_directory_path() / ("lh-test-steamlater-" + std::to_string(lh::platform::ProcessId()));
  std::filesystem::create_directories(dir);
  const std::string path = (dir / "lighthousedb.json").string();
  std::ofstream(path) << R"({"revision": 4, "known_objects": [], "known_universes": [], "base_stations": []})";
  const auto read = [&] { std::ifstream in(path); return nlohmann::json::parse(in); };
  const auto list = [&](uint32_t serial) {
    auto j = read();
    j["base_stations"].push_back({{"config", {{"serialNumber", serial}}}});
    std::ofstream(path) << j;
  };
  const auto named = [&] {
    std::vector<uint32_t> serials;
    const auto j = read();
    for (const auto& u : j.at("known_universes"))
      for (const auto& b : u.at("base_stations")) serials.push_back(b.at("base_serial_number"));
    return serials;
  };
  lh::openvr::UniverseBase a, b;
  a.serial = 2;
  b.serial = 3;
  lh::openvr::UniverseWriter writer;
  std::string error;
  const auto write = [&](double now) { return writer.Write(now, path, "55", "room and poses", {a, b}, &error); };
  EXPECT_EQ(write(0), 0u) << error;
  EXPECT_EQ(named(), std::vector<uint32_t>{});
  list(2);
  EXPECT_EQ(write(10), 0u) << "at most every 30 s";
  EXPECT_EQ(write(31), 1u) << error;
  EXPECT_EQ(named(), std::vector<uint32_t>{2});
  const auto revision = read().at("revision");
  EXPECT_EQ(write(62), 0u) << error;
  EXPECT_EQ(read().at("revision"), revision) << "nothing new: left alone";
  list(3);
  EXPECT_EQ(write(93), 2u) << error;
  EXPECT_EQ(named(), (std::vector<uint32_t>{2, 3}));
  EXPECT_EQ(write(124), 0u) << error;
  std::filesystem::remove_all(dir);
}

// File writes wait for the disk on the writer's thread, in order, and none is lost at the end.
TEST(BackgroundWriter, PostingNeverWaitsForAWrite) {
  using namespace std::chrono_literals;
  std::vector<int> done;   // the jobs' (this thread's before Start and after Stop)
  lh::openvr::BackgroundWriter writer;
  EXPECT_TRUE(writer.Post([&] { done.push_back(0); }));
  EXPECT_EQ(done, std::vector<int>{0}) << "not started: done at once";
  writer.Start();
  std::mutex disk;
  disk.lock();
  writer.Post([&] { std::lock_guard busy(disk); done.push_back(1); });
  EXPECT_TRUE(writer.Post([&] { done.push_back(2); }, lh::openvr::BackgroundWriter::kMaxBytes));
  EXPECT_FALSE(writer.Post([&] { done.push_back(-1); }, 1)) << "that far behind: a line is dropped";
  EXPECT_TRUE(writer.Post([&] { writer.Post([&] { done.push_back(4); }); done.push_back(3); }));   // never a file
  disk.unlock();
  writer.Drain();
  writer.Post([] { throw std::runtime_error("a write failed"); });
  writer.Stop();
  EXPECT_EQ(done, (std::vector<int>{0, 1, 2, 3, 4}));
  writer.Post([&] { done.push_back(5); });
  EXPECT_EQ(done.back(), 5);
  writer.Start();   // the next session
  writer.Post([&] { done.push_back(6); });
  writer.Drain();
  EXPECT_EQ(done.back(), 6);
}

// A slow disk holds up the cache's thread, not the one that asks.
TEST(SettingsCache, ASlowReadDoesntHoldUpTheReader) {
  using namespace std::chrono_literals;
  std::mutex m;
  std::condition_variable cv;
  bool blocked = false, release = false;
  std::atomic<int> reads{0};
  std::atomic<int> value{1};
  std::atomic<bool> bad{false}, block{false};
  lh::openvr::SettingsCache cache([&](const std::string&) -> std::optional<nlohmann::json> {
    const int v = value;
    if (block) {
      std::unique_lock l(m);
      blocked = true;
      cv.notify_all();
      cv.wait(l, [&] { return release; });
    }
    ++reads;
    if (bad) return std::nullopt;
    return nlohmann::json{{"v", v}};
  }, 5ms);
  const auto until = [&](int want) {
    for (int i = 0; i < 1000 && cache.Get("a").value("v", 0) != want; ++i) std::this_thread::sleep_for(5ms);
    return cache.Get("a").value("v", 0);
  };
  EXPECT_EQ(cache.Get("a").value("v", 0), 1);
  value = 2;
  EXPECT_EQ(until(2), 2) << "an edit is picked up";
  bad = true;
  const int before = reads;
  while (reads < before + 3) std::this_thread::sleep_for(1ms);
  EXPECT_EQ(cache.Get("a").value("v", 0), 2) << "a file that can't be read whole: the last contents stay";
  bad = false;
  block = true;
  {
    std::unique_lock l(m);
    ASSERT_TRUE(cv.wait_for(l, 5s, [&] { return blocked; }));
  }
  const auto start = std::chrono::steady_clock::now();
  EXPECT_EQ(cache.Get("a").value("v", 0), 2);
  cache.Put("a", {{"v", 3}});
  EXPECT_EQ(cache.Get("a").value("v", 0), 3) << "our own write at once";
  EXPECT_LT(std::chrono::steady_clock::now() - start, 2s);
  const int then = reads;
  value = 3;
  block = false;
  { std::lock_guard l(m); release = true; }
  cv.notify_all();
  while (reads == then) std::this_thread::sleep_for(1ms);
  EXPECT_EQ(cache.Get("a").value("v", 0), 3) << "the read from before our write doesn't undo it";
}

// The driver can write a file before it first reads it (moving old settings over at start): edits from outside, as
// the overlay makes them, are still picked up.
TEST(SettingsCache, UnreadableFirstFileRetriesWithoutEnablingDefaults) {
  std::atomic<bool> bad{true};
  lh::openvr::SettingsCache cache([&](const std::string&) -> std::optional<nlohmann::json> {
    if (bad) return {};
    return nlohmann::json{{"vrchatCalibration", false}};
  }, std::chrono::milliseconds(5));
  bool loaded;
  EXPECT_TRUE(cache.Get("prefs", &loaded).empty());
  EXPECT_FALSE(loaded);
  bad = false;
  for (int i = 0; i < 400 && !loaded; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    cache.Get("prefs", &loaded);
  }
  EXPECT_TRUE(loaded);
  EXPECT_FALSE(cache.Get("prefs").value("vrchatCalibration", true));
}

TEST(SettingsCache, AFileWrittenBeforeItsFirstReadIsStillWatched) {
  using namespace std::chrono_literals;
  std::atomic<int> value{1};
  lh::openvr::SettingsCache cache(
      [&](const std::string&) -> std::optional<nlohmann::json> { return nlohmann::json{{"v", value.load()}}; }, 5ms);
  cache.Put("a", {{"v", 1}});
  EXPECT_EQ(cache.Get("a").value("v", 0), 1);
  value = 2;
  for (int i = 0; i < 400 && cache.Get("a").value("v", 0) != 2; ++i) std::this_thread::sleep_for(5ms);
  EXPECT_EQ(cache.Get("a").value("v", 0), 2);
}
