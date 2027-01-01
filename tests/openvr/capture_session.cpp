// The real driver command and report paths, without USB devices.
#include "runtime/driver_session.hpp"
#include "transport/usb/raw_capture.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <string_view>
#include <zlib.h>

extern "C" gzFile __real_gzopen(const char*, const char*);
extern "C" gzFile __wrap_gzopen(const char* path, const char* mode) {
  if (const auto marker = std::getenv("LH_TEST_SIDECAR"); marker && std::string_view(path).ends_with(".driver.jsonl.part.gz")) {
    std::string action;
    std::ifstream(marker) >> action;
    if (action == "fail") return nullptr;
  }
  return __real_gzopen(path, mode);
}

namespace lh::runtime {
namespace {
class CaptureSession final : public DriverSession {
  static constexpr auto kTracker = "LHR-002169E6";
  usb::RawCaptureWriter writer_;
  int stopped_ = 0;

 public:
  bool Start(std::string*) override {
    writer_.SetRecent();
    return true;
  }
  void Stop() override {}
  bool Running() const override { return true; }
  bool Finished() const override { return false; }
  double HostNow() const override {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }
  std::vector<DeviceUpdate> Updates() const override {
    DeviceUpdate tracker;
    tracker.serial = kTracker;
    tracker.connected = tracker.enabled = true;
    tracker.pose.hostTime = HostNow();
    tracker.pose.valid = true;
    tracker.pose.state = TrackingState::Tracking;
    tracker.pose.result = TrackingResult::RunningOk;
    return {tracker};
  }
  SessionSnapshot Snapshot() const override {
    SessionSnapshot s;
    s.hostTime = HostNow();
    auto& tracker = s.devices.emplace_back().info;
    tracker.serial = kTracker;
    tracker.connected = tracker.enabled = true;
    return s;
  }
  bool SaveRecentCapture(const std::string& path, std::string* error) override {
    return writer_.SaveRecent(path, error);
  }
  bool SetCapture(const std::string& path) override {
    writer_.Request(path);
    if (!path.empty()) {
      const uint8_t sample[] = {1, 2, 3};
      writer_.WriteReport(1, 0, true, sample, sizeof sample);
    }
    return true;
  }
  // Simulate a failed completion even though a readable file exists.
  bool FinishRecording() override { return writer_.Drain() && writer_.Healthy() && ++stopped_ != 1; }
  std::vector<SessionEvent> PollEvents() override { return {}; }
  void SetDeviceEnabled(const std::string&, bool) override {}
  void SetDeviceImuDisabled(const std::string&, bool) override {}
  void SetDeviceHoldCovered(const std::string&, bool) override {}
  void SetOutputTuning(double, double, bool) override {}
  void SetMixedLight(const MixedLightOptions&) override {}
  std::vector<Receiver> Receivers() const override { return {}; }
  bool SetReceiverName(const std::string&, const std::string&) override { return false; }
  bool SetPairing(const std::string&, double) override { return false; }
  bool HasBluetoothRadio() const override { return false; }
  bool SetBluetoothRadio(bool) override { return false; }
  std::optional<bool> BluetoothRadioOn() override { return {}; }
  bool Haptic(const std::string&, double, double, double) override { return false; }
  bool PowerOff(const std::string&) override { return false; }
  void ResetRoom() override {}
  uint64_t RoomResets() const override { return 0; }
  bool SaveRoom(std::string*) override { return false; }
};
}  // namespace

std::unique_ptr<DriverSession> DriverSession::Create(const SessionOptions&, SettingsReader) { return std::make_unique<CaptureSession>(); }
}  // namespace lh::runtime
