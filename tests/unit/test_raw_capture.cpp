#include <gtest/gtest.h>
#include <filesystem>
#include <stdexcept>
#include <cstdlib>
#include <fstream>
#include <string>
#include "platform/platform.hpp"
#include "raw_capture.hpp"
#ifdef __linux__
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {
// A fresh file in the temp directory (also on Windows, where there's no mkstemp).
struct TemporaryFile {
  std::string path;
  TemporaryFile() {
    static int counter = 0;
    path = (std::filesystem::temp_directory_path() / ("lh-capture-test-" + std::to_string(lh::platform::ProcessId()) +
                                                      "-" + std::to_string(++counter)))
               .string();
    if (!std::ofstream(path, std::ios::binary)) throw std::runtime_error("cannot create " + path);
  }
  ~TemporaryFile() { std::error_code error; std::filesystem::remove(path, error); }
};

TEST(RawCapture, RoundTripAndHealth) {
  TemporaryFile file;
  lh::usb::RawCaptureWriter writer;
  ASSERT_TRUE(writer.Open(file.path));
  lh::usb::EndpointInfo endpoint;
  endpoint.ep = 3; endpoint.serial = "test-controller";
  endpoint.kind = lh::usb::EndpointKind::Wireless;
  endpoint.gyroRange = 3; endpoint.accelRange = 2; endpoint.configJson = "{}";
  writer.WriteEndpoint(endpoint);
  const uint8_t bytes[] = {0x23, 0x12, 0x34};
  writer.WriteReport(123.5, 3, true, bytes, sizeof bytes);
  writer.Close();
  EXPECT_TRUE(writer.Healthy());
  lh::usb::RawCaptureReader reader;
  ASSERT_TRUE(reader.Open(file.path));
  int endpoints = 0, reports = 0;
  ASSERT_TRUE(reader.ReadAll([&](const auto& e) {
    ++endpoints; EXPECT_EQ(e.serial, endpoint.serial); EXPECT_EQ(e.configJson, "{}");
    EXPECT_EQ(e.gyroRange, 3); EXPECT_EQ(e.accelRange, 2);
  }, [&](const auto& r) {
    ++reports; EXPECT_EQ(r.hostTime, 123.5); EXPECT_EQ(r.ep, 3);
    EXPECT_TRUE(r.lastInBatch); EXPECT_EQ(r.data, std::vector<uint8_t>(bytes, bytes + sizeof bytes));
  }));
  EXPECT_EQ(endpoints, 1); EXPECT_EQ(reports, 1);
}

#ifdef __linux__
TEST(RawCapture, QueueOmissionFollowsTheAffectedRecordingAndRecentWindow) {
  TemporaryFile gate, affected, clean, recent;
  std::filesystem::remove(gate.path);
  ASSERT_EQ(mkfifo(gate.path.c_str(), 0600), 0);
  lh::usb::RawCaptureWriter writer;
  writer.SetRecent(1, 2);
  writer.Request(gate.path);   // block the writer until the reader opens
  EXPECT_FALSE(writer.Drain(0.05));
  writer.Request(affected.path);
  const std::vector<uint8_t> payload(65535);
  for (size_t i = 0; i <= writer.kMaxQueued / payload.size(); ++i)
    writer.WriteReport(0, 1, true, payload.data(), payload.size());
  writer.Request("");
  const int reader = open(gate.path.c_str(), O_RDONLY | O_NONBLOCK);
  ASSERT_GE(reader, 0);
  writer.Drain();
  close(reader);
  EXPECT_FALSE(writer.Healthy());
  std::string error;
  std::filesystem::remove(recent.path);
  EXPECT_FALSE(writer.SaveRecent(recent.path, &error));
  EXPECT_FALSE(std::filesystem::exists(recent.path));
  EXPECT_NE(error.find("dropped"), std::string::npos);
  lh::usb::RawCaptureReader saved;
  EXPECT_TRUE(saved.Open(affected.path));
  writer.Request(clean.path);
  for (double t : {1., 2.}) writer.WriteReport(t, 1, true, payload.data(), 1);
  writer.Close();
  EXPECT_TRUE(writer.Healthy());
  EXPECT_TRUE(writer.SaveRecent(recent.path));
}
#endif

TEST(RawCapture, ReportsBufferedWriteFailuresOnClose) {
  if (!std::filesystem::exists("/dev/full")) GTEST_SKIP() << "Linux /dev/full required";
  lh::usb::RawCaptureWriter writer;
  writer.Open("/dev/full");
  writer.Close();
  EXPECT_FALSE(writer.Healthy());
}
// Files from before compression (plain "LHRAW001" + records) still read.
TEST(RawCapture, ReadsUncompressedFiles) {
  TemporaryFile file;
  {
    std::ofstream out(file.path, std::ios::binary);
    out.write("LHRAW001", 8);
    const uint8_t type = 2; const double t = 7.25; const uint16_t ep = 4; const uint8_t last = 0; const uint16_t len = 2;
    const uint8_t data[2] = {9, 8};
    out.write(reinterpret_cast<const char*>(&type), 1); out.write(reinterpret_cast<const char*>(&t), 8);
    out.write(reinterpret_cast<const char*>(&ep), 2); out.write(reinterpret_cast<const char*>(&last), 1);
    out.write(reinterpret_cast<const char*>(&len), 2); out.write(reinterpret_cast<const char*>(data), 2);
  }
  lh::usb::RawCaptureReader reader;
  ASSERT_TRUE(reader.Open(file.path));
  int reports = 0;
  ASSERT_TRUE(reader.ReadAll([](const auto&) {}, [&](const auto& r) { ++reports; EXPECT_EQ(r.hostTime, 7.25); EXPECT_EQ(r.ep, 4); }));
  EXPECT_EQ(reports, 1);
}

// The recent capture: segments of a set length, the oldest dropped, saved as one file that reads like
// a recording made over that time (each endpoint once, every report in order).
TEST(RawCapture, RecentCaptureKeepsTheLastSegmentsAndSavesThemAsOne) {
  TemporaryFile saved;
  lh::usb::RawCaptureWriter writer;
  writer.SetRecent(10, 3);  // 10 s segments, 3 kept
  lh::usb::EndpointInfo a;
  a.ep = 1; a.serial = "LHR-A"; a.configJson = "{}";
  writer.WriteEndpoint(a);
  const uint8_t bytes[] = {1, 2, 3};
  for (int i = 0; i < 60; ++i) {  // 60 s: segments at 0, 10, ... 50; the last three kept
    if (i == 25) {
      lh::usb::EndpointInfo b;
      b.ep = 2; b.serial = "LHR-B"; b.configJson = "{}";
      writer.WriteEndpoint(b);
    }
    writer.WriteReport(100.0 + i, i >= 25 && i % 2 ? 2 : 1, true, bytes, sizeof bytes);
  }
  ASSERT_TRUE(writer.SaveRecent(saved.path));
  writer.WriteReport(160.0, 1, true, bytes, sizeof bytes);  // recording goes on after a save
  lh::usb::RawCaptureReader reader;
  ASSERT_TRUE(reader.Open(saved.path));
  std::vector<std::string> endpoints;
  std::vector<double> times;
  ASSERT_TRUE(reader.ReadAll([&](const auto& e) { endpoints.push_back(e.serial); }, [&](const auto& r) { times.push_back(r.hostTime); }));
  EXPECT_EQ(endpoints, (std::vector<std::string>{"LHR-A", "LHR-B"}));
  ASSERT_EQ(times.size(), 30u);
  for (size_t i = 0; i < times.size(); ++i) EXPECT_EQ(times[i], 130.0 + double(i));
  // A second save: what was saved, and what came after.
  TemporaryFile again;
  ASSERT_TRUE(writer.SaveRecent(again.path));
  lh::usb::RawCaptureReader second;
  ASSERT_TRUE(second.Open(again.path));
  times.clear();
  ASSERT_TRUE(second.ReadAll([](const auto&) {}, [&](const auto& r) { times.push_back(r.hostTime); }));
  ASSERT_FALSE(times.empty());
  EXPECT_EQ(times.back(), 160.0);
  writer.SetRecent(0);
  EXPECT_FALSE(writer.SaveRecent(again.path)) << "turned off: nothing kept";
}

// Saving over and over keeps the last five minutes: a save doesn't use up a place in what's kept.
TEST(RawCapture, RepeatedSavesKeepFiveMinutes) {
  TemporaryFile saved;
  lh::usb::RawCaptureWriter writer;
  writer.SetRecent(60, 6);
  lh::usb::EndpointInfo ep;
  ep.ep = 1;
  writer.WriteEndpoint(ep);
  const uint8_t bytes[] = {1, 2, 3};
  for (int t = 0; t <= 310; ++t) {
    writer.WriteReport(double(t), 1, true, bytes, sizeof bytes);
    if (t >= 290) ASSERT_TRUE(writer.SaveRecent(saved.path));
  }
  lh::usb::RawCaptureReader reader;
  ASSERT_TRUE(reader.Open(saved.path));
  std::vector<double> times;
  ASSERT_TRUE(reader.ReadAll([](const auto&) {}, [&](const auto& r) { times.push_back(r.hostTime); }));
  ASSERT_EQ(times.size(), 311u);
  for (size_t i = 0; i < times.size(); ++i) EXPECT_EQ(times[i], double(i));
}

TEST(RawCapture, RecentRotationToleratesMixedTimestampsAndHandlesClockResets) {
  TemporaryFile saved;
  lh::usb::RawCaptureWriter writer;
  writer.SetRecent(60, 6);
  const uint8_t byte = 1;
  for (int t = 0; t <= 360; ++t) {
    writer.WriteReport(t, 1, false, &byte, 1);
    writer.WriteReport(t - 0.0015, 2, true, &byte, 1);
    if (t >= 290) ASSERT_TRUE(writer.SaveRecent(saved.path));
  }
  auto read = [&] {
    lh::usb::RawCaptureReader reader;
    std::vector<double> times;
    EXPECT_TRUE(reader.Open(saved.path));
    EXPECT_TRUE(reader.ReadAll([](const auto&) {}, [&](const auto& r) { times.push_back(r.hostTime); }));
    return times;
  };
  const auto times = read();
  ASSERT_EQ(times.size(), 602u);
  EXPECT_EQ(times.front(), 60);
  EXPECT_EQ(times.back(), 360 - 0.0015);
  writer.WriteReport(0, 1, true, &byte, 1);
  ASSERT_TRUE(writer.SaveRecent(saved.path));
  const auto reset = read();
  ASSERT_FALSE(reset.empty());
  EXPECT_EQ(reset.front(), 120);
  EXPECT_EQ(reset.back(), 0);
}

// Record session, switched on and off while reports come: each file has what was queued between, and a file that
// can't be opened is said once.
TEST(RawCapture, RequestsKeepTheOrderOfTheReports) {
  TemporaryFile first, second;
  lh::usb::RawCaptureWriter writer;
  lh::usb::EndpointInfo ep;
  ep.ep = 1;
  const uint8_t bytes[] = {1, 2, 3};
  const auto report = [&](double t) { writer.WriteReport(t, 1, true, bytes, sizeof bytes); };
  writer.WriteEndpoint(ep);
  writer.Request(first.path);
  report(1);
  report(2);
  writer.Request(second.path);
  report(3);
  writer.Request("");
  writer.Drain();
  EXPECT_FALSE(writer.IsOpen());
  EXPECT_FALSE(writer.TakeOpenFailure());
  const auto times = [](const std::string& path) {
    std::vector<double> out;
    lh::usb::RawCaptureReader reader;
    EXPECT_TRUE(reader.Open(path));
    int endpoints = 0;
    EXPECT_TRUE(reader.ReadAll([&](const auto& e) { ++endpoints; EXPECT_EQ(e.ep, 1); },
                               [&](const auto& r) { out.push_back(r.hostTime); }));
    EXPECT_EQ(endpoints, 1);
    return out;
  };
  EXPECT_EQ(times(first.path), (std::vector<double>{1, 2}));
  EXPECT_EQ(times(second.path), (std::vector<double>{3}));
  writer.Request(first.path + "/no/such/folder");
  writer.Request("");
  ASSERT_TRUE(writer.Drain(2));
  EXPECT_FALSE(writer.Healthy());
  EXPECT_TRUE(writer.TakeOpenFailure());
  EXPECT_FALSE(writer.TakeOpenFailure());
}
}  // namespace
