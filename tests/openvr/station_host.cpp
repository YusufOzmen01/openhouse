// Exercise the same provider twice without USB devices or a shared room.
#include "../../apps/lhsession/headless_host.hpp"
#include "lh/session.hpp"
#include "transport/usb/hid_list.hpp"
#include <cerrno>

extern "C" void* HmdDriverFactory(const char*, int*);
// Keep the shutdown notification from inheriting the telemetry listener.
extern "C" int __wrap_system(const char*) { return 0; }
extern "C" int __wrap_shm_open(const char*, int, mode_t) {
  errno = EACCES;
  return -1;
}

namespace lh::usb {
std::vector<HidEntry> ListHid(uint16_t) { return {}; }
}

namespace lh {
const char* ToString(DeviceRole) { return "?"; }

class StationSession final : public Session {
  bool Start(std::string*) override { return true; }
  void Stop() override {}
  bool Running() const override { return true; }
  bool Finished() const override { return false; }
  double HostNow() const override {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }
  std::vector<KnownBase> KnownRoomBases() const override {
    if (std::getenv("LH_REPLAY")) return {};
    return {{"LHB-1234ABCD", true, "Test"}};
  }
  SessionSnapshot Snapshot() const override { return {}; }
  std::vector<DeviceUpdate> Updates() const override { return {}; }
  std::vector<SessionEvent> PollEvents() override { return {}; }
  void SetDeviceEnabled(const std::string&, bool) override {}
  void SetDeviceImuDisabled(const std::string&, bool) override {}
  void SetOutputTuning(double, double, bool) override {}
  void SetMixedLight(const MixedLightOptions&) override {}
  std::vector<Receiver> Receivers() const override { return {}; }
  bool SetReceiverName(const std::string&, const std::string&) override { return false; }
  bool SetPairing(const std::string&, double) override { return false; }
  bool HasBluetoothRadio() const override { return false; }
  bool SetBluetoothRadio(bool) override { return false; }
  std::optional<bool> BluetoothRadioOn() override { return {}; }
  bool SetCapture(const std::string&) override { return false; }
  bool Haptic(const std::string&, double, double, double) override { return false; }
  bool PowerOff(const std::string&) override { return false; }
  void ResetRoom() override {}
  uint64_t RoomResets() const override { return 0; }
  bool SaveRoom(std::string*) override { return false; }
};
std::unique_ptr<Session> Session::Create(const SessionOptions&) { return std::make_unique<StationSession>(); }
}  // namespace lh

int main() {
  Host host;
  int error = 0;
  auto* provider = static_cast<IServerTrackedDeviceProvider*>(HmdDriverFactory(IServerTrackedDeviceProvider_Version, &error));
  for (bool replay : {false, true}) {
    if (replay) setenv("LH_REPLAY", "synthetic", 1);
    if (provider->Init(&host) != VRInitError_None) return 1;
    puts("ready");
    fflush(stdout);
    const int ack = getchar();
    provider->Cleanup();
    if (ack != '\n') return 1;
  }
}
