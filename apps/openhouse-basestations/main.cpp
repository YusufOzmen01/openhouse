// openhouse-basestations: base station power and channels over the system's Bluetooth, for the driver.
//
// The driver starts it and talks to it over stdin / stdout, one JSON object per line. All Bluetooth goes
// through ShayBox's Lighthouse library (liblighthouse.so / lighthouse.dll, third_party/lighthouse-ble), which
// has no panic guard at its C boundary: a panic there aborts the process that loaded it. Here that's this
// helper, never vrserver or monado-service; the driver starts it again.
//
// driver -> helper
//   {"cmd":"config","manage":B,"bases":[{"serial":"LHB-...","lh2":B,"autoOn":B}],"autoOn":B,"autoPower":B,
//    "noAutoOn":["LHB-..."]}
//       manage off: only the adapter is watched (the overlay offers the toggle when there is one).
//       autoOn: once the first scan is done, the room's stations are turned on (all found ones when the
//       room has none yet), but those in noAutoOn ("Turn on automatically" unchecked). The ones not turned on
//       are looked for again for a minute (auto_on_chase.hpp); autoPower or manage off stops that.
//   {"cmd":"power","serial":S,"state":"on"|"off"|"standby"}     (S: a room serial, or a station's BLE id)
//   {"cmd":"channel","serial":S,"channel":N}                     (2.0 only)
//   {"cmd":"scan"}
//   {"cmd":"exit","state":"off"|"standby"|""}   the room's stations to that state (none for ""), then exit.
//       The driver doesn't wait: this outlives it.
// helper -> driver
//   {"type":"status","library":B,"adapter":B,"adapterInfo":S,"error":S,"scanning":B,"scanned":B,
//    "stations":[{"name","id","version":1|2,"serial":linked room serial or "","busy":B,
//                 "action":S,"ok":B,"error":S}],
//    "chase":{"active":B,"pending":[room serial, or a station's id]}}
//   {"type":"log","level":"info"|"warn"|"error","text":S}
// Without a stdin (EOF, the driver gone without "exit"): it exits as it is.
// Once "exit" came or stdin closed, it ends within kExitDeadline whatever it's doing (a Bluetooth call that
// never returns included).
// One helper at a time on the Bluetooth: one that starts while the last one (the previous SteamVR's, still
// putting its stations to standby) runs waits for it, kPreviousWait at most, before touching the adapter.
//
//   openhouse-basestations --once on|off|standby SERIAL...   (testing): scan, set, exit
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "auto_on_chase.hpp"
#include "platform/platform.hpp"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#endif
#include <array>
#include <memory>

namespace {

using json = nlohmann::json;
using Handle = uint64_t;
using Clock = std::chrono::steady_clock;

// ---- ShayBox/Lighthouse 2.1 C ABI (include/lighthouse.h, ABI version 1) ----
struct Lib {
#ifdef _WIN32
  HMODULE module = nullptr;
#else
  void* module = nullptr;
#endif
  uint32_t (*version)() = nullptr;
  int32_t (*init)() = nullptr;
  int32_t (*adapters)(Handle*, uint32_t*) = nullptr;
  int32_t (*adapterInfo)(Handle, const char**) = nullptr;
  int32_t (*scan)(Handle, uint32_t, const char* const*, uint32_t, Handle*, uint32_t*) = nullptr;
  int32_t (*name)(Handle, const char**) = nullptr;
  int32_t (*id)(Handle, const char**) = nullptr;
  int32_t (*setState)(Handle, Handle, int32_t, const char*, uint32_t, uint32_t) = nullptr;
  int32_t (*setChannel)(Handle, Handle, uint32_t, const char*, uint32_t, uint32_t) = nullptr;
  int32_t (*detect)(const char*) = nullptr;
  int32_t (*release)(Handle) = nullptr;
  void (*freeString)(char*) = nullptr;
  const char* (*lastError)() = nullptr;

