// Exercise the real USB writer without starting the transport or opening any devices.
#include "usb_transport.hpp"
#include <gtest/gtest.h>
#include <zlib.h>
#include <atomic>
#include <filesystem>
#include <future>
#include <unistd.h>

namespace {
enum Fault { None, HoldClose, FailClose, Copy, Init, Finish };
std::atomic<Fault> fault;
std::atomic<bool> closingOrStopped;

void NotifyCloseOrStop() {
  closingOrStopped = true;
  closingOrStopped.notify_one();
}

extern "C" int __real_gzclose(gzFile);
extern "C" int __wrap_gzclose(gzFile f) {
  NotifyCloseOrStop();
  fault.wait(HoldClose);
  const int result = __real_gzclose(f);
  return fault == FailClose ? Z_ERRNO : result;
}
extern "C" int __real_deflateCopy(z_streamp, z_streamp);
extern "C" int __wrap_deflateCopy(z_streamp dst, z_streamp src) {
  return fault == Copy ? Z_MEM_ERROR : __real_deflateCopy(dst, src);
}
extern "C" int __real_deflateInit2_(z_streamp, int, int, int, int, int, const char*, int);
extern "C" int __wrap_deflateInit2_(z_streamp z, int l, int m, int w, int b, int s, const char* v, int n) {
  return fault == Init ? Z_MEM_ERROR : __real_deflateInit2_(z, l, m, w, b, s, v, n);
}
extern "C" int __real_deflate(z_streamp, int);
extern "C" int __wrap_deflate(z_streamp z, int flush) {
  return fault == Finish && flush == Z_FINISH ? Z_STREAM_ERROR : __real_deflate(z, flush);
}

class CaptureFailure : public testing::Test {
 protected:
  const std::string path = (std::filesystem::temp_directory_path() /
                            ("capture-" + std::to_string(getpid()) + ".lhraw")).string();
  void TearDown() override {
    fault = None;
    std::filesystem::remove(path);
  }
};

TEST_F(CaptureFailure, WaitsForCloseAndReportsItsResult) {
  lh::usb::UsbTransport transport(nullptr);
  auto record = [&] {
    transport.SetCapture(path);
    transport.SetCapture("");
    const bool ok = transport.FinishCapture();
    NotifyCloseOrStop();  // A failed open never reaches gzclose.
    return ok;
  };
  closingOrStopped = false;
  fault = HoldClose;
  auto stopped = std::async(std::launch::async, record);
  closingOrStopped.wait(false);
  EXPECT_FALSE(transport.FinishCapture(0));
  // Hold past the old ten-second default. Only the explicit wait above may time out.
  EXPECT_EQ(stopped.wait_for(std::chrono::milliseconds(10500)), std::future_status::timeout);
  fault = None;
  fault.notify_one();
  ASSERT_TRUE(stopped.get()) << "failed to record " << path;
  fault = FailClose;
  EXPECT_FALSE(record());
  fault = None;
  EXPECT_TRUE(record());
}

TEST_F(CaptureFailure, RetrySnapshotAndExpireMissingMinutes) {
  lh::usb::RawCaptureWriter writer;
  writer.SetRecent(60, 2);
  auto report = [&](double time) {
    const uint8_t byte = 1;
    writer.WriteReport(time, 1, true, &byte, 1);
    writer.Drain();
  };
  auto check = [&](double first, double last) {
    ASSERT_TRUE(writer.SaveRecent(path));
    lh::usb::RawCaptureReader reader;
    ASSERT_TRUE(reader.Open(path));
    std::vector<double> times;
    ASSERT_TRUE(reader.ReadAll([](const auto&) {}, [&](const auto& r) { times.push_back(r.hostTime); }));
    EXPECT_EQ(times, (std::vector<double>{first, last}));
  };
  report(1);
  report(61);
  for (auto failure : {Copy, Finish}) {
    fault = failure;
    EXPECT_FALSE(writer.SaveRecent(path));
    EXPECT_FALSE(std::filesystem::exists(path));
  }
  fault = None;
  check(1, 61);
  fault = Init;
  report(121);
  fault = None;
  report(181);
  EXPECT_FALSE(writer.SaveRecent(path));
  report(241);
  check(181, 241);
  fault = Finish;
  report(301);
  fault = None;
  EXPECT_FALSE(writer.SaveRecent(path));
  report(361);
  check(301, 361);
}
}  // namespace
