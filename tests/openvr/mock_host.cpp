// Headless OpenVR host for the drop-in driver, modelled on Monado's steamvr_lh:
// dlopen + HmdDriverFactory, Activate() called from inside TrackedDeviceAdded(),
// devices only accepted during a discovery window, properties/inputs recorded.
// Runs the driver on a replayed capture (LH_REPLAY) and checks what a host sees.
#include "../../apps/lhsession/headless_host.hpp"

#include <fstream>
#include <filesystem>

#ifdef __linux__
#include "fake_mailbox.hpp"
#include <cerrno>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

// Hold individual filesystem calls until the test has seen the driver keep publishing poses.
static void HoldStorage(char operation) {
  if (const auto gate = std::getenv("LH_TEST_RECORDING_GATE")) {
    const int fd = std::atoi(gate);
    if (send(fd, &operation, 1, MSG_NOSIGNAL) == 1) recv(fd, &operation, 1, 0);
  }
}

extern "C" int stat(const char* path, struct stat* result) noexcept {
  if (const auto marker = std::getenv("LH_TEST_DELAY_STORAGE"); marker &&
      std::strstr(path, "/recordings/recording-") && unlink(marker) == 0) {
    if (std::getenv("LH_TEST_RECORDING_GATE")) HoldStorage('p');
    else usleep(600000);
  }
  return reinterpret_cast<decltype(&stat)>(dlsym(RTLD_NEXT, "stat"))(path, result);
}

extern "C" ssize_t write(int fd, const void* data, size_t size) {
  if (fd > 2 && std::string_view(static_cast<const char*>(data), size).find("hold-log-") != std::string_view::npos)
    HoldStorage('l');
  return reinterpret_cast<decltype(&write)>(dlsym(RTLD_NEXT, "write"))(fd, data, size);
}

// Keep a detached waiter visible across Cleanup even when the helper exits immediately.
static std::atomic<pid_t> reaped{0};
extern "C" pid_t waitpid(pid_t pid, int* status, int options) {
  int unused;
  if (!status) status = &unused;
  const auto child = reinterpret_cast<decltype(&waitpid)>(dlsym(RTLD_NEXT, "waitpid"))(pid, status, options);
  if (child > 0 && WIFSIGNALED(*status) && std::getenv("LH_TEST_STARTS")) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    reaped = child;
  }
  return child;
}

// Count only starts on the thread calling Init, independent of work in the new threads.
static thread_local int starts, failAt;
extern "C" int pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*run)(void*), void* arg) noexcept {
  if (++starts == failAt) return EAGAIN;
  if (const char* path = std::getenv("LH_TEST_FAIL_THREAD"); path && unlink(path) == 0) return EAGAIN;
  return reinterpret_cast<decltype(&pthread_create)>(dlsym(RTLD_NEXT, "pthread_create"))(thread, attr, run, arg);
}
#endif

namespace {

class TrackerSettings : public Settings {
 public:
  void GetString(const char* section, const char* key, char* value, uint32_t n, EVRSettingsError* error) override {
    const char* file = std::getenv("LH_TEST_STEAM_ROLE");
    std::string role;
    if (file && !std::strcmp(section, k_pch_Trackers_Section) && !std::strcmp(key, "/devices/htc/vive_trackerLHR-8B8377F2") &&
        std::getline(std::ifstream(file), role)) {
      if (n) std::snprintf(value, n, "%s", role.c_str());
      if (error) *error = VRSettingsError_None;
      return;
    }
    Settings::GetString(section, key, value, n, error);
  }
};

class MockHost : public Host {
 public:
  std::atomic<int> lateHeadsets{0};
  std::atomic<double> firstTranslation{-1};
  void Log(const char* text) override {
    if (std::strstr(text, "a head-mounted display is attached")) ++lateHeadsets;
    Host::Log(text);
  }
  void TrackedDevicePoseUpdated(uint32_t which, const DriverPose_t& pose, uint32_t size) override {
    Host::TrackedDevicePoseUpdated(which, pose, size);
    if (pose.poseIsValid && firstTranslation == -1) {
      std::lock_guard lock(g.mutex);
      if (which < g.devices.size() && g.devices[which].cls == TrackedDeviceClass_GenericTracker)
        firstTranslation = pose.vecWorldFromDriverTranslation[0];
    }
  }