  template <class T> void Load(T& fn, const char* symbol) {
#ifdef _WIN32
    fn = reinterpret_cast<T>(GetProcAddress(module, symbol));
#else
    fn = reinterpret_cast<T>(dlsym(module, symbol));
#endif
  }
  // Next to this program (the data directory and the packages' apps/ have both), or OPENHOUSE_LIGHTHOUSE_BLE.
  bool Open(std::string* error) {
#ifdef _WIN32
    constexpr const char* file = "lighthouse.dll";
    wchar_t exe[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameW(nullptr, exe, DWORD(std::size(exe)));
    std::filesystem::path path = std::filesystem::path(std::wstring(exe, n)).parent_path() / file;
#else
    constexpr const char* file = "liblighthouse.so";
    std::error_code ec;
    std::filesystem::path path = std::filesystem::read_symlink("/proc/self/exe", ec).parent_path() / file;
#endif
    if (const std::string o = lh::platform::Env("OPENHOUSE_LIGHTHOUSE_BLE"); !o.empty()) path = lh::platform::FsPath(o);
    std::error_code ec2;
    if (!std::filesystem::is_regular_file(path, ec2)) path = lh::platform::FsPath(lh::platform::DataDirectory() + "/" + file);
#ifdef _WIN32
    module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
#else
    module = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
    if (!module) { *error = "Bluetooth library missing (" + path.filename().string() + ")"; return false; }
    Load(version, "lighthouse_abi_version");
    Load(init, "lighthouse_init");
    Load(adapters, "lighthouse_discover_adapters");
    Load(adapterInfo, "lighthouse_adapter_info");
    Load(scan, "lighthouse_scan");
    Load(name, "lighthouse_peripheral_name");
    Load(id, "lighthouse_peripheral_id");
    Load(setState, "lighthouse_set_state");
    Load(setChannel, "lighthouse_set_channel");
    Load(detect, "lighthouse_detect_version");
    Load(release, "lighthouse_release_handle");
    Load(freeString, "lighthouse_free_string");
    Load(lastError, "lighthouse_last_error");
    if (!version || version() != 1 || !init || !adapters || !adapterInfo || !scan || !name || !id || !setState ||
        !setChannel || !detect || !release || !freeString || !lastError) {
      *error = "Bluetooth library incompatible";
      return false;
    }
    if (init() != 0) { *error = Error("Bluetooth didn't start"); return false; }
    return true;
  }
  std::string Error(const char* fallback) const {
    const char* e = lastError ? lastError() : nullptr;
    // its text isn't always terminated where the message ends: up to the first byte that isn't plain text
    std::string out;
    for (const char* c = e; c && *c && static_cast<unsigned char>(*c) >= 0x20 && static_cast<unsigned char>(*c) < 0x7f; ++c) out += *c;
    return out.empty() ? fallback : out;
  }
  std::string Take(int32_t (*get)(Handle, const char**), Handle h) const {
    const char* s = nullptr;
    if (get(h, &s) != 0 || !s) return {};
    std::string out(s);
    freeString(const_cast<char*>(s));
    return out;
  }
};

// ---- output ----
std::mutex g_out;
bool g_outClosed = false;
void CloseOutput() {
  std::lock_guard l(g_out);
  std::fflush(stdout);
  std::cout.flush();
  g_outClosed = true;
#ifdef _WIN32
  _close(1);
#else
  close(1);
#endif
}
void Emit(const json& j) {
  std::lock_guard l(g_out);
  if (g_outClosed) return;
  std::cout << j.dump(-1, ' ', false, json::error_handler_t::replace) << '\n' << std::flush;
}
void Log(const char* level, const std::string& text) { Emit({{"type", "log"}, {"level", level}, {"text", text}}); }

// ---- input ----
std::mutex g_inMutex;
std::condition_variable g_inCv;
std::deque<json> g_in;
std::atomic<bool> g_eof{false};

// The exit's longest normal run: a scan (5 s) if none was done yet, each station's command, the ones that
// failed scanned again (5 s) and sent again. A command on Linux waits up to 30 s for its held link and then
// takes the library 16-22 s (AttLink, below); on Windows it's a few seconds. "exit" also comes while another
// command is still running, so the margin is wide.
#ifdef _WIN32
constexpr auto kExitDeadline = std::chrono::seconds(120);
#else
constexpr auto kExitDeadline = std::chrono::seconds(180);
#endif
// A helper still running from before is waited for this long at most: past its own deadline, with some to spare.
constexpr auto kPreviousWait = kExitDeadline + std::chrono::seconds(15);

// From "exit" or the end of stdin: a thread of its own ends the process at kExitDeadline, even with the main
// one stuck in a Bluetooth call. (The stations normally go to standby / off well before.)
std::once_flag g_exitWatch;
void WatchExit() {
  std::call_once(g_exitWatch, [] {
    std::thread([] {
      std::this_thread::sleep_for(kExitDeadline);
      std::_Exit(3);
    }).detach();
  });
}

void ReadInput() {
  std::string line;
  while (std::getline(std::cin, line)) {
    json j = json::parse(line, nullptr, false);
    if (!j.is_object()) continue;
    if (j.value("cmd", std::string()) == "exit") WatchExit();
    std::lock_guard l(g_inMutex);
    g_in.push_back(std::move(j));
    g_inCv.notify_all();
  }
  WatchExit();
  g_eof = true;
  g_inCv.notify_all();
}

// Held by the helper using the Bluetooth, until it ends (the system lets go of it then, a crash included).
class InstanceLock {
 public:
  // false: it couldn't be made (nothing is waited for then)
  bool Open(std::string* error) {
#ifdef _WIN32
    mutex_ = CreateMutexW(nullptr, FALSE, L"Local\\openhouse-basestations");
    if (!mutex_) { *error = "error " + std::to_string(GetLastError()); return false; }
#else
    const std::string path = lh::platform::DataDirectory() + "/openhouse-basestations.lock";
    fd_ = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd_ < 0) { *error = path + ": " + std::strerror(errno); return false; }
#endif
    return true;
  }
  // Without waiting: true once it's ours.
  bool TryTake() {
#ifdef _WIN32
    const DWORD r = WaitForSingleObject(mutex_, 0);
    return r == WAIT_OBJECT_0 || r == WAIT_ABANDONED;
#else
    return flock(fd_, LOCK_EX | LOCK_NB) == 0;
#endif
  }

