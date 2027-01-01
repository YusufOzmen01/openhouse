// The real driver command and report paths, without USB devices.
#include "runtime/driver_session.hpp"
#include "transport/usb/raw_capture.hpp"

#include <chrono>

namespace lh::runtime {
namespace {
class CaptureSession final : public DriverSession {
  usb::RawCaptureWriter writer_;
  int stopped_ = 0;

 public:
  bool Start(std::string*) override { return true; }
  void Stop() override {}
  bool Running() const override { return true; }
  bool Finished() const override { return false; }
  double HostNow() const override {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }
  std::vector<DeviceUpdate> Updates() const override { return {}; }
  SessionSnapshot Snapshot() const override { return {}; }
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
