// The real driver command and report paths, without USB devices.
#include "runtime/driver_session.hpp"
#include "transport/usb/hid_list.hpp"
#include "transport/usb/raw_capture.hpp"
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sys/stat.h>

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

namespace lh::usb {
std::vector<HidEntry> ListHid(uint16_t) { return {}; }
}

extern "C" int __wrap_shm_open(const char*, int, mode_t) {
  errno = EACCES;
  return -1;
}

// Both startup recordings must select their names in the same second.
extern "C" time_t __real_time(time_t*);
extern "C" time_t __wrap_time(time_t* result) {
  if (!std::getenv("LH_TEST_STARTS")) return __real_time(result);
  constexpr time_t fixed = 1798804800;
  if (result) *result = fixed;
  return fixed;
}

namespace lh::runtime {
namespace {
class CaptureSession final : public DriverSession {
  static constexpr auto kTracker = "LHR-002169E6";
  usb::RawCaptureWriter writer_;
  static inline int sessions_ = 0;
  const int session_ = ++sessions_;
  mutable int snapshots_ = 0;
  int stopped_ = 0;
  bool hold_ = true;
  bool headReported_ = false;

 public:
  bool Start(std::string*) override {
    writer_.SetRecent();
    return true;
  }
  void Stop() override {}
  bool Running() const override { return true; }
  bool Finished() const override { return false; }
  void SetHostHead(const std::optional<Pose>& head) override {
    if (head && !headReported_ && std::getenv("LH_TEST_STARTS")) {
      std::ofstream(std::string(std::getenv("LH_TEST_STARTS")) + ".heads", std::ios::app) << head->position[0] << '\n';
      headReported_ = true;
    }
  }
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
    tracker.holdCovered = hold_;
    const bool replay = std::getenv("LH_REPLAY");
    if (std::getenv("LH_TEST_STARTS") && (!replay || ++snapshots_ >= 2)) {
      auto& hmd = s.devices.emplace_back().info;
      hmd.serial = replay ? "late" : "early";
      hmd.role = DeviceRole::Hmd;
      hmd.connected = hmd.enabled = true;
    }
    return s;
  }
  bool SaveRecentCapture(const std::string& path, std::string* error) override {
    return writer_.SaveRecent(path, error);
  }
  std::vector<DoormanRepeaterStatus> DoormanDongles() const override {
    if (!std::getenv("LH_TEST_STARTS") || session_ > 2) return {};
    DoormanRepeaterStatus d;
    d.serial = "OHDG-0000000" + std::to_string(session_);
    d.usbMode = 2;
    return {d};
  }
  bool SetCapture(const std::string& path) override {
    if (const auto starts = std::getenv("LH_TEST_STARTS"); starts && !path.empty()) std::ofstream(starts, std::ios::app) << path << '\n';
    writer_.Request(path);
    if (!path.empty()) {
      const uint8_t sample[] = {1, 2, 3};
      writer_.WriteReport(1, 0, true, sample, sizeof sample);
    }
    return true;
  }
  // Simulate a failed completion even though a readable file exists.
  bool FinishRecording() override { return writer_.Drain() && writer_.Healthy() && (!std::getenv("LH_TEST_RECORDING_GATE") || ++stopped_ != 1); }
  std::vector<SessionEvent> PollEvents() override { return {}; }
  void SetDeviceEnabled(const std::string&, bool) override {}
  void SetDeviceImuDisabled(const std::string&, bool) override {}
  void SetDeviceHoldCovered(const std::string&, bool value) override { hold_ = value; }
  void SetOutputTuning(double, double, bool) override {}
  void SetMixedLight(const MixedLightOptions&) override {}
  std::vector<Receiver> Receivers() const override {
    if (!std::getenv("LH_TEST_STARTS")) return {};
    Receiver r;
    r.serial = "receiver";
    return {r};
  }
  bool SetReceiverName(const std::string&, const std::string&) override { return false; }
  bool SetPairing(const std::string&, double) override { return true; }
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
