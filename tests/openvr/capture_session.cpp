// The real driver command and report paths, with one tracker and no USB session.
#include "runtime/driver_session.hpp"
#include "transport/usb/hid_list.hpp"
#include "transport/usb/raw_capture.hpp"
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sys/stat.h>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <zlib.h>

namespace lh::usb {
std::vector<HidEntry> ListHid(uint16_t) { return {}; }
}

extern "C" int __wrap_shm_open(const char*, int, mode_t) {
  errno = EACCES;
  return -1;
}

// Hold the real writer in the sidecar open while poses and the stop command arrive.
extern "C" gzFile __real_gzopen(const char*, const char*);
extern "C" gzFile __wrap_gzopen(const char* path, const char* mode) {
  if (const auto marker = std::getenv("LH_TEST_SIDECAR"); marker && std::string_view(path).ends_with(".driver.jsonl.part.gz")) {
    std::string action;
    std::ifstream(marker) >> action;
    if (action == "fail") return nullptr;
    if (action == "delay") {
      std::ofstream(marker) << "opening";
      for (int i = 0; i < 500 && std::ifstream(marker); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }
  return __real_gzopen(path, mode);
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
  void Sample(const std::string& text) {
    writer_.WriteReport(1, 0, true, reinterpret_cast<const uint8_t*>(text.data()), text.size());
  }
  int stopped_ = 0;
  static inline int sessions_ = 0;
  const int session_ = ++sessions_;
  bool headReported_ = false;
  mutable int snapshots_ = 0;
  bool enabled_ = true, imuDisabled_ = false, hold_ = true;

 public:
  bool Start(std::string*) override {
    writer_.SetRecent();
    writer_.WriteEndpoint({});
    Sample("recent recording");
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
    tracker.connected = true;
    tracker.enabled = enabled_;
    tracker.pose.hostTime = HostNow();
    tracker.pose.valid = true;
    tracker.pose.state = TrackingState::Tracking;
    tracker.pose.result = TrackingResult::RunningOk;
    tracker.pose.worldFromImu.position = tracker.pose.worldFromHead.position = {0, 1, 0};
    return {tracker};
  }
  SessionSnapshot Snapshot() const override {
    SessionSnapshot s;
    s.hostTime = HostNow();
    auto& tracker = s.devices.emplace_back().info;
    tracker.serial = kTracker;
    tracker.connected = true;
    tracker.enabled = enabled_;
    tracker.imuDisabled = imuDisabled_;
    tracker.holdCovered = hold_;
    const bool replay = std::getenv("LH_REPLAY");
    if (std::getenv("LH_TEST_STARTS") && (!replay || ++snapshots_ >= 2)) {
      auto& hmd = s.devices.emplace_back().info;
      hmd.serial = replay ? "late" : "early";
      hmd.role = DeviceRole::Hmd;
      hmd.connected = hmd.enabled = true;
    }
    if (std::getenv("LH_TEST_REUSE")) {
      s.roomId = "reuse";
      auto& base = s.bases.emplace_back();
      base.serial = "LHB-00000001";
      base.known = base.origin = true;
      if (++snapshots_ >= 3) {
        auto& hmd = s.devices.emplace_back().info;
        hmd.serial = "late";
        hmd.role = DeviceRole::Hmd;
        hmd.connected = true;
      }
    }
    return s;
  }
  bool SetCapture(const std::string& path) override {
    if (const auto starts = std::getenv("LH_TEST_STARTS"); starts && !path.empty()) std::ofstream(starts, std::ios::app) << path << '\n';
    const auto fail = std::getenv("LH_TEST_FAIL_CAPTURE");
    writer_.Request(!path.empty() && fail && std::ifstream(fail) ? path + "/missing" : path);
    if (!path.empty()) Sample(std::getenv("LH_TEST_RECORDING_GATE") ? "\1\2\3" : "stopped recording");
    return true;
  }
  Preferences DevicePreferences(const std::string&) const override { return {imuDisabled_, hold_}; }
  bool FinishRecording() override { return writer_.Drain() && writer_.Healthy() && (!std::getenv("LH_TEST_RECORDING_GATE") || ++stopped_ != 1); }
  bool SaveRecentCapture(const std::string& path, std::string*) override {
    if (const char* fail = std::getenv("LH_TEST_FAIL_CAPTURE"); fail && std::ifstream(fail)) throw std::runtime_error("capture failed");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));  // overlap a second command
    return writer_.SaveRecent(path);
  }

  std::vector<SessionEvent> PollEvents() override { return {}; }
  void SetDeviceEnabled(const std::string&, bool value) override { enabled_ = value; }
  void SetDeviceImuDisabled(const std::string&, bool value) override { imuDisabled_ = value; }
  void SetDeviceHoldCovered(const std::string&, bool value) override { hold_ = value; }
  void SetOutputTuning(double, double, bool) override {}
  void SetMixedLight(const MixedLightOptions&) override {}
  std::vector<DoormanRepeaterStatus> DoormanDongles() const override {
    DoormanRepeaterStatus d;
    if (std::getenv("LH_TEST_HELPERS")) d.serial = "OHDG-TEST";
    else if (std::getenv("LH_TEST_STARTS") && session_ <= 2) d.serial = "OHDG-0000000" + std::to_string(session_);
    else return {};
    d.usbMode = 2;
    return {d};
  }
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
