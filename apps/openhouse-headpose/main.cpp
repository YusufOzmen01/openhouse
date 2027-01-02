// openhouse-headpose: the headset's pose for the driver under Monado and WiVRn, which, unlike SteamVR, don't give
// drivers the pose of a headset that isn't theirs (a standalone one streamed in). The driver runs it during tracker
// role detection or while Move covered body or arms is on.
//
// A headless OpenXR client (XR_MND_headless): the headset (the view space) and devices identified by serial
// (XR_MNDX_xdev_space) in one runtime space, about 60 times a second, sent as the telemetry command
//   {"type":"command","cmd":"hostPose","head":[x,y,z,qw,qx,qy,qz],"devices":{"LHR-...":[x,y,z,qw,qx,qy,qz]}}
// The driver learns where that space sits in its own from a still device of ours, as it does under SteamVR.
// The OpenXR loader is opened at run time, so the package doesn't need it to start.
#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define XR_USE_TIMESPEC 1
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <nlohmann/json.hpp>
#include "openvr/telemetry_server.hpp"

#include <cerrno>
#include <cstdarg>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <map>
#include <string>
#include <thread>
#include <vector>

// XR_MNDX_xdev_space (Monado's, not in the registry's headers yet): extension 445.
#define XR_MNDX_XDEV_SPACE_EXTENSION_NAME "XR_MNDX_xdev_space"
XR_DEFINE_ATOM(XrXDevIdMNDX)
XR_DEFINE_HANDLE(XrXDevListMNDX)
constexpr XrStructureType XR_TYPE_CREATE_XDEV_LIST_INFO_MNDX = XrStructureType(1000444002);
constexpr XrStructureType XR_TYPE_GET_XDEV_INFO_MNDX = XrStructureType(1000444003);
constexpr XrStructureType XR_TYPE_XDEV_PROPERTIES_MNDX = XrStructureType(1000444004);
constexpr XrStructureType XR_TYPE_CREATE_XDEV_SPACE_INFO_MNDX = XrStructureType(1000444005);
struct XrCreateXDevListInfoMNDX {
  XrStructureType type;
  const void* next;
};
struct XrGetXDevInfoMNDX {
  XrStructureType type;
  const void* next;
  XrXDevIdMNDX id;
};
struct XrXDevPropertiesMNDX {
  XrStructureType type;
  void* next;
  char name[256];
  char serial[256];
  XrBool32 canCreateSpace;
};
struct XrCreateXDevSpaceInfoMNDX {
  XrStructureType type;
  const void* next;
  XrXDevListMNDX xdevList;
  XrXDevIdMNDX id;
  XrPosef offset;
};
typedef XrResult(XRAPI_PTR* PFN_xrCreateXDevListMNDX)(XrSession, const XrCreateXDevListInfoMNDX*, XrXDevListMNDX*);
typedef XrResult(XRAPI_PTR* PFN_xrGetXDevListGenerationNumberMNDX)(XrXDevListMNDX, uint64_t*);
typedef XrResult(XRAPI_PTR* PFN_xrEnumerateXDevsMNDX)(XrXDevListMNDX, uint32_t, uint32_t*, XrXDevIdMNDX*);
typedef XrResult(XRAPI_PTR* PFN_xrGetXDevPropertiesMNDX)(XrXDevListMNDX, const XrGetXDevInfoMNDX*, XrXDevPropertiesMNDX*);
typedef XrResult(XRAPI_PTR* PFN_xrDestroyXDevListMNDX)(XrXDevListMNDX);
typedef XrResult(XRAPI_PTR* PFN_xrCreateXDevSpaceMNDX)(XrSession, const XrCreateXDevSpaceInfoMNDX*, XrSpace*);

