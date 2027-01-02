// Several Doorman Dongles at once, against fake HID entry points: no call here can reach a real
// device. Each fake dongle has interface 0 (commands, replies, even slots' stream) and, unless a
// test leaves it out, interface 1 (odd slots' stream), listed in whatever order a test chooses.
#ifndef _WIN32
#include <sys/stat.h>
#endif
#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <zlib.h>
#include <hidapi/hidapi.h>

#include "usb_transport.hpp"
#include "doorman_dongle.hpp"
#include "../../doorman/common/doorman_versions.h"
#include "../../doorman/dongle-fw/src/failsafe.h"

namespace fake {
struct Interface {
  std::string path;
  std::wstring serial;
  int number = 0;
  unsigned short firmware = 0x002A;   // the USB bcdDevice: five interfaces from 0x002B
  unsigned short vid = 0x6767, pid = 0x0727;   // a Doorman Dongle unless set (Watchman: 28de:2101)
};
struct Handle {
  std::string path;
  std::deque<std::vector<uint8_t>> input;
  std::vector<std::vector<uint8_t>> written;
  bool gone = false, closed = false, writeFails = false, readFails = false;   // writeFails: only writes fail (interrupt OUT stuck)
};
// Every fake call holds this: a dongle's open and writes can run on threads of their own.
std::recursive_mutex m;
std::condition_variable_any changed;
std::vector<Interface> plugged;           // what hid_enumerate lists, in this order
std::vector<hid_device_info> listed;      // the last enumeration
std::vector<std::unique_ptr<Handle>> handles;
std::function<void()> endPass;
// Opening a path that starts with one of these hangs (a dongle that stopped answering, still
// listed) until Release(), or for kHangCap at most: then every hang ends and it opens as usual.
std::set<std::string> hangOpens;
int hanging = 0;                          // opens waiting in a hang now
constexpr auto kHangCap = std::chrono::seconds(3);
// Feature requests on a path starting with one of these hang (a wedged Watchman dongle: Windows
// HID calls on it never return) until ReleaseFeatures(), or kFeatureHangCap at most.
std::set<std::string> hangFeatures;
int featureHanging = 0;
constexpr auto kFeatureHangCap = std::chrono::seconds(15);
// Fake dongle firmware for a test: answers each command as it's written, so the reply is there for the same
// read pass.
std::function<void(Handle&, const std::vector<uint8_t>&)> onWrite;

void Reset() {
  std::lock_guard lock(m);
  plugged.clear();
  listed.clear();
  handles.clear();
  endPass = {};
  hangOpens.clear();
  hangFeatures.clear();
  onWrite = {};
}
void ReleaseFeatures() {
  std::lock_guard lock(m);
  hangFeatures.clear();
  changed.notify_all();
}
void Hang(const std::string& prefix) {
  std::lock_guard lock(m);
  hangOpens.insert(prefix);
}
void Release() {
  std::lock_guard lock(m);
  hangOpens.clear();
  changed.notify_all();
}
// The open handle of an interface (the newest, after a replug).
Handle* Open(const std::string& path) {
  std::lock_guard lock(m);
  for (auto it = handles.rbegin(); it != handles.rend(); ++it)
    if ((*it)->path == path && !(*it)->closed) return it->get();
  return nullptr;
}
// Unplugged: gone from the list, and its open handles fail.
void Unplug(const std::string& prefix) {
  std::lock_guard lock(m);
  std::erase_if(plugged, [&](const Interface& i) { return i.path.rfind(prefix, 0) == 0; });
  for (auto& h : handles)
    if (h->path.rfind(prefix, 0) == 0) h->gone = true;
}
}  // namespace fake

extern "C" {
int HID_API_CALL hid_init() { return 0; }
hid_device_info* HID_API_CALL hid_enumerate(unsigned short vid, unsigned short pid) {
  std::lock_guard lock(fake::m);
  std::vector<const fake::Interface*> match;
  for (const auto& i : fake::plugged)
    if ((vid == 0 || i.vid == vid) && (pid == 0 || i.pid == pid)) match.push_back(&i);
  fake::listed.assign(match.size(), hid_device_info{});
  for (size_t i = 0; i < match.size(); ++i) {
    hid_device_info& d = fake::listed[i];
    d.path = const_cast<char*>(match[i]->path.c_str());
    d.vendor_id = match[i]->vid;
    d.product_id = match[i]->pid;
    d.serial_number = const_cast<wchar_t*>(match[i]->serial.c_str());
    d.product_string = const_cast<wchar_t*>(L"Doorman Dongle Pro Micro");   // board-named, matched by prefix
    d.interface_number = match[i]->number;
    d.release_number = match[i]->firmware;
    d.next = i + 1 < fake::listed.size() ? &fake::listed[i + 1] : nullptr;
  }
  return fake::listed.empty() ? nullptr : fake::listed.data();
}
void HID_API_CALL hid_free_enumeration(hid_device_info*) {}
hid_device* HID_API_CALL hid_open_path(const char* path) {
  std::unique_lock lock(fake::m);
  const auto hangs = [&] {
    return std::any_of(fake::hangOpens.begin(), fake::hangOpens.end(),
                       [&](const std::string& p) { return std::string(path).rfind(p, 0) == 0; });
  };
  if (hangs()) {
    ++fake::hanging;
    if (!fake::changed.wait_for(lock, fake::kHangCap, [&] { return !hangs(); })) fake::hangOpens.clear();
    --fake::hanging;
  }
  const bool present = std::any_of(fake::plugged.begin(), fake::plugged.end(), [&](const auto& i) { return i.path == path; });
  if (!present) return nullptr;
  fake::handles.push_back(std::make_unique<fake::Handle>());
  fake::handles.back()->path = path;
  return reinterpret_cast<hid_device*>(fake::handles.back().get());
}
void HID_API_CALL hid_close(hid_device* d) {
  std::lock_guard lock(fake::m);
  reinterpret_cast<fake::Handle*>(d)->closed = true;
}
int HID_API_CALL hid_set_nonblocking(hid_device*, int) { return 0; }
int HID_API_CALL hid_send_feature_report(hid_device* d, const unsigned char* data, size_t n) {
  std::unique_lock lock(fake::m);
  auto* h = reinterpret_cast<fake::Handle*>(d);
  const auto hangs = [&] {
    return std::any_of(fake::hangFeatures.begin(), fake::hangFeatures.end(),
                       [&](const std::string& p) { return h->path.rfind(p, 0) == 0; });
  };
  if (hangs()) {
    ++fake::featureHanging;
    if (!fake::changed.wait_for(lock, fake::kFeatureHangCap, [&] { return !hangs(); })) fake::hangFeatures.clear();
    --fake::featureHanging;
  }
  if (h->gone) return -1;
  h->written.emplace_back(data, data + n);
  return int(n);
}
int HID_API_CALL hid_get_feature_report(hid_device*, unsigned char*, size_t) { return -1; }
int HID_API_CALL hid_read(hid_device* d, unsigned char* data, size_t n) {
  std::lock_guard lock(fake::m);
  auto* h = reinterpret_cast<fake::Handle*>(d);
  if (h->gone || h->readFails) return -1;
  if (h->input.empty()) {
    if (fake::endPass) fake::endPass();
    return 0;
  }
  auto r = h->input.front();
  h->input.pop_front();
  // A queued live (0x29) or slots (0x25) reply answers the last request for its first page: it carries that
  // request's seq, taken here because the pass that reads it may have just asked again.
  // (A fake firmware's reply already carries its request's.)
  const auto asked = [&](uint8_t seq) {
    return std::any_of(h->written.begin(), h->written.end(), [&](const auto& w) { return w.size() > 3 && w[1] == r[0] && w[2] == seq; });
  };
  if (r.size() > 1 && (r[0] == 0x29 || r[0] == 0x25) && !(fake::onWrite && asked(r[1])))
    for (auto w = h->written.rbegin(); w != h->written.rend(); ++w)
      if (w->size() > 3 && (*w)[1] == r[0] && (*w)[3] == 0) { r[1] = (*w)[2]; break; }
  const size_t count = std::min(n, r.size());
  std::memcpy(data, r.data(), count);
  return int(count);
}
// Linked instead of the real hidapi's, which would read a fake handle.
const wchar_t* HID_API_CALL hid_error(hid_device*) { return L"fake error"; }
int HID_API_CALL hid_write(hid_device* d, const unsigned char* data, size_t n) {
  std::lock_guard lock(fake::m);
  auto* h = reinterpret_cast<fake::Handle*>(d);
  if (h->gone || h->writeFails) return -1;
  h->written.emplace_back(data, data + n);
  if (fake::onWrite) fake::onWrite(*h, h->written.back());
  return int(n);
}
}

namespace lh::usb {
struct UsbTransportTestAccess {
  static void Scan(UsbTransport& t) { t.ScanDoorman(); }
  static void Pump(UsbTransport& t, double now) { t.PumpDoorman(now); }
  static void AddEndpoint(UsbTransport& t, const std::string& path, const DeviceId& serial,
                          EndpointKind kind = EndpointKind::Wireless) {
    UsbTransport::Open endpoint;
    endpoint.dev = hid_open_path(path.c_str());
    endpoint.path = path;
    if (kind == EndpointKind::Wireless) endpoint.receiver = path;
    endpoint.info.ep = t.nextEp_++;
    endpoint.info.kind = kind;
    endpoint.info.serial = serial;
    t.decoder_.AddEndpoint(endpoint.info);
    t.open_.push_back(std::move(endpoint));
  }
  static void SetDeviceCheckResult(UsbTransport& t, const std::string& path, int result) {
    t.runningChecks_.at(path)->result = result;
  }
  static void AgeReceiver(UsbTransport& t) {
    auto& receiver = t.open_.front();
    if (receiver.lastData > 0) receiver.lastData -= 5;
    receiver.checkUntil -= 5;
  }
  static bool CheckingReceiver(const UsbTransport& t) { return t.open_.front().checkDevice; }
  static void AllowReceiverRetry(UsbTransport& t) { t.open_.front().nextCheck = 0; }
  // One reader pass (commands, then the dongles); ends at the first empty read.
  static void Pass(UsbTransport& t) {
    fake::endPass = [&t] { t.stop_ = true; };
    t.stop_ = false;
    t.Run();
    fake::endPass = {};
  }
  static RawCaptureWriter& Capture(UsbTransport& t) { return t.capture_; }
  static constexpr int kOpenDeadlineMs = UsbTransport::kOpenDeadlineMs;
  // The first endpoint as a Watchman device that negotiates its radio protocol.
  static void WantVersion(UsbTransport& t) { t.open_.front().wantVersion = true; }
  static void Feed(UsbTransport& t, double now, const std::vector<uint8_t>& report) {
    t.decoder_.OnReport(now, t.open_.front().info.ep, true, report.data(), report.size());
  }
  static void Wake(UsbTransport& t, double now) { t.WakeDarkDevice(t.open_.front(), now); }
  static std::vector<int> QueuedLightModes(UsbTransport& t) {
    std::lock_guard lock(t.hapticMutex_);
    std::vector<int> out;
    for (const auto& c : t.haptics_) out.push_back(c.opticalMode);
    return out;
  }
  // The reader's retry of a request with no transition packet yet; the transition arriving.
  static void Transition(UsbTransport& t, double now) {
    const uint8_t transition[30] = {0x23, 0, 3, 0, 0xe2, 1};
    t.decoder_.OnReport(now, t.open_.front().info.ep, true, transition, sizeof transition);
    t.open_.front().versionRequestTime = 0;
  }
};
}  // namespace lh::usb

