#include <gtest/gtest.h>

#include "telemetry_client.hpp"

TEST(TrackerRoles, ViewerRequiresFreshCompleteDetectionTelemetry) {
  openhouse::viewer::State state;
  state.time = state.receivedAt = 10;
  auto& d = state.devices.emplace_back();
  d.serial = "LHR-A";
  d.role = "tracker";
  d.connected = true;
  d.state = "tracking";
  state.settings = {{"trackerRoles", {{"LHR-A", "waist"}}}, {"trackerRoleSources", {{"LHR-A", "Manual"}}},
                    {"bodyRoles", nlohmann::json::object()}};
  EXPECT_NE(state.TrackerAssignments(10).find("Unavailable"), std::string::npos);
  auto& detection = state.settings["roleDetection"];
  detection["status"] = "complete";
  EXPECT_NE(state.TrackerAssignments(10).find("Unavailable"), std::string::npos);
  detection["elapsed"] = -1;
  EXPECT_NE(state.TrackerAssignments(10).find("Unavailable"), std::string::npos);
  detection["elapsed"] = 0;
  const auto report = state.TrackerAssignments(10);
  EXPECT_NE(state.TrackerAssignments(13).find("stale"), std::string::npos);
  state.settings["live"] = true;
  state.time = 5;
  EXPECT_NE(state.TrackerAssignments(10).find("stale"), std::string::npos);
  state.time = 9700;
  EXPECT_NE(state.TrackerAssignments(10).find("stale"), std::string::npos);
  state.settings["live"] = false;
  EXPECT_EQ(state.TrackerAssignments(10), report);
  EXPECT_NE(state.TrackerAssignments(13).find("stale"), std::string::npos);
  d.enabled = false;
  EXPECT_EQ(state.TrackerAssignments(10).find("LHR-A"), std::string::npos);
  EXPECT_NE(report.find("LHR-A"), std::string::npos);
  EXPECT_NE(report.find("Waist"), std::string::npos);
}