namespace {

void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Log(const char* fmt, ...) {
  va_list a;
  va_start(a, fmt);
  std::fputs("openhouse-headpose: ", stderr);
  std::vfprintf(stderr, fmt, a);
  std::fputc('\n', stderr);
  va_end(a);
}

// The driver's hello identifies the parent. Each state updates the registered devices.
struct Driver {
  int fd = -1;
  lh::openvr::HeadposePeer peer;
  std::string buffer;
  bool Connect() {
    const char* env = std::getenv("LH_TELEMETRY_PORT");
    const int port = env && *env ? std::atoi(env) : lh::telemetry::kDefaultPort;
    if (port <= 0) return false;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(uint16_t(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) return false;
    const int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return true;
  }
  // false once the driver has gone
  bool Drain() {
    char buf[65536];
    for (;;) {
      const ssize_t n = recv(fd, buf, sizeof buf, MSG_DONTWAIT);
      if (n > 0) {
        buffer.append(buf, size_t(n));
        size_t start = 0;
        for (size_t nl; (nl = buffer.find('\n', start)) != std::string::npos; start = nl + 1)
          if (!peer.Accept(nlohmann::json::parse(buffer.begin() + start, buffer.begin() + nl, nullptr, false), getppid())) return false;
        buffer.erase(0, start);
        if (buffer.size() > (8u << 20)) return false;
        continue;
      }
      if (n == 0) return false;
      return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    }
  }
  bool Send(const std::string& line) {
    for (size_t sent = 0; sent < line.size();) {
      const ssize_t n = send(fd, line.data() + sent, line.size() - sent, MSG_NOSIGNAL);
      if (n <= 0) return false;
      sent += size_t(n);
    }
    return true;
  }
};

std::string PoseJson(const XrPosef& p) {
  char s[200];
  std::snprintf(s, sizeof s, "[%.5f,%.5f,%.5f,%.6f,%.6f,%.6f,%.6f]", p.position.x, p.position.y, p.position.z, p.orientation.w,
                p.orientation.x, p.orientation.y, p.orientation.z);
  return s;
}

// Some runtimes embed the radio serial in a longer string. Others only expose the registered maker serial.
std::string DeviceKey(const XrXDevPropertiesMNDX& p) {
  std::string serial(p.serial, strnlen(p.serial, sizeof p.serial));
  const std::string name(p.name, strnlen(p.name, sizeof p.name));
  for (const char* text : {serial.c_str(), name.c_str()}) {
    const char* at = std::strstr(text, "LHR-");
    if (at && std::strspn(at + 4, "0123456789ABCDEF") == 8) {
      serial.assign(at, 12);
      break;
    }
  }
  if (serial.empty()) return {};
  // Escape the serial once when the device list changes.
  return nlohmann::json(serial).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) + ":";
}

// Gone with the runtime: the process that started it (the runtime's service, which loads the driver) ending, or the
// loop stuck for 3 s (a call into a runtime that went away doesn't return), ends it at once. A client left hanging on
// a stopped runtime keeps the next start from working.
std::atomic<long long> g_beat{0};
std::atomic<bool> g_looping{false};
long long NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
void Watchdog() {
  const pid_t parent = getppid();
  g_beat = NowMs();
  std::thread([parent] {
    for (;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      if (getppid() != parent) _exit(0);
      // 10 s to reach the runtime, then 3 s a turn
      if (NowMs() - g_beat > (g_looping ? 3000 : 10000)) _exit(0);
    }
  }).detach();
}

int Run() {
  Watchdog();
  void* lib = dlopen("libopenxr_loader.so.1", RTLD_NOW);
  if (!lib) lib = dlopen("libopenxr_loader.so", RTLD_NOW);
  if (!lib) return Log("no OpenXR loader"), 1;
  const auto gipa = reinterpret_cast<PFN_xrGetInstanceProcAddr>(dlsym(lib, "xrGetInstanceProcAddr"));
  if (!gipa) return Log("no xrGetInstanceProcAddr"), 1;
  const auto get = [&](XrInstance inst, const char* name) {
    PFN_xrVoidFunction f = nullptr;
    gipa(inst, name, &f);
    return f;
  };
#define XR_FN(inst, name) reinterpret_cast<PFN_##name>(get(inst, #name))
  const auto enumerateExtensions = XR_FN(XR_NULL_HANDLE, xrEnumerateInstanceExtensionProperties);
  const auto createInstance = XR_FN(XR_NULL_HANDLE, xrCreateInstance);
  if (!enumerateExtensions || !createInstance) return Log("broken loader"), 1;
  uint32_t n = 0;
  enumerateExtensions(nullptr, 0, &n, nullptr);
  std::vector<XrExtensionProperties> exts(n, {XR_TYPE_EXTENSION_PROPERTIES});
  enumerateExtensions(nullptr, n, &n, exts.data());
  const auto has = [&](const char* name) {
    for (const auto& e : exts)
      if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
  };
  for (const char* need : {XR_MND_HEADLESS_EXTENSION_NAME, XR_MNDX_XDEV_SPACE_EXTENSION_NAME, XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME})
    if (!has(need)) return Log("the runtime has no %s", need), 1;
  const char* enabled[] = {XR_MND_HEADLESS_EXTENSION_NAME, XR_MNDX_XDEV_SPACE_EXTENSION_NAME, XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME};
  XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
  std::snprintf(ici.applicationInfo.applicationName, sizeof ici.applicationInfo.applicationName, "openhouse-headpose");
  ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  ici.enabledExtensionCount = 3;
  ici.enabledExtensionNames = enabled;
  XrInstance inst = XR_NULL_HANDLE;
  if (XR_FAILED(createInstance(&ici, &inst))) return Log("no OpenXR instance"), 1;

  const auto getSystem = XR_FN(inst, xrGetSystem);
  const auto createSession = XR_FN(inst, xrCreateSession);
  const auto beginSession = XR_FN(inst, xrBeginSession);
  const auto pollEvent = XR_FN(inst, xrPollEvent);
  const auto createReferenceSpace = XR_FN(inst, xrCreateReferenceSpace);
  const auto enumerateReferenceSpaces = XR_FN(inst, xrEnumerateReferenceSpaces);
  const auto locateSpace = XR_FN(inst, xrLocateSpace);
  const auto destroySpace = XR_FN(inst, xrDestroySpace);
  const auto destroyInstance = XR_FN(inst, xrDestroyInstance);
  const auto convertTime = XR_FN(inst, xrConvertTimespecTimeToTimeKHR);
  const auto createList = XR_FN(inst, xrCreateXDevListMNDX);
  const auto generation = XR_FN(inst, xrGetXDevListGenerationNumberMNDX);
  const auto enumerateXDevs = XR_FN(inst, xrEnumerateXDevsMNDX);
  const auto properties = XR_FN(inst, xrGetXDevPropertiesMNDX);
  const auto destroyList = XR_FN(inst, xrDestroyXDevListMNDX);
  const auto createXDevSpace = XR_FN(inst, xrCreateXDevSpaceMNDX);
#undef XR_FN
  if (!getSystem || !createSession || !beginSession || !pollEvent || !createReferenceSpace || !enumerateReferenceSpaces || !locateSpace ||
      !destroySpace || !destroyInstance || !convertTime || !createList || !generation || !enumerateXDevs || !properties || !destroyList ||
      !createXDevSpace)
    return Log("missing OpenXR functions"), 1;

  XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
  sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
  XrSystemId system = XR_NULL_SYSTEM_ID;
  XrSession session = XR_NULL_HANDLE;
  XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
  if (XR_FAILED(getSystem(inst, &sgi, &system)) || (sci.systemId = system, XR_FAILED(createSession(inst, &sci, &session)))) {
    destroyInstance(inst);
    return Log("no headless session"), 1;
  }
  // Any one space: the driver learns where it is. The stage when there is one (a recentre moves the local space).
  uint32_t count = 0;
  enumerateReferenceSpaces(session, 0, &count, nullptr);
  std::vector<XrReferenceSpaceType> types(count);
  enumerateReferenceSpaces(session, count, &count, types.data());
  XrReferenceSpaceCreateInfo rci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
  rci.poseInReferenceSpace.orientation.w = 1;
  rci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
  for (auto t : types)
    if (t == XR_REFERENCE_SPACE_TYPE_STAGE) rci.referenceSpaceType = t;
  XrSpace base = XR_NULL_HANDLE, view = XR_NULL_HANDLE;
  createReferenceSpace(session, &rci, &base);
  rci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
  createReferenceSpace(session, &rci, &view);

  Driver driver;
  if (!driver.Connect()) {
    destroyInstance(inst);
    return Log("no driver telemetry"), 1;
  }

  XrXDevListMNDX list = XR_NULL_HANDLE;
  uint64_t listGeneration = ~0ull;
  std::map<std::string, XrSpace> spaces;
  const auto refreshDevices = [&] {
    if (!list) {
      XrCreateXDevListInfoMNDX li{XR_TYPE_CREATE_XDEV_LIST_INFO_MNDX, nullptr};
      if (XR_FAILED(createList(session, &li, &list))) return;
    }
    uint64_t g = 0;
    if (XR_FAILED(generation(list, &g)) || g == listGeneration) return;
    // a new generation: the old list's ids are stale, so its spaces go with it
    for (auto& [key, space] : spaces) destroySpace(space);
    spaces.clear();
    destroyList(list);
    list = XR_NULL_HANDLE;
    XrCreateXDevListInfoMNDX li{XR_TYPE_CREATE_XDEV_LIST_INFO_MNDX, nullptr};
    if (XR_FAILED(createList(session, &li, &list))) return;
    generation(list, &listGeneration);
    uint32_t k = 0;
    enumerateXDevs(list, 0, &k, nullptr);
    std::vector<XrXDevIdMNDX> ids(k);
    enumerateXDevs(list, k, &k, ids.data());
    for (auto id : ids) {
      XrGetXDevInfoMNDX gi{XR_TYPE_GET_XDEV_INFO_MNDX, nullptr, id};
      XrXDevPropertiesMNDX p{XR_TYPE_XDEV_PROPERTIES_MNDX};
      if (XR_FAILED(properties(list, &gi, &p)) || !p.canCreateSpace) continue;
      const std::string key = DeviceKey(p);
      if (key.empty() || spaces.count(key)) continue;
      XrCreateXDevSpaceInfoMNDX ci{XR_TYPE_CREATE_XDEV_SPACE_INFO_MNDX, nullptr, list, id, {{0, 0, 0, 1}, {0, 0, 0}}};
      XrSpace s = XR_NULL_HANDLE;
      if (XR_SUCCEEDED(createXDevSpace(session, &ci, &s))) spaces[key] = s;
    }
    Log("%zu device spaces", spaces.size());
  };

  bool running = false, done = false;
  auto lastRefresh = std::chrono::steady_clock::now() - std::chrono::hours(1);
  g_looping = true;
  while (!done) {
    g_beat = NowMs();
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (pollEvent(inst, &ev) == XR_SUCCESS) {
      if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
        const auto state = reinterpret_cast<XrEventDataSessionStateChanged*>(&ev)->state;
        if (state == XR_SESSION_STATE_READY && !running) {
          XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
          bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
          running = XR_SUCCEEDED(beginSession(session, &bi));
        }
        if (state == XR_SESSION_STATE_STOPPING || state == XR_SESSION_STATE_LOSS_PENDING || state == XR_SESSION_STATE_EXITING) done = true;
      }
      if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) done = true;
      ev = XrEventDataBuffer{XR_TYPE_EVENT_DATA_BUFFER};
    }
    if (!driver.Drain()) break;
    const auto now = std::chrono::steady_clock::now();
    if (now - lastRefresh > std::chrono::seconds(2)) {
      lastRefresh = now;
      refreshDevices();
    }
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    XrTime t = 0;
    if (driver.peer.hello && running && XR_SUCCEEDED(convertTime(inst, &ts, &t))) {
      const auto locate = [&](XrSpace s, XrPosef* out) {
        XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
        const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
                                          XR_SPACE_LOCATION_POSITION_TRACKED_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
        if (XR_FAILED(locateSpace(s, base, t, &loc)) || (loc.locationFlags & need) != need) return false;
        *out = loc.pose;
        return true;
      };
      XrPosef head;
      std::string line = "{\"type\":\"command\",\"cmd\":\"hostPose\",\"head\":";
      line += locate(view, &head) ? PoseJson(head) : "null";
      line += ",\"devices\":{";
      bool first = true;
      for (const auto& [key, space] : spaces) {
        XrPosef p;
        if (!driver.peer.keys.count(key) || !locate(space, &p)) continue;
        if (!first) line += ',';
        line += key;
        line += PoseJson(p);
        first = false;
      }
      line += "}}\n";
      if (!driver.Send(line)) break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  // no cleanup calls: the runtime may be gone, and they'd hang
  close(driver.fd);
  (void)destroyInstance;
  _exit(0);
}

}  // namespace

int main() { return Run(); }