 private:
#ifdef _WIN32
  HANDLE mutex_ = nullptr;
#else
  int fd_ = -1;
#endif
};

std::string Upper(std::string s) {
  for (auto& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

#ifndef _WIN32
// BlueZ keeps every device it has ever seen, and the library lists them all; only the ones heard during this
// scan have an RSSI (cleared once discovery stops). Polled while the library scans: object path -> dBm.
// false: busctl missing or BlueZ not answering (nothing filtered then).
std::map<std::string, bool> g_randomAddress;   // object path -> random address (BlueZ's AddressType)
bool LiveBluezDevices(std::map<std::string, int>* live) {
  FILE* p = popen("busctl --system --json=short call org.bluez / org.freedesktop.DBus.ObjectManager GetManagedObjects 2>/dev/null", "r");
  if (!p) return false;
  std::string text;
  char buf[65536];
  for (size_t n; (n = fread(buf, 1, sizeof buf, p)) > 0;) text.append(buf, n);
  pclose(p);
  const json j = json::parse(text, nullptr, false);
  if (!j.is_object() || !j.contains("data") || !j["data"].is_array() || j["data"].empty() || !j["data"][0].is_object()) return false;
  for (const auto& [path, ifs] : j["data"][0].items()) {
    const auto dev = ifs.find("org.bluez.Device1");
    if (dev == ifs.end() || !dev->is_object()) continue;
    if (const auto t = dev->find("AddressType"); t != dev->end() && t->is_object() && (*t)["data"].is_string())
      g_randomAddress[path] = (*t)["data"] == "random";
    const auto rssi = dev->find("RSSI");
    if (rssi != dev->end() && rssi->is_object() && rssi->contains("data") && (*rssi)["data"].is_number_integer())
      (*live)[path] = (*rssi)["data"].get<int>();
  }
  return true;
}
#endif

#ifndef _WIN32
// ---- Linux fast path: a held ATT link per linked station ----
// The library connects, discovers every service and sleeps a second for each command (16-22 s on BlueZ, most
// of it the connection). Here a link to each station of the room is opened in the background and kept: its
// characteristics are found once, and a command is a single Write Command on the open link. Without a link
// up (station away, adapter busy) the library does it as before.
constexpr int kAfBluetooth = 31, kL2cap = 0, kAttCid = 4;
struct SockaddrL2 {
  unsigned short family, psm;
  uint8_t addr[6];
  unsigned short cid;
  uint8_t type;   // 1 LE public, 2 LE random
};
// 128-bit UUIDs as they go over the air (little endian)
std::array<uint8_t, 16> Uuid128(const char* text) {
  std::array<uint8_t, 16> out{};
  int k = 15;
  for (const char* p = text; *p && k >= 0;) {
    if (*p == '-') { ++p; continue; }
    out[size_t(k--)] = uint8_t(std::stoi(std::string(p, 2), nullptr, 16));
    p += 2;
  }
  return out;
}
const auto kV1Power = Uuid128("0000cb01-0000-1000-8000-00805f9b34fb");
const auto kV2Power = Uuid128("00001525-1212-efde-1523-785feabcd124");
const auto kV2Mode = Uuid128("00001524-1212-efde-1523-785feabcd124");

class AttLink {
 public:
  // address "AC:37:43:B0:BA:7A"
  AttLink(std::string address, bool random) : address_(std::move(address)), random_(random) {
    thread_ = std::thread([this] { Run(); });
  }
  ~AttLink() {
    stop_ = true;
    {
      std::lock_guard l(mutex_);
      if (fd_ >= 0) shutdown(fd_, SHUT_RDWR);
    }
    if (thread_.joinable()) thread_.join();
  }
  bool Up() const { return up_; }
  // A Write Command on the held link: false (the caller falls back) when it isn't up or the write fails.
  bool Write(const std::array<uint8_t, 16>& uuid, const std::vector<uint8_t>& data) {
    std::lock_guard l(mutex_);
    if (!up_ || fd_ < 0) return false;
    const auto h = handles_.find(uuid);
    if (h == handles_.end() || data.size() > 20) return false;
    std::vector<uint8_t> pdu = {0x52, uint8_t(h->second), uint8_t(h->second >> 8)};
    pdu.insert(pdu.end(), data.begin(), data.end());
    return send(fd_, pdu.data(), pdu.size(), MSG_NOSIGNAL) == ssize_t(pdu.size());
  }

 private:
  bool Connect() {
    unsigned v[6];
    if (std::sscanf(address_.c_str(), "%x:%x:%x:%x:%x:%x", &v[5], &v[4], &v[3], &v[2], &v[1], &v[0]) != 6) return false;
    const int fd = socket(kAfBluetooth, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, kL2cap);
    if (fd < 0) return false;
    SockaddrL2 a{};
    a.family = kAfBluetooth;
    a.cid = kAttCid;
    if (bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { close(fd); return false; }
    for (int i = 0; i < 6; ++i) a.addr[i] = uint8_t(v[i]);
    a.type = random_ ? 2 : 1;
    if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 && errno != EINPROGRESS) { close(fd); return false; }
    pollfd p{fd, POLLOUT, 0};
    for (int waited = 0; waited < 30000 && !stop_; waited += 200)
      if (poll(&p, 1, 200) > 0) break;
    int err = 0;
    socklen_t len = sizeof err;
    if (stop_ || !(p.revents & POLLOUT) || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err) { close(fd); return false; }
    std::lock_guard l(mutex_);
    fd_ = fd;
    return true;
  }
  // One request, its answer (skipping notifications / other traffic): empty on a timeout or a dead link.
  std::vector<uint8_t> Request(const std::vector<uint8_t>& pdu, uint8_t want, uint8_t errorOp) {
    if (send(fd_, pdu.data(), pdu.size(), MSG_NOSIGNAL) != ssize_t(pdu.size())) return {};
    uint8_t buf[512];
    for (int waited = 0; waited < 5000 && !stop_;) {
      pollfd p{fd_, POLLIN, 0};
      if (poll(&p, 1, 200) <= 0) { waited += 200; continue; }
      const ssize_t n = recv(fd_, buf, sizeof buf, 0);
      if (n <= 0) return {};
      if (buf[0] == want || (buf[0] == 0x01 && n >= 2 && buf[1] == errorOp)) return std::vector<uint8_t>(buf, buf + n);
      Answer(buf, n);
    }
    return {};
  }
  // What the station asks of us: indications confirmed, requests refused (we're no server).
  void Answer(const uint8_t* buf, ssize_t n) {
    if (n < 1) return;
    if (buf[0] == 0x1D) { const uint8_t c = 0x1E; send(fd_, &c, 1, MSG_NOSIGNAL); }
    else if (!(buf[0] & 0x40) && buf[0] != 0x1B && (buf[0] & 1) == 0 && n >= 3) {
      const uint8_t e[5] = {0x01, buf[0], buf[1], buf[2], 0x06};   // request not supported
      send(fd_, e, sizeof e, MSG_NOSIGNAL);
    }
  }
  // Every characteristic's value handle, by 128-bit UUID (Read By Type of 0x2803 over the whole table).
  bool Discover() {
    std::map<std::array<uint8_t, 16>, uint16_t> found;
    for (uint32_t start = 1; start <= 0xFFFF && !stop_;) {
      const auto r = Request({0x08, uint8_t(start), uint8_t(start >> 8), 0xFF, 0xFF, 0x03, 0x28}, 0x09, 0x08);
      if (r.empty()) return false;
      if (r[0] == 0x01) break;   // attribute not found: the end
      const size_t len = r[1];
      if (len < 7) return false;
      uint16_t last = 0;
      for (size_t at = 2; at + len <= r.size(); at += len) {
        last = uint16_t(r[at] | r[at + 1] << 8);
        const uint16_t value = uint16_t(r[at + 3] | r[at + 4] << 8);
        std::array<uint8_t, 16> u{};
        if (len == 21) {
          std::memcpy(u.data(), &r[at + 5], 16);
        } else if (len == 7) {
          // a 16-bit UUID: Bluetooth's base UUID around it (1.0's cb01 comes this way)
          u = {0xFB, 0x34, 0x9B, 0x5F, 0x80, 0x00, 0x00, 0x80, 0x00, 0x10, 0x00, 0x00, r[at + 5], r[at + 6], 0x00, 0x00};
        } else {
          continue;
        }
        found[u] = value;
      }
      if (!last) break;
      start = uint32_t(last) + 1;
    }
    std::lock_guard l(mutex_);
    handles_ = std::move(found);
    return !handles_.empty();
  }
  void Run() {
    while (!stop_) {
      if (Connect()) {
        if (handles_.empty() ? Discover() : true) {
          up_ = true;
          // Held until it drops: the station's traffic answered.
          uint8_t buf[512];
          while (!stop_) {
            pollfd p{fd_, POLLIN, 0};
            const int r = poll(&p, 1, 500);
            if (r < 0 || (p.revents & (POLLHUP | POLLERR))) break;
            if (r == 0) continue;
            const ssize_t n = recv(fd_, buf, sizeof buf, 0);
            if (n <= 0) break;
            Answer(buf, n);
          }
        }
        up_ = false;
        std::lock_guard l(mutex_);
        close(fd_);
        fd_ = -1;
      }
      for (int i = 0; i < 30 && !stop_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));   // 3 s
    }
  }

  std::string address_;
  bool random_;
  std::thread thread_;
  std::mutex mutex_;
  int fd_ = -1;
  std::atomic<bool> stop_{false}, up_{false};
  std::map<std::array<uint8_t, 16>, uint16_t> handles_;
};
#endif

struct RoomBase {
  std::string serial;
  bool lh2 = false;
  std::string bluetooth;   // the Bluetooth name it was linked to before (the room map keeps it), "" none
  bool autoOn = true;      // "Turn on automatically"
};

struct Station {
  std::string name, id, serial;   // serial: the room base it's linked to
  int version = 0;                // 1, 2
  int rssi = 0;                   // dBm heard in the last scan (Linux), 0 unknown
  Handle handle = 0;
  bool busy = false, ok = true;
  std::string action, error;
};

// A station's room base: 2.0 by name (the serial itself), 1.0 by the last 4 digits of its ID ("HTC BS 92DC40"
// is the station whose ID ends in DC40), as ShayBox's library matches them.
std::string LinkOf(const Station& s, const std::vector<RoomBase>& bases, const std::vector<std::string>& known) {
  // linked before (and saved in the room map): by that name
  for (const auto& b : bases)
    if (!b.bluetooth.empty() && b.bluetooth == s.name) return b.serial;
  for (const auto& b : bases) {
    if (s.version == 2 && Upper(s.name) == Upper(b.serial)) return b.serial;
    if (s.version == 1 && !b.lh2 && s.name.size() >= 4 && b.serial.size() >= 4 &&
        Upper(s.name.substr(s.name.size() - 4)) == Upper(b.serial.substr(b.serial.size() - 4)))
      return b.serial;
  }
  // A 1.0 station the room doesn't have (relearned while it was off): its ID from another room, SteamVR's
  // included. Off, it can't be seen, so it never came back into the room; it can't be turned on without the ID.
  if (s.version == 1 && s.name.size() >= 4)
    for (const auto& k : known)
      if (k.size() == 12 && Upper(s.name.substr(s.name.size() - 4)) == Upper(k.substr(8))) return k;
  return {};
}

class Manager {
 public:
  explicit Manager(Lib& lib) : lib_(lib) {}

  void Config(const json& j) {
    manage_ = j.value("manage", false);
    bases_.clear();
    if (const auto b = j.find("bases"); b != j.end() && b->is_array())
      for (const auto& x : *b)
        if (x.is_object() && x.value("serial", std::string()).rfind("LHB-", 0) == 0)
          bases_.push_back({x.value("serial", std::string()), x.value("lh2", false), x.value("bluetooth", std::string()),
                            x.value("autoOn", true)});
    known_.clear();
    if (const auto k = j.find("known"); k != j.end() && k->is_array())
      for (const auto& x : *k)
        if (x.is_string() && x.get<std::string>().rfind("LHB-", 0) == 0) known_.push_back(x.get<std::string>());
    autoPower_ = j.value("autoPower", true);
    noAutoOn_.clear();
    if (const auto n = j.find("noAutoOn"); n != j.end() && n->is_array())
      for (const auto& x : *n)
        if (x.is_string()) noAutoOn_.insert(x.get<std::string>());
    if (j.value("autoOn", false)) autoOn_ = true;
    if (!manage_ || !autoPower_) autoOn_ = false;
    for (auto& s : stations_) s.serial = LinkOf(s, bases_, known_);
    chase_.Config(manage_, autoPower_, Unchecked());
    if (manage_ && !scanned_) scanDue_ = Clock::now();
#ifndef _WIN32
    KeepLinks();
#endif
    dirty_ = true;
  }

  // Another helper still has the Bluetooth: nothing of ours touches it until that one is done (TryTake every
  // 0.5 s) or kPreviousWait has passed.
  void WaitForPrevious(InstanceLock* lock) {
    lock_ = lock;
    waiting_ = true;
    waitSince_ = nextLockTry_ = Clock::now();
    error_ = "Waiting for the previous base station helper to finish";
    dirty_ = true;
  }

  // One pass: the adapter, a scan when due, the waiting commands. Never throws out of here.
  bool Step() {
    const auto now = Clock::now();
    if (waiting_) {
      if (now >= nextLockTry_) {
        nextLockTry_ = now + std::chrono::milliseconds(500);
        if (lock_->TryTake()) waiting_ = false;
        else if (now - waitSince_ >= kPreviousWait) {
          waiting_ = false;
          Log("warn", "the previous base station helper is still running after " +
                          std::to_string(std::chrono::duration_cast<std::chrono::seconds>(kPreviousWait).count()) + " s; starting anyway");
        }
        if (!waiting_) {
          error_.clear();
          if (manage_ && !scanned_) scanDue_ = Clock::now();
          dirty_ = true;
        }
      }
      if (waiting_) return WaitingStep(now);
    }
    /* adapterCheck_ gates the check in every state. `!adapter_ ||` ran it on every pass once there was
       no adapter; a failed check sets dirty_, so the status below returned without the wait. */
    if (now >= adapterCheck_) CheckAdapter(now);
    if (manage_ && adapter_ && now >= scanDue_) Scan(now);
    if (manage_ && adapter_ && scanned_ && autoOn_) {
      const bool none = std::none_of(stations_.begin(), stations_.end(), [](const Station& s) { return !s.serial.empty(); });
      // Nothing of the room heard yet (a slow adapter's first scan can come back empty): scanned again every 10 s
      // for two minutes before giving up.
      if (none && !bases_.empty()) {
        if (autoOnSince_ == Clock::time_point{}) autoOnSince_ = now;
        if (now - autoOnSince_ < std::chrono::minutes(2)) {
          if (scanDue_ > now + std::chrono::seconds(10)) {
            if (!autoOnRetrying_) Log("info", "no base station of this room found over Bluetooth yet, looking again");
            autoOnRetrying_ = true;
            scanDue_ = now + std::chrono::seconds(10);
          }
        } else {
          Log("info", "no base station of this room found over Bluetooth to turn on");
          autoOn_ = false;
        }
      }
    }
    if (manage_ && adapter_ && scanned_ && autoOn_ &&
        (bases_.empty() || std::any_of(stations_.begin(), stations_.end(), [](const Station& s) { return !s.serial.empty(); }))) {
      autoOn_ = false;
      waking_ = true;   // the whole turn-on at start (one notification, however fast each command is)
      std::vector<std::pair<std::string, bool>> room;
      for (const auto& b : bases_) room.push_back({b.serial, b.autoOn});
      std::vector<openhouse::basestations::FoundStation> found;
      for (const auto& s : stations_) found.push_back({s.id, UncheckedOf(s), s.version});
      chase_.Begin(openhouse::basestations::AutoOnTargets(room, found, noAutoOn_));
      PreviewCommands();   // what came in while scanning goes first: nothing is sent to what it cancels
      SendAutoOn(false);
      waking_ = false;
      if (chase_.StartChase(Clock::now()))
        Log("info", std::to_string(chase_.Pending().size()) + " base station(s) not turned on yet (" + Joined(chase_.Pending()) +
                        "), looking for them for a minute");
      dirty_ = true;
    }
    // The ones the turn-on missed (not heard, or the command failed): a 5 s scan, 5 s rest, for a minute.
    if (chase_.Active()) {
      if (chase_.Expired(now)) {
        Log("info", "gave up looking for base station(s) " + Joined(chase_.Pending()) + " after a minute; not turned on");
        chase_.Finish();
        dirty_ = true;
      } else if (manage_ && adapter_ && chase_.ScanDue(now)) {
        const auto due = scanDue_;
        Scan(now, true);
        scanDue_ = due;   // the regular scans keep their own time
        chase_.Scanned(Clock::now());
        PreviewCommands();
        const bool was = chase_.Active();
        SendAutoOn(true);
        if (was && chase_.Done()) Log("info", "the base stations looked for again are all turned on");
        dirty_ = true;
      }
    }
    json cmd;
    {
      std::unique_lock l(g_inMutex);
      if (g_in.empty()) {
        if (dirty_ || now >= nextStatus_) { l.unlock(); Status(); return true; }
        g_inCv.wait_for(l, std::chrono::milliseconds(500));
        if (g_in.empty()) return !g_eof;
      }
      cmd = std::move(g_in.front());
      g_in.pop_front();
    }
    const std::string c = cmd.value("cmd", std::string());
    if (c == "config") Config(cmd);
    else if (c == "scan") scanDue_ = Clock::now();
    else if (c == "power") {
      // Power commands waiting together (the overlay's All on / All off) go out together.
      std::vector<json> batch{cmd};
      {
        std::lock_guard l(g_inMutex);
        while (!g_in.empty() && g_in.front().value("cmd", std::string()) == "power") { batch.push_back(std::move(g_in.front())); g_in.pop_front(); }
      }
      PowerMany(batch);
    } else if (c == "channel") Act(cmd);
    else if (c == "exit") {
      chase_.CancelAll();
      // The driver stops reading now (it's unloading): our stdout closed first, the stations after.
      CloseOutput();
      const std::string state = cmd.value("state", std::string());
      if (!state.empty() && adapter_) {
        if (!scanned_) Scan(Clock::now());
        std::vector<std::string> ids;
        for (auto& s : stations_)
          if (!s.serial.empty()) ids.push_back(s.id);
        PowerAll(ids, state);   // (1.0 has no standby: SetPower makes it off)
      }
      return false;
    }
    return true;
  }

  // While waiting for the previous helper: a config is taken now (and off the queue, not taken again later; its
  // autoOn stays for after the wait), an exit or the end of stdin ends it without touching the Bluetooth (the
  // previous one is putting the stations away). Power, channel and scan wait their turn in the queue.
  bool WaitingStep(Clock::time_point now) {
    std::vector<json> configs;
    bool exit = false;
    {
      std::unique_lock l(g_inMutex);
      const auto take = [&] {
        for (auto it = g_in.begin(); it != g_in.end();) {
          const std::string c = it->value("cmd", std::string());
          if (c == "exit") { exit = true; return; }
          if (c == "config") { configs.push_back(std::move(*it)); it = g_in.erase(it); }
          else ++it;
        }
      };
      take();
      if (configs.empty() && !exit && !g_eof && !dirty_ && now < nextStatus_) {
        g_inCv.wait_for(l, std::chrono::milliseconds(500));
        take();
      }
    }
    for (const auto& j : configs) Config(j);
    if (exit || g_eof) {
      Log("info", std::string(exit ? "exit" : "the driver gone") +
                      " while waiting for the previous base station helper; the Bluetooth is left to it");
      CloseOutput();
      return false;
    }
    if (dirty_ || Clock::now() >= nextStatus_) Status();
    return true;
  }

  void Status() {
    std::lock_guard l(state_);
    dirty_ = false;
    nextStatus_ = Clock::now() + std::chrono::seconds(2);
    json st = json::array();
    for (const auto& s : stations_) {
#ifndef _WIN32
      const bool fast = links_.count(s.id) && links_.at(s.id)->Up();
#else
      const bool fast = false;
#endif
      st.push_back({{"name", s.name}, {"id", s.id}, {"version", s.version}, {"serial", s.serial}, {"rssi", s.rssi}, {"fast", fast}, {"busy", s.busy},
                    {"action", s.action}, {"ok", s.ok}, {"error", s.error}});
    }
    Emit({{"type", "status"}, {"library", true}, {"adapter", adapter_ != 0}, {"adapterInfo", adapterInfo_}, {"error", error_},
          {"scanning", scanning_}, {"scanned", scanned_}, {"waking", waking_}, {"stations", st},
          {"chase", {{"active", chase_.Active()}, {"pending", chase_.Pending()}}}});
  }

  // --once (testing)
  int Once(const std::string& state, const std::vector<std::string>& serials) {
    for (const auto& s : serials) bases_.push_back({Upper(s), false, {}});
    for (auto& b : bases_) b.lh2 = false;
    CheckAdapter(Clock::now());
    if (!adapter_) { std::fprintf(stderr, "%s\n", error_.c_str()); return 1; }
    Scan(Clock::now());
    int failed = 0;
    for (auto& s : stations_) {
      if (s.serial.empty()) {
        // 2.0: their names are the serials
        for (const auto& want : serials) if (s.version == 2 && Upper(s.name) == Upper(want)) s.serial = s.name;
        if (s.serial.empty()) continue;
      }
      SetPower(s, state);
      std::fprintf(stderr, "%s (%s): %s\n", s.serial.c_str(), s.name.c_str(), s.ok ? "ok" : s.error.c_str());
      failed += !s.ok;
    }
    return failed;
  }

 private:
  void Drop() {
    for (auto& s : stations_) if (s.handle) { lib_.release(s.handle); s.handle = 0; }
    if (adapter_) { lib_.release(adapter_); adapter_ = 0; }
  }

  void CheckAdapter(Clock::time_point now) {
    adapterCheck_ = now + std::chrono::seconds(10);
    // Each discovery makes the library a new Bluetooth manager that it never frees (on Linux a system bus
    // connection and a task reading it), so the adapter held is only asked whether it still answers.
    if (adapter_) {
      const std::string info = lib_.Take(lib_.adapterInfo, adapter_);
      if (!info.empty() && info == adapterInfo_) return;
    } else if (adapterTries_++ > 0) {
      adapterCheck_ = now + std::chrono::seconds(60);   // none yet: looked for less often
    }
#ifdef __linux__
    // Without an adapter the kernel has no such folder, or an empty one: nothing to ask BlueZ for (each time leaks a
    // system bus connection, and starts a bluetooth.service that has nothing to do; upstream issues 318, 334).
    std::error_code ec;
    const bool empty = std::filesystem::is_empty("/sys/class/bluetooth", ec);
    if (!adapter_ && (empty || ec)) {
      adapterCheck_ = now + std::chrono::seconds(10);   // (cheap: one plugged in later is found soon)
      adapterTries_ = 0;
      if (error_.empty()) dirty_ = true;
      error_ = "No Bluetooth adapter found";
      return;
    }
#endif
    Handle list[8]{};
    uint32_t n = 8;
    const bool had = adapter_ != 0;
    const std::string hadInfo = adapterInfo_;
    if (lib_.adapters(list, &n) != 0 || n == 0) {
      Drop();
      adapterInfo_.clear();
      error_ = "No Bluetooth adapter found";
      if (had) Log("warn", "Bluetooth adapter gone (" + hadInfo + ")");
      dirty_ = true;
      return;
    }
    // The same one kept (its stations' handles stay good): the first listed is used.
    const std::string info = lib_.Take(lib_.adapterInfo, list[0]);
    if (had && info == adapterInfo_) {
      for (uint32_t i = 0; i < n; ++i) lib_.release(list[i]);
      return;
    }
    Drop();
    adapter_ = list[0];
    adapterTries_ = 0;
    for (uint32_t i = 1; i < n; ++i) lib_.release(list[i]);
    adapterInfo_ = info;
    error_.clear();
    Log("info", "Bluetooth adapter " + info);
    scanDue_ = now;
    dirty_ = true;
  }

  // quiet: the chase's scans (auto_on_chase.hpp), which don't log what they found.
  void Scan(Clock::time_point now, bool quiet = false) {
    scanning_ = true;
    Status();
    Handle found[128]{};
    uint32_t n = 128;
#ifndef _WIN32
    std::map<std::string, int> live;
    std::atomic<bool> scanDone{false}, bluezOk{false};
    std::thread watch([&] {
      while (!scanDone) {
        std::map<std::string, int> now;
        if (LiveBluezDevices(&now)) {
          bluezOk = true;
          for (const auto& [k, v] : now) live[k] = v;
        }
        for (int i = 0; i < 10 && !scanDone; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
    });
#endif
    const int32_t r = lib_.scan(adapter_, 5, nullptr, 0, found, &n);
#ifndef _WIN32
    scanDone = true;
    watch.join();
#endif
    scanning_ = false;
    scanDue_ = Clock::now() + std::chrono::seconds(60);
    if (r != 0) {
      error_ = lib_.Error("Bluetooth scan failed");
      Log("warn", error_);
      adapterCheck_ = now;   // gone, most likely: looked at again on the next pass
      dirty_ = true;
      return;
    }
    error_.clear();
    std::vector<Station> next;
    for (uint32_t i = 0; i < n; ++i) {
      Station s;
      s.name = lib_.Take(lib_.name, found[i]);
      const int v = s.name.empty() ? 0 : lib_.detect(s.name.c_str());
      if (v != 1 && v != 2) { lib_.release(found[i]); continue; }
      s.version = v;
      s.id = lib_.Take(lib_.id, found[i]);
#ifndef _WIN32
      // only remembered by BlueZ, not heard now: left out
      if (bluezOk) {
        const auto it = live.find("/org/bluez/" + s.id);
        if (it == live.end()) { lib_.release(found[i]); continue; }
        s.rssi = it->second;
      }
#endif
      s.handle = found[i];
      s.serial = LinkOf(s, bases_, known_);
      // what was last done to it stays shown
      for (const auto& old : stations_)
        if (old.id == s.id) { s.action = old.action; s.ok = old.ok; s.error = old.error; }
      next.push_back(std::move(s));
    }
    for (auto& s : stations_) if (s.handle) lib_.release(s.handle);
    const size_t before = stations_.size();
    stations_ = std::move(next);
    std::sort(stations_.begin(), stations_.end(), [](const Station& a, const Station& b) { return a.name < b.name; });
    if (!quiet && (!scanned_ || stations_.size() != before)) {
      int linked = 0;
      for (const auto& s : stations_) linked += !s.serial.empty();
      Log("info", "found " + std::to_string(stations_.size()) + " base station(s) over Bluetooth, " + std::to_string(linked) +
                      " of this room");
    }
    scanned_ = true;
    dirty_ = true;
#ifndef _WIN32
    KeepLinks();
#endif
  }

  Station* Find(const std::string& who) {
    for (auto& s : stations_) if (s.serial == who || s.id == who) return &s;
    return nullptr;
  }

  void Act(const json& cmd) {
    const std::string who = cmd.value("serial", std::string());
    if (!adapter_) { Log("warn", who + ": no Bluetooth adapter"); return; }
    Station* s = Find(who);
    if (!s) { Scan(Clock::now()); s = Find(who); }
    if (!s) { Log("warn", who + ": not found over Bluetooth"); return; }
    const auto run = [&](Station& st) {
      if (cmd.value("cmd", std::string()) == "power") SetPower(st, cmd.value("state", std::string("on")));
      else SetChannel(st, cmd.value("channel", 0));
    };
    run(*s);
    if (s->ok || s->busy) return;
    // A 2.0 station that just woke up (or went to sleep) advertises anew, and the handle from the last scan can't
    // reach it any more ("Device not found" on Windows): scanned again, then once more.
    const std::string id = s->id;
    Log("info", who + ": looking for it again");
    Scan(Clock::now());
    if ((s = Find(id))) run(*s);
  }

  // Every station at once, each on a thread of its own: a command first connects to its station (on Windows a
  // second or more each), so one after another the last station waits for all the others. A station that fails
  // gets one rescan, as in Act (a 2.0 station that just woke up advertises anew), and those go out together again.
  void PowerAll(const std::vector<std::string>& ids, const std::string& state) {
    std::vector<std::pair<std::string, std::string>> jobs;
    for (const auto& id : ids) jobs.push_back({id, state});
    PowerJobs(jobs);
  }
  void PowerMany(const std::vector<json>& cmds) {
    // Turned off / to standby by hand: no longer turned on by the chase. Stations not heard yet: one scan for
    // all of them.
    bool missing = false;
    for (const auto& cmd : cmds) {
      const std::string who = cmd.value("serial", std::string());
      CancelFor(who, cmd.value("state", std::string("on")));
      missing |= adapter_ && !Find(who);
    }
    if (missing) Scan(Clock::now());
    std::vector<std::pair<std::string, std::string>> jobs;
    for (const auto& cmd : cmds) {
      const std::string who = cmd.value("serial", std::string());
      if (!adapter_) { Log("warn", who + ": no Bluetooth adapter"); continue; }
      Station* s = Find(who);
      if (!s) { Log("warn", who + ": not found over Bluetooth"); continue; }
      jobs.push_back({s->id, cmd.value("state", std::string("on"))});
    }
    PowerJobs(jobs);
    // Turned on by hand: no longer looked for.
    for (const auto& [id, state] : jobs)
      if (const Station* s = Find(id); s && state == "on" && s->ok) {
        chase_.Sent(s->id, true);
        if (!s->serial.empty()) chase_.Sent(s->serial, true);
      }
    dirty_ = true;
  }
  // retry: a station that fails gets one rescan (not the turn-on's: the chase looks for those). log: each
  // command's result logged (not the chase's, which logs what it turned on).
  void PowerJobs(const std::vector<std::pair<std::string, std::string>>& jobs, bool retry = true, bool log = true) {
    const auto run = [&](const std::vector<std::pair<std::string, std::string>>& list) {
      std::vector<std::thread> threads;
      for (const auto& [id, state] : list)
        if (Station* s = Find(id)) threads.emplace_back([this, s, state, log] { SetPower(*s, state, log); });
      for (auto& t : threads) t.join();
    };
    run(jobs);
    if (!retry) return;
    std::vector<std::pair<std::string, std::string>> again;
    for (const auto& job : jobs)
      if (const Station* s = Find(job.first); s && !s->ok) again.push_back(job);
    if (again.empty()) return;
    Log("info", std::to_string(again.size()) + " base station(s): looking for them again");
    Scan(Clock::now());
    run(again);
  }

  void Begin(Station& s, const std::string& action) {
    std::lock_guard l(state_);
    s.busy = true;
    s.action = action;
    s.error.clear();
    Status();
  }
  void End(Station& s, int32_t r, const char* what, bool log = true) {
    std::lock_guard l(state_);
    s.busy = false;
    s.ok = r == 0;
    s.error = s.ok ? std::string() : lib_.Error(what);
    const std::string who = s.serial.empty() ? s.name : s.serial;
    if (log && s.ok) Log("info", who + ": " + s.action);
    else if (log) Log("warn", who + ": " + s.action + " failed: " + s.error);
    dirty_ = true;
  }

  void SetPower(Station& s, const std::string& state, bool log = true) {
    const int32_t v = state == "on" ? 1 : state == "standby" ? 2 : 0;
    if (s.version == 1 && v == 2) return SetPower(s, "off", log);   // 1.0: no standby
    // 1.0 takes its full ID with the command: the linked room serial's 8 digits
    std::string bsid;
    if (s.version == 1) {
      if (s.serial.size() != 12) { std::lock_guard l(state_); s.ok = false; s.error = "not linked to a base station of this room"; dirty_ = true; return; }
      bsid = s.serial.substr(4);
    }
    Begin(s, state == "on" ? "turned on" : state == "standby" ? "put in standby" : "turned off");
#ifndef _WIN32
    if (AttLink* link = Link(s)) {
      if (s.version == 1) {
        auto hex = [&](int i) { return uint8_t(std::stoi(bsid.substr(size_t(i) * 2, 2), nullptr, 16)); };
        auto cmd = [&](uint8_t a, uint8_t b, uint8_t c) {
          std::vector<uint8_t> out = {0x12, a, b, c, hex(3), hex(2), hex(1), hex(0)};
          out.resize(20, 0);
          return out;
        };
        // A 1.0 station ignores 0x1202 (sleep) while its Bluetooth power management is off, and 0x1200
        // ("on") is what turns that off: on then off never slept a station, with any number of retries.
        // 0x1201 enables it, and the sleep that follows is taken (measured on two 1.0 stations through
        // their own MCU console's sys.standby). The 0x1201 -> 0x1202 sequence is the fix.
        const bool sent = v == 1 ? link->Write(kV1Power, cmd(0x00, 0x00, 0x00))
                                 : link->Write(kV1Power, cmd(0x01, 0x00, 0x00)) &&
                                   link->Write(kV1Power, cmd(0x02, 0x00, 0x01));
        if (sent) { End(s, 0, "", log); return; }
      } else if (link->Write(kV2Power, {uint8_t(v)})) {
        End(s, 0, "", log);
        return;
      }
    }
#endif
    End(s, lib_.setState(adapter_, s.handle, v, bsid.empty() ? nullptr : bsid.c_str(), 3, 1), "Power command failed", log);
  }

  void SetChannel(Station& s, int channel) {
    if (s.version != 2 || channel < 1 || channel > 16) return;
    Begin(s, "channel " + std::to_string(channel));
#ifndef _WIN32
    if (AttLink* link = Link(s))
      if (link->Write(kV2Mode, {uint8_t(channel)})) { End(s, 0, ""); return; }
#endif
    End(s, lib_.setChannel(adapter_, s.handle, uint32_t(channel), nullptr, 3, 1), "Channel change failed");
  }

  // ---- the turn-on at start and its chase (auto_on_chase.hpp) ----
  // A station's room serial in noAutoOn (linked: by its serial; with no room, matched as LinkOf does), "" none.
  std::string UncheckedOf(const Station& s) const {
    if (!s.serial.empty()) return noAutoOn_.count(s.serial) ? s.serial : std::string();
    std::vector<RoomBase> unchecked;
    for (const auto& serial : noAutoOn_) {
      RoomBase b{serial, false, {}};
      for (const auto& r : bases_) if (r.serial == serial) b = r;
      unchecked.push_back(b);
    }
    return LinkOf(s, unchecked, {});
  }
  // What an unchecked station is known by in the chase: its room serial, and its id.
  std::set<std::string> Unchecked() const {
    std::set<std::string> out = noAutoOn_;
    for (const auto& b : bases_) if (!b.autoOn) out.insert(b.serial);
    for (const auto& s : stations_) if (!UncheckedOf(s).empty()) out.insert(s.id);
    return out;
  }
  void CancelFor(const std::string& who, const std::string& state) {
    chase_.PowerRequested(who, state);
    if (const Station* s = Find(who)) {
      chase_.PowerRequested(s->id, state);
      if (!s->serial.empty()) chase_.PowerRequested(s->serial, state);
    }
  }
  // Commands that came in while scanning, before anything is turned on: a config is taken now; a station
  // turned off / to standby by hand, or an exit, cancels its turn-on (they still run after, in order).
  void PreviewCommands() {
    std::vector<json> configs;
    {
      std::lock_guard l(g_inMutex);
      for (auto it = g_in.begin(); it != g_in.end();) {
        const std::string c = it->value("cmd", std::string());
        if (c == "config") { configs.push_back(std::move(*it)); it = g_in.erase(it); continue; }
        if (c == "exit") chase_.CancelAll();
        else if (c == "power") CancelFor(it->value("serial", std::string()), it->value("state", std::string("on")));
        ++it;
      }
    }
    for (const auto& j : configs) Config(j);
  }
  // On to the stations still to turn on that the last scan heard, together. No rescan of PowerJobs' own: what
  // fails stays for the chase.
  void SendAutoOn(bool chase) {
    if (!manage_ || !adapter_) return;
    std::set<std::string> heard;
    for (const auto& s : stations_) {
      heard.insert(s.id);
      if (!s.serial.empty()) heard.insert(s.serial);
    }
    const std::vector<std::string> keys = chase_.ToSend(heard);
    std::vector<std::pair<std::string, std::string>> jobs;
    for (const auto& k : keys)
      if (const Station* s = Find(k)) jobs.push_back({s->id, "on"});
    PowerJobs(jobs, false, !chase);
    for (const auto& k : keys)
      if (const Station* s = Find(k)) {
        chase_.Sent(k, s->ok);
        if (chase && s->ok) Log("info", (s->serial.empty() ? s->name : s->serial) + ": turned on (looked for again)");
      }
  }
  static std::string Joined(const std::set<std::string>& list) {
    std::string out;
    for (const auto& x : list) out += (out.empty() ? "" : ", ") + x;
    return out;
  }

  Lib& lib_;
  Handle adapter_ = 0;
  std::string adapterInfo_, error_;
  std::vector<RoomBase> bases_;
  std::vector<std::string> known_;   // every room's stations (config "known"): a 1.0 one's ID
  std::vector<Station> stations_;
  bool manage_ = false, scanned_ = false, scanning_ = false, autoOn_ = false, dirty_ = true, waking_ = false;
  bool autoOnRetrying_ = false, autoPower_ = true;
  std::set<std::string> noAutoOn_;   // room serials with "Turn on automatically" unchecked
  openhouse::basestations::AutoOnChase chase_;
  std::recursive_mutex state_;   // the stations' state, while their commands run on threads (PowerJobs)
  Clock::time_point autoOnSince_{};   // when auto-on first found none of the room
#ifndef _WIN32
  std::map<std::string, std::unique_ptr<AttLink>> links_;   // by station id, the room's stations
  // Held links to the room's stations (opened in the background), none for others or with management off.
  void KeepLinks() {
    std::set<std::string> want;
    if (manage_ && !waiting_)
      for (const auto& s : stations_)
        if (!s.serial.empty()) want.insert(s.id);
    for (auto it = links_.begin(); it != links_.end();) it = want.count(it->first) ? std::next(it) : links_.erase(it);
    for (const auto& id : want) {
      if (links_.count(id)) continue;
      // "hci0/dev_AC_37_43_B0_BA_7A" -> "AC:37:43:B0:BA:7A"
      const size_t k = id.find("dev_");
      if (k == std::string::npos) continue;
      std::string address = id.substr(k + 4);
      std::replace(address.begin(), address.end(), '_', ':');
      const auto r = g_randomAddress.find("/org/bluez/" + id);
      links_[id] = std::make_unique<AttLink>(address, r != g_randomAddress.end() && r->second);
    }
  }
  // The station's held link, waited for while it's still coming up (just after a scan: the auto-on at start).
  // Not up in 30 s: dropped, so the library's own connection doesn't collide with its attempt (it's opened
  // again on the next scan).
  // (The map under the lock: stations' commands run on threads of their own; each only erases its own.)
  AttLink* Link(const Station& s) {
    AttLink* link = nullptr;
    {
      std::lock_guard l(state_);
      const auto it = links_.find(s.id);
      if (it == links_.end()) return nullptr;
      link = it->second.get();
    }
    for (int i = 0; i < 300 && !link->Up(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (link->Up()) return link;
    Log("warn", (s.serial.empty() ? s.name : s.serial) + ": no Bluetooth link yet; trying the slow way");
    std::lock_guard l(state_);
    links_.erase(s.id);
    return nullptr;
  }
#endif
  Clock::time_point adapterCheck_{}, scanDue_{}, nextStatus_{};
  int adapterTries_ = 0;   // discoveries with no adapter found, since the last one was
  InstanceLock* lock_ = nullptr;
  bool waiting_ = false;   // for the previous helper (WaitForPrevious)
  Clock::time_point waitSince_{}, nextLockTry_{};
};

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
  _setmode(_fileno(stdout), _O_BINARY);
#endif
  Lib lib;
  std::string error;
  const bool once = argc >= 3 && !std::strcmp(argv[1], "--once");
  // The stdin reader, and with it the exit watch, before anything that can block: a Bluetooth call that never
  // returns must not leave a helper the host is waiting on. init() on a machine with no adapter is exactly that
  // (a SteamVR stuck on "Stopping" until the helper is killed by hand).
  if (!once) std::thread(ReadInput).detach();
  if (!lib.Open(&error)) {
    if (once) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
    // Told once, then kept: the driver shows why there's no base station management.
    Emit({{"type", "status"}, {"library", false}, {"adapter", false}, {"adapterInfo", ""}, {"error", error},
          {"scanning", false}, {"scanned", false}, {"stations", json::array()}});
    // The reader owns stdin now: wait for it to see the driver go (it arms the exit watch on the way).
    while (!g_eof) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    return 0;
  }
  Manager m(lib);
  if (once) return m.Once(argv[2], std::vector<std::string>(argv + 3, argv + argc));
  // The previous helper (if it's still running): waited for in Step, with stdin read and status sent meanwhile.
  InstanceLock lock;
  std::string lockError;
  if (!lock.Open(&lockError)) Log("warn", "can't tell whether a previous base station helper is running (" + lockError + "); not waiting for one");
  else if (!lock.TryTake()) m.WaitForPrevious(&lock);
  while (m.Step()) {}
  m.Status();
  // The library's runtime threads: not torn down (ShayBox's own advice), the process just ends.
  std::fflush(stdout);
  std::_Exit(0);
}
