// The driver registered with SteamVR as a driver of its own ("openhouse", src/openvr/install_mode.hpp)
// stays out of the way while SteamVR's own lighthouse driver is on: no session, no devices, no watchdog.
//
// This program stands in for vrserver: the driver tells SteamVR by its host's name, so the program is
// built as "vrserver_passive_test". The headless host's settings have no driver_lighthouse / enable, which
// counts as on. Init returns before the driver opens any file of SteamVR's; its own log, which says why it
// stays off, goes to a temporary folder.
//
//   vrserver_passive_test driver_openhouse.so [capture.lhraw]
//
// The capture is what a driver that did start would replay (and add devices from), instead of live USB.
#include "../../apps/lhsession/headless_host.hpp"

namespace {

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

std::mutex g_logMutex;
std::string g_log;

int g_wakeUps = 0;
struct WatchdogHost : IVRWatchdogHost {
  void WatchdogWakeUp(ETrackedDeviceClass) override { ++g_wakeUps; }
} g_watchdogHost;

// The headless host, with what the driver logs kept, and Steam's side of a watchdog.
struct LoggingHost : Host {
  void* GetGenericInterface(const char* version, EVRInitError* err) override {
    if (!std::strcmp(version, IVRWatchdogHost_Version)) {
      if (err) *err = VRInitError_None;
      return &g_watchdogHost;
    }
    return Host::GetGenericInterface(version, err);
  }
  void Log(const char* text) override {
    {
      std::lock_guard lock(g_logMutex);
      g_log += text;
    }
    Host::Log(text);
  }
};

void SetEnv(const char* name, const std::string& value) {
#ifdef _WIN32
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s driver_openhouse.so [capture.lhraw]\n", argv[0]);
    return 2;
  }
  if (argc > 2 && std::filesystem::exists(argv[2])) SetEnv("LH_REPLAY", argv[2]);
  // Its files stay out of the real config and data directories: the log (openhouse's data folder), and the
  // rest should the driver start after all.
  const auto scratch = std::filesystem::temp_directory_path() / ("lh_passive_host_" + std::to_string(
#ifdef _WIN32
      _getpid()
#else
      getpid()
#endif
      ));
  std::filesystem::create_directories(scratch);
#ifdef _WIN32
  SetEnv("LOCALAPPDATA", scratch.string());
#else
  SetEnv("XDG_DATA_HOME", scratch.string());
#endif
  SetEnv("LH_ROOM_MAP", (scratch / "roommap.json").string());
  SetEnv("LH_REFERENCE_DB", (scratch / "lighthousedb.json").string());
  SetEnv("LH_NO_STOCK_HMD", "1");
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
  LoggingHost host;
  g.initTime = std::chrono::steady_clock::now();
  const EVRInitError init = provider->Init(&host);
  CHECK(init == VRInitError_None, "Init returned %d", int(init));
  // Long enough for a driver that did start to add the capture's first devices.
  const auto start = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - start < std::chrono::seconds(3)) {
    provider->RunFrame();
    std::this_thread::sleep_for(std::chrono::milliseconds(11));
  }
  provider->EnterStandby();
  provider->LeaveStandby();
  provider->Cleanup();
  std::string log;
  {
    std::lock_guard lock(g_logMutex);
    log = g_log;
  }
  {
    std::lock_guard lock(g.mutex);
    CHECK(g.devices.empty(), "%zu devices added beside SteamVR's own driver", g.devices.size());
    CHECK(g.declined == 0, "%d devices offered beside SteamVR's own driver", g.declined);
  }
  CHECK(log.find("stays off for this session") != std::string::npos, "the log says why nothing is tracked: %s", log.c_str());
  CHECK(log.find("liblh session started") == std::string::npos, "no session is started: %s", log.c_str());

  // Its watchdog (in Steam while SteamVR isn't running) leaves the dongles to that driver's watchdog too.
  err = 0;
  auto* watchdog = static_cast<IVRWatchdogProvider*>(factory(IVRWatchdogProvider_Version, &err));
  CHECK(watchdog != nullptr, "no watchdog provider (%d)", err);
  if (watchdog) {
    const EVRInitError w = watchdog->Init(&host);
    CHECK(w == VRInitError_Init_WatchdogDisabledInSettings, "watchdog Init returned %d", int(w));
    if (w == VRInitError_None) watchdog->Cleanup();
    CHECK(g_wakeUps == 0, "the watchdog woke SteamVR %d times", g_wakeUps);
  }
#ifdef _WIN32
  FreeLibrary(lib);   // its log is open until it goes, and Windows deletes no open file
#endif
  std::error_code ec;
  std::filesystem::remove_all(scratch, ec);
  std::printf(failures ? "%d FAILURES\n" : "PASS\n", failures);
  return failures ? 1 : 0;
}
