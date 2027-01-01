// The real driver with one tracker, a late replay headset and no USB or shared room.
#include "runtime/driver_session.hpp"
#include "transport/usb/hid_list.hpp"
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sys/stat.h>

namespace lh::usb {
std::vector<HidEntry> ListHid(uint16_t) { return {}; }
}

extern "C" int __wrap_shm_open(const char*, int, mode_t) {
  errno = EACCES;
  return -1;
}

namespace lh::runtime {
namespace {
class CaptureSession final : public DriverSession {
  static constexpr auto kTracker = "LHR-002169E6";
  mutable int snapshots_ = 0;
  bool hold_ = true;
  bool headReported_ = false;

 public:
  bool Start(std::string*) override { return true; }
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
    if (!replay || ++snapshots_ >= 2) {
      auto& hmd = s.devices.emplace_back().info;
      hmd.serial = replay ? "late" : "early";
      hmd.role = DeviceRole::Hmd;
      hmd.connected = hmd.enabled = true;
    }
    return s;
  }
  bool SetCapture(const std::string& path) override {
    if (const auto starts = std::getenv("LH_TEST_STARTS"); starts && !path.empty()) std::ofstream(starts, std::ios::app) << path << '\n';
    return true;
  }
  std::vector<SessionEvent> PollEvents() override { return {}; }
  void SetDeviceEnabled(const std::string&, bool) override {}
  void SetDeviceImuDisabled(const std::string&, bool) override {}
  void SetDeviceHoldCovered(const std::string&, bool value) override { hold_ = value; }
  void SetOutputTuning(double, double, bool) override {}
  void SetMixedLight(const MixedLightOptions&) override {}
  std::vector<Receiver> Receivers() const override {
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