  void* GetGenericInterface(const char* version, EVRInitError* error) override {
    auto* result = Host::GetGenericInterface(version, error);
    return result == &g_settings ? &settings_ : result;
  }
 private:
  TrackerSettings settings_;
};

int failures = 0;
#define CHECK(cond, ...)                                       \
  do {                                                         \
    if (!(cond)) {                                             \
      ++failures;                                              \
      std::printf("FAIL %s: ", #cond);                         \
      std::printf(__VA_ARGS__);                                \
      std::printf("\n");                                       \
    }                                                          \
  } while (0)

#ifdef __linux__
void CheckWorkersStopped() {
  // Linux can briefly list a joined thread while it finishes exiting.
  const auto workers = [] { return ++std::filesystem::directory_iterator("/proc/self/task") != std::filesystem::directory_iterator{}; };
  for (int i = 0; i < 100 && workers(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK(!workers(), "driver left worker threads behind");
}

struct StartupHost : Host {
  FakeMailbox mailbox;
  std::atomic<int> inputs{0}, displayPoses{0}, attached{0}, staleEvents{0};
  Host publicInput;
  bool fallback = false;

  void* GetGenericInterface(const char* version, EVRInitError* error) override {
    if (!std::strcmp(version, lh::openvr::kMailboxVersion)) {
      if (error) *error = VRInitError_None;
      return &mailbox;
    }
    // Count calls only on the preferred interface, or on _004 if _005 is absent.
    if (!fallback && !std::strcmp(version, IVRDriverInput_Version)) return publicInput.GetGenericInterface(version, error);
    if (fallback && !std::strcmp(version, "IVRDriverInput_005")) {
      if (error) *error = VRInitError_Init_InterfaceNotFound;
      return nullptr;
    }
    return Host::GetGenericInterface(version, error);
  }
  EVRInputError CreateBooleanComponent(PropertyContainerHandle_t c, const char* n, VRInputComponentHandle_t* h) override {
    ++inputs;
    return Host::CreateBooleanComponent(c, n, h);
  }
  void TrackedDevicePoseUpdated(uint32_t id, const DriverPose_t& pose, uint32_t size) override {
    if (pose.willDriftInYaw) ++displayPoses;
    Host::TrackedDevicePoseUpdated(id, pose, size);
  }
  void Log(const char* text) override {
    if (std::strstr(text, "head-mounted display early: pose from our tracking")) ++attached;
    if (std::strstr(text, "stale display event")) ++staleEvents;
    Host::Log(text);
  }
};

// startup.py waits for real telemetry replies before letting the host clean up.
void Record() {
  std::puts("record");
  std::fflush(stdout);
  CHECK(std::getchar() == '\n', "record command");
}
#endif

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s driver_lighthouse.so capture.lhraw [seconds]\n", argv[0]);
    return 2;
  }
  const bool live = std::string(argv[2]) == "live";
  if (!live && !std::filesystem::exists(argv[2])) {
    std::printf("SKIP: capture %s not found\n", argv[2]);
    return 0;
  }
  if (!live) {
#ifdef _WIN32
    _putenv_s("LH_REPLAY", argv[2]);
#else
    setenv("LH_REPLAY", argv[2], 1);
#endif
  }
  // Keep the driver's room map, host frame and SteamVR files out of the real config
  // directory: a test run wrote its rooms into the user's hostframe.json.
  const auto scratch = std::filesystem::temp_directory_path() / ("lh_mock_host_" + std::to_string(
#ifdef _WIN32
      _getpid()
#else
      getpid()
#endif
      ));
  std::filesystem::create_directories(scratch);
  const auto setDefault = [](const char* name, const std::string& value) {
    if (std::getenv(name)) return;
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
  };
  setDefault("LH_ROOM_MAP", (scratch / "roommap.json").string());
  setDefault("LH_REFERENCE_DB", (scratch / "lighthousedb.json").string());
  const double seconds = argc > 3 ? std::atof(argv[3]) : 12;
  using Factory = void* (*)(const char*, int*);
#ifdef _WIN32
  HMODULE lib = LoadLibraryW(std::filesystem::path(argv[1]).c_str());
  if (!lib) { std::printf("FAIL LoadLibrary: %lu\n", GetLastError()); return 1; }
  auto factory = reinterpret_cast<Factory>(GetProcAddress(lib, "HmdDriverFactory"));
#else
  void* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!lib) { std::printf("FAIL dlopen: %s\n", dlerror()); return 1; }
  auto factory = reinterpret_cast<Factory>(dlsym(lib, "HmdDriverFactory"));
#endif
  if (!factory) { std::printf("FAIL: no HmdDriverFactory\n"); return 1; }
  int err = 0;
  auto* provider = static_cast<IServerTrackedDeviceProvider*>(factory(IServerTrackedDeviceProvider_Version, &err));
  if (!provider) { std::printf("FAIL: factory returned null (%d)\n", err); return 1; }
  MockHost host;
  g.initTime = std::chrono::steady_clock::now();
#ifdef __linux__
  if (argc > 4 && std::string(argv[4]) == "--startup") {
    const auto value = std::getenv("LH_TELEMETRY_PORT");
    const int port = value ? std::atoi(value) : 0;
    if (port <= 0 || port > 65535) { std::printf("FAIL: supply LH_TELEMETRY_PORT\n"); return 1; }
    const auto listening = [port] {
      sockaddr_in addr{};
      addr.sin_family = AF_INET;
      addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      addr.sin_port = htons(port);
      const int fd = socket(AF_INET, SOCK_STREAM, 0);
      const bool connected = connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
      close(fd);
      return connected;
    };
    const auto stopped = [&] {
      CHECK(!listening(), "telemetry listener still open");
      CheckWorkersStopped();
      g.devices.clear();
      g.components.clear();
    };
    const bool fixture = std::getenv("LH_TEST_STARTS");
    const auto cleanup = [&] {
      provider->Cleanup();
      if (fixture) {
        pid_t helper = 0;
        std::ifstream(std::string(std::getenv("LH_TEST_STARTS")) + ".pid") >> helper;
        CHECK(helper > 0 && reaped.exchange(0) == helper, "headpose wait must finish before Cleanup returns");
      }
    };
    StartupHost first, second, failed, retry;
    starts = 0;
    CHECK(provider->Init(&first) == VRInitError_None && listening(), "baseline Init");
    const int last = starts;
    if (fixture) {
      first.mailbox.inbox.emplace_back(R"({"type":"start_pairing","serial":"receiver","returnAddress":"old","sendStatusUpdates":true})");
      provider->RunFrame();
      CHECK(first.mailbox.sent.size() == 1 && first.mailbox.sent.front().at("isPairing") == true, "start pairing");
      Record();
    }
    cleanup();
    ITrackedDeviceServerDriver* oldHeadset = nullptr;
    for (const auto& device : g.devices)
      if (device.cls == TrackedDeviceClass_HMD) oldHeadset = device.driver;
    stopped();
    const int initialInputs = first.inputs;
    if (fixture) {
      CHECK(initialInputs > 0 && first.attached == 1 && first.displayPoses == 1, "first host activated tracker and headset");
      second.fallback = true;
      CHECK(provider->Init(&second) == VRInitError_None && listening(), "new live context");
      second.mailbox.inbox.emplace_back(R"({"type":"discover_dongles","returnAddress":"new"})");
      second.mailbox.inbox.emplace_back(R"({"type":"stop_pairing","serial":"receiver"})");
      provider->RunFrame();
      CHECK(second.mailbox.sent.size() == 1 && second.mailbox.sent.front().at("isPairing") == false, "fresh pairing state");
      Record();
      cleanup();
      stopped();
      CHECK(first.inputs == initialInputs && second.inputs == initialInputs, "tracker inputs on new host");
      CHECK(second.displayPoses == 1 && !second.staleEvents, "fresh display events and pose ownership");
      CHECK(oldHeadset && !oldHeadset->GetPose().deviceIsConnected, "old proxy closed but still callable");
    }
    failAt = starts + last;
    const auto result = provider->Init(&failed);
    CHECK(result == VRInitError_Init_HmdNotFound && starts == failAt, "last thread start should fail Init");
    if (result == VRInitError_None) provider->Cleanup();
    stopped();  // no Cleanup after failure
    if (fixture) {
      CHECK(failed.displayPoses == 1 && !failed.staleEvents, "synchronous headset before rollback");
      unsetenv("LH_STOCK_HMD");
      setenv("LH_REPLAY", "synthetic", 1);
    }
    CHECK(provider->Init(&retry) == VRInitError_None && listening(), "retry on the same port");
    if (fixture) {
      for (int i = 0; i < 200 && !retry.displayPoses; ++i) {
        provider->RunFrame();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }
    cleanup();
    CHECK(dlclose(lib) == 0, "unload");
    if (fixture) {
      for (const auto& device : g.devices) CHECK(device.serial != "early", "previous headset still allowed");
      CHECK(retry.inputs == initialInputs && !failed.inputs, "tracker inputs on retry");
      CHECK(retry.displayPoses == 1 && !retry.staleEvents, "late headset loaded without old events");
      CHECK(!retry.attached, "activation left over from failed Init");
      CHECK(!failed.mailbox.reads && !retry.mailbox.reads, "replay polled a mailbox");
    }
    stopped();
    return failures ? 1 : 0;
  }
#endif
  if (provider->Init(&host) != VRInitError_None) { std::printf("FAIL: Init\n"); return 1; }
  // Discovery window like Monado's LH_DISCOVER_WAIT_MS (real time, replay runs in real time).
  const auto start = std::chrono::steady_clock::now();
  auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
  std::ofstream poseCounts;
  if (const auto path = std::getenv("LH_TEST_POSE_COUNTS")) poseCounts.open(path);
  double nextCount = 0;
  const bool reuse = argc > 4 && std::string(argv[4]) == "--reuse";
  bool restarted = false, standbyTested = false;
  while (seconds == 0 || elapsed() < seconds) {
#ifdef __linux__
    // Tracker command tests close stdin when the final operation is in flight.
    if (seconds == 0) {
      pollfd input{STDIN_FILENO, POLLIN, 0};
      if (poll(&input, 1, 0) != 0) break;
    }
#else
    if (seconds == 0) break;
#endif
    if (reuse && !restarted && elapsed() >= seconds / 2) {
      provider->Cleanup();
      if (live && std::getenv("LH_TEST_REUSE")) {
        CHECK(host.lateHeadsets == 1, "first late HMD");
        CHECK(host.firstTranslation == 0, "first frame");
        host.firstTranslation = -1;
        std::ofstream(scratch / "hostframe.json")
            << R"({"rooms":{"reuse":{"base":"LHB-00000001","orientation":[1,0,0,0],"position":[0.2,0,0]}}})";
      }
      g.devices.clear();
      if (provider->Init(&host) != VRInitError_None) return 1;
      restarted = true;
    }
    if (!live && elapsed() > 8.0 && !standbyTested) {
      std::vector<ITrackedDeviceServerDriver*> devices;
      { std::lock_guard lock(g.mutex); for (const auto& d : g.devices) devices.push_back(d.driver); }
      for (auto* d : devices) d->EnterStandby();
      standbyTested = true;
    }
    if (elapsed() > 6.0) g.discovering = false;
    provider->RunFrame();
    if (poseCounts.is_open() && elapsed() >= nextCount) {
      int count = 0;
      {
        std::lock_guard lock(g.mutex);
        for (const auto& d : g.devices)
          if (d.cls == TrackedDeviceClass_GenericTracker) count += d.poses;
      }
      poseCounts << count << std::endl;
      nextCount = elapsed() + 0.05;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(11));
  }
  provider->Cleanup();
  if (live && reuse && std::getenv("LH_TEST_REUSE")) {
    CHECK(host.lateHeadsets == 2, "second late HMD");
    CHECK(std::abs(host.firstTranslation - 0.2) < 1e-6, "first frame after reuse %f", host.firstTranslation.load());
  }
#ifdef _WIN32
  // Cleanup ends every thread the driver started: one left running holds the DLL loaded, and waiting for it from the
  // DLL's global destructors instead can deadlock under the loader lock.
  FreeLibrary(lib);
  CHECK(GetModuleHandleW(std::filesystem::path(argv[1]).filename().c_str()) == nullptr,
        "the driver is still loaded after Cleanup and FreeLibrary");
#endif

#ifdef __linux__
  if (std::getenv("LH_TEST_HELPERS")) {
    CHECK(dlclose(lib) == 0, "unload while desktop helper runs");
    CheckWorkersStopped();
    CHECK(waitpid(-1, nullptr, WNOHANG) == -1 && errno == ECHILD, "unreaped desktop child");
  }
#endif
  // Other captures exercise the telemetry protocol without the fixture-specific controller assertions.
  if (reuse || (argc > 4 && std::string(argv[4]) == "--telemetry")) return failures ? 1 : 0;
  std::lock_guard lock(g.mutex);
  std::printf("devices accepted %zu, declined %d\n", g.devices.size(), g.declined);
  const Recorded::Dev* controller = nullptr;
  for (const auto& d : g.devices) {
    std::printf("  %-14s class %d profile %-55s role %d poses %d (valid %d) universe %llu battery %.2f\n",
                d.serial.c_str(), int(d.cls), PropString(d, Prop_InputProfilePath_String).c_str(),
                PropValue<int32_t>(d, Prop_ControllerRoleHint_Int32, -1), d.poses, d.valid,
                static_cast<unsigned long long>(PropValue<uint64_t>(d, Prop_CurrentUniverseId_Uint64, 0)),
                PropValue<float>(d, Prop_DeviceBatteryPercentage_Float, -1));
    CHECK(d.cls != TrackedDeviceClass_HMD, "HMDs must not be exposed");
    if (d.cls == TrackedDeviceClass_Controller) controller = &d;
  }
  CHECK(controller != nullptr, "the Index controller must be registered");
  if (controller) {
    CHECK(PropString(*controller, Prop_InputProfilePath_String) == "{indexcontroller}/input/index_controller_profile.json", "profile");
    CHECK(PropString(*controller, Prop_ControllerType_String) == "knuckles", "controller type");
    CHECK(PropValue<bool>(*controller, Prop_DeviceCanPowerOff_Bool, false), "power-off capability");
    CHECK(PropValue<bool>(*controller, Prop_Identifiable_Bool, false), "identify capability");
    CHECK(PropString(*controller, Prop_TrackingSystemName_String) == "lighthouse", "tracking system");
    CHECK(PropValue<int32_t>(*controller, Prop_ControllerRoleHint_Int32, 0) == TrackedControllerRole_RightHand, "right hand");
    CHECK(PropValue<uint64_t>(*controller, Prop_CurrentUniverseId_Uint64, 0) != 0, "universe id");
    CHECK(PropValue<float>(*controller, Prop_DeviceBatteryPercentage_Float, -1) > 0, "battery");
    for (const char* path : {"/input/system/click", "/input/a/click", "/input/a/touch", "/input/b/click", "/input/trigger/value",
                             "/input/trigger/click", "/input/grip/force", "/input/grip/value", "/input/thumbstick/x",
                             "/input/thumbstick/y", "/input/trackpad/force", "/input/finger/index", "/output/haptic"})
      CHECK(controller->inputs.count(path), "missing input %s", path);
    CHECK(controller->valid > 50, "valid poses: %d", controller->valid);
    const auto& p = controller->last;
    const double qn = std::sqrt(p.qRotation.w * p.qRotation.w + p.qRotation.x * p.qRotation.x + p.qRotation.y * p.qRotation.y + p.qRotation.z * p.qRotation.z);
    CHECK(std::fabs(qn - 1) < 1e-6, "unit quaternion");
    CHECK(p.poseTimeOffset <= 0 && p.poseTimeOffset > -0.1, "pose time offset %f", p.poseTimeOffset);
    CHECK(p.result == TrackingResult_Running_OK, "result %d", int(p.result));
    std::printf("  last pose (%.3f %.3f %.3f) offset %.1f ms, input updates: trigger %d, finger/index %d\n", p.vecPosition[0],
                p.vecPosition[1], p.vecPosition[2], p.poseTimeOffset * 1000, g.inputUpdates["/input/trigger/value"],
                g.inputUpdates["/input/finger/index"]);
  }
  CHECK(g.hapticEvents == 2, "haptic events were polled");
  CHECK(g.unroutedHaptics == 0, "SteamVR- and Monado-style haptic events reach their controller");
  int dropped = 0, held = 0;
  for (const auto& d : g.devices) { dropped += d.dropped; held += d.held; }
  CHECK(dropped == 0, "lost devices held at their last pose, not dropped to the origin: %d dropped", dropped);
  std::printf("  lost-and-held poses %d\n", held);
  if (!live && seconds > 9) CHECK(g.powerOffRequests > 0, "standby routed a power-off request");
  // Asset-dependent checks are opt-in so a source checkout without SteamVR still tests.
  if (std::getenv("LH_HAND_POSES")) {
    CHECK(g.skeletonCreates == 1, "skeleton created: %d", g.skeletonCreates);
    CHECK(g.skeletonUpdates > 10, "skeleton updates: %d", g.skeletonUpdates);
    CHECK(g.invalidBones == 0, "invalid bone data: %d", g.invalidBones);
  }
  std::printf("  skeletons %d, updates %d, invalid bones %d; haptic events %d\n", g.skeletonCreates, g.skeletonUpdates, g.invalidBones, g.hapticEvents);
  std::printf(failures ? "%d FAILURES\n" : "PASS\n", failures);
  return failures ? 1 : 0;
}
