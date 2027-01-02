// Activate synchronously, before the driver can start its pose thread.
#include <openvr_driver.h>
#include <libudev.h>
#include <cstdlib>

namespace {
using namespace vr;
struct Headset : ITrackedDeviceServerDriver {
  EVRInitError Activate(uint32_t) override { return VRInitError_None; }
  void Deactivate() override {}
  void EnterStandby() override {}
  void* GetComponent(const char*) override { return nullptr; }
  void DebugRequest(const char*, char*, uint32_t) override {}
  DriverPose_t GetPose() override { return {}; }
} headset;

struct Display : IServerTrackedDeviceProvider {
  EVRInitError Init(IVRDriverContext* context) override {
    // Exercise the display's import hooks again after reload. Never scan for devices.
    auto* udev = udev_new();
    auto* empty = udev_enumerate_new(udev);
    udev_list_entry* entry;
    int entries = 0;
    udev_list_entry_foreach(entry, udev_enumerate_get_list_entry(empty)) ++entries;
    udev_enumerate_unref(empty);
    udev_unref(udev);
    if (entries) return VRInitError_Driver_Failed;

    auto* host = static_cast<IVRServerDriverHost*>(context->GetGenericInterface(IVRServerDriverHost_Version, nullptr));
    VREvent_t event{};
    if (host->PollNextEvent(&event, sizeof event)) {
      auto* log = static_cast<IVRDriverLog*>(context->GetGenericInterface(IVRDriverLog_Version, nullptr));
      log->Log("stale display event");
    }
    // A device previously identified as an HMD must no longer be exempt from filtering.
    const auto cls = std::getenv("LH_REPLAY") ? TrackedDeviceClass_GenericTracker : TrackedDeviceClass_HMD;
    host->TrackedDeviceAdded("early", cls, &headset);
    // An object id owned by tracking in a prior session must reach the new host.
    DriverPose_t pose{};
    pose.willDriftInYaw = true;
    host->TrackedDevicePoseUpdated(0, pose, sizeof pose);
    return VRInitError_None;
  }
  void Cleanup() override {}
  const char* const* GetInterfaceVersions() override { return k_InterfaceVersions; }
  void RunFrame() override {}
  bool ShouldBlockStandbyMode() override { return false; }
  void EnterStandby() override {}
  void LeaveStandby() override {}
} display;
}  // namespace

extern "C" void* HmdDriverFactory(const char*, int*) { return &display; }