namespace {
using Access = lh::usb::UsbTransportTestAccess;
namespace fs = std::filesystem;

// Made-up devices: LHR-0000A001 ... (a config for each in the fake Steam folder).
constexpr uint32_t kA1 = 0xA001, kA2 = 0xA002, kB1 = 0xB001, kB2 = 0xB002;
std::string Serial(uint32_t id) {
  char s[16];
  std::snprintf(s, sizeof s, "LHR-%08X", unsigned(id));
  return s;
}

struct Sink : lh::InputSinkBase {
  lh::usb::UsbTransport* transport = nullptr;
  std::vector<std::string> attached, detached, logs;
  int imuSamples = 0, warns = 0;
  double holdSeconds = 0;   // SetHoldCovered's time, 0 with the hold off
  double CoveredHoldSeconds() const override { return holdSeconds; }
  void OnImu(const lh::DeviceId&, const lh::ImuSample&) override { ++imuSamples; }
  void OnDeviceAttached(const lh::DeviceId& id, const std::string&) override { attached.push_back(id); }
  // SessionImpl forwards detach notifications to the transport.
  void OnDeviceDetached(const lh::DeviceId& id) override {
    detached.push_back(id);
    if (transport) transport->OnDeviceGone(id);
  }
  mutable std::mutex logMutex;   // the transport's threads log too
  std::vector<std::pair<lh::DeviceId, lh::InputReport>> inputs;
  void OnInput(const lh::DeviceId& id, const lh::InputReport& r) override {
    std::lock_guard lock(logMutex);
    inputs.emplace_back(id, r);
  }
  void OnTransportLog(lh::LogLevel level, const std::string& text) override {
    std::lock_guard lock(logMutex);
    warns += level == lh::LogLevel::Warn;
    logs.push_back(text);
  }
  size_t Count(const std::string& line) const {
    std::lock_guard lock(logMutex);
    return size_t(std::count(logs.begin(), logs.end(), line));
  }
  size_t CountContaining(const std::string& part) const {
    std::lock_guard lock(logMutex);
    return size_t(std::count_if(logs.begin(), logs.end(), [&](const auto& l) { return l.find(part) != std::string::npos; }));
  }
};

// Dongle -> host reports.
std::vector<uint8_t> Live(uint8_t active, uint8_t used = 0x3f) {   // command 0x29's reply: each slot's state
  std::vector<uint8_t> r(63);
  r[0] = 0x29;
  for (int i = 0; i < 6; ++i) r[3 + i * 10] = uint8_t(((used >> i) & 1) | (((active >> i) & 1) << 1));
  return r;
}
std::vector<uint8_t> IdentFrame(uint32_t id) {   // our tracker firmware's 'H': serial, IMU ranges, hw id
  return {'H', 1, uint8_t(id), uint8_t(id >> 8), uint8_t(id >> 16), uint8_t(id >> 24), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
}
std::vector<uint8_t> Stream(int slot, const std::vector<uint8_t>& frame) {   // one whole frame in a 0x80 report
  std::vector<uint8_t> r = {0x80, uint8_t(slot), uint8_t(frame.size() + 1), uint8_t(frame.size())};
  r.insert(r.end(), frame.begin(), frame.end());
  return r;
}
std::vector<uint8_t> Ident(int slot, uint32_t id) { return Stream(slot, IdentFrame(id)); }
std::vector<uint8_t> Info(int firmware) {   // command 0x01's reply: "OHDG", the firmware, 8 slots
  std::vector<uint8_t> r(64, 0);
  r[0] = 0x01;
  std::memcpy(r.data() + 3, "OHDG", 4);
  r[7] = uint8_t(firmware);
  r[8] = uint8_t(firmware >> 8);
  r[63] = 8;
  return r;
}
std::vector<uint8_t> Imu(int slot, uint8_t mark) {   // 'p': one IMU sample (17 bytes)
  std::vector<uint8_t> f(18, mark);
  f[0] = 'p';
  return Stream(slot, f);
}
std::vector<uint8_t> Usb(uint8_t seq, int asserts, int quietMs = 0) {   // command 0x02's reply
  std::vector<uint8_t> r(64, 0);
  r[0] = 0x02; r[1] = seq;
  r[3 + 8] = 0xE8; r[3 + 9] = 0x03;   // up 1 s
  r[3 + 38] = uint8_t(quietMs); r[3 + 39] = uint8_t(quietMs >> 8);
  r[3 + 24] = uint8_t(asserts); r[3 + 26] = 0x5A; r[3 + 27] = 0x01;   // last assert: line 346
  r[3 + 28] = 1; r[3 + 32] = 9; r[3 + 36] = 7;
  return r;
}
// Host -> dongle commands on interface 0: [0][cmd][seq][args...].
size_t Sent(const std::string& path, uint8_t cmd, std::function<bool(const std::vector<uint8_t>&)> match = {}) {
  std::lock_guard lock(fake::m);
  size_t n = 0;
  for (const auto& h : fake::handles)
    if (h->path == path)
      for (const auto& w : h->written)
        if (w.size() > 3 && w[1] == cmd && (!match || match(w))) ++n;
  return n;
}
// A radio downlink (0x21) to a slot carrying a 'P' frame (a feature report or command).
size_t Downlinks(const std::string& path, int slot) {
  return Sent(path, 0x21, [&](const auto& w) { return w[3] == slot && w[5] == 'P'; });
}
size_t PairCommands(const std::string& path, int slotArg) {
  return Sent(path, 0x24, [&](const auto& w) { return w[4] == slotArg; });
}

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

class Doorman : public testing::Test {
 protected:
  fs::path configs;
  Sink sink;
  std::unique_ptr<lh::usb::UsbTransport> transport;
  double t = 0;

  void SetUp() override {
    lh::usb::g_doormanInlineIo = true;   // what was opened and written is checked right after each pass
    lh::usb::g_doormanNoOpenThread = false;
    fake::Reset();
    configs = fs::temp_directory_path() / ("lh-doorman-dongles-test-" + std::to_string(uint64_t(Now() * 1e6)));
    for (uint32_t id : {kA1, kA2, kB1, kB2}) {   // the fake Steam config cache: no config is read over the radio
      std::string lower = Serial(id);
      std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
      fs::create_directories(configs / lower);
      std::ofstream(configs / lower / "config.json") << "{\"device_serial_number\":\"" << Serial(id) << "\"}";
    }
    lh::usb::UsbTransportOptions options;
    options.steamLighthouseConfigDir = configs.string();
    transport = std::make_unique<lh::usb::UsbTransport>(&sink, options);
    sink.transport = transport.get();
    t = Now();
  }
  void TearDown() override {
    if (transport) transport->Stop();   // null if SetUp failed
    transport.reset();
    std::error_code ec;
    fs::remove_all(configs, ec);
    fake::Reset();
  }
  // A dongle's interfaces: <name>0 .. <name>3 (slot s streams on interface s % 4).
  static void Plug(const std::string& name, const std::wstring& serial) {
    for (int i = 0; i < 4; ++i) fake::plugged.push_back({name + std::to_string(i), serial, i});
  }
  // The probe's scan, then a reader pass of the dongles, 0.3 s later than the last.
  void Step() {
    t += 0.3;
    Access::Scan(*transport);
    Access::Pump(*transport, t);
  }
  static void Queue(const std::string& path, std::vector<uint8_t> report) {
    std::lock_guard lock(fake::m);
    fake::Handle* h = fake::Open(path);
    ASSERT_NE(h, nullptr) << path << " is not open";
    h->input.push_back(std::move(report));
  }
  std::map<std::string, std::string> Slots() const {   // receiver -> device ("" none), Doorman slots only
    std::map<std::string, std::string> out;
    for (const auto& r : transport->Receivers())
      if (r.kind == "openhouse") out[r.serial] = r.connected;
    return out;
  }
  size_t EndpointsOf(const std::string& device) const {
    const auto eps = transport->Endpoints();
    return size_t(std::count_if(eps.begin(), eps.end(), [&](const auto& e) { return e.serial == device; }));
  }
  std::string ImuConfigOf(const std::string& device) const {   // the config its Imu endpoint was set up with
    for (const auto& e : transport->Endpoints())
      if (e.serial == device && e.kind == lh::usb::EndpointKind::Imu) return e.configJson;
    return "";
  }
  // `device` set up in `slot` of the dongle whose interfaces are <name>0/<name>1.
  void Connect(const std::string& name, int slot, uint32_t device, uint8_t active) {
    Queue(name + "0", Live(active));
    Step();
    Queue(name + std::to_string(slot % 4), Ident(slot, device));
    Step();
    Step();   // the slot table (Receivers) follows on the next stats refresh
  }
};

// Every interface of two dongles, interleaved and out of order.
// The scans below go through the fake hid_enumerate on Windows too (the build there lists with
// ListHid, which would see the real devices).
const bool kHidapiScan = (lh::usb::g_doormanHidapiScan = true);

std::vector<fake::Interface> Interleaved() {
  std::vector<fake::Interface> out;
  for (int i : {3, 1, 0, 2}) {
    out.push_back({"B" + std::to_string(i), L"TESTB", i});
    out.push_back({"A" + std::to_string(i), L"TESTA", i});
  }
  return out;
}

TEST(DoormanFind, InterfacesAreGroupedBySerialWhateverTheOrder) {
  fake::Reset();
  fake::plugged = Interleaved();
  std::map<std::string, int> shared;
  const auto found = lh::usb::ScanDoormanDongles(&shared);
  ASSERT_EQ(found.size(), 2u);
  EXPECT_EQ(found[0].serial, "OHDG-TESTA");
  EXPECT_EQ(found[0].paths, (std::array<std::string, 5>{"A0", "A1", "A2", "A3", ""}));
  EXPECT_EQ(found[1].serial, "OHDG-TESTB");
  EXPECT_EQ(found[1].paths, (std::array<std::string, 5>{"B0", "B1", "B2", "B3", ""}));
  EXPECT_TRUE(shared.empty());
  fake::Reset();
}

TEST(DoormanFind, FiveInterfacesFromFirmware002B) {
  fake::Reset();
  // A five-interface dongle waits for its fifth; a four-interface one never needs it.
  for (int i = 0; i < 4; ++i) fake::plugged.push_back({"N" + std::to_string(i), L"NEW", i, 0x002B});
  for (int i = 0; i < 4; ++i) fake::plugged.push_back({"O" + std::to_string(i), L"OLD", i, 0x002A});
  auto found = lh::usb::ScanDoormanDongles(nullptr);
  ASSERT_EQ(found.size(), 1u);
  EXPECT_EQ(found[0].serial, "OHDG-OLD");
  fake::plugged.push_back({"N4", L"NEW", 4, 0x002B});
  found = lh::usb::ScanDoormanDongles(nullptr);
  ASSERT_EQ(found.size(), 2u);
  EXPECT_EQ(found[0].serial, "OHDG-NEW");
  EXPECT_EQ(found[0].paths, (std::array<std::string, 5>{"N0", "N1", "N2", "N3", "N4"}));
  fake::Reset();
}

TEST(DoormanFind, SharedOrMissingSerialsAreNotGuessed) {
  fake::Reset();
  // Two dongles without a serial, two with the same one; one with an interface not listed yet waits.
  for (const char* name : {"E", "F"}) for (int i = 0; i < 4; ++i) fake::plugged.push_back({name + std::to_string(i), L"", i});
  for (const char* name : {"T", "U"}) for (int i = 0; i < 4; ++i) fake::plugged.push_back({name + std::to_string(i), L"TWIN", i});
  for (int i = 0; i < 3; ++i) fake::plugged.push_back({"L" + std::to_string(i), L"LATE", i});
  for (int i = 0; i < 4; ++i) fake::plugged.push_back({"A" + std::to_string(i), L"TESTA", i});
  std::map<std::string, int> shared;
  const auto found = lh::usb::ScanDoormanDongles(&shared);
  ASSERT_EQ(found.size(), 1u);
  EXPECT_EQ(found[0].serial, "OHDG-TESTA");
  EXPECT_EQ(shared, (std::map<std::string, int>{{"OHDG-", 2}, {"OHDG-TWIN", 2}}));
  fake::Reset();
}

// What ListHid gives on Windows: no device asked, the product string and version as Windows kept
// them at plug-in. A dongle that stopped answering string requests is listed all the same.
lh::usb::HidEntry Listed(const std::string& path, const std::wstring& serial, int iface, uint16_t release,
                         const std::wstring& product = L"Doorman Dongle Pro Micro") {
  lh::usb::HidEntry e;
  e.path = path;
  e.vid = 0x6767;
  e.pid = 0x0727;
  e.iface = iface;
  e.serial = serial;
  e.release = release;
  e.product = product;
  return e;
}

TEST(DoormanFind, FromAListingWithoutDeviceIo) {
  std::vector<lh::usb::HidEntry> list;
  for (int i : {4, 2, 0, 3, 1}) list.push_back(Listed("N" + std::to_string(i), L"NEW", i, 0x0030));
  for (int i : {1, 3, 0, 2}) list.push_back(Listed("O" + std::to_string(i), L"OLD", i, 0x002A));
  // Product string not kept (empty): its USB id is the Doorman's own, so it's taken.
  for (int i = 0; i < 4; ++i) list.push_back(Listed("Q" + std::to_string(i), L"QUIET", i, 0x002A, L""));
  // Another product on the same USB id, and another PID: left out.
  for (int i = 0; i < 4; ++i) list.push_back(Listed("X" + std::to_string(i), L"OTHER", i, 0x002A, L"Some Gadget"));
  list.push_back(Listed("P0", L"PID", 0, 0x002A));
  list.back().pid = 0x0728;
  std::map<std::string, int> shared;
  const auto found = lh::usb::FindDoormanDongles(list, &shared);
  ASSERT_EQ(found.size(), 3u);
  EXPECT_EQ(found[0].serial, "OHDG-NEW");
  EXPECT_EQ(found[0].paths, (std::array<std::string, 5>{"N0", "N1", "N2", "N3", "N4"}));
  EXPECT_EQ(found[1].serial, "OHDG-OLD");
  EXPECT_EQ(found[1].paths, (std::array<std::string, 5>{"O0", "O1", "O2", "O3", ""}));
  EXPECT_EQ(found[2].serial, "OHDG-QUIET");
  EXPECT_TRUE(shared.empty());
}

TEST(DoormanFind, AListingWithoutTheVersionTakesTheInterfacesListed) {
  // Version unknown (0): five interfaces when a fifth is listed, four otherwise.
  std::vector<lh::usb::HidEntry> list;
  for (int i = 0; i < 5; ++i) list.push_back(Listed("U" + std::to_string(i), L"FIVE", i, 0));
  for (int i = 0; i < 4; ++i) list.push_back(Listed("V" + std::to_string(i), L"FOUR", i, 0));
  const auto found = lh::usb::FindDoormanDongles(list, nullptr);
  ASSERT_EQ(found.size(), 2u);
  EXPECT_EQ(found[0].paths, (std::array<std::string, 5>{"U0", "U1", "U2", "U3", "U4"}));
  EXPECT_EQ(found[1].paths, (std::array<std::string, 5>{"V0", "V1", "V2", "V3", ""}));
}

TEST(DoormanFind, FromFirmware005AItTakesTheInterfacesListed) {
  // Compatibility mode lists two interfaces, the USB fail-safe one; three or four are still being listed.
  std::vector<lh::usb::HidEntry> list;
  for (int i = 0; i < 2; ++i) list.push_back(Listed("C" + std::to_string(i), L"COMPAT", i, 0x005A));
  list.push_back(Listed("S0", L"SAFE", 0, 0x005A));
  for (int i = 0; i < 4; ++i) list.push_back(Listed("L" + std::to_string(i), L"LISTING", i, 0x005A));
  const auto found = lh::usb::FindDoormanDongles(list, nullptr);
  ASSERT_EQ(found.size(), 2u);
  EXPECT_EQ(found[0].serial, "OHDG-COMPAT");
  EXPECT_EQ(found[0].paths, (std::array<std::string, 5>{"C0", "C1", "", "", ""}));
  EXPECT_EQ(found[1].serial, "OHDG-SAFE");
  EXPECT_EQ(found[1].paths, (std::array<std::string, 5>{"S0", "", "", "", ""}));
}

TEST_F(Doorman, TwoDonglesEnumeratedInterleavedEachReadItsOwnSlots) {
  fake::plugged = Interleaved();
  Step();
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTA opened"), 1u);
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTB opened"), 1u);
  ASSERT_NE(fake::Open("A1"), nullptr);
  ASSERT_NE(fake::Open("B1"), nullptr);
  Queue("A0", Live(0b10));
  Queue("B0", Live(0b10));
  Step();
  Queue("A1", Ident(1, kA1));   // slot 1's stream comes on each dongle's own interface 1
  Queue("B1", Ident(1, kB1));
  Step();
  Step();
  EXPECT_EQ(sink.Count(Serial(kA1) + ": connected on Doorman Dongle OHDG-TESTA slot 1"), 1u);
  EXPECT_EQ(sink.Count(Serial(kB1) + ": connected on Doorman Dongle OHDG-TESTB slot 1"), 1u);
  const auto slots = Slots();
  EXPECT_EQ(slots.size(), 16u);   // eight per dongle
  EXPECT_EQ(slots.at("OHDG-TESTA/1"), Serial(kA1));
  EXPECT_EQ(slots.at("OHDG-TESTB/1"), Serial(kB1));
}

TEST_F(Doorman, EmptySlotsOfEveryDongleAreOfferedBeforePairedOnes) {
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Step();
  Queue("A0", Live(0, 0b111111));   // A: slots 0-5 paired, 6 and 7 free
  Queue("B0", Live(0, 0b000001));   // B: slot 0 paired
  Step();
  Step();
  std::vector<std::string> order;
  for (const auto& r : transport->Receivers()) order.push_back(r.serial + (r.paired ? "*" : ""));
  ASSERT_EQ(order.size(), 16u);
  EXPECT_EQ(std::vector<std::string>(order.begin(), order.begin() + 9),
            (std::vector<std::string>{"OHDG-TESTA/6", "OHDG-TESTA/7", "OHDG-TESTB/1", "OHDG-TESTB/2", "OHDG-TESTB/3",
                                      "OHDG-TESTB/4", "OHDG-TESTB/5", "OHDG-TESTB/6", "OHDG-TESTB/7"}));
  EXPECT_EQ(order[9], "OHDG-TESTA/0*");
  EXPECT_EQ(order.back(), "OHDG-TESTB/0*");
}

TEST_F(Doorman, ADongleOpensOnceEveryInterfaceIsListedAndEachSlotStreamsOnItsOwn) {
  for (int i = 0; i < 3; ++i) fake::plugged.push_back({"A" + std::to_string(i), L"TESTA", i});
  Step();
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTA opened"), 0u);   // interface 3 isn't listed yet
  fake::plugged.push_back({"A3", L"TESTA", 3});
  Step();
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTA opened"), 1u);
  Connect("A", 3, kA1, 0b1000);   // slot 3 on interface 3
  Connect("A", 6, kA2, 0b1001000);   // slot 6 on interface 2
  EXPECT_EQ(sink.Count(Serial(kA1) + ": connected on Doorman Dongle OHDG-TESTA slot 3"), 1u);
  EXPECT_EQ(sink.Count(Serial(kA2) + ": connected on Doorman Dongle OHDG-TESTA slot 6"), 1u);
}

// A main firmware whose radio answered 'u' 3 (an EOZ glove) sends its mapped input as
// 't' 2 [record], read like a wired 0x0900; 't' 0 / 1 are its 'Q' / 'n', and 't' [kind] alone sets the mode.
TEST_F(Doorman, MappedInputFromTFramesIsInput) {
  Plug("A", L"TESTA");
  Step();
  Connect("A", 1, kA1, 0b10);
  std::vector<uint8_t> record(25);
  for (int i = 0; i < 25; ++i) record[size_t(i)] = uint8_t(0x30 + i);
  std::vector<uint8_t> mapped = {'t', 2};
  mapped.insert(mapped.end(), record.begin(), record.end());
  std::vector<uint8_t> asQ(18, 0);
  asQ[0] = 't';
  asQ[1] = 0;
  asQ[2] = 0x01;                               // wired buttons bit 0: trigger
  Queue("A1", Stream(1, {'t', 2}));
  Queue("A1", Stream(1, mapped));
  Queue("A1", Stream(1, asQ));
  Step();
  std::lock_guard lock(sink.logMutex);
  ASSERT_EQ(sink.inputs.size(), 2u);
  EXPECT_EQ(sink.inputs[0].first, Serial(kA1));
  EXPECT_EQ(sink.inputs[0].second.format, lh::InputFormat::Raw);
  EXPECT_EQ(sink.inputs[0].second.raw, record);
  EXPECT_NE(sink.inputs[1].second.format, lh::InputFormat::Raw);
  EXPECT_TRUE(sink.inputs[1].second.hasButtons);
  EXPECT_EQ(sink.inputs[1].second.buttons & 0x01, 0x01);
}

TEST_F(Doorman, EmptySerialDongleWorksAlone) {
  Plug("E", L"");
  Step();
  Connect("E", 1, kA1, 0b10);
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG- opened"), 1u);
  EXPECT_EQ(Slots().at("OHDG-/1"), Serial(kA1));
  ASSERT_TRUE(transport->SetPairing("OHDG-/2", 5000));
  Step();
  EXPECT_EQ(PairCommands("E0", 3), 1u);
}

TEST_F(Doorman, DonglesThatCantBeToldApartAreNotOpened) {
  Plug("E", L"");
  Plug("F", L"");
  Plug("T", L"TWIN");
  Plug("U", L"TWIN");
  Plug("A", L"TESTA");
  Step();
  Step();
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTA opened"), 1u);
  EXPECT_EQ(sink.CountContaining("Doorman Dongle OHDG"), 1u);
  EXPECT_EQ(sink.Count("2 Doorman Dongles share the name OHDG- (the same USB serial): their interfaces can't be told "
                       "apart, so none of them is used"), 1u);   // warned once, not on every scan
  EXPECT_EQ(sink.Count("2 Doorman Dongles share the name OHDG-TWIN (the same USB serial): their interfaces can't be "
                       "told apart, so none of them is used"), 1u);
  for (const char* path : {"E0", "E1", "F0", "F1", "T0", "T1", "U0", "U1"}) EXPECT_EQ(fake::Open(path), nullptr) << path;
  // One of the twins goes: the other is unambiguous now.
  fake::Unplug("U");
  Step();
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TWIN opened"), 1u);
  EXPECT_NE(fake::Open("T1"), nullptr);
}

// A planner fed reports: `loss[d][k]` for dongle d, every channel of its home in use unless in `off[d]`.
struct PlannerRun {
  lh::usb::DoormanHomePlanner planner;
  std::vector<std::string> serials{"A", "B"};
  double t = 0;
  std::vector<uint16_t> homes = planner.Homes(serials, 0);
  std::vector<std::string> changes;
  void Run(double seconds, const std::vector<std::array<uint8_t, 16>>& loss, const std::vector<uint16_t>& off = {}) {
    for (double end = t + seconds; t < end; t += 2) {
      for (size_t d = 0; d < serials.size(); ++d)
        planner.Observe(serials[d], uint16_t(homes[d] & ~(d < off.size() ? off[d] : 0)), loss[d], t);
      homes = planner.Homes(serials, t);
      if (!planner.Change().empty()) changes.push_back(planner.Change());
    }
  }
};
std::array<uint8_t, 16> Flat(uint8_t pct) { std::array<uint8_t, 16> a; a.fill(pct); return a; }

TEST(DoormanHomesPlan, ADongleShortOfGoodChannelsTakesTheChannelAtTheBorder) {
  PlannerRun r;
  ASSERT_EQ(r.homes, (std::vector<uint16_t>{0x00FF, 0xFF00}));
  // Wi-Fi on A's lower channels: A switched off 0-4 and has 3 good ones left; B is clean.
  r.Run(60, {Flat(3), Flat(3)}, {0x001F, 0});
  ASSERT_FALSE(r.changes.empty());
  // A takes B's channel next to its own (8): the homes stay two blocks
  EXPECT_EQ(r.homes, (std::vector<uint16_t>{0x01FF, 0xFE00}));
  EXPECT_EQ(r.changes.size(), 1u);                 // with 4 good channels again, A is fine
  const auto settled = r.homes;
  r.Run(120, {Flat(3), Flat(3)}, {0x001F, 0});
  EXPECT_EQ(r.changes.size(), 1u);
  EXPECT_EQ(r.homes, settled);
}

TEST(DoormanHomesPlan, NothingMovesWhenEveryDongleHasEnoughOrLossIsEverywhere) {
  PlannerRun fine;
  fine.Run(120, {Flat(2), Flat(5)});
  EXPECT_TRUE(fine.changes.empty());
  EXPECT_EQ(fine.homes, (std::vector<uint16_t>{0x00FF, 0xFF00}));
  PlannerRun full;   // a full link loses on every channel alike: more channels won't help
  full.Run(120, {Flat(30), Flat(2)}, {0x0003, 0});
  EXPECT_TRUE(full.changes.empty());
}

TEST(DoormanHomesPlan, OneDongleFarAwayLosingEverywhereIsNotShortOfChannels) {
  PlannerRun r;   // A's devices are across the room: 15 % on every channel, none worse than the rest
  r.Run(120, {Flat(15), Flat(2)});
  EXPECT_TRUE(r.changes.empty());
}

TEST(DoormanHomesPlan, OneTwoThreeAndMoreDongles) {
  EXPECT_EQ(lh::usb::DoormanHomes(0, false), (std::vector<uint16_t>{}));
  EXPECT_EQ(lh::usb::DoormanHomes(1, false), (std::vector<uint16_t>{0xFFFF}));
  EXPECT_EQ(lh::usb::DoormanHomes(2, false), (std::vector<uint16_t>{0x00FF, 0xFF00}));
  EXPECT_EQ(lh::usb::DoormanHomes(3, false), (std::vector<uint16_t>{0x001F, 0x03E0, 0xFC00}));
  EXPECT_EQ(lh::usb::DoormanHomes(4, false), (std::vector<uint16_t>{0x001F, 0x03E0, 0xFC00, 0x001F}));
  EXPECT_EQ(lh::usb::DoormanHomes(3, true), (std::vector<uint16_t>{0x001F, 0x03E0, 0xFC00}));
  EXPECT_EQ(lh::usb::DoormanHomes(4, true), (std::vector<uint16_t>{0x000F, 0x00F0, 0x0F00, 0xF000}));
  EXPECT_EQ(lh::usb::DoormanHomes(5, true), (std::vector<uint16_t>{0x000F, 0x00F0, 0x0F00, 0xF000, 0x000F}));
  for (int n = 2; n <= 4; ++n) {   // every channel used, none twice, at least 4 each
    uint16_t all = 0;
    for (uint16_t h : lh::usb::DoormanHomes(n, n == 4)) {
      EXPECT_EQ(all & h, 0);
      all |= h;
      EXPECT_GE(lh::usb::DoormanPopcount(h), 4);
    }
    EXPECT_EQ(all, 0xFFFF);
  }
}

// The home (0x36) last sent on a dongle's command interface, or -1.
int LastHome(const std::string& path) {
  std::lock_guard lock(fake::m);
  int home = -1;
  for (const auto& h : fake::handles)
    if (h->path == path)
      for (const auto& w : h->written)
        if (w.size() > 4 && w[1] == 0x36) home = w[3] | w[4] << 8;
  return home;
}

TEST_F(Doorman, TwoDonglesSplitTheChannelsAndOneLeftGetsThemAllBack) {
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Step();
  EXPECT_EQ(LastHome("A0"), -1);   // not before its firmware is known
  Queue("A0", Info(0x0030));
  Queue("B0", Info(0x0030));
  Step();
  Step();
  EXPECT_EQ(LastHome("A0"), 0xFFFF);   // no devices yet: nothing to split
  EXPECT_EQ(LastHome("B0"), 0xFFFF);
  Connect("A", 0, kA1, 0b1);
  EXPECT_EQ(LastHome("A0"), 0xFFFF);   // the only one carrying a device
  Connect("B", 0, kB1, 0b1);
  Step();
  EXPECT_EQ(LastHome("A0"), 0x00FF);
  EXPECT_EQ(LastHome("B0"), 0xFF00);
  EXPECT_EQ(sink.Count("2 Doorman Dongles: radio channels split between them"), 1u);
  EXPECT_EQ(Sent("A0", 0x36), 2u);   // all 16, then its half: told once each, not every pass

  fake::Unplug("A");
  Step();
  Step();
  EXPECT_EQ(LastHome("B0"), 0xFFFF);
}

// Dongles whose firmware can share the channels out over the air (it answers the home in use) get channels of their own
// too, from the start (upstream issue 330), and are told how many here did: they share only with other PCs' then.
// Channels the user picks are fixed.
TEST_F(Doorman, DonglesThatShareTheChannelsGetTheirOwnUntilThen) {
  const auto own = [](const std::string& path) {
    std::lock_guard lock(fake::m);
    int n = -1;
    for (const auto& h : fake::handles)
      if (h->path == path)
        for (const auto& w : h->written)
          if (w.size() > 5 && w[1] == 0x36) n = w[5];
    return n;
  };
  const auto home = [](uint8_t lo, uint8_t hi) {
    std::vector<uint8_t> r(64, 0);
    r[0] = 0x36; r[1] = 1; r[3] = r[4] = 0xFF; r[9] = lo; r[10] = hi;
    return r;
  };
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Step();
  Queue("A0", Info(0x005D));
  Queue("B0", Info(0x005D));
  Step();
  Step();
  Queue("A0", home(0xFF, 0xFF));
  Queue("B0", home(0x55, 0x55));
  Step();
  Connect("A", 0, kA1, 0b1);
  Connect("B", 0, kB1, 0b1);
  Step();
  EXPECT_EQ(LastHome("A0"), 0x00FF);
  EXPECT_EQ(LastHome("B0"), 0xFF00);
  EXPECT_EQ(own("A0"), 2);
  EXPECT_EQ(own("B0"), 2);
  EXPECT_EQ(sink.CountContaining("radio channels split between them"), 1u);

  lh::DoormanChannelPolicy policy;
  policy.globalBlacklist = 0x000F;
  transport->SetDoormanChannelPolicy(policy);
  Step();
  Step();
  EXPECT_EQ(own("A0"), 0);
  EXPECT_EQ(own("B0"), 0);
  EXPECT_EQ(LastHome("A0") & 0x000F, 0);   // the user's choice wins
  EXPECT_EQ(LastHome("B0") & 0x000F, 0);
  EXPECT_EQ(LastHome("A0") & LastHome("B0"), 0);
}

TEST_F(Doorman, ADongleTooOldForItsShareKeepsAllChannelsAndIsReported) {
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Plug("C", L"TESTC");
  Step();
  Queue("A0", Info(0x0030));
  Queue("B0", Info(0x002F));   // takes homes of 8 or more, not 5
  Queue("C0", Info(0x0030));
  Step();
  Connect("A", 0, kA1, 0b1);
  Connect("B", 0, kB1, 0b1);
  Connect("C", 0, kA2, 0b1);
  Step();
  EXPECT_EQ(LastHome("A0"), 0x001F);
  EXPECT_EQ(LastHome("B0"), 0xFFFF);
  EXPECT_EQ(LastHome("C0"), 0xFC00);
  EXPECT_EQ(sink.CountContaining("Doorman Dongle OHDG-TESTB: its firmware can't take its share"), 1u);
}

TEST_F(Doorman, FourDonglesGetFourChannelsEachOnlyFrom003A) {
  lh::DoormanChannelPolicy policy;
  policy.fourWaySplit = true;   // opt-in
  transport->SetDoormanChannelPolicy(policy);
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Plug("C", L"TESTC");
  Plug("D", L"TESTD");
  Step();
  Queue("A0", Info(0x003A));
  Queue("B0", Info(0x003A));
  Queue("C0", Info(0x0039));   // takes homes of 5 or more, not 4
  Queue("D0", Info(0x003A));
  Step();
  Connect("A", 0, kA1, 0b1);
  Connect("B", 0, kB1, 0b1);
  Connect("C", 0, kA2, 0b1);
  Connect("D", 0, kB2, 0b1);
  Step();
  EXPECT_EQ(LastHome("A0"), 0x000F);
  EXPECT_EQ(LastHome("B0"), 0x00F0);
  EXPECT_EQ(LastHome("C0"), 0xFFFF);
  EXPECT_EQ(LastHome("D0"), 0xF000);
  EXPECT_EQ(sink.CountContaining("Doorman Dongle OHDG-TESTC: its firmware can't take its share"), 1u);
  EXPECT_EQ(sink.CountContaining("more than"), 0u);
}

TEST(DoormanHomesPlan, GlobalBlacklistAppliesToSingleAndMultiDongles) {
  lh::usb::DoormanHomePlanner planner;
  lh::DoormanChannelPolicy policy;
  policy.globalBlacklist = 0x000F;  // block lowest 4 hop channels (2404..2419 MHz, Wi-Fi ch 1)
  planner.SetPolicy(policy);

  // Single dongle gets all 12 clean channels (no blacklisted bits).
  const auto one = planner.Homes({"A"}, 0);
  ASSERT_EQ(one.size(), 1u);
  EXPECT_EQ(one[0], 0xFFF0);

  // Two dongles split the 12 clean channels 6 + 6, disjoint, no blacklisted bits.
  const auto two = planner.Homes({"A", "B"}, 1);
  ASSERT_EQ(two.size(), 2u);
  EXPECT_EQ(two[0] & 0x000F, 0);
  EXPECT_EQ(two[1] & 0x000F, 0);
  EXPECT_EQ(two[0] & two[1], 0);
  EXPECT_EQ(lh::usb::DoormanPopcount(two[0]), 6);
  EXPECT_EQ(lh::usb::DoormanPopcount(two[1]), 6);
  EXPECT_EQ(two[0] | two[1], 0xFFF0);

  // Three dongles with only 12 clean channels (< 15) still stay strictly outside the blacklist.
  const auto three = planner.Homes({"A", "B", "C"}, 2);
  ASSERT_EQ(three.size(), 3u);
  for (uint16_t h : three) {
    EXPECT_EQ(h & 0x000F, 0);
    EXPECT_GE(lh::usb::DoormanPopcount(h), 5);
  }

  // With the four-way split they get 4 + 4 + 4, disjoint, outside the blacklist.
  policy.fourWaySplit = true;
  planner.SetPolicy(policy);
  const auto four = planner.Homes({"A", "B", "C"}, 3);
  ASSERT_EQ(four.size(), 3u);
  uint16_t all = 0;
  for (uint16_t h : four) {
    EXPECT_EQ(h & 0x000F, 0);
    EXPECT_EQ(all & h, 0);
    EXPECT_EQ(lh::usb::DoormanPopcount(h), 4);
    all |= h;
  }
  EXPECT_EQ(all, 0xFFF0);
}

TEST(DoormanHomesPlan, PerDongleWhitelistPinsAndLeavesRemainingForAuto) {
  lh::usb::DoormanHomePlanner planner;
  lh::DoormanChannelPolicy policy;
  policy.dongles["A"] = {lh::DoormanChannelPolicy::Mode::Whitelist, 0xFC00};  // 6 upper channels
  planner.SetPolicy(policy);

  const auto homes = planner.Homes({"A", "B"}, 0);
  ASSERT_EQ(homes.size(), 2u);
  EXPECT_EQ(homes[0], 0xFC00);
  EXPECT_EQ(homes[1], 0x03FF);  // remaining 10 channels, disjoint from A

  // Even if A reports bad channels, a whitelisted dongle is pinned and never rebalanced.
  for (double t = 10; t < 80; t += 2) {
    planner.Observe("A", uint16_t(0xFC00 & ~0x7000), Flat(3), t);
    planner.Observe("B", 0x03FF, Flat(3), t);
    const auto h = planner.Homes({"A", "B"}, t);
    EXPECT_EQ(h[0], 0xFC00);
    EXPECT_EQ(h[1], 0x03FF);
  }
}

TEST(DoormanHomesPlan, RebalanceNeverIntroducesBlacklistedChannels) {
  lh::usb::DoormanHomePlanner planner;
  lh::DoormanChannelPolicy policy;
  policy.globalBlacklist = 0x000F;  // 2404..2419 MHz blocked
  planner.SetPolicy(policy);

  auto homes = planner.Homes({"A", "B"}, 0);  // 6 + 6 across 0xFFF0
  ASSERT_EQ(homes, (std::vector<uint16_t>{0x03F0, 0xFC00}));
  // A loses 3 of its 6 channels -> 3 good (< 4); B has 6 good (> 4).
  for (double t = 10; t < 70; t += 2) {
    planner.Observe("A", uint16_t(homes[0] & ~0x0070), Flat(3), t);
    planner.Observe("B", homes[1], Flat(3), t);
    homes = planner.Homes({"A", "B"}, t);
  }
  EXPECT_EQ(homes[0] & 0x000F, 0);
  EXPECT_EQ(homes[1] & 0x000F, 0);
  EXPECT_EQ(homes[0] & homes[1], 0);
  EXPECT_EQ(homes[0], 0x07F0);  // A took B's channel at the border
  EXPECT_EQ(homes[1], 0xF800);
}

// Two dongles side by side deafen each other on neighbouring channels: swaps move the border between their
// homes, never interleave them (the report: 00FF/FF00 became 21DD/DE22 and loss rose to 30-40%).
TEST(DoormanHomesPlan, SwapsKeepHomesApart) {
  lh::usb::DoormanHomePlanner planner;
  auto homes = planner.Homes({"A", "B"}, 0);
  ASSERT_EQ(homes, (std::vector<uint16_t>{0x00FF, 0xFF00}));
  // A loses channels in the middle of its block, B has all good: A takes some of B's
  for (double t = 10; t < 400; t += 2) {
    planner.Observe("A", uint16_t(homes[0] & ~0x007C), Flat(3), t);
    planner.Observe("B", homes[1], Flat(3), t);
    homes = planner.Homes({"A", "B"}, t);
  }
  EXPECT_EQ(homes[0] & homes[1], 0);
  int neighbours = 0;
  for (int k = 0; k + 1 < 16; ++k)
    neighbours += (((homes[0] >> k) & 1) && ((homes[1] >> (k + 1)) & 1)) + (((homes[1] >> k) & 1) && ((homes[0] >> (k + 1)) & 1));
  EXPECT_LE(neighbours, 1) << std::hex << homes[0] << " " << homes[1];
  EXPECT_NE(homes[0] & 0xFF00, 0);  // A did get some of B's channels
}

TEST(DoormanHomesPlan, InvalidPolicyBelowFiveChannelsFallsBackSafely) {
  lh::usb::DoormanHomePlanner planner;
  lh::DoormanChannelPolicy policy;
  policy.globalBlacklist = 0xFFF0;  // leaves only 4 channels (< 5)
  planner.SetPolicy(policy);
  const auto h1 = planner.Homes({"A"}, 0);
  EXPECT_EQ(h1, (std::vector<uint16_t>{0xFFFF}));
  EXPECT_FALSE(planner.Change().empty());

  lh::DoormanChannelPolicy wl;
  wl.dongles["A"] = {lh::DoormanChannelPolicy::Mode::Whitelist, 0x0007};  // only 3 channels
  planner.SetPolicy(wl);
  const auto h2 = planner.Homes({"A"}, 1);
  EXPECT_EQ(h2, (std::vector<uint16_t>{0xFFFF}));
}

TEST(DoormanHomesPlan, HopTuningLockManualFreezesRebalanceAndTuningOnlyKeepsHome) {
  lh::usb::DoormanHomePlanner planner;
  auto homes = planner.Homes({"A", "B"}, 0);
  ASSERT_EQ(homes, (std::vector<uint16_t>{0x00FF, 0xFF00}));

  // Enabling lockManual does not reset homes and prevents multi-dongle rebalancing.
  lh::DoormanChannelPolicy locked;
  locked.tuning.lockManual = true;
  planner.SetPolicy(locked);
  EXPECT_EQ(planner.Homes({"A", "B"}, 1), homes);
  EXPECT_TRUE(planner.Change().empty());
  for (double t = 10; t < 70; t += 2) {
    planner.Observe("A", uint16_t(0x00FF & ~0x001F), Flat(3), t);  // only 3 good channels left
    planner.Observe("B", 0xFF00, Flat(3), t);
    EXPECT_EQ(planner.Homes({"A", "B"}, t), homes);
    EXPECT_TRUE(planner.Change().empty());
  }
}

std::vector<uint8_t> LastTuning(const std::string& path) {
  std::lock_guard lock(fake::m);
  std::vector<uint8_t> out;
  for (const auto& h : fake::handles)
    if (h->path == path)
      for (const auto& w : h->written)
        if (w.size() > 6 && w[1] == 0x30) out.assign(w.begin() + 3, w.begin() + 7);
  return out;
}

TEST_F(Doorman, HopTuningSentOnFw0034AndWarnsOnceOnOlderFw) {
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Step();
  Queue("A0", Info(0x0034));
  Queue("B0", Info(0x0032));
  Step();
  Step();
  EXPECT_EQ(Sent("A0", 0x30), 1u);
  EXPECT_EQ(LastTuning("A0"), (std::vector<uint8_t>{8, 0xFF, 20, 0x80}));
  EXPECT_EQ(Sent("B0", 0x30), 0u);
  EXPECT_EQ(sink.CountContaining("firmware 0x0034+"), 0u);

  const size_t homeBefore = Sent("A0", 0x36);
  lh::DoormanChannelPolicy policy;
  policy.tuning.badPct = 5;
  policy.tuning.minOn = 6;
  policy.tuning.everywherePct = 25;
  policy.tuning.lowerQuartile = true;
  policy.tuning.lockManual = true;
  transport->SetDoormanChannelPolicy(policy);
  Step();
  EXPECT_EQ(Sent("A0", 0x30), 2u);
  EXPECT_EQ(LastTuning("A0"), (std::vector<uint8_t>{5, 6, 25, 0x83}));
  EXPECT_EQ(Sent("A0", 0x36), homeBefore) << "tuning-only update must not reset home channels";
  EXPECT_EQ(Sent("B0", 0x30), 0u);
  EXPECT_EQ(sink.CountContaining("firmware 0x0034+"), 1u);

  // Another tuning change updates A again without repeating the old-firmware warning for B.
  policy.tuning.badPct = 4;
  transport->SetDoormanChannelPolicy(policy);
  Step();
  EXPECT_EQ(Sent("A0", 0x30), 3u);
  EXPECT_EQ(LastTuning("A0"), (std::vector<uint8_t>{4, 6, 25, 0x83}));
  EXPECT_EQ(sink.CountContaining("firmware 0x0034+"), 1u);
}

TEST_F(Doorman, ChannelPolicyAppliesLiveAndSingleDonglePollsChannels) {
  Plug("A", L"TESTA");
  Step();
  Queue("A0", Info(0x0032));
  Step();
  Connect("A", 0, kA1, 0b1);
  Step();
  EXPECT_EQ(LastHome("A0"), 0xFFFF);
  EXPECT_GE(Sent("A0", 0x27), 1u);  // single dongle now polls cmd 0x27 for channel diagnostics

  // Apply a blacklist live: cmd 0x36 is sent immediately on the next reader pass.
  lh::DoormanChannelPolicy policy;
  policy.globalBlacklist = 0x000F;
  transport->SetDoormanChannelPolicy(policy);
  Step();
  EXPECT_EQ(LastHome("A0"), 0xFFF0);

  // Switch to a per-dongle whitelist live.
  policy.dongles["OHDG-TESTA"] = {lh::DoormanChannelPolicy::Mode::Whitelist, 0xFC00};
  transport->SetDoormanChannelPolicy(policy);
  Step();
  EXPECT_EQ(LastHome("A0"), 0xFC00);
}

TEST_F(Doorman, UnplugOneOfTwoKeepsTheOtherAndReplugReopensIt) {
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Step();
  Connect("A", 0, kA1, 0b1);
  Connect("B", 0, kB1, 0b1);
  ASSERT_EQ(sink.attached, (std::vector<std::string>{Serial(kA1), Serial(kB1)}));

  fake::Unplug("A");
  Step();
  EXPECT_EQ(sink.detached, (std::vector<std::string>{Serial(kA1)}));
  EXPECT_EQ(sink.Count(Serial(kA1) + ": disconnected from Doorman Dongle OHDG-TESTA slot 0"), 1u);
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTA closed"), 1u);
  auto slots = Slots();
  EXPECT_EQ(slots.size(), 8u);
  EXPECT_EQ(slots.at("OHDG-TESTB/0"), Serial(kB1));
  EXPECT_FALSE(transport->SetPairing("OHDG-TESTA", 5000));
  EXPECT_EQ(EndpointsOf(Serial(kA1)), 0u);
  EXPECT_EQ(EndpointsOf(Serial(kB1)), 3u);
  // B carries on: its data is read, its device takes commands.
  Queue("B0", Imu(0, 1));
  transport->Haptic(Serial(kB1), 160, 1.0, 0.01);
  Access::Pass(*transport);
  EXPECT_EQ(Downlinks("B0", 0), 1u);
  EXPECT_TRUE(fake::Open("B0")->input.empty());

  // Back: opened again, as a new dongle (its devices identify again).
  Plug("A", L"TESTA");
  for (int i = 0; i < 8 && !fake::Open("A0"); ++i) Step();   // at most one open attempt every 2 s, as before
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTA opened"), 2u);
  Connect("A", 0, kA1, 0b1);
  EXPECT_EQ(sink.Count(Serial(kA1) + ": connected on Doorman Dongle OHDG-TESTA slot 0"), 2u);
  EXPECT_EQ(Slots().at("OHDG-TESTA/0"), Serial(kA1));
  EXPECT_EQ(EndpointsOf(Serial(kA1)), 3u);
}

TEST_F(Doorman, SameDeviceOnTwoDonglesIsSetUpOnce) {
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Step();
  Connect("A", 0, kA1, 0b1);
  const auto before = transport->Endpoints();
  // The same tracker shows up on B (paired to both, B's slot still active).
  Connect("B", 2, kA1, 0b100);
  Step();
  Step();
  const std::string duplicate =
      Serial(kA1) + ": also on Doorman Dongle OHDG-TESTB slot 2; kept on Doorman Dongle OHDG-TESTA slot 0";
  EXPECT_EQ(sink.Count(duplicate), 1u);   // once, not on every pass
  EXPECT_EQ(sink.attached, (std::vector<std::string>{Serial(kA1)}));
  EXPECT_EQ(EndpointsOf(Serial(kA1)), 3u);
  EXPECT_EQ(Slots().at("OHDG-TESTB/2"), "");
  transport->Haptic(Serial(kA1), 160, 1.0, 0.01);
  Access::Pass(*transport);
  EXPECT_EQ(Downlinks("A0", 0), 1u);
  EXPECT_EQ(Downlinks("B0", 2), 0u);

  // It leaves A: B takes it over.
  Queue("A0", Live(0));
  Step();
  Step();
  Step();
  EXPECT_EQ(sink.Count(Serial(kA1) + ": disconnected from Doorman Dongle OHDG-TESTA slot 0"), 1u);
  EXPECT_EQ(sink.Count(Serial(kA1) + ": connected on Doorman Dongle OHDG-TESTB slot 2"), 1u);
  EXPECT_EQ(sink.attached, (std::vector<std::string>{Serial(kA1), Serial(kA1)}));
  EXPECT_EQ(sink.detached, (std::vector<std::string>{Serial(kA1)}));
  EXPECT_EQ(EndpointsOf(Serial(kA1)), 3u);
  EXPECT_EQ(sink.CountContaining("no config"), 0u);   // set up on B with the config it waited with
  EXPECT_NE(ImuConfigOf(Serial(kA1)), "");
  const auto after = transport->Endpoints();
  for (const auto& e : after)
    for (const auto& b : before) EXPECT_NE(e.ep, b.ep);   // new endpoint ids, never reused
  const auto slots = Slots();
  EXPECT_EQ(slots.at("OHDG-TESTA/0"), "");
  EXPECT_EQ(slots.at("OHDG-TESTB/2"), Serial(kA1));
  transport->Haptic(Serial(kA1), 160, 1.0, 0.01);
  Access::Pass(*transport);
  EXPECT_EQ(Downlinks("B0", 2), 1u);
  // Back on A while B has it: now A waits.
  Queue("A0", Live(0b1));
  Step();
  Queue("A0", Ident(0, kA1));
  Step();
  EXPECT_EQ(sink.Count(Serial(kA1) + ": also on Doorman Dongle OHDG-TESTA slot 0; kept on Doorman Dongle OHDG-TESTB slot 2"), 1u);
  EXPECT_EQ(EndpointsOf(Serial(kA1)), 3u);
}

TEST_F(Doorman, AnotherIdentityOnAWaitingSlotChangesNothing) {
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Step();
  Connect("A", 0, kA1, 0b1);
  Connect("B", 2, kA1, 0b100);   // waits: A has it
  const std::string duplicate =
      Serial(kA1) + ": also on Doorman Dongle OHDG-TESTB slot 2; kept on Doorman Dongle OHDG-TESTA slot 0";
  ASSERT_EQ(sink.Count(duplicate), 1u);
  // The device sends its identity again: the slot keeps waiting, quietly.
  Queue("B0", Ident(2, kA1));
  Step();
  Step();
  EXPECT_EQ(sink.Count(duplicate), 1u);
  EXPECT_EQ(sink.CountContaining("reading device config"), 0u);
  EXPECT_EQ(sink.attached, (std::vector<std::string>{Serial(kA1)}));
  EXPECT_EQ(Slots().at("OHDG-TESTB/2"), "");
}

TEST_F(Doorman, UnplugAndReplugADongleThatWaitsForADevice) {
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Step();
  Connect("A", 0, kA1, 0b1);
  Connect("B", 2, kA1, 0b100);   // waits: A has it
  // B goes while its slot waits: nothing is set up for it, under any name.
  fake::Unplug("B");
  Step();
  Step();
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTB closed"), 1u);
  EXPECT_EQ(sink.attached, (std::vector<std::string>{Serial(kA1)}));
  EXPECT_EQ(EndpointsOf(""), 0u);
  // Back: the slot starts over (its device identifies again), waits again, and takes the
  // device over once A lets it go.
  Plug("B", L"TESTB");
  for (int i = 0; i < 8 && !fake::Open("B0"); ++i) Step();
  ASSERT_NE(fake::Open("B0"), nullptr);
  Queue("B0", Live(0b100));
  Step();
  Step();
  EXPECT_EQ(sink.attached, (std::vector<std::string>{Serial(kA1)}));
  EXPECT_EQ(EndpointsOf(""), 0u);
  Queue("B0", Ident(2, kA1));
  Step();
  EXPECT_EQ(sink.Count(Serial(kA1) + ": also on Doorman Dongle OHDG-TESTB slot 2; kept on Doorman Dongle OHDG-TESTA slot 0"), 2u);
  Queue("A0", Live(0));
  Step();
  Step();
  EXPECT_EQ(sink.Count(Serial(kA1) + ": connected on Doorman Dongle OHDG-TESTB slot 2"), 1u);
  EXPECT_EQ(sink.attached, (std::vector<std::string>{Serial(kA1), Serial(kA1)}));
  EXPECT_EQ(EndpointsOf(Serial(kA1)), 3u);
  EXPECT_EQ(sink.CountContaining("no config"), 0u);
  EXPECT_NE(ImuConfigOf(Serial(kA1)), "");
}

TEST_F(Doorman, EveryPerDeviceCallReachesTheDongleCarryingTheDevice) {
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Step();
  Connect("A", 0, kA1, 0b1);
  Connect("B", 3, kB1, 0b1000);
  transport->Haptic(Serial(kA1), 160, 1.0, 0.01);
  transport->PowerOff(Serial(kB1));
  Access::Pass(*transport);
  EXPECT_EQ(Downlinks("A0", 0), 1u);
  EXPECT_EQ(Downlinks("B0", 3), 1u);
  EXPECT_EQ(Downlinks("A0", 3) + Downlinks("B0", 0), 0u);
  transport->SetOpticalSubProtocol(Serial(kB1), 1);   // light mode: two reports (mode, verbosity)
  Access::Pass(*transport);
  EXPECT_EQ(Downlinks("B0", 3), 3u);
  EXPECT_EQ(Downlinks("A0", 0), 1u);

  ASSERT_TRUE(transport->SetPairing("OHDG-TESTB/4", 5000));
  ASSERT_TRUE(transport->SetPairing("OHDG-TESTA", 5000));
  EXPECT_FALSE(transport->SetPairing("OHDG-TESTC", 5000));
  Step();
  EXPECT_EQ(PairCommands("B0", 5), 1u);   // slot + 1
  EXPECT_EQ(PairCommands("A0", 0), 1u);   // 0: the dongle's first free slot
  EXPECT_EQ(Sent("A0", 0x24) + Sent("B0", 0x24), 2u);

  // The session's OnDeviceGone frees the slot that showed the device at once.
  transport->OnDeviceGone(Serial(kB1));
  const auto slots = Slots();
  EXPECT_EQ(slots.at("OHDG-TESTB/3"), "");
  EXPECT_EQ(slots.at("OHDG-TESTA/0"), Serial(kA1));
}

class WiredWatchmanRouting : public Doorman, public testing::WithParamInterface<int> {};

TEST_P(WiredWatchmanRouting, OpticalModeUsesTheCable) {
  const auto serial = Serial(kA1);
  for (int i = 0; i < 3; ++i) {
    const bool wired = i == GetParam();
    const auto path = wired ? "cable" : "watchman-" + std::to_string(i);
    fake::plugged.push_back({path, L"", 0});
    Access::AddEndpoint(*transport, path, serial,
                        wired ? lh::usb::EndpointKind::Imu : lh::usb::EndpointKind::Wireless);
  }

  transport->SetOpticalSubProtocol(serial, 1);
  Access::Pass(*transport);
  std::lock_guard lock(fake::m);
  for (const auto& handle : fake::handles) {
    if (handle->path != "cable") EXPECT_TRUE(handle->written.empty()) << handle->path;
  }
  const auto& reports = fake::Open("cable")->written;
  ASSERT_EQ(reports.size(), 2u);
  std::vector<uint8_t> mode(64), verbosity(64);
  mode[0] = 0x04; mode[1] = 1;
  verbosity[0] = 0x07; verbosity[1] = 3;
  EXPECT_EQ(reports[0], mode);
  EXPECT_EQ(reports[1], verbosity);
}

INSTANTIATE_TEST_SUITE_P(CableAtEachScanPosition, WiredWatchmanRouting, testing::Values(0, 1, 2));

TEST_F(Doorman, WatchmanCommandsFollowTheReceiverReportingData) {
  fake::plugged.push_back({"watchman-a", L"WATCHMAN-A", 0});
  fake::plugged.push_back({"watchman-b", L"WATCHMAN-B", 0});
  const auto serial = Serial(kA1);
  Access::AddEndpoint(*transport, "watchman-a", serial);
  std::vector<uint8_t> report(30);
  report[0] = 0x23;
  Queue("watchman-a", report);
  Access::Pass(*transport);
  Queue("watchman-a", {0x26});
  Access::Pass(*transport);

  Access::AddEndpoint(*transport, "watchman-b", serial);
  Queue("watchman-b", report);
  Access::Pass(*transport);
  transport->SetOpticalSubProtocol(serial, 1);
  Access::Pass(*transport);
  EXPECT_TRUE(fake::Open("watchman-a")->written.empty());
  EXPECT_EQ(fake::Open("watchman-b")->written.size(), 1u);

  Queue("watchman-b", {0x26});
  Queue("watchman-a", report);
  Access::Pass(*transport);
  Access::SetDeviceCheckResult(*transport, "watchman-a", 0);
  Queue("watchman-a", report);
  Access::Pass(*transport);
  transport->PowerOff(serial);
  Access::Pass(*transport);
  EXPECT_EQ(fake::Open("watchman-a")->written.size(), 1u);
  EXPECT_EQ(fake::Open("watchman-b")->written.size(), 1u);
}

TEST_F(Doorman, WatchmanCommandsPreferConfirmedReceiverDuringIdentityCheck) {
  fake::plugged.push_back({"watchman-a", L"WATCHMAN-A", 0});
  fake::plugged.push_back({"watchman-b", L"WATCHMAN-B", 0});
  const auto serial = Serial(kA1);
  Access::AddEndpoint(*transport, "watchman-a", serial);
  Access::AddEndpoint(*transport, "watchman-b", serial);
  std::vector<uint8_t> report(30);
  report[0] = 0x23;
  Queue("watchman-b", {0x26});
  Access::Pass(*transport);
  Queue("watchman-a", report);
  Queue("watchman-b", report);
  Access::Pass(*transport);

  transport->PowerOff(serial);
  Access::Pass(*transport);
  EXPECT_EQ(fake::Open("watchman-a")->written.size(), 1u);
  EXPECT_TRUE(fake::Open("watchman-b")->written.empty());

  Queue("watchman-a", {0x26});
  Access::Pass(*transport);
  transport->PowerOff(serial);
  Access::Pass(*transport);
  EXPECT_EQ(fake::Open("watchman-a")->written.size(), 1u);
  EXPECT_TRUE(fake::Open("watchman-b")->written.empty());
}

TEST_F(Doorman, WatchmanIdentityCheckCanRetryAfterALongDisconnect) {
  fake::plugged.push_back({"watchman-a", L"WATCHMAN-A", 0});
  Access::AddEndpoint(*transport, "watchman-a", Serial(kA1));
  std::vector<uint8_t> report(30);
  report[0] = 0x23;
  Queue("watchman-a", report);
  Access::Pass(*transport);
  Queue("watchman-a", {0x26});
  Access::Pass(*transport);
  Access::AgeReceiver(*transport);
  Queue("watchman-a", report);
  Access::Pass(*transport);

  Access::SetDeviceCheckResult(*transport, "watchman-a", -1);
  Queue("watchman-a", report);
  Access::Pass(*transport);
  ASSERT_TRUE(Access::CheckingReceiver(*transport));

  Access::AllowReceiverRetry(*transport);
  Queue("watchman-a", report);
  Access::Pass(*transport);
  Access::SetDeviceCheckResult(*transport, "watchman-a", 0);
  Queue("watchman-a", report);
  Access::Pass(*transport);
  EXPECT_FALSE(Access::CheckingReceiver(*transport));
}

TEST_F(Doorman, PairingNamesTheWholeDongleSerial) {
  Plug("P", L"12");
  Plug("Q", L"123");
  Step();
  ASSERT_TRUE(transport->SetPairing("OHDG-123/3", 5000));
  Step();
  EXPECT_EQ(PairCommands("Q0", 4), 1u);
  EXPECT_EQ(Sent("P0", 0x24), 0u);
  ASSERT_TRUE(transport->SetPairing("OHDG-12/3", 5000));
  EXPECT_FALSE(transport->SetPairing("OHDG-12/9", 5000));
  Step();
  EXPECT_EQ(PairCommands("P0", 4), 1u);
  EXPECT_EQ(Sent("Q0", 0x24), 1u);
}

TEST_F(Doorman, SplitFramesStayWithTheirDongle) {
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Step();
  Queue("A0", Live(0b1));
  Queue("B0", Live(0b1));
  Step();
  // Each dongle's 'H' for slot 0 in two 0x81 parts, the parts of both in alternate passes.
  const auto part = [](uint32_t id, bool first) {
    std::vector<uint8_t> frame = IdentFrame(id);
    frame.insert(frame.begin(), uint8_t(frame.size()));
    std::vector<uint8_t> bytes = first ? std::vector<uint8_t>(frame.begin(), frame.begin() + 9)
                                       : std::vector<uint8_t>(frame.begin() + 9, frame.end());
    std::vector<uint8_t> r = {0x81, 0, uint8_t(bytes.size())};
    r.insert(r.end(), bytes.begin(), bytes.end());
    return r;
  };
  Queue("A0", part(kA1, true));
  Queue("B0", part(kB1, true));
  Step();
  Queue("A0", part(kA1, false));
  Queue("B0", part(kB1, false));
  Step();
  EXPECT_EQ(sink.Count(Serial(kA1) + ": connected on Doorman Dongle OHDG-TESTA slot 0"), 1u);
  EXPECT_EQ(sink.Count(Serial(kB1) + ": connected on Doorman Dongle OHDG-TESTB slot 0"), 1u);
  EXPECT_EQ(sink.attached.size(), 2u);
}

TEST_F(Doorman, ATwoDongleRecordingReplaysUnambiguously) {
  const fs::path file = configs / "two-dongles.lhraw";
  ASSERT_TRUE(Access::Capture(*transport).Open(file.string()));
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Step();
  Connect("A", 1, kA1, 0b10);   // the same slot number on both dongles
  Connect("B", 1, kB1, 0b10);
  Queue("A1", Imu(1, 0xA1));
  Queue("B1", Imu(1, 0xB1));
  Step();
  Access::Capture(*transport).Close();

  lh::usb::RawCaptureReader reader;
  ASSERT_TRUE(reader.Open(file.string()));
  std::map<uint16_t, lh::usb::EndpointInfo> eps;
  std::map<std::string, std::set<uint8_t>> marks;   // device -> the bytes its IMU reports carried
  ASSERT_TRUE(reader.ReadAll(
      [&](const lh::usb::EndpointInfo& e) { EXPECT_TRUE(eps.emplace(e.ep, e).second) << "endpoint id reused: " << e.ep; },
      [&](const lh::usb::RawReport& r) {
        ASSERT_TRUE(eps.count(r.ep)) << "report for an unknown endpoint " << r.ep;
        const auto& e = eps.at(r.ep);
        if (e.kind == lh::usb::EndpointKind::Imu && r.data.size() > 1) marks[e.serial].insert(r.data[1]);
      }));
  EXPECT_EQ(eps.size(), 6u);   // three per device
  std::map<std::string, int> perDevice;
  for (const auto& [ep, e] : eps) ++perDevice[e.serial];
  EXPECT_EQ(perDevice, (std::map<std::string, int>{{Serial(kA1), 3}, {Serial(kB1), 3}}));
  EXPECT_EQ(marks[Serial(kA1)], std::set<uint8_t>{0xA1});
  EXPECT_EQ(marks[Serial(kB1)], std::set<uint8_t>{0xB1});
}

}  // namespace

// A device plugged in by USB is carried by its cable: a dongle slot it's linked on waits, and takes it
// again once every USB interface of it is closed.
TEST(DoormanCarriers, UsbCableCarriesTheDevice) {
  lh::usb::DoormanCarriers c;
  c.AddWired("LHR-1");
  c.AddWired("LHR-1");
  const auto other = c.Take("LHR-1", "OHDG-A", 2);
  ASSERT_TRUE(other.has_value());
  EXPECT_EQ(other->slot, -1);
  c.RemoveWired("LHR-1");
  EXPECT_TRUE(c.Take("LHR-1", "OHDG-A", 2).has_value());   // one interface still open
  c.RemoveWired("LHR-1");
  EXPECT_FALSE(c.Take("LHR-1", "OHDG-A", 2).has_value());  // unplugged: the slot takes it
  EXPECT_FALSE(c.Wired("LHR-1"));
}

// A 0x81 fragment that carries no bytes (its start was lost, or a short report) must not read
// the length byte of an empty accumulator: the first buffered byte is the frame's length only
// once a fragment has actually arrived.
TEST_F(Doorman, AZeroLengthFragmentWithNothingBufferedIsIgnored) {
  Plug("A", L"TESTA");
  Step();
  Queue("A0", {0x81, 0, 0});   // slot 0, no bytes: frag[0] is still empty when the length is read
  Step();
  // The dongle still works afterwards: a device on slot 1 identifies and attaches.
  Queue("A0", Live(0b10));
  Step();
  Queue("A1", Ident(1, kA1));
  Step();
  Step();
  EXPECT_EQ(sink.Count(Serial(kA1) + ": connected on Doorman Dongle OHDG-TESTA slot 1"), 1u);
}

namespace {
// Fake handles opened on paths starting with `prefix`.
size_t HandlesOf(const std::string& prefix) {
  std::lock_guard lock(fake::m);
  return size_t(std::count_if(fake::handles.begin(), fake::handles.end(),
                              [&](const auto& h) { return h->path.rfind(prefix, 0) == 0; }));
}
// Waits (up to 2 s) until `done`.
bool WaitFor(const std::function<bool()>& done) {
  for (int i = 0; i < 200 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  return done();
}
}  // namespace

// A dongle that stopped answering but is still listed can take as long as the system likes to
// open (half a minute was seen). That wait must not hold up the reader thread: the other dongles'
// data keeps coming, every pass, while it opens.
TEST_F(Doorman, AHungOpenDoesNotHoldUpTheOtherDonglesData) {
  Plug("A", L"TESTA");
  Step();
  Connect("A", 0, kA1, 0b1);
  ASSERT_EQ(sink.attached, (std::vector<std::string>{Serial(kA1)}));
  lh::usb::g_doormanInlineIo = false;   // B is opened and written as in the driver, on threads of its own
  fake::Hang("B");
  Plug("B", L"TESTB");
  double longest = 0;
  for (int i = 0; i < 20; ++i) {
    Queue("A0", Imu(0, uint8_t(i)));
    const auto start = std::chrono::steady_clock::now();
    Step();
    longest = std::max(longest, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    EXPECT_TRUE(fake::Open("A0")->input.empty()) << "pass " << i;   // A's report was read in this pass
  }
  EXPECT_LT(longest, 0.5) << "a reader pass waited for B's open";   // a pass takes well under 1 ms
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTB opened"), 0u);
  EXPECT_TRUE(WaitFor([] { std::lock_guard lock(fake::m); return fake::hanging == 1; }));   // still opening

  // B answers again: a later pass takes it, and its commands go out.
  fake::Release();
  EXPECT_TRUE(WaitFor([&] { Step(); return sink.Count("Doorman Dongle OHDG-TESTB opened") > 0; }));
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTB opened"), 1u);
  ASSERT_TRUE(transport->SetPairing("OHDG-TESTB", 5000));
  Step();
  EXPECT_TRUE(WaitFor([] { return Sent("B0", 0x24) > 0; }));
  transport->Stop();
  std::lock_guard lock(fake::m);
  for (const auto& h : fake::handles) EXPECT_TRUE(h->closed) << h->path;
}

// A dongle unplugged while it opens is not set up; one still opening when the transport stops has
// what it opened closed.
TEST_F(Doorman, ADongleThatOpensWhileUnpluggedOrStoppedIsNotSetUp) {
  lh::usb::g_doormanInlineIo = false;
  fake::Hang("B");
  Plug("B", L"TESTB");
  Step();   // the open starts, and hangs
  fake::Unplug("B");
  fake::Release();
  for (int i = 0; i < 5; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    Step();
  }
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTB opened"), 0u);
  EXPECT_EQ(HandlesOf("B"), 0u);

  fake::Hang("B");
  Plug("B", L"TESTB");
  ASSERT_TRUE(WaitFor([&] { Step(); std::lock_guard lock(fake::m); return fake::hanging > 0; }));
  fake::Release();
  ASSERT_TRUE(WaitFor([] { return HandlesOf("B") == 5; }));   // its four interfaces and the writer's
  transport->Stop();   // before a pass takes it
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTB opened"), 0u);
  std::lock_guard lock(fake::m);
  for (const auto& h : fake::handles) EXPECT_TRUE(h->closed) << h->path;
}

// A dongle whose control requests time out (#158) is still listed, and opening it takes ~90 s
// (Windows' hidapi reads every handle's strings, 15 s each). The other dongles must not wait for
// it: with one such dongle at SteamVR's start, the rest opened 90 s late.
TEST_F(Doorman, ADongleSlowToOpenDoesNotHoldUpTheOthersOpening) {
#if !(defined(HID_API_VERSION_MAJOR) && defined(HID_API_VERSION_MINOR) && HID_API_VERSION_MAJOR == 0 && HID_API_VERSION_MINOR == 15)
  GTEST_SKIP() << "with this hidapi version an open holds the mutex for the whole call (kReleaseEarly)";
#endif
  lh::usb::g_doormanInlineIo = false;   // opened on threads of their own, as in the driver
  fake::Hang("B");
  Plug("B", L"TESTB");
  ASSERT_TRUE(WaitFor([&] { Step(); std::lock_guard lock(fake::m); return fake::hanging == 1; }));   // B's open is stuck
  Plug("A", L"TESTA");
  Plug("C", L"TESTC");
  bool bStuck = false;   // when both had opened
  ASSERT_TRUE(WaitFor([&] {
    Step();
    if (sink.Count("Doorman Dongle OHDG-TESTA opened") != 1 || sink.Count("Doorman Dongle OHDG-TESTC opened") != 1) return false;
    std::lock_guard lock(fake::m);
    bStuck = fake::hanging == 1;
    return true;
  })) << "A and C waited for B's open";
  EXPECT_TRUE(bStuck) << "A and C opened only once B's open ended";
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTB opened"), 0u);

  fake::Release();   // B answers again: it opens too
  EXPECT_TRUE(WaitFor([&] { Step(); return sink.Count("Doorman Dongle OHDG-TESTB opened") == 1; }));
  // B's slow open is logged; A's and C's wait for the lock isn't.
  EXPECT_EQ(sink.CountContaining("Doorman Dongle OHDG-TESTB: slow to open: interface 0 "), 1u);
  EXPECT_EQ(sink.CountContaining("slow to open"), 1u);
  EXPECT_EQ(sink.CountContaining("(failed)"), 0u);
  transport->Stop();
  std::lock_guard lock(fake::m);
  for (const auto& h : fake::handles) EXPECT_TRUE(h->closed) << h->path;
}

// With no thread to spare for an open (std::async throws std::system_error), the dongle is opened
// with the mutex held for the whole call, as before; the exception doesn't end the opener thread
// (and the driver with it).
TEST_F(Doorman, ADongleOpensWhenNoThreadCanBeStartedForItsOpen) {
  lh::usb::g_doormanInlineIo = false;
  lh::usb::g_doormanNoOpenThread = true;
  Plug("A", L"TESTA");
  ASSERT_TRUE(WaitFor([&] { Step(); return sink.Count("Doorman Dongle OHDG-TESTA opened") == 1; }));
  EXPECT_EQ(HandlesOf("A"), 5u);   // its four interfaces and the writer's
  transport->Stop();
  lh::usb::g_doormanNoOpenThread = false;
  std::lock_guard lock(fake::m);
  for (const auto& h : fake::handles) EXPECT_TRUE(h->closed) << h->path;
}

// The flag outlived its writer when the reopen got no writer handle: the dongle was dropped at every reopen.
TEST_F(Doorman, AReopenedDongleIsNotDroppedForAnOldWriteFailure) {
  lh::usb::g_doormanInlineIo = false;
  Plug("A", L"TESTA");
  ASSERT_TRUE(WaitFor([&] { Step(); return sink.Count("Doorman Dongle OHDG-TESTA opened") == 1; }));
  {
    std::lock_guard lock(fake::m);
    fake::Open("A0")->writeFails = true;   // the newest handle on A0: the writer's
  }
  lh::usb::g_doormanInlineIo = true;   // the reopen starts no writer
  ASSERT_TRUE(WaitFor([&] { Step(); return sink.Count("Doorman Dongle OHDG-TESTA opened") == 2; }));
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTA closed"), 1u);
  Queue("A0", Usb(0, 0, 4000));   // the writer's failure counts for the unasked reports too (no info reply came)
  Step();
  EXPECT_EQ(sink.CountContaining("last command 4.0 s ago"), 1u);
}

// A Watchman dongle that stopped answering (#149's case: two processes' device-info requests at
// once wedged it, and every HID call on it then waited): starting must not wait for it, or
// SteamVR aborts the driver while it loads. The others are set up right away, it's not opened a
// second time while it's stuck, and once it answers it's taken like a dongle plugged in later.
TEST_F(Doorman, AWedgedWatchmanDongleDoesNotHoldUpStarting) {
#ifdef _WIN32
  GTEST_SKIP() << "Windows lists Valve devices with SetupDi (hid_list.cpp), not through the fake hidapi";
#endif
  const double kDeadline = Access::kOpenDeadlineMs;
  fake::plugged.push_back({"WOK0", L"WOKDONGLE", 0, 0, 0x28de, 0x2101});
  fake::plugged.push_back({"WHUNG0", L"WHUNGDONGLE", 0, 0, 0x28de, 0x2101});
  {
    std::lock_guard lock(fake::m);
    fake::hangFeatures.insert("WHUNG");
  }
  const auto receivers = [&] {
    std::set<std::string> out;
    for (const auto& r : transport->Receivers()) out.insert(r.serial);
    return out;
  };
  const auto start = std::chrono::steady_clock::now();
  ASSERT_TRUE(transport->Start());
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  EXPECT_LT(took, kDeadline / 1000.0 + 1.0) << "Start waited for the wedged dongle";
  EXPECT_GT(took, kDeadline / 1000.0 - 0.5);   // it did wait, up to the deadline
  EXPECT_TRUE(receivers().count("WOKDONGLE"));
  EXPECT_FALSE(receivers().count("WHUNGDONGLE"));
  // Logged as Start gives up on it, but delivered through the decoding thread, so it can reach the
  // sink just after Start returns.
  EXPECT_TRUE(WaitFor([&] { return sink.CountContaining("WHUNGDONGLE (WHUNG0) isn't answering") > 0; }));
  // The probe thread keeps listing devices meanwhile: the stuck one isn't opened again.
  std::this_thread::sleep_for(std::chrono::milliseconds(2500));
  EXPECT_EQ(HandlesOf("WHUNG"), 1u);
  {
    std::lock_guard lock(fake::m);
    EXPECT_EQ(fake::featureHanging, 1);
  }
  // It answers again: picked up without a replug.
  fake::ReleaseFeatures();
  bool back = false;
  for (int i = 0; i < 100 && !back; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    // Listed once its open finishes, then handed over on the probe thread's next pass.
    back = receivers().count("WHUNGDONGLE") > 0 && sink.CountContaining("answering now (WHUNG0)") > 0;
  }
  EXPECT_TRUE(back);
  EXPECT_GT(sink.CountContaining("answering now (WHUNG0)"), 0u);
  EXPECT_EQ(HandlesOf("WHUNG"), 1u);
  transport->Stop();
  std::lock_guard lock(fake::m);
  for (const auto& h : fake::handles) EXPECT_TRUE(h->closed) << h->path;
}

// One still stuck when the transport stops: Stop doesn't wait forever, and what it opens after is
// closed.
TEST_F(Doorman, AWedgedWatchmanDongleDoesNotHoldUpStopping) {
#ifdef _WIN32
  GTEST_SKIP() << "Windows lists Valve devices with SetupDi (hid_list.cpp), not through the fake hidapi";
#endif
  fake::plugged.push_back({"WHUNG0", L"WHUNGDONGLE", 0, 0, 0x28de, 0x2101});
  {
    std::lock_guard lock(fake::m);
    fake::hangFeatures.insert("WHUNG");
  }
  ASSERT_TRUE(transport->Start());
  const auto start = std::chrono::steady_clock::now();
  transport->Stop();
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  EXPECT_LT(took, 6.0);
  fake::ReleaseFeatures();
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  std::lock_guard lock(fake::m);
  EXPECT_EQ(fake::featureHanging, 0);
}

namespace {
// Radio reports (0x23: one Wv2 packet) of a Watchman device in protocol 1.
std::vector<uint8_t> Wv2(uint8_t msb, uint8_t lsb, uint8_t flags, std::vector<uint8_t> body) {
  std::vector<uint8_t> r(30, 0);
  r[0] = 0x23;
  r[1] = msb;
  r[2] = uint8_t(2 + body.size());
  r[3] = lsb;
  r[4] = flags;
  for (size_t i = 0; i < body.size(); ++i) r[5 + i] = body[i];
  return r;
}
std::vector<uint8_t> Announce2(uint8_t msb, uint8_t lsb) { return Wv2(msb, lsb, 0x40, {0x30, 1, 0}); }   // 2.0 light, controller 0
std::vector<uint8_t> ImuOnly(uint8_t msb, uint8_t lsb) {
  std::vector<uint8_t> body(13, 0);
  body[0] = lsb;   // stamp byte
  body[5] = 0x10;  // some gravity
  return Wv2(msb, lsb, 0x80, body);
}
std::vector<uint8_t> ImuAndLight(uint8_t msb, uint8_t lsb) {
  std::vector<uint8_t> body(13, 0);
  body[0] = lsb;
  body[5] = 0x10;
  for (uint8_t b : {0x01, 0x0a, 0x00, 0x00, 0x18}) body.push_back(b);   // channel 0, one sensor word
  return Wv2(msb, lsb, 0x90, body);
}
size_t VersionRequests(const std::string& path) {
  std::lock_guard lock(fake::m);
  size_t n = 0;
  for (const auto& h : fake::handles)
    if (h->path == path)
      for (const auto& w : h->written) n += w.size() > 1 && w[0] == 0xff && w[1] == 0x87;
  return n;
}
}  // namespace

// A Watchman device that announces 2.0 light mode and sends IMU but no light (a device-info
// request from another program as it connected): its protocol is requested again after 3 s, its
// light mode cycled the next time, less and less often; light coming back starts that over, and
// a device sending nothing isn't asked.
TEST_F(Doorman, AWatchmanDeviceSendingImuButNoLightIsAskedForItsProtocolAgain) {
  fake::plugged.push_back({"W0", L"WDONGLE", 0, 0, 0x28de, 0x2101});
  Access::AddEndpoint(*transport, "W0", "LHR-0000D001");
  Access::WantVersion(*transport);
  Access::Transition(*transport, 0.0);
  Access::Feed(*transport, 0.0, Announce2(1, 0));
  double now = 0;
  uint8_t lsb = 1;
  // IMU only, 250 Hz, checked every 10 ms (a reader pass).
  const auto run = [&](double until, bool light) {
    for (; now < until; now += 0.01) {
      Access::Feed(*transport, now, light ? ImuAndLight(1, lsb) : ImuOnly(1, lsb));
      ++lsb;
      Access::Wake(*transport, now);
    }
  };
  run(2.9, false);
  EXPECT_EQ(VersionRequests("W0"), 0u) << "asked before 3 s";
  run(3.2, false);
  EXPECT_EQ(VersionRequests("W0"), 1u);
  EXPECT_GT(sink.CountContaining("LHR-0000D001: no light for 3 s while its IMU keeps coming"), 0u);
  Access::Transition(*transport, now);
  Access::Feed(*transport, now, Announce2(1, lsb++));
  run(8.0, false);
  EXPECT_TRUE(Access::QueuedLightModes(*transport).empty()) << "the second try waits longer (6 s)";
  run(9.5, false);
  EXPECT_EQ(VersionRequests("W0"), 1u);
  EXPECT_EQ(Access::QueuedLightModes(*transport), (std::vector<int>{0, 1})) << "1.0 mode, then back to 2.0";
  EXPECT_GT(sink.CountContaining("cycling its light mode"), 0u);
  run(21.5, false);
  EXPECT_EQ(VersionRequests("W0"), 2u) << "then a request again, 12 s later";
  Access::Transition(*transport, now);
  Access::Feed(*transport, now, Announce2(1, lsb++));
  // Light again: the backoff starts over, so the next dark spell is asked about after 3 s again.
  run(22.0, true);
  run(24.8, false);
  EXPECT_EQ(VersionRequests("W0"), 2u);
  run(25.2, false);
  EXPECT_EQ(VersionRequests("W0"), 3u);
  // Neither IMU nor light (off, out of range): not asked.
  const size_t before = VersionRequests("W0");
  for (double t = now; t < now + 30; t += 0.5) Access::Wake(*transport, t);
  EXPECT_EQ(VersionRequests("W0"), before);
}

// Fake firmware with repeaters: answers 0x23, 0x3F, 0x3D and 0x3E with totals that grow at fixed rates per
// second of the test clock.
namespace {
struct RepeaterFirmware {
  bool upstream = false;        // 0x3F unknown (status 1)
  int role = 0;                 // 0 main (repeater 0 in use), 1 repeater 0 of kMainBase
  uint32_t netBase = 0;
  double* t = nullptr;
  double t0 = 0;
  bool slot8 = false;           // a device in slot 8 (0x29 from 6)
  int mask = 1;                 // main: the repeaters in use
  bool relaying = false;
  uint32_t autoBase = 0, autoId = 0;   // main: repeater 0 joined on its own (net base, device id), 0 none
  int firmware = 0;             // answers 0x01 with this firmware (0: only with slot8, firmware 0)
  bool ownRole = false;         // role 1 taken on its own (0x3F: role 0, running 1)
  int autoPaired = 0;           // the auto repeater's byte for devices of its own: 0 not known, 1 none, 2 some
  static constexpr uint32_t kMainBase = 0x21436587;
  void operator()(fake::Handle& h, const std::vector<uint8_t>& w) const {
    const uint8_t cmd = w[1];
    std::vector<uint8_t> r(64);
    r[0] = cmd; r[1] = w[2];
    uint8_t* d = r.data() + 3;
    const double s = *t - t0;
    auto put = [](uint8_t* p, double v) { const uint32_t u = uint32_t(v); std::memcpy(p, &u, 4); };
    if (cmd == 0x3F) {
      if (upstream) { r[2] = 1; h.input.push_back(r); return; }
      d[0] = ownRole ? 0 : uint8_t(role); d[11] = uint8_t(role); d[1] = 0;
      put(d + 2, role ? kMainBase : 0); std::memcpy(d + 6, &netBase, 4); d[10] = uint8_t(role ? 0 : mask);
    } else if (cmd == 0x23 && w[3] == 0) {
      put(d, 1000 * s); put(d + 4, 900 * s);   // polls, answers (relayed ones too): 10 % loss
    } else if (cmd == 0x3D) {
      if (w[3] == 0) { d[0] = uint8_t(role); d[1] = role; d[16] = 60; }
      else { d[0] = 1; put(d + 1, 100 * s); d[41] = 62; }   // slot 0 heard 100/s at -62
    } else if (cmd == 0x3E && w[3] == 0) {
      put(d + 1, 60 * s); put(d + 1 + 4, 55 * s); put(d + 1 + 8, 50 * s); put(d + 1 + 12, 100);   // asked, SREPs, taken, ms
      put(d + 1 + 16 + 12, 0xFFFFFFFFu);
      d[33] = uint8_t(mask); d[36] = relaying; d[38] = autoBase ? 1 : 0; put(d + 39, autoBase);
    } else if (cmd == 0x3E && w[3] == 2) {
      put(d + 1, autoBase); put(d + 1 + 4, autoId);   // the auto repeater's net base and device id
      d[41] = uint8_t(autoPaired);
    } else if (cmd == 0x3E && w[3] == 1 && w[4] == 0) {
      put(d + 1, 50 * s); put(d + 1 + 4, 40 * s);   // slot 0: relayed, taken
    } else if (cmd == 0x3E && w[3] == 1 && w[4] == 4) {
      put(d + 1 + 9 * 4, 30 * s); put(d + 1 + 9 * 4 + 4, 20 * s);   // slot 8 (slots 4-9 from 4)
    } else if (cmd == 0x29 && slot8) {
      d[w[3] == 6 ? 2 * 10 : 0] = 3;   // slots 0 and 8 used and active
    } else if (cmd == 0x01 && (slot8 || firmware)) {
      std::memcpy(d, "OHDG", 4); d[4] = uint8_t(firmware); d[5] = uint8_t(firmware >> 8); d[60] = slot8 ? 10 : 8;
    } else {
      return;
    }
    h.input.push_back(r);
  }
};
}  // namespace

TEST_F(Doorman, UpstreamFirmwareGetsNoRepeaterCommands) {
  Plug("A", L"TESTA");
  fake::onWrite = RepeaterFirmware{true, 0, 0, &t, t};
  for (int i = 0; i < 12; ++i) Step();
  EXPECT_EQ(Sent("A0", 0x3F), 1u);   // probed once
  EXPECT_EQ(Sent("A0", 0x3D) + Sent("A0", 0x3E), 0u);
  EXPECT_TRUE(transport->DoormanRepeaters().empty());
}

TEST_F(Doorman, MainAndRepeaterStatusAndRates) {
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  const RepeaterFirmware main{false, 0, RepeaterFirmware::kMainBase, &t, t, true}, rep{false, 1, 0x0A0B0C0D, &t, t};
  fake::onWrite = [&](fake::Handle& h, const std::vector<uint8_t>& w) { (h.path[0] == 'A' ? main : rep)(h, w); };
  Step();
  Queue("A0", Live(0b1, 0b1));
  Step();
  Queue("A0", Ident(0, kA1));
  Queue("A0", Ident(8, kA2));   // slot 8 streams on interface 0 too
  const double start = t;
  for (int i = 0; i < 24; ++i) Step();   // (each relay page every other second: slots 6-9 are paired)
  EXPECT_LE(Sent("A0", 0x3D) + Sent("A0", 0x3E), size_t(3 * (t - start) + 3));   // ~3 a second
  EXPECT_EQ(Sent("B0", 0x3E), 0u);
  const lh::usb::UsbTransport::Receiver *a = nullptr, *a8 = nullptr, *b = nullptr;
  const auto receivers = transport->Receivers();
  for (const auto& r : receivers) {
    if (r.serial == "OHDG-TESTA/0") a = &r;
    if (r.serial == "OHDG-TESTA/8") a8 = &r;
    if (r.serial == "OHDG-TESTB/0") b = &r;
  }
  ASSERT_TRUE(a && a8 && b);
  EXPECT_NEAR(a8->viaRepeaterPerSec, 20, 1);   // slots 6-9 come from the relay page from slot 4
  const auto reps = transport->DoormanRepeaters();
  ASSERT_EQ(reps.size(), 2u);
  const auto& ma = reps[0].serial == "OHDG-TESTA" ? reps[0] : reps[1];
  const auto& rb = reps[0].serial == "OHDG-TESTA" ? reps[1] : reps[0];
  EXPECT_EQ(ma.role, 0);
  ASSERT_EQ(ma.repeaters.size(), 1u);
  EXPECT_TRUE(ma.repeaters[0].answering);
  EXPECT_NEAR(ma.repeaters[0].lastAnswer, 0.1, 1e-9);
  EXPECT_NEAR(ma.repeaters[0].asksPerSec, 60, 1);
  EXPECT_NEAR(ma.repeaters[0].answersPerSec, 55, 1);
  EXPECT_NEAR(a->lossPercent, 10, 0.2);
  EXPECT_NEAR(a->lossAlonePercent, 15, 0.2);   // 10 % + 50 relayed answers per 1000 polls
  EXPECT_NEAR(a->viaRepeaterPerSec, 40, 1);
  EXPECT_NEAR(a->viaRepeaterPercent, 100.0 * 40 / 900, 0.2);
  EXPECT_EQ(rb.role, 1);
  EXPECT_EQ(rb.mainSerial, "OHDG-TESTA");
  EXPECT_TRUE(rb.following);
  EXPECT_EQ(rb.mainRssi, -60);
  EXPECT_NEAR(rb.heardPerSec[0], 100, 1);
  EXPECT_EQ(rb.heardRssi[0], -62);
  EXPECT_LT(b->viaRepeaterPerSec, 0);
  EXPECT_FALSE(transport->SetPairing("OHDG-TESTB/0", 1000));   // one set up as a repeater can't be a pairing target
}

// One that became a repeater on its own takes a pairing (it's a dongle again then). Its free slots are offered after
// the other dongles'.
TEST_F(Doorman, ARepeaterOnItsOwnCanBePairedTo) {
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  RepeaterFirmware rep{false, 1, 0x0A0B0C0D, &t, t};
  rep.ownRole = true;
  const RepeaterFirmware main{false, 0, RepeaterFirmware::kMainBase, &t, t};
  fake::onWrite = [&](fake::Handle& h, const std::vector<uint8_t>& w) { (h.path[0] == 'A' ? rep : main)(h, w); };
  for (int i = 0; i < 12; ++i) Step();
  for (const auto& r : transport->DoormanRepeaters())
    if (r.serial == "OHDG-TESTA") { EXPECT_EQ(r.role, 1); EXPECT_TRUE(r.autoRole); }
  const auto receivers = transport->Receivers();
  ASSERT_GE(receivers.size(), 2u);
  EXPECT_EQ(receivers.front().serial.rfind("OHDG-TESTB/", 0), 0u);
  EXPECT_EQ(receivers.back().serial.rfind("OHDG-TESTA/", 0), 0u);
  const size_t before = Sent("A0", 0x24);
  EXPECT_TRUE(transport->SetPairing("OHDG-TESTA/0", 10000));
  Step();
  EXPECT_EQ(Sent("A0", 0x24), before + 1);
}

// Whether a repeater has devices of its own (then it isn't updated from here).
TEST_F(Doorman, ARepeaterSaysWhetherItHasItsOwnDevices) {
  Plug("A", L"TESTA");
  RepeaterFirmware main{false, 0, RepeaterFirmware::kMainBase, &t, t};
  main.firmware = 0x0060; main.autoBase = 0x01030507; main.autoId = 0xAABBCCDD;
  int byte = 0;
  fake::onWrite = [&](fake::Handle& h, const std::vector<uint8_t>& w) { main.autoPaired = byte; main(h, w); };
  const int want[] = {-1, 0, 1};
  for (byte = 0; byte < 3; ++byte) {
    for (int i = 0; i < 24; ++i) Step();
    const auto reps = transport->DoormanRepeaters();
    ASSERT_EQ(reps.size(), 1u);
    ASSERT_EQ(reps[0].repeaters.size(), 1u);
    EXPECT_EQ(reps[0].repeaters[0].paired, want[byte]);
  }
}

namespace {
// The seq of the last command `cmd` written to `path`.
uint8_t LastSeq(const std::string& path, uint8_t cmd) {
  std::lock_guard lock(fake::m);
  for (auto h = fake::handles.rbegin(); h != fake::handles.rend(); ++h)
    if ((*h)->path == path)
      for (auto w = (*h)->written.rbegin(); w != (*h)->written.rend(); ++w)
        if (w->size() > 3 && (*w)[1] == cmd) return (*w)[2];
  return 0;
}
// Command 0x23's reply: a slot's counters since the dongle started.
std::vector<uint8_t> LinkStats(uint8_t seq, uint32_t polls, uint32_t ok, uint32_t bytes, uint32_t drops) {
  std::vector<uint8_t> r(63, 0);
  r[0] = 0x23;
  r[1] = seq;
  uint32_t v[15] = {polls, ok, 0, 0, 0, 0, bytes, drops};
  std::memcpy(r.data() + 3, v, sizeof v);
  return r;
}
}  // namespace

// A dongle that restarted (reset, replugged) counts from 0 again: the next 30 s line must not be
// the new counts taken from the old (that came out as 143,000 kB/s and 143M drops/s).
TEST_F(Doorman, ADongleThatRestartedStartsItsLinkStatsOver) {
  Plug("A", L"TESTA");
  Step();
  Connect("A", 0, kA1, 0b1);
  Queue("A0", Live(0b1, 0b1));   // slot 0 alone: every stats request is for it
  Step();
  const double t0 = t;
  // At `at`: a pass (its 30 s line, if due, and a stats request), then the reply read 10 ms later.
  const auto stats = [&](double at, uint32_t polls, uint32_t ok, uint32_t bytes, uint32_t drops) {
    t = at;
    Access::Pump(*transport, t);
    Queue("A0", LinkStats(LastSeq("A0", 0x23), polls, ok, bytes, drops));
    t += 0.01;
    Access::Pump(*transport, t);
  };
  stats(t0 + 40, 1000, 990, 150000, 5);
  stats(t0 + 70, 100, 98, 1000, 0);   // restarted
  stats(t0 + 100, 3100, 3038, 151000, 0);
  EXPECT_EQ(sink.CountContaining("link (30 s)"), 0u) << "the old counts taken from the new";
  t = t0 + 130;
  Access::Pump(*transport, t);
  EXPECT_EQ(sink.CountContaining("link (30 s)"), 1u);
  EXPECT_EQ(sink.CountContaining("link (30 s): slot 0: loss 2.0%, 5.0 kB/s, drops 0.0/s"), 1u);
}

// Replugged, a dongle starts from 0 too, but by its first stats reply its totals can already be past
// the old ones (it had only just started before): its stats start over when it's opened again.
TEST_F(Doorman, ADongleOpenedAgainStartsItsLinkStatsOver) {
  Plug("A", L"TESTA");
  Step();
  Connect("A", 0, kA1, 0b1);
  Queue("A0", Live(0b1, 0b1));
  Step();
  const double t0 = t;
  const auto stats = [&](double at, uint32_t polls, uint32_t ok, uint32_t bytes, uint32_t drops) {
    t = at;
    Access::Pump(*transport, t);
    Queue("A0", LinkStats(LastSeq("A0", 0x23), polls, ok, bytes, drops));
    t += 0.01;
    Access::Pump(*transport, t);
  };
  stats(t0 + 40, 100, 99, 1000, 0);
  t = t0 + 50;
  fake::Unplug("A");
  Access::Pump(*transport, t);
  ASSERT_EQ(sink.Count("Doorman Dongle OHDG-TESTA closed"), 1u);
  Plug("A", L"TESTA");
  for (int i = 0; i < 8 && !fake::Open("A0"); ++i) Step();
  ASSERT_EQ(sink.Count("Doorman Dongle OHDG-TESTA opened"), 2u);
  Queue("A0", Live(0b1, 0b1));
  Step();
  stats(t0 + 70, 2000, 1960, 100000, 0);   // up for 20 s: every total past the old ones
  stats(t0 + 100, 5000, 4900, 250000, 0);
  EXPECT_EQ(sink.CountContaining("link (30 s)"), 0u) << "the new counts taken from the old";
  t = t0 + 130;
  Access::Pump(*transport, t);
  EXPECT_EQ(sink.CountContaining("link (30 s)"), 1u);
  EXPECT_EQ(sink.CountContaining("link (30 s): slot 0: loss 2.0%, 5.0 kB/s, drops 0.0/s"), 1u);
}

namespace {
std::vector<uint8_t> ChannelReply(uint8_t seq, uint16_t mask, const std::array<uint8_t, 16>& loss) {
  std::vector<uint8_t> r(64, 0);
  r[0] = 0x27;
  r[1] = seq;
  r[2] = 0;
  r[3] = uint8_t(mask);
  r[4] = uint8_t(mask >> 8);
  for (int k = 0; k < 16; ++k) r[21 + k] = loss[size_t(k)];
  return r;
}
}  // namespace

TEST_F(Doorman, SingleDongleLogs30sChannelSummaryAlongsideLinkStats) {
  Plug("A", L"TESTA");
  Step();
  Queue("A0", Info(0x0034));
  Step();
  Connect("A", 0, kA1, 0b1);
  Queue("A0", Live(0b1, 0b1));
  Step();
  const double t0 = t;
  const auto stats = [&](double at, uint32_t polls, uint32_t ok, uint32_t bytes, uint32_t drops) {
    t = at;
    Access::Pump(*transport, t);
    Queue("A0", LinkStats(LastSeq("A0", 0x23), polls, ok, bytes, drops));
    t += 0.01;
    Access::Pump(*transport, t);
  };
  stats(t0 + 40, 1000, 990, 100000, 0);
  stats(t0 + 70, 4000, 3930, 250000, 0);
  // Feed a cmd 0x27 channel report inside the active [t0+70, t0+100] window: channels 0 and 1 off, rest at 4% loss.
  std::array<uint8_t, 16> loss;
  loss.fill(4);
  Queue("A0", ChannelReply(LastSeq("A0", 0x27), 0xFFFC, loss));
  t = t0 + 80;
  Access::Pump(*transport, t);
  t = t0 + 100;
  Access::Pump(*transport, t);
  EXPECT_EQ(sink.CountContaining("link (30 s): slot 0: loss 2.0%, 5.0 kB/s, drops 0.0/s"), 1u);
  EXPECT_EQ(sink.CountContaining("channels (30 s): home FFFF, mask FFFC (14/16 on), avg loss%: 2404=off 2409=off 2414=4"), 1u);
}

TEST_F(Doorman, The30sSyncLineReportsWindowDeltasOnlyWhenFollowing) {
  Plug("A", L"TESTA");
  Step();
  Queue("A0", Info(0x0035));
  Step();
  const double t0 = t + 1;
  const auto status = [&](double at, uint8_t mode, uint32_t windows, uint32_t heard, uint32_t lost, uint32_t restarts,
                          uint8_t slot, uint8_t reserve) {
    t = t0 + at;
    Access::Pump(*transport, t);
    const uint8_t seq = LastSeq("A0", 0x44);
    ASSERT_NE(seq, 0);
    std::vector<uint8_t> r(37, 0);
    r[0] = 0x44; r[1] = seq;
    uint8_t* d = r.data() + 3;
    d[0] = mode; d[3] = slot; d[4] = 5; d[33] = reserve;
    std::memcpy(d + 11, &lost, 4);
    std::memcpy(d + 21, &windows, 4);
    std::memcpy(d + 25, &heard, 4);
    std::memcpy(d + 29, &restarts, 4);
    t += 0.01;
    Queue("A0", std::move(r));
    Access::Pump(*transport, t);
  };
  const std::string prefix = "Doorman Dongle OHDG-TESTA sync (30 s): ";
  status(0, 2, 1000, 900, 5, 6, 103, 0);
  status(1.1, 2, 1020, 919, 5, 6, 97, 0);
  status(2.2, 2, 1040, 938, 5, 6, 97, 50);
  status(3.3, 2, 1060, 957, 5, 6, 103, 50);
  status(4.4, 2, 1080, 976, 5, 6, 103, 0);
  status(29, 0, 1700, 1570, 7, 8, 97, 0);
  EXPECT_EQ(sink.CountContaining(prefix), 0u);
  status(30.1, 2, 1720, 1583, 7, 9, 103, 50);
  EXPECT_EQ(sink.Count(prefix + "following, 720 listen windows, 683 with leader beacon, 2 sync losses, 3 cycle restarts"
                                ", shared slot 824 us x 5 (776-824 us, 4 changes), repeater reserve 400 us (0-400 us, 3 changes)"), 1u);

  status(31.2, 1, 1720, 1583, 7, 9, 103, 50);
  status(32.3, 1, 1720, 1583, 7, 9, 103, 25);
  status(33.4, 1, 1720, 1583, 7, 9, 100, 25);
  status(61, 1, 1720, 1583, 8, 11, 100, 50);
  EXPECT_EQ(sink.Count(prefix + "leading, 1 sync losses, 2 cycle restarts"
                                ", shared slot 800 us x 5 (800-824 us, 1 change), repeater reserve 400 us (200-400 us, 2 changes)"), 1u);
  status(92, 0, 1720, 1583, 9, 11, 100, 50);   // out of step at the mark: no line, the interval runs on
  EXPECT_EQ(sink.CountContaining(prefix), 2u);
  status(122.1, 1, 1720, 1583, 9, 11, 100, 50);
  EXPECT_EQ(sink.Count(prefix + "leading, 1 sync losses, 0 cycle restarts, shared slot 800 us x 5, repeater reserve 400 us"), 1u);

  status(124, 2, 1725, 1588, 9, 11, 80, 0);
  status(125.1, 2, 2, 1, 0, 0, 103, 20);   // the dongle reset its totals and timing baseline
  status(128, 2, 45, 40, 0, 0, 103, 20);
  EXPECT_EQ(sink.CountContaining(prefix), 3u);
  status(156, 2, 602, 581, 0, 0, 103, 20);
  EXPECT_EQ(sink.Count(prefix + "following, 600 listen windows, 580 with leader beacon, 0 sync losses, 0 cycle restarts"
                                ", shared slot 824 us x 5, repeater reserve 160 us"), 1u);
}

// Which of the two makes a dongle that isn't there (issue 358): each is told when its count goes up, not every second.
TEST_F(Doorman, FaultsInOtherDonglesAddressesAreToldOnce) {
  Plug("A", L"TESTA");
  Step();
  Queue("A0", Info(0x0061));
  Step();
  const double t0 = t + 1;
  const auto status = [&](double at, uint16_t mended, uint16_t refused) {
    t = t0 + at;
    Access::Pump(*transport, t);
    const uint8_t seq = LastSeq("A0", 0x44);
    ASSERT_NE(seq, 0);
    std::vector<uint8_t> r(64, 0);
    r[0] = 0x44; r[1] = seq;
    std::memcpy(r.data() + 3 + 39, &mended, 2);
    std::memcpy(r.data() + 3 + 41, &refused, 2);
    t += 0.01;
    Queue("A0", std::move(r));
    Access::Pump(*transport, t);
  };
  status(0, 0, 0);
  EXPECT_EQ(sink.CountContaining("since it started"), 0u);
  status(1.1, 1, 0);
  status(2.2, 1, 0);
  EXPECT_EQ(sink.CountContaining("changed in its memory and was put right (1 since it started)"), 1u);
  status(3.3, 1, 2);
  status(4.4, 1, 2);
  EXPECT_EQ(sink.CountContaining("passed the radio's check (2 since it started)"), 1u);
  EXPECT_EQ(sink.CountContaining("since it started"), 2u);
  status(5.5, 0, 0);   // restarted
  status(6.6, 1, 0);
  EXPECT_EQ(sink.CountContaining("changed in its memory and was put right (1 since it started)"), 2u);
}

// ---- device radio updates over the air ----
namespace {
// A VIVE Tracker 1.0 style radio image (app at 0x400): small, so a test sends it in a few dozen blocks.
std::string TestRadioImage(uint32_t version) {
  std::string img(0x480, '\0');
  auto put = [&](size_t at, uint32_t v) { for (int b = 0; b < 4; ++b) img[at + size_t(b)] = char(v >> (8 * b)); };
  put(0x00, 0x20003000);   // stack
  put(0x04, 0x00000401);   // reset, in the app
  put(0x10, 0x480);        // length
  put(0x18, version);
  for (size_t i = 0x40; i < img.size(); ++i) img[i] = char(i * 7);
  return img;
}
// A Valve nRF52 style radio image (app at 0x1000), what the 2.0 devices take.
std::string TestWm3Image(uint32_t version) {
  std::string img(0x1040, '\0');
  auto put = [&](size_t at, uint32_t v) { for (int b = 0; b < 4; ++b) img[at + size_t(b)] = char(v >> (8 * b)); };
  put(0x00, 0x20008000);   // stack
  put(0x04, 0x00001001);   // reset, in the app
  put(0x1C, 0x1040);       // length
  put(0x24, version);
  for (size_t i = 0x40; i < img.size(); ++i) img[i] = char(i * 7);
  return img;
}
// The radio's updater (radio-fw air_update) and its 'X' version, for one slot of dongle "A".
struct FakeRadio {
  int slot = 1;
  uint32_t version = 0;
  bool answersRestart = true;   // 'R' (radios without it are turned off instead)
  bool badSignature = false;    // its check of what was staged fails
  int commitAnswersLost = 0;    // '[' answers lost on the way back, the first ones
  std::string staged, committedSig;
  uint32_t offset = 0;          // where staging is ('X' says it: the length staged, 0 again after a restart)
  bool open = false, committed = false, restartAsked = false, poweredOff = false;
  bool silent = false;   // out of reach: answers nothing
  int opens = 0;         // 'Y' taken
  int commitsHeard = 0, reboots = 0;
  void Reply(const std::vector<uint8_t>& frame) {
    fake::Handle* h = fake::Open("A" + std::to_string(slot % 4));
    if (h) h->input.push_back(Stream(slot, frame));
  }
  void operator()(fake::Handle& h, const std::vector<uint8_t>& w) {
    if (h.path != "A0" || w.size() < 6 || w[1] != 0x21 || w[3] != slot) return;
    const std::vector<uint8_t> f(w.begin() + 5, w.begin() + 5 + w[4]);
    if (f.size() >= 3 && f[0] == 'P' && f[1] == 0x9f) { poweredOff = true; return; }
    if (f.size() >= 2 && f[0] == 'P' && f[1] == 0x95 && !silent) {   // the device restarts: a committed radio installs
      ++reboots;
      lh::radio::Image img;
      if (committed && lh::radio::Parse(staged, &img, nullptr)) version = img.version;
      open = false; offset = 0;
      return;
    }
    if (f.size() < 2 || f[0] != 0xF0 || silent) return;
    std::vector<uint8_t> r = {0xF0, f[1], 0};
    switch (f[1]) {
      case 'X':   // ver[4] open off[4]
        r = {0xF0, 'X', uint8_t(version), uint8_t(version >> 8), uint8_t(version >> 16), uint8_t(version >> 24), uint8_t(open)};
        for (int b = 0; b < 4; ++b) r.push_back(uint8_t(offset >> (8 * b)));
        break;
      case 'Y': open = true; staged.clear(); offset = 0; ++opens; break;
      case 'Z': {
        uint32_t off = 0;
        std::memcpy(&off, f.data() + 2, 4);
        if (!open || off != staged.size()) r[2] = 3;
        else staged.append(f.begin() + 6, f.end());
        const uint32_t at = offset = uint32_t(staged.size());
        for (int b = 0; b < 4; ++b) r.push_back(uint8_t(at >> (8 * b)));
        break;
      }
      case '[':   // as radios without the resend fix: the first '[' closes staging, so a resend is refused
        ++commitsHeard;
        if (!open || badSignature) r[2] = 1;
        else { committedSig.assign(f.begin() + 2, f.end()); committed = true; }
        open = false;
        if (commitAnswersLost > 0) { --commitAnswersLost; return; }
        break;
      case 'R': if (!answersRestart) return; restartAsked = true; break;
      default: return;
    }
    Reply(r);
  }
};
}  // namespace

class DoormanRadioUpdate : public Doorman {
 protected:
  fs::path images;
  FakeRadio radio;
  void SetUp() override {
    Doorman::SetUp();
    images = configs / "radio";
    fs::create_directories(images);
    std::ofstream(images / "doorman-radio-neo.bin", std::ios::binary) << TestRadioImage(DML_VERSION_HTC);
    std::ofstream(images / "doorman-radio-wm3.fw", std::ios::binary) << TestWm3Image(DML_VERSION_IDX);
  }
  // A 2.0 device on a radio too old to track with, so its update starts on its own; until the update ends.
  // `rejoins`: its restart is long enough for the dongle to see it gone and back.
  void UpdateWm3(bool rejoins = false) {
    radio.version = DML_RADIO_MIN_IDX - 1;
    Restart(true);
    Plug("A", L"TESTA");
    Step();
    Connect("A", 1, kA1, 0b10);
    const auto ended = [&] { return Slot1().update == "done" || Slot1().update == "failed"; };
    StepUntil([&] { return radio.reboots > 0 || ended(); }, 2000);
    if (rejoins && radio.reboots > 0) {
      Queue("A0", Live(0));
      Step(); Step();
      Connect("A", 1, kA1, 0b10);
    }
    StepUntil(ended, 200);
  }
  void Restart(bool autoUpdate) {
    transport->Stop();
    lh::usb::UsbTransportOptions options;
    options.steamLighthouseConfigDir = configs.string();
    options.radioImageDir = images.string();
    options.autoRadioUpdate = autoUpdate;
    transport = std::make_unique<lh::usb::UsbTransport>(&sink, options);
    sink.transport = transport.get();
    fake::onWrite = std::ref(radio);
  }
  lh::usb::UsbTransport::Receiver Slot1() {
    for (const auto& r : transport->Receivers())
      if (r.serial == "OHDG-TESTA/1") return r;
    return {};
  }
  void StepUntil(const std::function<bool()>& done, int steps = 400) {
    for (int i = 0; i < steps && !done(); ++i) Step();
  }
};

TEST_F(DoormanRadioUpdate, AnIncompatibleRadioIsUpdatedOnItsOwnAndRestarts) {
  radio.version = DML_RADIO_MIN_HTC - 1;   // older than this driver's dongles can talk to
  Restart(true);
  Plug("A", L"TESTA");
  Step();
  Connect("A", 1, kA1, 0b10);
  StepUntil([&] { return Slot1().radio != 0; });
  EXPECT_TRUE(Slot1().radioIncompatible);
  EXPECT_EQ(sink.CountContaining("is too old for this openhouse"), 1u);
  // Its data isn't taken while it's too old: no IMU reaches the device, though it's listed.
  for (int k = 0; k < 5; ++k) { Queue("A1", Imu(1, uint8_t(k))); Step(); }
  EXPECT_EQ(sink.imuSamples, 0);
  EXPECT_EQ(EndpointsOf(Serial(kA1)), 3u);
  StepUntil([&] { return radio.restartAsked; });
  ASSERT_TRUE(radio.committed);
  EXPECT_EQ(radio.staged.substr(0, 0x480), TestRadioImage(DML_VERSION_HTC));
  EXPECT_EQ(radio.committedSig, lh::radio::Signature(TestRadioImage(DML_VERSION_HTC)));
  StepUntil([&] { return Slot1().update == "turnOn"; }, 10);   // the slot table refreshes each second
  EXPECT_EQ(Slot1().update, "turnOn");   // restarting: waits for it to come back
  // It restarts: gone, back with the new radio.
  radio.version = DML_VERSION_HTC;
  Queue("A0", Live(0));
  Step(); Step();
  Connect("A", 1, kA1, 0b10);
  StepUntil([&] { return Slot1().update == "done"; }, 60);
  EXPECT_EQ(Slot1().update, "done");
  EXPECT_FALSE(Slot1().radioIncompatible);
  EXPECT_FALSE(radio.poweredOff);
}

// Any radio that isn't this openhouse's gets this one on its own, older or newer: a dongle and its radios always
// match the package. One that can still talk to the dongles is tracked meanwhile.
TEST_F(DoormanRadioUpdate, AnOldButCompatibleRadioIsUpdatedOnItsOwnAndTrackedMeanwhile) {
  radio.version = DML_RADIO_MIN_HTC;   // compatible; differs from the driver's own only if MIN != current
  ASSERT_NE(radio.version, DML_VERSION_HTC);
  Restart(true);
  Plug("A", L"TESTA");
  Step();
  Connect("A", 1, kA1, 0b10);
  StepUntil([&] { return Slot1().radio != 0; });
  EXPECT_FALSE(Slot1().radioIncompatible);
  for (int k = 0; k < 5; ++k) { Queue("A1", Imu(1, uint8_t(k))); Step(); }
  EXPECT_GT(sink.imuSamples, 0);   // a compatible radio's data is taken
  StepUntil([&] { return radio.committed; });
  EXPECT_TRUE(radio.committed);
  EXPECT_EQ(radio.staged.substr(0, 0x480), TestRadioImage(DML_VERSION_HTC));
}

TEST_F(DoormanRadioUpdate, ANewerRadioIsPutBackToThisOpenhousesOwn) {
  radio.version = DML_VERSION_HTC + 1;   // a test build newer than the package
  Restart(true);
  Plug("A", L"TESTA");
  Step();
  Connect("A", 1, kA1, 0b10);
  StepUntil([&] { return radio.committed; });
  EXPECT_TRUE(radio.committed);
  EXPECT_EQ(radio.staged.substr(0, 0x480), TestRadioImage(DML_VERSION_HTC));
}

TEST_F(DoormanRadioUpdate, ARadioWithoutRestartIsTurnedOffToInstall) {
  radio.version = DML_RADIO_MIN_HTC - 1;
  radio.answersRestart = false;
  Restart(true);
  Plug("A", L"TESTA");
  Step();
  Connect("A", 1, kA1, 0b10);
  StepUntil([&] { return radio.poweredOff; });
  EXPECT_TRUE(radio.poweredOff);
  StepUntil([&] { return Slot1().update == "turnOn"; }, 10);
  EXPECT_EQ(Slot1().update, "turnOn");
}

// A link that drops every 10-20 s (a Tracker 1.0 with a weak radio) never got a whole image through when each
// drop started it over: it continues where the radio's staging got to once the device is back.
TEST_F(DoormanRadioUpdate, ADropWhileSendingContinuesWhereTheRadioGotTo) {
  radio.version = DML_RADIO_MIN_HTC - 1;
  Restart(true);
  Plug("A", L"TESTA");
  Step();
  Connect("A", 1, kA1, 0b10);
  StepUntil([&] { return radio.staged.size() >= 0x200; });
  ASSERT_GE(radio.staged.size(), 0x200u);
  radio.silent = true;                 // out of reach, then gone
  Queue("A0", Live(0));
  StepUntil([&] { return sink.CountContaining("continuing when it answers again") > 0; }, 60);
  EXPECT_EQ(sink.CountContaining("continuing when it answers again"), 1u);
  EXPECT_EQ(sink.CountContaining("radio update failed"), 0u);
  const size_t had = radio.staged.size();
  radio.silent = false;                // back
  Connect("A", 1, kA1, 0b10);
  StepUntil([&] { return radio.committed; });
  ASSERT_TRUE(radio.committed);
  EXPECT_EQ(radio.opens, 1);           // carried on, not started over
  EXPECT_GE(radio.staged.size(), had);
  EXPECT_EQ(radio.staged.substr(0, 0x480), TestRadioImage(DML_VERSION_HTC));
  EXPECT_EQ(radio.committedSig, lh::radio::Signature(TestRadioImage(DML_VERSION_HTC)));
}

// Asked for (the Firmware Updater decides from the version the dongle remembers, before the device says its own)
// while the radio already runs this image: nothing is sent.
TEST_F(DoormanRadioUpdate, AnUpdateToWhatItRunsSendsNothing) {
  radio.version = DML_VERSION_HTC;
  Restart(true);
  Plug("A", L"TESTA");
  Step();
  Connect("A", 1, kA1, 0b10);
  StepUntil([&] { return Slot1().radio != 0; });
  ASSERT_TRUE(transport->StartRadioUpdate("OHDG-TESTA/1"));
  StepUntil([&] { return Slot1().update == "done"; }, 60);
  EXPECT_EQ(Slot1().update, "done");
  EXPECT_EQ(radio.opens, 0);
  EXPECT_FALSE(radio.committed);
}

TEST_F(DoormanRadioUpdate, A2Point0RadioIsRestartedIntoItsUpdate) {
  UpdateWm3(/*rejoins=*/true);
  EXPECT_EQ(Slot1().update, "done") << Slot1().updateError;
  EXPECT_EQ(radio.commitsHeard, 1);
  EXPECT_EQ(radio.committedSig, lh::radio::Signature(TestWm3Image(DML_VERSION_IDX)));
  EXPECT_GE(radio.reboots, 1);
  EXPECT_FALSE(radio.restartAsked);   // the whole device restarts, not the radio alone
  EXPECT_EQ(radio.version, DML_VERSION_IDX);
}

// The answer to '[' lost on the way back: its resend is refused by a radio that committed already. The device is
// restarted as after a commit, and the version it says then tells: it took it.
TEST_F(DoormanRadioUpdate, ACommitWhoseAnswerWasLostIsJudgedByTheVersionAfterARestart) {
  radio.commitAnswersLost = 1;
  UpdateWm3();
  EXPECT_EQ(radio.commitsHeard, 2);
  EXPECT_TRUE(radio.committed);
  EXPECT_GE(radio.reboots, 1);
  EXPECT_EQ(Slot1().update, "done") << Slot1().updateError;
  EXPECT_EQ(radio.version, DML_VERSION_IDX);
  EXPECT_EQ(sink.CountContaining("restarting it to see whether it took the update"), 1u);
}

// No answer to '[' at all: the same.
TEST_F(DoormanRadioUpdate, ACommitNeverAnsweredIsJudgedByTheVersionAfterARestart) {
  radio.commitAnswersLost = 100;
  UpdateWm3();
  EXPECT_GT(radio.commitsHeard, 2);
  EXPECT_GE(radio.reboots, 1);
  EXPECT_EQ(Slot1().update, "done") << Slot1().updateError;
  EXPECT_EQ(radio.version, DML_VERSION_IDX);
}

// The first '[' failed its check and that answer was lost: restarted, it comes back on its old radio and says so.
TEST_F(DoormanRadioUpdate, ARefusedCommitWhoseAnswerWasLostEndsOnTheOldRadio) {
  radio.badSignature = true;
  radio.commitAnswersLost = 1;
  UpdateWm3();
  EXPECT_FALSE(radio.committed);
  EXPECT_GE(radio.reboots, 1);
  EXPECT_EQ(Slot1().update, "failed");
  EXPECT_NE(Slot1().updateError.find("restarted on its old radio"), std::string::npos) << Slot1().updateError;
  EXPECT_EQ(radio.version, DML_RADIO_MIN_IDX - 1);
}

// Refused at the first try: the check failed, nothing is restarted.
TEST_F(DoormanRadioUpdate, ACommitRefusedAtOnceFailsWithoutARestart) {
  radio.badSignature = true;
  UpdateWm3();
  EXPECT_EQ(radio.commitsHeard, 1);
  EXPECT_EQ(radio.reboots, 0);
  EXPECT_EQ(Slot1().update, "failed");
  EXPECT_NE(Slot1().updateError.find("check of the firmware failed"), std::string::npos) << Slot1().updateError;
}

// The link drops between '[' and its answer (the radio drops its queued answers when it rejoins): once it's back
// it's restarted, and its version tells.
TEST_F(DoormanRadioUpdate, ADropWhileCheckingIsJudgedByTheVersionAfterARestart) {
  radio.version = DML_RADIO_MIN_IDX - 1;
  radio.commitAnswersLost = 1;
  Restart(true);
  Plug("A", L"TESTA");
  Step();
  Connect("A", 1, kA1, 0b10);
  StepUntil([&] { return radio.commitsHeard > 0; }, 2000);
  ASSERT_TRUE(radio.committed);
  radio.silent = true;                 // out of reach, then gone
  Queue("A0", Live(0));
  for (int k = 0; k < 4; ++k) Step();
  EXPECT_EQ(sink.CountContaining("radio update failed"), 0u);
  radio.silent = false;                // back
  Connect("A", 1, kA1, 0b10);
  StepUntil([&] { return Slot1().update == "done"; }, 200);
  EXPECT_EQ(Slot1().update, "done") << Slot1().updateError;
  EXPECT_EQ(radio.version, DML_VERSION_IDX);
  EXPECT_EQ(radio.opens, 1);           // not sent again
}

TEST_F(DoormanRadioUpdate, WithoutAnImageItFailsAndSaysWhy) {
  fs::remove(images / "doorman-radio-neo.bin");
  lh::usb::SetRadioImageDirectory("");   // forget the image loaded by an earlier test
  radio.version = DML_RADIO_MIN_HTC - 1;
  Restart(true);
  Plug("A", L"TESTA");
  Step();
  Connect("A", 1, kA1, 0b10);
  StepUntil([&] { return Slot1().update == "failed"; }, 60);
  EXPECT_EQ(Slot1().update, "failed");
  EXPECT_NE(Slot1().updateError.find("missing"), std::string::npos) << Slot1().updateError;
  EXPECT_FALSE(radio.open);
}

// openhouse-updater writing a dongle's firmware: the transport lets go of it until it's given back.
TEST_F(Doorman, AHeldDongleIsClosedUntilTakenBack) {
  Plug("A", L"TESTA");
  Step();
  Connect("A", 1, kA1, 0b10);
  ASSERT_NE(fake::Open("A0"), nullptr);
  ASSERT_EQ(EndpointsOf(Serial(kA1)), 3u);
  transport->HoldDoormanDongle("OHDG-TESTA", 120);
  Step(); Step();
  EXPECT_EQ(fake::Open("A0"), nullptr);       // every handle closed
  EXPECT_EQ(EndpointsOf(Serial(kA1)), 0u);    // its device dropped
  for (int i = 0; i < 5; ++i) Step();
  EXPECT_EQ(fake::Open("A0"), nullptr);       // and not opened again by the scans
  transport->HoldDoormanDongle("OHDG-TESTA", 0);
  for (int i = 0; i < 10 && !fake::Open("A0"); ++i) Step();
  EXPECT_NE(fake::Open("A0"), nullptr);
}

namespace {
// The 30 s link lines of a dongle, in order.
std::vector<std::string> LinkLines(const Sink& sink, const std::string& dongle) {
  std::lock_guard lock(sink.logMutex);
  std::vector<std::string> out;
  for (const auto& l : sink.logs)
    if (l.rfind("Doorman Dongle " + dongle + " link (30 s):", 0) == 0) out.push_back(l);
  return out;
}
// A slot entry's "N answers from a repeater (P%)" in a 30 s line; false without one.
bool FromRepeater(const std::string& line, unsigned* n, double* percent) {
  const size_t at = line.find(" answers from a repeater (");
  if (at == std::string::npos) return false;
  const size_t start = line.rfind(", ", at);
  return start != std::string::npos &&
         std::sscanf(line.c_str() + start + 2, "%u answers from a repeater (%lf%%)", n, percent) == 2;
}
}  // namespace

// A main logs its repeaters joining and leaving and relaying starting and stopping, once each, named by the
// serial an auto repeater sends; nothing while that stays the same, and at most a line in 30 s.
TEST_F(Doorman, AMainLogsItsRepeatersJoiningLeavingAndRelaying) {
  Plug("A", L"TESTA");
  RepeaterFirmware fw{false, 0, RepeaterFirmware::kMainBase, &t, t};
  fw.mask = 0;
  fw.firmware = 0x0033;   // repeaters that join on their own: from 0x0032
  fake::onWrite = [&fw](fake::Handle& h, const std::vector<uint8_t>& w) { fw(h, w); };
  const auto run = [&](double seconds) { for (const double end = t + seconds; t < end;) Step(); };
  const auto lines = [&] { return sink.CountContaining("Doorman Dongle OHDG-TESTA: repeaters in use"); };
  const std::string head = "Doorman Dongle OHDG-TESTA: repeaters in use ";
  run(10);
  ASSERT_EQ(sink.Count("Doorman Dongle OHDG-TESTA: main, repeaters in use 0x0"), 1u);
  EXPECT_EQ(lines(), 0u) << "none in use, as at the open";
  fw.mask = 1; fw.autoBase = 0x5A5A0001; fw.autoId = 0x0000C0DE;   // a spare dongle joins on its own
  run(10);
  EXPECT_EQ(sink.Count(head + "0x1, repeater 0 (0000C0DE) joined, standby"), 1u);
  EXPECT_EQ(lines(), 1u) << "one line, with its serial";
  run(60);
  EXPECT_EQ(lines(), 1u) << "nothing while it stays as it is";
  fw.relaying = true;
  run(3);
  EXPECT_EQ(sink.Count(head + "0x1, repeater 0 (0000C0DE), relaying"), 1u);
  for (int i = 0; i < 20; ++i) { fw.relaying = !fw.relaying; run(1); }   // on and off
  EXPECT_EQ(lines(), 2u) << "at most a line in 30 s";
  fw.relaying = false;
  run(15);
  EXPECT_EQ(sink.Count(head + "0x1, repeater 0 (0000C0DE), standby"), 1u) << "then the state at the end";
  EXPECT_EQ(lines(), 3u);
  fw.mask = 0; fw.autoBase = fw.autoId = 0;   // gone (unplugged, out of range)
  run(35);
  EXPECT_EQ(sink.Count(head + "0x0, repeater 0 (0000C0DE) left"), 1u);
  EXPECT_EQ(lines(), 4u);
}

// With a repeater in use, each slot's entry in the 30 s line counts the answers taken from it, and that against
// the slot's answers. Without one the line stays as it was, for the tools that read it.
TEST_F(Doorman, The30sLinkLineCountsAnswersFromARepeater) {
  Plug("A", L"TESTA");
  RepeaterFirmware fw{false, 0, RepeaterFirmware::kMainBase, &t, t};
  fw.mask = 0;
  fake::onWrite = [&fw](fake::Handle& h, const std::vector<uint8_t>& w) { fw(h, w); };
  const auto run = [&](double seconds) { for (const double end = t + seconds; t < end;) Step(); };
  Step();
  Queue("A0", Live(0b1, 0b1));
  Step();
  Queue("A0", Ident(0, kA1));
  run(100);
  const std::string plain = "Doorman Dongle OHDG-TESTA link (30 s): slot 0: loss 10.0%, 0.0 kB/s, drops 0.0/s, rssi 0/0 dBm";
  auto links = LinkLines(sink, "OHDG-TESTA");
  ASSERT_GE(links.size(), 2u);
  EXPECT_EQ(links.back(), plain) << "no repeater: as before";
  const size_t before = links.size();
  fw.mask = 1;   // 900 answers a second, 40 of them taken from the repeater
  run(65);
  links = LinkLines(sink, "OHDG-TESTA");
  ASSERT_GE(links.size(), before + 2);
  unsigned n = 0;
  double percent = 0;
  ASSERT_TRUE(FromRepeater(links.back(), &n, &percent)) << links.back();
  EXPECT_NEAR(n, 40 * 30, 40 * 1.5);
  EXPECT_NEAR(percent, 100.0 * 40 / 900, 0.3);
  EXPECT_EQ(links.back().rfind(plain + ", ", 0), 0u) << "added at the end";
  fw.mask = 0;
  run(65);
  links = LinkLines(sink, "OHDG-TESTA");
  EXPECT_EQ(links.back(), plain) << "none in use for a whole 30 s: as before again";
}

TEST_F(Doorman, AFailedWriteLogsWhy) {
  Plug("A", L"TESTA");
  Step();
  {
    std::lock_guard lock(fake::m);
    fake::Open("A0")->writeFails = true;
  }
  Step();
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTA: a write failed (fake error)"), 1u);
}

TEST_F(Doorman, AFailedReadLogsWhy) {
  Plug("A", L"TESTA");
  Step();
  {
    std::lock_guard lock(fake::m);
    fake::Open("A0")->readFails = true;
  }
  Step();
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTA: a read failed (fake error)"), 1u);
  EXPECT_EQ(sink.CountContaining("a write failed"), 0u);
}

TEST_F(Doorman, UsbCountersAreLoggedOnOpenAndOnChange) {
  Plug("A", L"TESTA");
  Step();
  Queue("A0", Info(0x0056));
  Step();
  EXPECT_EQ(Sent("A0", 0x02), 1u);   // asked right after the info reply
  Queue("A0", Usb(5, 0));
  Step();
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTA: usb: up 1.0 s, asserts 0 (last line 346), resets 1, suspends 0, dma defers 9, longest task gap 7 ms, last command 0.0 s ago"), 1u);
  Queue("A0", Usb(6, 0));         // nothing changed: no line
  Step();
  Queue("A0", Usb(0, 2));         // sent unasked: asserts rose
  Step();
  EXPECT_EQ(sink.CountContaining(": usb: "), 2u);
  EXPECT_EQ(sink.CountContaining(": usb: up 1.0 s, asserts 2 (last line 346), resets 1"), 1u);
  const int warns = sink.warns;
  Queue("A0", Usb(0, 2, 2000));   // sent unasked, no command for 2 s: logged though no counter changed
  Step();
  EXPECT_EQ(sink.CountContaining(": usb: "), 3u);
  EXPECT_EQ(sink.CountContaining("longest task gap 7 ms, last command 2.0 s ago"), 1u);
  EXPECT_EQ(sink.warns, warns + 1);
  Plug("B", L"TESTB");               // firmware before 0x0056: never asked, and a 0x02 reply isn't its counters
  Step();
  Queue("B0", Info(0x0055));
  for (int i = 0; i < 110; ++i) Step();   // past the 30 s poll
  Queue("B0", Usb(0, 1, 2000));
  Step();
  EXPECT_EQ(Sent("B0", 0x02), 0u);
  EXPECT_EQ(sink.CountContaining("OHDG-TESTB: usb: "), 0u);
}

// OUT stuck since before the driver started: the info reply never comes, so the firmware version stays unknown.
TEST_F(Doorman, ADriverStartedWithOutStuckLogsTheDonglesReports) {
  Plug("A", L"TESTA");
  Step();
  Queue("A0", Usb(0, 0, 2000));   // before any write failed: it may be one left from before the open (Linux)
  Step();
  EXPECT_EQ(sink.CountContaining(": usb: "), 0u);
  {
    std::lock_guard lock(fake::m);
    fake::Open("A0")->writeFails = true;
  }
  for (int i = 0; i < 8; ++i) Step();   // the write fails, and it's opened again 2 s later
  Queue("A0", Usb(0, 0, 4000));
  Step();
  EXPECT_EQ(sink.CountContaining("last command 4.0 s ago"), 1u);
}

// Linux reads nothing from a dongle no program has open: the report it sent unasked 2 s after the driver let go
// waits, and is read at the next open. It says nothing is wrong: not logged.
TEST_F(Doorman, AUsbReportLeftFromBeforeAnOpenIsNotLogged) {
  Plug("A", L"TESTA");
  Step();
  {
    std::lock_guard lock(fake::m);
    fake::Open("A0")->writeFails = true;   // an old write failure (a replug) no longer counts once it answers
  }
  for (int i = 0; i < 8; ++i) Step();
  Queue("A0", Info(0x0056));
  Step();
  transport->HoldDoormanDongle("OHDG-TESTA", 120);   // closed and opened again with no fault
  Step();
  transport->HoldDoormanDongle("OHDG-TESTA", 0);
  for (int i = 0; i < 10 && !fake::Open("A0"); ++i) Step();
  Queue("A0", Usb(0, 0, 2000));   // read before this open's info reply
  Step();
  EXPECT_EQ(sink.CountContaining("last command 2.0 s ago"), 0u);
  Queue("A0", Info(0x0056));
  Step();
  Queue("A0", Usb(0, 0, 4000));   // sent while it's open
  Step();
  EXPECT_EQ(sink.CountContaining("last command 4.0 s ago"), 1u);
}

TEST_F(Doorman, ACrashRecordIsLoggedOnOpen) {
  Plug("A", L"TESTA");
  Step();
  auto info = Info(0x0050);
  info[3 + 16] = 0xE8; info[3 + 17] = 0x03;   // up 1 s
  info[3 + 12] = 4;                           // RESETREAS: soft reset
  info[3 + 28] = 2; info[3 + 32] = 6;         // 2 crashes, the last a hang
  info[3 + 36] = 0x34; info[3 + 37] = 0x12; info[3 + 40] = 0x78; info[3 + 41] = 0x56;
  info[3 + 58] = 1;
  Queue("A0", info);
  Step();
  EXPECT_EQ(sink.Count("Doorman Dongle OHDG-TESTA: up 1.0 s, reset reason 0x4, crashes 2 (last: hang at pc 0x00001234 lr 0x00005678), safe mode"), 1u);
}

// A device sending IMU but no light while another on the dongle sees it: made to rejoin after 15 s,
// light mode commands sent to it every few seconds notwithstanding, and again once a minute while it stays
// dark. Only that device: the dongle is never restarted, and the one with light keeps its link.
TEST_F(Doorman, ADeviceDarkWhileOthersSeeLightRejoinsAloneAndNeverRestartsTheDongle) {
  Plug("A", L"TESTA");
  Step();
  Connect("A", 0, kA1, 0b11);
  Connect("A", 1, kA2, 0b11);
  const auto light = [](int slot) {
    std::vector<uint8_t> f(9, 0x10);
    f[0] = 'q';
    return Stream(slot, f);
  };
  const auto imu = [](int slot, uint32_t ticks) {   // timestamps stepping as a device's (not garbled)
    std::vector<uint8_t> f(18, 0);
    f[0] = 'p';
    std::memcpy(f.data() + 13, &ticks, 4);
    return Stream(slot, f);
  };
  const double t0 = t;
  double nextMode = t0;
  uint32_t ticks = 1;
  const auto run = [&](double until) {
    for (; t < until; t += 0.1) {
      ticks += 4800000;
      Queue("A0", imu(0, ticks));
      Queue("A1", imu(1, ticks));
      Queue("A1", light(1));
      if (t >= nextMode) { transport->SetOpticalSubProtocol(Serial(kA1), 1); nextMode = t + 3; }
      Access::Pump(*transport, t);
    }
  };
  run(t0 + 14);
  EXPECT_EQ(Sent("A0", 0x33), 0u) << "rejoined before 15 s";
  run(t0 + 16);
  EXPECT_EQ(Sent("A0", 0x33), 1u);
  EXPECT_EQ(sink.CountContaining("(" + Serial(kA1) + "): IMU but no light for 15 s"), 1u);
  run(t0 + 74);
  EXPECT_EQ(Sent("A0", 0x33), 1u) << "rejoined again within a minute";
  run(t0 + 200);
  EXPECT_EQ(Sent("A0", 0x33), 4u) << "one rejoin a minute while dark";
  EXPECT_EQ(Sent("A0", 0x12), 0u) << "restarted the dongle under the device with light";
  EXPECT_EQ(sink.CountContaining("(" + Serial(kA2) + "): IMU but no light"), 0u);
}

// Other apps on the dongle ask for the remembered radios every second and the driver's handle sees each answer: a
// slot's line is logged when what it remembers changes, not once per answer.
TEST_F(Doorman, RememberedRadiosAreLoggedOnlyWhenTheyChange) {
  Plug("A", L"TESTA");
  Step();
  Queue("A0", Info(0x0034));
  Step();
  const auto radios = [](uint32_t slot0, uint32_t slot1) {
    std::vector<uint8_t> r(64, 0);
    r[0] = 0x38;
    r[3] = 2;
    std::memcpy(r.data() + 4, &slot0, 4);
    std::memcpy(r.data() + 8, &slot1, 4);
    return r;
  };
  for (int i = 0; i < 5; ++i) {
    Queue("A0", radios(0x6A00002B, 0x0A00001B));
    t += 1;
    Access::Pump(*transport, t);
  }
  EXPECT_EQ(sink.CountContaining("slot 0: radio 0x6A00002B (remembered)"), 1u);
  EXPECT_EQ(sink.CountContaining("slot 1: radio 0x0A00001B (remembered)"), 1u);
  Queue("A0", radios(0x6A00002C, 0x0A00001B));   // slot 0 updated
  t += 1;
  Access::Pump(*transport, t);
  EXPECT_EQ(sink.CountContaining("slot 0: radio 0x6A00002C (remembered)"), 1u);
  EXPECT_EQ(sink.CountContaining("slot 1: radio 0x0A00001B (remembered)"), 1u);
}

// A wand's 'Q' carries its analog trigger as the byte at [12] of the buttons report (0..255 over the travel; the
// click bit only at the end), where the wired report has a u16 at 0x1a: it comes out as the trigger value.
TEST_F(Doorman, WandAnalogTriggerFromQFrames) {
  Plug("A", L"TESTA");
  Step();
  Connect("A", 1, kA1, 0b10);
  const auto q = [](uint8_t trigger, bool click) {
    std::vector<uint8_t> f(17, 0);
    f[0] = 'Q';
    f[1] = click ? 0x01 : 0x00;   // wired buttons bit 0: the trigger's click
    f[5] = trigger;               // report byte 12
    return f;
  };
  Queue("A1", Stream(1, q(0x00, false)));
  Queue("A1", Stream(1, q(0x80, false)));
  Queue("A1", Stream(1, q(0xff, true)));
  Step();
  std::lock_guard lock(sink.logMutex);
  ASSERT_EQ(sink.inputs.size(), 3u);
  EXPECT_EQ(sink.inputs[0].second.trigger, 0x00);
  EXPECT_EQ(sink.inputs[1].second.trigger, 0x80);
  EXPECT_EQ(sink.inputs[1].second.buttons & 0x01, 0x00);
  EXPECT_EQ(sink.inputs[2].second.trigger, 0xff);
  EXPECT_EQ(sink.inputs[2].second.buttons & 0x01, 0x01);
}

// With the hold on (300 s here), a device that had light on this link and then lost it is covered
// not stuck: no rejoin until the hold and 30 s are over, then one every 330 s, and the dongle
// is never restarted.
TEST_F(Doorman, ADeviceCoveredAfterHavingLightWaitsOutTheHoldAndNeverRestartsTheDongle) {
  sink.holdSeconds = 300;
  Plug("A", L"TESTA");
  Step();
  Connect("A", 0, kA1, 0b11);
  Connect("A", 1, kA2, 0b11);
  const auto light = [](int slot) {
    std::vector<uint8_t> f(9, 0x10);
    f[0] = 'q';
    return Stream(slot, f);
  };
  const auto imu = [](int slot, uint32_t ticks) {
    std::vector<uint8_t> f(18, 0);
    f[0] = 'p';
    std::memcpy(f.data() + 13, &ticks, 4);
    return Stream(slot, f);
  };
  const double t0 = t;
  uint32_t ticks = 1;
  const auto run = [&](double until) {
    for (; t < until; t += 0.1) {
      ticks += 4800000;
      Queue("A0", imu(0, ticks));
      Queue("A1", imu(1, ticks));
      Queue("A1", light(1));
      if (t < t0 + 5) Queue("A0", light(0));   // lit for 5 s, then under the towel
      Access::Pump(*transport, t);
    }
  };
  run(t0 + 5 + 329);
  EXPECT_EQ(Sent("A0", 0x33), 0u) << "rejoined a covered device during its hold";
  run(t0 + 5 + 331);
  EXPECT_EQ(Sent("A0", 0x33), 1u);
  EXPECT_EQ(sink.CountContaining("(" + Serial(kA1) + "): no light for 330 s since it had some"), 1u);
  run(t0 + 5 + 700);
  EXPECT_EQ(Sent("A0", 0x12), 0u) << "restarted the dongle for a covered device";
  EXPECT_EQ(Sent("A0", 0x33), 2u) << "one rejoin per 330 s";
  const auto pairedTo = [&](uint8_t id) {   // the slots reply (0x25) to the last request: slot 0's pair id
    std::vector<uint8_t> r(63);
    r[0] = 0x25; r[3] = 1; r[5] = id;
    Queue("A0", r);
    Step();
  };
  pairedTo(1);
  // Off and on again after its dark rejoin: maybe the same covered device relinking slowly, so it waits.
  Queue("A0", Live(0b10));
  Step();
  Connect("A", 0, kA1, 0b11);
  run(t + 61);
  EXPECT_EQ(Sent("A0", 0x33), 2u) << "a slot that dropped out lost its cover";
  EXPECT_EQ(Sent("A0", 0x12), 0u);
  // Paired to another device: a new link, dark from its start, is a stuck radio.
  pairedTo(2);
  EXPECT_TRUE(WaitFor([&] { return sink.CountContaining("slot 0: paired to another device") == 1; }));   // through the decoding thread
  Connect("A", 0, kB1, 0b11);
  run(t + 16);
  EXPECT_EQ(Sent("A0", 0x33), 3u);
  EXPECT_EQ(sink.CountContaining("(" + Serial(kB1) + "): IMU but no light for 15 s"), 1u);
}

// A dongle that dropped off USB and reopened has new links: a device lit before the drop that
// comes back with IMU but no light is a stuck radio, not covered, and rejoins at 15 s, not after the hold.
TEST_F(Doorman, ADeviceLitBeforeTheDongleReopenedIsNotCoveredAfterIt) {
  sink.holdSeconds = 300;
  Plug("A", L"TESTA");
  Step();
  Connect("A", 0, kB1, 0b11);
  Connect("A", 1, kA2, 0b11);
  const auto light = [](int slot) {
    std::vector<uint8_t> f(9, 0x10);
    f[0] = 'q';
    return Stream(slot, f);
  };
  const auto imu = [](int slot, uint32_t ticks) {
    std::vector<uint8_t> f(18, 0);
    f[0] = 'p';
    std::memcpy(f.data() + 13, &ticks, 4);
    return Stream(slot, f);
  };
  uint32_t ticks = 1;
  const auto run = [&](double until, bool lit0) {
    for (; t < until; t += 0.1) {
      ticks += 4800000;
      Queue("A0", imu(0, ticks));
      Queue("A1", imu(1, ticks));
      Queue("A1", light(1));
      if (lit0) Queue("A0", light(0));
      Access::Pump(*transport, t);
    }
  };
  run(t + 5, true);
  fake::Unplug("A");
  Step();
  ASSERT_EQ(sink.Count("Doorman Dongle OHDG-TESTA closed"), 1u);
  Plug("A", L"TESTA");
  for (int i = 0; i < 8 && sink.Count("Doorman Dongle OHDG-TESTA opened") < 2; ++i) Step();
  ASSERT_EQ(sink.Count("Doorman Dongle OHDG-TESTA opened"), 2u);
  Connect("A", 0, kB1, 0b11);
  Connect("A", 1, kA2, 0b11);
  run(t + 16, false);
  EXPECT_EQ(Sent("A0", 0x33), 1u) << "waited out the hold for a device lit only before the reopen";
  EXPECT_EQ(sink.CountContaining("(" + Serial(kB1) + "): IMU but no light for 15 s"), 1u);
}

// With the hold off, a lit-then-dark device is still covered or facing away, not stuck: it rejoins once
// 30 s are over and never restarts the dongle (that dropped every other device on it).
TEST_F(Doorman, ADeviceDarkAfterHavingLightWithTheHoldOffRejoinsButNeverRestartsTheDongle) {
  Plug("A", L"TESTA");
  Step();
  Connect("A", 0, kB2, 0b11);
  Connect("A", 1, kA2, 0b11);
  const auto light = [](int slot) {
    std::vector<uint8_t> f(9, 0x10);
    f[0] = 'q';
    return Stream(slot, f);
  };
  const auto imu = [](int slot, uint32_t ticks) {
    std::vector<uint8_t> f(18, 0);
    f[0] = 'p';
    std::memcpy(f.data() + 13, &ticks, 4);
    return Stream(slot, f);
  };
  const double t0 = t;
  uint32_t ticks = 1;
  const auto run = [&](double until) {
    for (; t < until; t += 0.1) {
      ticks += 4800000;
      Queue("A0", imu(0, ticks));
      Queue("A1", imu(1, ticks));
      Queue("A1", light(1));
      if (t < t0 + 5) Queue("A0", light(0));   // lit for 5 s, then dark
      Access::Pump(*transport, t);
    }
  };
  run(t0 + 5 + 28);
  EXPECT_EQ(Sent("A0", 0x33), 0u) << "rejoined before 30 s";
  run(t0 + 5 + 32);
  EXPECT_EQ(Sent("A0", 0x33), 1u);
  EXPECT_EQ(sink.CountContaining("(" + Serial(kB2) + "): no light for"), 1u);
  run(t0 + 5 + 120);
  EXPECT_EQ(Sent("A0", 0x12), 0u) << "restarted the dongle for a covered device";
}

// Let go of while a device's config is being read (openhouse-updater takes the dongle): its reader is waited for then,
// and not again once the dongle is back.
TEST_F(Doorman, AHoldWhileAConfigIsReadDoesNotJoinItsReaderTwice) {
  Plug("A", L"TESTA");
  Step();
  Queue("A0", Live(0b10));
  Step();
  Queue("A1", Ident(1, 0xA003));   // no cached config: read over the radio
  Step();
  ASSERT_GT(sink.CountContaining("reading device config over the radio"), 0u);
  transport->HoldDoormanDongle("OHDG-TESTA", 120);
  Step();
  ASSERT_EQ(fake::Open("A0"), nullptr);
  transport->HoldDoormanDongle("OHDG-TESTA", 0);
  for (int i = 0; i < 10 && !fake::Open("A0"); ++i) ASSERT_NO_THROW(Step());
  ASSERT_NE(fake::Open("A0"), nullptr);
  ASSERT_NO_THROW(Step());
}

// A pass reads at most 64 reports of an interface: the ones past that come with the next pass, none is lost.
TEST_F(Doorman, ABacklogPastOnePassLosesNoReport) {
  Plug("A", L"TESTA");
  Step();
  Connect("A", 1, kA1, 0b10);
  std::vector<int> expected, received;
  for (int id = 1; id <= 130; ++id) {
    std::vector<uint8_t> frame(27, 0);
    frame[0] = 't';
    frame[1] = 2;
    frame[2] = uint8_t(id);
    Queue("A1", Stream(1, frame));
    expected.push_back(id);
  }
  for (int pass = 0; pass < 4; ++pass) Step();
  std::lock_guard lock(sink.logMutex);
  for (const auto& input : sink.inputs) {
    ASSERT_FALSE(input.second.raw.empty());
    received.push_back(input.second.raw.front());
  }
  EXPECT_EQ(received, expected);
}

#ifndef _WIN32
// A device's cached config on a disk that doesn't answer (a pipe nobody writes to yet): the other devices' reports go
// on, and it's set up once the read is done. One that took the slot meanwhile gets its own config.
TEST_F(Doorman, ASlowConfigReadDoesntHoldUpTheOtherDevices) {
  Plug("A", L"TESTA");
  Plug("B", L"TESTB");
  Step();
  Connect("A", 1, kA1, 0b10);
  Queue("B0", Live(0b10));
  Step();
  const fs::path slow = configs / "lhr-0000b001" / "config.json";
  fs::remove(slow);
  ASSERT_EQ(mkfifo(slow.c_str(), 0600), 0);
  lh::usb::g_doormanInlineIo = false;
  Queue("B1", Ident(1, kB1));
  std::vector<uint8_t> frame(27, 0);
  frame[0] = 't';
  frame[1] = 2;
  for (int i = 0; i < 5; ++i) {
    Queue("A1", Stream(1, frame));
    Step();
  }
  {
    std::lock_guard lock(sink.logMutex);
    EXPECT_EQ(sink.inputs.size(), 5u);
  }
  EXPECT_EQ(sink.CountContaining(Serial(kB1) + ": connected"), 0u);
  Queue("B1", Ident(1, kB2));   // another device in that slot, before the first one's config came
  Step();
  std::ofstream(slow) << "{\"device_serial_number\":\"" << Serial(kB1) << "\"}";
  for (int i = 0; i < 200 && !sink.CountContaining(Serial(kB2) + ": connected"); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    Step();
  }
  EXPECT_EQ(sink.CountContaining(Serial(kB1) + ": connected"), 0u);
  EXPECT_EQ(sink.CountContaining(Serial(kB2) + ": connected"), 1u);
  EXPECT_NE(ImuConfigOf(Serial(kB2)).find(Serial(kB2)), std::string::npos);
}
#endif

namespace {
// The dongle's fail-safe check, one call per ms as its main loop does (at least).
struct FailsafeRun {
  failsafe_t f{};
  uint32_t now = 5000, resets = 0;
  int why = 0;
  void Run(uint32_t ms, bool mounted, bool quiet = false, bool armed = true) {
    for (uint32_t i = 0; i < ms; ++i, ++now)
      if (const int w = failsafe_step(&f, now, mounted, quiet, resets, armed); w && !why) why = w;
  }
  // The host resets it (twice, as an enumeration does) and has it configured again after ms.
  void Drop(uint32_t ms) { ++resets; Run(50, false); ++resets; Run(ms, false); }
  // Plugged in: nothing has opened it yet.
  void Plug() { ++resets; Run(50, false, false, false); ++resets; Run(200, false, false, false); }
};
}  // namespace

TEST(UsbFailsafe, DropsThatRecoverNeverTurnItOn) {
  FailsafeRun r;
  r.Plug();
  r.Run(60000, true);
  // Seconds of tracking between the drops of a dongle that was put in the fail-safe for them, each back in 1-2 s.
  for (const uint32_t up : {78000u, 101000u, 15000u, 11000u, 11000u, 11000u, 56000u, 66000u, 52000u}) {
    r.Drop(1500);
    r.Run(up, true);
  }
  EXPECT_EQ(r.why, 0);
}

TEST(UsbFailsafe, AHostThatCantKeepItTurnsItOn) {
  FailsafeRun r;   // configured, gone again within seconds, over and over
  r.Plug();
  for (int i = 0; i < 3; ++i) { r.Run(3000, true); r.Drop(1000); }
  EXPECT_EQ(r.why, 1);

  FailsafeRun never;   // it worked, then the host has no room for it
  never.Plug();
  never.Run(60000, true);
  for (int i = 0; i < 4; ++i) never.Drop(4000);
  EXPECT_EQ(never.why, 2);
}

TEST(UsbFailsafe, AGoodStretchStartsTheCountOver) {
  FailsafeRun r;
  r.Plug();
  for (int i = 0; i < 6; ++i) {   // two quick drops, then it holds
    r.Run(3000, true); r.Drop(500);
    r.Run(3000, true); r.Drop(500);
    r.Run(12000, true); r.Drop(500);
  }
  EXPECT_EQ(r.why, 0);
}

TEST(UsbFailsafe, ReplugsSleepAndUnusedDonglesDontCount) {
  FailsafeRun r;
  r.Plug();
  for (int i = 0; i < 6; ++i) { r.Run(3000, true); r.Run(1500, false, true); r.Drop(300); r.Drop(300); }
  EXPECT_EQ(r.why, 0);
  FailsafeRun idle;   // nothing opened it
  for (int i = 0; i < 8; ++i) { ++idle.resets; idle.Run(2000, true, false, false); }
  EXPECT_EQ(idle.why, 0);
}

// Every Tundra Tracker's config names the same device_serial_number (LHR-A6B3A15B). A Doorman slot with no
// 'H' identity takes its serial from the config, so several Tundras on one dongle claimed one serial: the
// first attached, the rest waited ("also on ...; kept on ...") for good. A slot whose config serial is
// already held by another slot of the same dongle now takes a serial of its own from its pairing id (the
// FICR DEVICEID in the 0x25 slot table).
TEST_F(Doorman, ASharedConfigSerialOnASecondSlotGetsASerialFromItsPairingId) {
  const std::string shared = "LHR-A6B3A15B";
  const std::vector<uint8_t> pair0 = {0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87};
  const std::vector<uint8_t> pair1 = {0x91, 0x82, 0x73, 0x64, 0x55, 0x46, 0x37, 0x28};
  const auto pairSerial = [](const std::vector<uint8_t>& id) {
    uint32_t a, b;
    std::memcpy(&a, id.data(), 4);
    std::memcpy(&b, id.data() + 4, 4);
    char s[16];
    std::snprintf(s, sizeof s, "LHR-%08X", unsigned(a * 2654435761u ^ b));
    return std::string(s);
  };
  // The Tundra's config over the radio: one zlib stream (features 0x10/0x11), its IMU ranges (0x01) and hw id (0x05).
  const std::string json = R"({"device_serial_number":"LHR-A6B3A15B"})";
  std::vector<uint8_t> z(compressBound(static_cast<uLong>(json.size())));
  uLongf zn = static_cast<uLongf>(z.size());
  ASSERT_EQ(compress(z.data(), &zn, reinterpret_cast<const Bytef*>(json.data()), static_cast<uLong>(json.size())), Z_OK);
  z.resize(zn);
  size_t off[2] = {0, 0};
  fake::onWrite = [&](fake::Handle& h, const std::vector<uint8_t>& w) {
    if (h.path != "A0" || w.size() < 8 || w[1] != 0x21) return;
    const int slot = w[3];
    if (slot < 0 || slot > 1) return;
    const std::vector<uint8_t> f(w.begin() + 5, w.begin() + 5 + w[4]);
    if (f.size() < 3 || f[0] != 0xC5) return;   // a feature request: [0xC5][tag][id]
    const uint8_t tag = f[1], id = f[2];
    std::vector<uint8_t> d;   // after [0xC4][tag]: the feature reply's bytes from the second on
    if (id == 0x10) {
      d = {uint8_t(z.size() >> 8), uint8_t(z.size())};
      off[slot] = 0;
    } else if (id == 0x11) {
      const size_t n = std::min<size_t>(16, z.size() - off[slot]);
      d.push_back(uint8_t(n));
      d.insert(d.end(), z.begin() + off[slot], z.begin() + off[slot] + n);
      off[slot] += n;
    } else if (id == 0x01) {
      d = {3, 2};   // IMU ranges: gyro 3, accel 2
    } else if (id == 0x05) {
      d.assign(44, 0);
      d[0] = 1;     // build
      d[40] = 9;    // hw id low byte: sensor type 9
    } else {
      return;
    }
    std::vector<uint8_t> frame = {0xC4, tag};
    frame.insert(frame.end(), d.begin(), d.end());
    if (fake::Handle* sh = fake::Open("A" + std::to_string(slot % 4))) sh->input.push_back(Stream(slot, frame));
  };

  Plug("A", L"TESTA");
  Step();
  std::vector<uint8_t> slots(63, 0);
  slots[0] = 0x25;
  slots[3] = 1;   // slot 0 paired
  std::memcpy(&slots[5], pair0.data(), 8);
  slots[13] = 1;  // slot 1 paired
  std::memcpy(&slots[15], pair1.data(), 8);
  Queue("A0", slots);
  Step();

  // Slot 0 alone: no 'H' identity comes, so it reads its config over the radio and takes the config serial.
  Queue("A0", Live(0b01));
  for (int i = 0; i < 200 && sink.attached.empty(); ++i) {
    Step();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_EQ(sink.attached, (std::vector<std::string>{shared}));

  // Slot 1 has the same config serial: instead of waiting for slot 0 to let go, it gets a serial from
  // its own pairing id.
  Queue("A0", Live(0b11));
  for (int i = 0; i < 200 && sink.attached.size() < 2; ++i) {
    Step();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_EQ(sink.attached, (std::vector<std::string>{shared, pairSerial(pair1)}));
  EXPECT_EQ(sink.CountContaining(pairSerial(pair1) + ": connected on Doorman Dongle OHDG-TESTA slot 1"), 1u);
  EXPECT_EQ(sink.CountContaining(shared + ": slot 1 reads the same serial as another slot of this dongle; using " +
                                 pairSerial(pair1) + " from its pairing id"), 1u);
}
