#include "ui.hpp"
#include "sw3.hpp"
#include "common/i18n.hpp"
#include "common/ui_language.hpp"
#include "common/ui_fonts.hpp"
#include "platform/platform.hpp"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <future>
#include <mutex>
#include <thread>
#include <iterator>

#ifdef _WIN32
#include <windows.h>
#endif

#include "common/doorman_boards.hpp"
#include "common/dongle_firmware.hpp"
#include "common/nordic_dfu.hpp"
#include "common/radio_image.hpp"
#include "common/valve_radio.hpp"
#include "common/ui_theme.hpp"
#include "lh/telemetry.hpp"

namespace openhouse::updater {

namespace {

const ImVec4 kGood = ImGui::ColorConvertU32ToFloat4(lh::ui::kGreen);
const ImVec4 kWarn = ImGui::ColorConvertU32ToFloat4(lh::ui::kYellow);
const ImVec4 kBad = ImGui::ColorConvertU32ToFloat4(lh::ui::kRed);
const ImVec4 kMuted = ImGui::ColorConvertU32ToFloat4(lh::ui::kMutedText);
const ImVec4 kInfo = ImGui::ColorConvertU32ToFloat4(lh::ui::kAccent);

std::string Hex8(uint32_t v) {
  char b[12];
  std::snprintf(b, sizeof b, "%08X", unsigned(v));
  return b;
}
std::string Hex4(int v) {
  char b[8];
  std::snprintf(b, sizeof b, "%04X", unsigned(v));
  return b;
}

bool BigButton(const char* label, float width = 0) { return ImGui::Button(label, ImVec2(width, ImGui::GetFrameHeight() * 1.3f)); }

bool TintButton(const char* label, const ImVec4& c, float width = 0) {
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(c.x * 0.55f, c.y * 0.55f, c.z * 0.55f, 1));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(c.x * 0.7f, c.y * 0.7f, c.z * 0.7f, 1));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(c.x * 0.45f, c.y * 0.45f, c.z * 0.45f, 1));
  const bool r = BigButton(label, width);
  ImGui::PopStyleColor(3);
  return r;
}

void Dot(const ImVec4& c) {
  const float fs = ImGui::GetFontSize();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + fs * 0.4f, p.y + fs * 0.55f), fs * 0.3f, ImGui::GetColorU32(c), 16);
  ImGui::Dummy(ImVec2(fs * 0.9f, fs));
  ImGui::SameLine();
}

// The package folder an app runs from: its own folder, or the one above (apps/).
fs::path ExeDir() {
#ifdef _WIN32
  wchar_t self[MAX_PATH * 2]{};
  GetModuleFileNameW(nullptr, self, DWORD(std::size(self)));
  return fs::path(self).parent_path();
#else
  std::error_code ec;
  fs::path dir = fs::read_symlink("/proc/self/exe", ec).parent_path();
  return ec ? fs::current_path() : dir;
#endif
}

std::string ReadAll(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

}  // namespace

Ui::Ui(Options options) : options_(std::move(options)), telemetry_(lh::telemetry::PortFromEnvironment()) {
  selected_ = options_.dongle;
  LoadNames();
}

Ui::~Ui() = default;

void Ui::SetUpImGui(float k) {
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  ImGui::GetStyle() = ImGuiStyle();
  ImGui::StyleColorsDark();
  ImGuiStyle& style = ImGui::GetStyle();
  style.WindowRounding = 0;
  style.FramePadding = ImVec2(8, 6);
  style.ItemSpacing = ImVec2(10, 8);
  style.WindowPadding = ImVec2(14, 14);
  style.ScaleAllSizes(k);
  style.FontScaleMain = k;
  lh::ui::ApplyTheme(k);
  style.Colors[ImGuiCol_ChildBg] = lh::ui::CardColor();
}

fs::path Ui::PackageFolder(const char* sub) const {
  std::error_code ec;
  const fs::path exe = ExeDir();
  // The package (apps/ inside it, or its root), then the installed copy the installer keeps.
  for (const fs::path& base : {exe, exe.parent_path(), exe / "package"}) {
    const fs::path p = base / "firmwares" / sub;
    if (fs::is_directory(p, ec)) return p;
  }
  return {};
}

bool Ui::Busy() const {
  std::lock_guard lock(*jobMutex_);
  for (const auto& [s, j] : dongleJobs_)
    if (j.state == "holding" || j.state == "writing" || j.state == "restarting") return true;
  for (const auto& [s, jobs] : radioJobs_)
    for (const auto& j : jobs)
      if (j.state == "sending" || j.state == "checking") return true;
  for (const auto& v : views_)
    for (const auto& d : v.devices)
      if (d.update == "sending" || d.update == "checking") return true;
  return false;
}

void Ui::Notify(const std::string& text) {
  if (!notified_.insert(text).second) return;
#ifndef _WIN32
  // Linux, also under Monado: the desktop's notification. (SteamVR's in-headset one comes from the
  // openhouse overlay, which watches the same firmware state.)
  std::string q = "'";
  for (char c : text) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
  q += "'";
  std::system(("notify-send -a openhouse openhouse " + q + " >/dev/null 2>&1 &").c_str());
#else
  (void)text;
#endif
}

void Ui::Poll(double now) {
  now_ = now;
  if (startT_ < 0) startT_ = now;
  manager_.Poll(now);
  telemetry_.Poll(now);
  for (const auto& r : telemetry_.TakeReplies())
    if (!r.ok) std::fprintf(stderr, "openhouse-updater: driver: %s\n", r.error.c_str());
  Refresh(now);
  AdvanceRuns(now);
  if (!options_.device.empty() && now - startT_ > 1) StartAsked(now);
  // --auto: every dongle with something to update starts once the dongles and the driver had a moment to
  // show up (devices that are off aren't waited for). After that, a device turned on later with an old
  // radio (or a dongle plugged in) starts too, in this window: once each.
  if (options_.automatic && now - startT_ > 2) {
    const bool first = !autoStarted_;
    autoStarted_ = true;
    int devices = 0;
    for (auto& v : views_) {
      const std::string serial = v.state.serial;
      const auto& run = runs_[serial];
      std::vector<int> slots;
      for (const auto& d : v.devices) {
        // paired again after its update was refused for another dongle's link key: due again
        const std::string tried = serial + "/" + std::to_string(d.slot) + "/" + d.pairId;
        const int key = v.state.slots[size_t(d.slot)].key;
        int& last = lastKey_[tried];
        if (last == 4 && (key == 3 || key == 5)) autoTried_.erase(tried);
        if (v.state.slots[size_t(d.slot)].active) last = key;
        if (d.outdated && d.on && !run.radios.count(d.slot) && autoTried_.insert(tried).second) slots.push_back(d.slot);
      }
      const bool dongle = v.firmwareOld && v.canUpdateHere && autoTried_.insert(serial).second;
      if (first && (dongle || !slots.empty())) {
        StartRun(v, false, true);
        devices += int(slots.size());
        continue;
      }
      if (run.active) { for (int slot : slots) { runs_[serial].radios.insert(slot); StartRadio(v, slot); devices++; } }
      else if (dongle || !slots.empty()) { StartRun(v, false, true); devices += int(slots.size()); }
      devices += StartOldRepeaters(v);   // a repeater that joined later (once each)
    }
    if (devices) Notify(devices == 1 ? TR("Updating a device's radio firmware") : TR("Updating your devices' radio firmware"));
  }
}

void Ui::Refresh(double now) {
  // SteamVR's Index radio package: what an Index or NekoVR radio from before its bank build is moved over with
  if (now - valvePackageT_ > 5) {
    valvePackageT_ = now;
    valvePackage_ = lh::valve_radio::IndexRadioPackage(lh::platform::SteamVRDirectory());
  }
  std::vector<DongleView> views;
  const fs::path dongleDir = PackageFolder("dongle");
  const uint16_t packaged = dongleDir.empty() ? 0 : lh::dongle_firmware::PackageVersion(dongleDir);
  // The driver's view of each slot, by receiver ("OHDG-.../3"), and device names.
  std::map<std::string, viewer::Receiver> rx;
  std::map<std::string, std::string> names;
  if (DriverRunning()) {
    for (const auto& r : telemetry_.Current().receivers)
      if (r.slot >= 0) rx[r.serial] = r;
    for (const auto& d : telemetry_.Current().devices)
      names[d.serial] = !d.name.empty() ? d.name : !d.model.empty() ? d.model : d.serial;
  }
  for (const auto& dongle : manager_.Dongles()) {
    DongleView v;
    v.dongle = dongle;
    v.state = dongle->Snapshot();
    const auto& st = v.state;
    if (!st.open) continue;
    const auto* board = lh::doorman_boards::Find(st.board, st.softdeviceVariant);
    v.label = (board ? std::string(board->indexRadio ? TR("Valve Index Radio") : board->display) : std::string(TR("Doorman Dongle"))) + "  " +
              (st.ReceiverRadio() ? lh::i18n::Fmt(TR("Radio %d"), st.hubPort) : dongle::ShortSerial(st.serial));
    v.canUpdateHere = st.Banked() && board && !dongleDir.empty() && lh::dongle_firmware::Has(dongleDir, *board);
    if (st.ValveSingleImage()) {   // moved onto the banks through Valve's bootloader: the Index and NekoVR zips, SteamVR's package
      bool zips = !dongleDir.empty();
      for (const auto& b : lh::doorman_boards::kBoards)
        if (b.indexRadio || b.nekoRadio) zips = zips && lh::dongle_firmware::Has(dongleDir, b);
      v.canUpdateHere = zips && !valvePackage_.empty();
    }
    // older or newer: the package's goes on; a Valve radio before its bank build, whatever its version
    v.firmwareOld = packaged && st.firmware && (st.firmware != packaged || st.ValveSingleImage());
    std::array<LocalRadioJob, dongle::kSlots> local;
    {
      std::lock_guard lock(*jobMutex_);
      auto& jobs = radioJobs_[st.serial];
      // Another device on a slot (a spare took it): the job and the run's place were for the one before.
      for (int i = 0; i < st.slotCount && i < dongle::kSlots; ++i)
        if (!jobs[size_t(i)].pairId.empty() && jobs[size_t(i)].pairId != st.slots[size_t(i)].pairId) {
          jobs[size_t(i)] = {};
          if (auto run = runs_.find(st.serial); run != runs_.end()) run->second.radios.erase(i);
        }
      local = jobs;
    }
    for (int i = 0; i < st.slotCount; ++i) {
      const auto& s = st.slots[size_t(i)];
      if (!s.used) continue;
      DeviceRow d;
      d.slot = i;
      d.pairId = s.pairId;
      d.on = s.active;
      d.radio = s.active && s.radio ? s.radio : s.storedRadio;
      d.name = !s.nickname.empty() ? s.nickname : !s.id.model.empty() ? s.id.model : !s.id.serial.empty() ? s.id.serial : "";
      const auto r = rx.find(st.serial + "/" + std::to_string(i));
      if (r != rx.end()) {
        if (r->second.radio) d.radio = r->second.radio;
        d.on = r->second.linked;
        d.serial = r->second.connected;
        if (!r->second.connected.empty() && names.count(r->second.connected)) d.name = names[r->second.connected];
        if (r->second.update != "none") { d.update = r->second.update; d.progress = r->second.updateProgress; d.error = r->second.updateError; }
      }
      // the name: the one known now is remembered (by the radio's pair id), for when it's off
      if (!s.pairId.empty()) {
        if (!d.name.empty()) RememberName(s.pairId, d.name);
        else if (auto n = names_.find(s.pairId); n != names_.end()) d.name = n->second;
      }
      if (d.name.empty()) d.name = TR("Paired device");
      const auto& j = local[size_t(i)];
      if (!j.state.empty() && (r == rx.end() || d.update.empty())) { d.update = j.state; d.progress = j.progress; d.error = j.error; }
      d.incompatible = lh::radio::Incompatible(d.radio);
      d.outdated = lh::radio::Outdated(d.radio);
      v.devices.push_back(d);
    }
    views.push_back(std::move(v));
  }
  // A radio in Valve's bootloader (or restarting out of it) is off USB as a dongle for a while: its card stays.
  {
    std::lock_guard lock(*jobMutex_);
    for (auto& old : views_) {
      const auto j = dongleJobs_.find(old.state.serial);
      const bool moving = j != dongleJobs_.end() && j->second.valve && (j->second.state == "writing" || j->second.state == "restarting");
      if (moving && std::none_of(views.begin(), views.end(), [&](const DongleView& x) { return x.state.serial == old.state.serial; }))
        views.push_back(std::move(old));
    }
  }
  // A receiver's radios together (where its first one is), by radio number.
  std::vector<size_t> order;
  std::vector<bool> taken(views.size());
  for (size_t i = 0; i < views.size(); ++i) {
    if (taken[i]) continue;
    if (!views[i].state.ReceiverRadio()) { order.push_back(i); taken[i] = true; continue; }
    std::vector<size_t> group;
    for (size_t j = i; j < views.size(); ++j)
      if (!taken[j] && views[j].state.ReceiverRadio() && views[j].state.hub == views[i].state.hub) group.push_back(j), taken[j] = true;
    std::sort(group.begin(), group.end(), [&](size_t a, size_t b) { return views[a].state.hubPort < views[b].state.hubPort; });
    order.insert(order.end(), group.begin(), group.end());
  }
  views_.clear();
  for (size_t i : order) views_.push_back(std::move(views[i]));
  std::set<std::string> keys;
  for (const auto& v : views_) keys.insert(Key(v));
  if (keys.size() == 1 && selected_.empty()) { selected_ = *keys.begin(); autoSelected_ = true; }
  // More than one dongle (or receiver) with something to update (its own firmware or a device's radio): the main
  // page, so all of them show. Not over a page picked by hand.
  std::set<std::string> needing;
  for (const auto& v : views_) {
    bool any = v.firmwareOld;
    for (const auto& d : v.devices) any |= d.outdated || d.incompatible;
    if (any) needing.insert(Key(v));
  }
  if (needing.size() > 1 && autoSelected_ && !selected_.empty()) { selected_.clear(); autoSelected_ = false; }
  if (!selected_.empty() && !keys.count(selected_) && keys.size() > 1) selected_.clear();
}

// Device names by pair id, kept between runs ("pairId<TAB>name" lines).
static fs::path NamesFile() { return fs::u8path(lh::platform::DataDirectory() + "/updater-names.txt"); }
void Ui::LoadNames() {
  std::ifstream in(NamesFile());
  std::string line;
  while (std::getline(in, line))
    if (const size_t t = line.find('\t'); t != std::string::npos && t + 1 < line.size()) names_[line.substr(0, t)] = line.substr(t + 1);
}
void Ui::RememberName(const std::string& pairId, const std::string& name) {
  if (name.find_first_of("\t\n") != std::string::npos) return;
  std::string& n = names_[pairId];
  if (n == name) return;
  n = name;
  std::ofstream out(NamesFile(), std::ios::trunc);
  for (const auto& [id, nm] : names_) out << id << '\t' << nm << '\n';
}

// ---- updates ----

void Ui::StartRadio(DongleView& v, int slot) {
  const std::string serial = v.state.serial;
  if (DriverRunning()) {
    // The driver has the dongle: it runs the update and reports it in its telemetry.
    telemetry_.SendCommand("{\"cmd\":\"updateRadio\",\"receiver\":\"" + serial + "/" + std::to_string(slot) + "\"}");
    return;
  }
  const auto& s = v.state.slots[size_t(slot)];
  const uint32_t radio = s.active && s.radio ? s.radio : s.storedRadio;
  auto set = [mutex = jobMutex_, this, serial, slot, pairId = s.pairId](const std::string& state, float progress, const std::string& error) {
    std::lock_guard lock(*mutex);
    auto& j = radioJobs_[serial][size_t(slot)];
    j.pairId = pairId;
    j.state = state;
    j.progress = progress;
    j.error = error;
  };
  if (!s.active) { set("waiting", 0, ""); return; }   // started once it's on (AdvanceRuns)
  const fs::path dir = PackageFolder("radio");
  lh::radio::Image image;
  std::string error;
  const auto family = lh::radio::FamilyOf(radio);
  if (dir.empty() || !lh::radio::Parse(ReadAll(dir / lh::radio::FileName(family)), &image, &error) || image.family != family) {
    set("failed", 0, lh::i18n::Fmt(TR("%s is missing next to the app"), lh::radio::FileName(family)));
    return;
  }
  set("sending", 0, "");
  {
    std::lock_guard lock(*jobMutex_);
    radioJobs_[serial][size_t(slot)].target = image.version;
  }
  v.dongle->UpdateRadio(
      slot, image.data, image.version, [set](float p) { set("sending", p, ""); },
      [mutex = jobMutex_, this, serial, slot](bool ok, const std::string& message) {
        std::lock_guard lock(*mutex);
        auto& j = radioJobs_[serial][size_t(slot)];
        j.state = ok ? "turnOn" : "failed";
        j.error = ok ? std::string() : message;
        j.sentT = now_;
        j.left = false;   // gone only once it's seen gone: until then its version is the old one
      });
}

// Reject a missing or mislabelled SW3 package before requesting a bank erase.
static uint16_t Sw3Version(const fs::path& dir) {
  const auto* board = lh::doorman_boards::Named("sw3");
  std::vector<uint8_t> data;
  if (!board || dir.empty() || !lh::dongle_firmware::Read(dir, *board, "board.json", &data)) return 0;
  auto meta = nlohmann::json::parse(data, nullptr, false);
  if (!meta.is_object() || meta["name"] != board->name || meta["id"] != board->id ||
      meta["softdevice"] != true || meta["flash"] != "valve") return 0;
  return lh::dongle_firmware::Version(dir, *board);
}

// The driver lets go of the dongle first (it would keep sending its own commands between ours, and
// the dongle's erase stalls them): the firmware goes in once it has.
void Ui::StartDongleUpdate(DongleView& v, bool installSw3) {
  const std::string serial = v.state.serial;
  const bool hold = DriverRunning();
  DongleJob next{"holding", 0, "", now_, hold};
  if (installSw3 || v.state.Sw3Radio()) {
    next.sw3Version = Sw3Version(PackageFolder("dongle"));
    if (!next.sw3Version || (v.state.bank != 1 && v.state.bank != 2)) {
      std::lock_guard lock(*jobMutex_);
      dongleJobs_[serial] = {"failed", 0, TR("Check the SW3 firmware package and reconnect the receiver"), now_};
      return;
    }
    next.sw3Bank = 3 - v.state.bank;
  }
  {
    std::lock_guard lock(*jobMutex_);
    dongleJobs_[serial] = next;
  }
  if (hold) {
    telemetry_.SendCommand("{\"cmd\":\"holdDongle\",\"receiver\":\"" + serial + "\",\"seconds\":120}");
    return;
  }
  WriteDongle(v);
}

void Ui::ReleaseDongle(const std::string& serial) {
  if (telemetry_.Connected()) telemetry_.SendCommand("{\"cmd\":\"holdDongle\",\"receiver\":\"" + serial + "\",\"seconds\":0}");
}

void Ui::WriteDongle(DongleView& v) {
  if (v.state.ValveSingleImage()) { MigrateRadio(v); return; }
  const std::string serial = v.state.serial;
  DongleJob pending;
  {
    std::lock_guard lock(*jobMutex_);
    pending = dongleJobs_[serial];
  }
  const bool held = pending.held;
  const auto* board = pending.sw3Bank ? lh::doorman_boards::Named("sw3")
                                     : lh::doorman_boards::Find(v.state.board, v.state.softdeviceVariant);
  const fs::path dir = PackageFolder("dongle");
  std::vector<uint8_t> image;
  auto& job = dongleJobs_[serial];
  if (pending.sw3Bank && ((!v.state.Sw3Radio() && !(v.state.NekoSync() && v.state.tundraHub)) || !v.state.softdeviceVariant ||
                          v.state.bank != 3 - pending.sw3Bank || Sw3Version(dir) != pending.sw3Version)) {
    std::lock_guard lock(*jobMutex_);
    job = {"failed", 0, TR("The receiver changed during the update"), now_, held};
    return;
  }
  if (!board || dir.empty() || !lh::dongle_firmware::Read(dir, *board, lh::doorman_boards::BankEntry(v.state.bank), &image) || image.size() < 1024) {
    std::lock_guard lock(*jobMutex_);
    job = {"failed", 0, TR("The dongle's firmware is missing next to the app"), now_, held};
    return;
  }
  {
    std::lock_guard lock(*jobMutex_);
    job.state = "writing";
    job.startT = now_;
  }
  v.dongle->BankUpdate(
      std::move(image),
      [mutex = jobMutex_, this, serial](float p) { std::lock_guard lock(*mutex); dongleJobs_[serial].progress = p; },
      [mutex = jobMutex_, this, serial](bool ok, const std::string& message) {
        std::lock_guard lock(*mutex);
        auto& j = dongleJobs_[serial];
        j.state = ok ? "restarting" : "failed";
        j.error = ok ? std::string() : message;
        j.startT = now_;
      });
}

namespace {
std::mutex g_valveFlash;   // one radio in Valve's bootloader at a time: each is told apart by its hub port or by appearing
}  // namespace

// An Index or NekoVR radio from before its bank build: Valve's bootloader installs the bank build's image (the boot
// stub with bank A), as the installer does; from then on it updates itself. A failed transfer leaves it in Valve's
// bootloader, where the installer (or this again) can still reach it.
void Ui::MigrateRadio(DongleView& v) {
  const std::string serial = v.state.serial;
  const bool nekoBuild = v.state.NekoRadio();
  // A radio on its receiver's hub running the synced build makes it a synced receiver (the driver holds the others'
  // bootloaders, so they aren't read).
  const bool hubSync = v.state.ReceiverRadio() && std::any_of(views_.begin(), views_.end(), [&](const DongleView& o) {
    return o.state.ReceiverRadio() && o.state.hub == v.state.hub && o.state.NekoSync();
  });
  {
    std::lock_guard lock(*jobMutex_);
    auto& j = dongleJobs_[serial];
    j = {"writing", 0, "", now_, j.held, true};
  }
  std::thread([this, mutex = jobMutex_, serial, nekoBuild, hubSync, dongle = v.dongle, dir = PackageFolder("dongle"), package = valvePackage_] {
    const auto set = [&](const std::string& state, float progress, const std::string& error) {
      std::lock_guard lock(*mutex);
      auto& j = dongleJobs_[serial];
      j.state = state; j.progress = progress; j.error = error;
      if (state != "writing") j.startT = now_;
    };
    std::lock_guard one(g_valveFlash);
    // Behind a NekoVR receiver's hub its bootloader is the one on its port, and its image the NekoVR build for its
    // receiver, synced or Index HMD: from the version its bootloader holds or hubSync (an Index build there moves over too).
    std::string hub;
    const int port = lh::dfu::NekoVrHubPort(0x6767, 0x0727, serial, &hub);
    const bool neko = nekoBuild || port;
    std::error_code ec;
    std::map<std::string, fs::path> images;   // by board name, extracted next to each other in the temp folder
    for (const auto& b : lh::doorman_boards::kBoards) {
      if (neko ? !b.nekoRadio : !b.indexRadio) continue;
      const fs::path path = fs::temp_directory_path(ec) / ("openhouse-" + std::string(b.name) + "-image.bin");
      if (!lh::dongle_firmware::Extract(dir, b, "image.bin", path)) {
        set("failed", 0, TR("The dongle's firmware is missing next to the app"));
        for (const auto& [n, f] : images) fs::remove(f, ec);
        return;
      }
      images[b.name] = path;
    }
    const lh::valve_radio::ImageFor imageFor = [&](uint32_t& version) {
      const bool sync = hubSync || version == lh::valve_radio::kNekoSyncVersion;
      if (neko) version = lh::valve_radio::NekoSignVersion(sync, version);
      for (const auto& b : lh::doorman_boards::kBoards)
        if (images.count(b.name) && (!neko || b.nekoSync == sync)) return lh::platform::PathUtf8(images[b.name]);
      return std::string("-");   // (none: fails before anything is written)
    };
    const auto enter = [&](std::string& bootSerial, std::string* why) {
      auto done = std::make_shared<std::promise<bool>>();
      auto ok = done->get_future();
      dongle->EnterBootloader([done](bool replied, const std::string&) { done->set_value(replied); });
      if (ok.wait_for(std::chrono::seconds(5)) != std::future_status::ready || !ok.get()) {
        *why = TR("the dongle didn't answer");
        return false;
      }
      if (!port) return true;   // the Index's: the bootloader that appears
      for (const auto start = std::chrono::steady_clock::now(); std::chrono::steady_clock::now() - start < std::chrono::seconds(15);) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        for (const auto& b : lh::dfu::FindValveBootloaders()) {
          std::string at;
          if (lh::dfu::NekoVrHubPort(0x28DE, 0x2104, b.serial, &at) == port && at == hub) { bootSerial = b.serial; return true; }
        }
      }
      *why = TR("the radio didn't come up in its bootloader: unplug the receiver, plug it back in and try again");
      return false;
    };
    // An Index radio takes a bootloader that appears, never one on a NekoVR receiver's hub.
    const auto receivers = [] {
      std::set<std::string> hubs;
      for (const auto& b : lh::dfu::FindValveBootloaders()) {
        std::string at;
        if (lh::dfu::NekoVrHubPort(0x28DE, 0x2104, b.serial, &at)) hubs.insert(at);
      }
      return hubs;
    };
    std::string error;
    const bool ok = lh::valve_radio::FlashIndexRadio("", enter, false, "", package,
                                                     [&](float f, const std::string&) { set("writing", f, ""); }, &error, receivers, imageFor);
    for (const auto& [n, f] : images) fs::remove(f, ec);
    set(ok ? "restarting" : "failed", ok ? 1.f : 0.f, error);
  }).detach();
}

void Ui::StartRun(DongleView& v, bool ask, bool automatic) {
  // Devices that are off would miss their update: asked first.
  int off = 0;
  for (const auto& d : v.devices) off += !d.on;
  if (ask && off) { confirmFor_ = v.state.serial; return; }
  Run& run = runs_[v.state.serial];
  run = {};
  run.active = true;
  for (const auto& d : v.devices) {
    // Off with an old (or unknown) radio: waits for it to be turned on. Not when it started on its own: a device
    // that's off updates once it connects (then it starts again), the dongle doesn't wait for it.
    if (automatic && !d.on) continue;
    if (d.outdated || (!d.on && !d.radio)) {
      run.radios.insert(d.slot);
      StartRadio(v, d.slot);
    }
  }
  StartOldRepeaters(v);   // over the air, before the dongle's own (it waits for them)
  run.dongleNext = v.firmwareOld && v.canUpdateHere;
}

void Ui::AdvanceRuns(double now) {
  // Local radio jobs: waiting ones start once their device is on; restarted ones are done once it's
  // back on the new radio.
  for (auto& v : views_) {
    for (const auto& d : v.devices) {
      LocalRadioJob j;
      {
        std::lock_guard lock(*jobMutex_);
        j = radioJobs_[v.state.serial][size_t(d.slot)];
      }
      if (j.state == "waiting" && d.on && !DriverRunning()) StartRadio(v, d.slot);
      if (j.state == "turnOn") {
        std::lock_guard lock(*jobMutex_);
        auto& live = radioJobs_[v.state.serial][size_t(d.slot)];
        const auto& s = v.state.slots[size_t(d.slot)];
        if (!s.active) { live.left = true; live.backT = -1; }
        else if (s.radio && s.radio == live.target) live.state = "done";
        else if (s.radio && live.left) {   // back, still old: only a failure after a while (the first read can be stale)
          if (live.backT < 0) live.backT = now;
          if (now - live.backT > 20) { live.state = "failed"; live.error = TR("the update didn't install; try again"); }
        }
      }
    }
    // The driver has let go of it (it closes within a pass; a moment more for the OS): written now.
    bool write = false;
    {
      std::lock_guard lock(*jobMutex_);
      auto it = dongleJobs_.find(v.state.serial);
      if (it != dongleJobs_.end() && it->second.state == "holding" && now - it->second.startT > 1.5) write = true;
      // The dongle back after its restart.
      if (it != dongleJobs_.end() && it->second.state == "restarting") {
        auto& j = it->second;
        if (j.sw3Bank ? v.state.Sw3Radio() && v.state.bank == j.sw3Bank && v.state.firmware == j.sw3Version
                      : !v.firmwareOld) j.state = "done";
      }
    }
    if (write) WriteDongle(v);
  }
  std::vector<std::string> release;
  {
    std::lock_guard lock(*jobMutex_);
    for (auto& [serial, j] : dongleJobs_) {
      // gone and never back with the new firmware
      if (j.state == "restarting" && now - j.startT > (j.valve ? 90 : 30)) { j.state = "failed"; j.error = TR("it didn't come back: unplug it and plug it back in"); }
      // over: the driver takes it back
      if (j.held && (j.state == "done" || j.state == "failed")) { j.held = false; release.push_back(serial); }
    }
  }
  for (const auto& serial : release) ReleaseDongle(serial);
  // A run's dongle update follows its radios: once none is still being sent.
  for (auto& [serial, run] : runs_) {
    if (!run.active) continue;
    auto v = std::find_if(views_.begin(), views_.end(), [&](const auto& x) { return x.state.serial == serial; });
    if (v == views_.end()) continue;
    bool sending = false;
    for (const auto& d : v->devices)
      if (run.radios.count(d.slot) && (d.update == "sending" || d.update == "checking" || d.update == "restarting")) sending = true;
    {   // its repeaters: the main's restart would cut their update off
      std::lock_guard lock(*jobMutex_);
      for (int k = 0; k < dongle::kMaxRepeaters; ++k)
        if ((v->state.autoMask >> k) & 1) {
          const auto it = repJobs_.find(v->state.autoReps[size_t(k)].serial);
          if (it != repJobs_.end() && it->second.state == "sending") sending = true;
        }
    }
    if (!sending && run.dongleNext && !run.dongleStarted && now - startT_ > 1) {
      run.dongleStarted = true;
      StartDongleUpdate(*v);
    }
    if (!sending && (!run.dongleNext || run.dongleStarted)) run.active = false;
  }
}

// ---- drawing ----

std::string Ui::Key(const DongleView& v) {
  return v.state.ReceiverRadio() ? "receiver:" + v.state.hub : v.state.serial;
}

void Ui::Draw(float width, float height) {
  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(ImVec2(width, height));
  ImGui::Begin("##updater", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
  lh::ui::Snow(ImGui::GetWindowDrawList(), ImGui::GetWindowPos(), ImGui::GetWindowSize());
  const float fs = ImGui::GetFontSize();
  if (logo_) {
    ImGui::Image(ImTextureRef(ImTextureID(logo_)), ImVec2(fs * 2.4f, fs * 2.4f));
    ImGui::SameLine();
  }
  ImGui::BeginGroup();
  // Smaller when it's wider than what's left beside the logo (longer in some languages).
  ImGui::PushFont(nullptr, lh::ui::kTitleSize);
  const float titleW = ImGui::CalcTextSize(TR("Doorman Firmware Updater")).x, titleRoom = ImGui::GetContentRegionAvail().x;
  ImGui::PopFont();
  ImGui::PushFont(nullptr, titleW > titleRoom ? lh::ui::kTitleSize * titleRoom / titleW : lh::ui::kTitleSize);
  ImGui::TextUnformatted(TR("Doorman Firmware Updater"));
  ImGui::PopFont();
  ImGui::TextColored(kMuted, "%s", DriverRunning() ? TR("openhouse is running") : TR("openhouse isn't running"));
  ImGui::EndGroup();
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  const float w = ImGui::GetContentRegionAvail().x;
  std::vector<DongleView*> shown;
  std::set<std::string> keys;
  for (auto& v : views_) {
    keys.insert(Key(v));
    if (Key(v) == selected_) shown.push_back(&v);
  }
  if (views_.empty()) {
    ImGui::TextColored(kMuted, "%s", now_ - startT_ < 3 ? TR("Looking for dongles...") : TR("No Doorman Dongles plugged in"));
  } else if (shown.empty()) {
    DrawPicker(w);
  } else {
    if (keys.size() > 1 && BigButton(TR("< Dongles"))) selected_.clear();
    if (shown.front()->state.ReceiverRadio()) DrawReceiver(shown, w);
    else DrawDongle(*shown.front(), w);
  }
  // The question before updating with devices off.
  if (!confirmFor_.empty()) ImGui::OpenPopup(TR("Devices off"));
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(std::min(w, fs * 26), 0));
  if (ImGui::BeginPopupModal(TR("Devices off"), nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize)) {
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kWarn, TR("Turn all your devices on first"));
    ImGui::TextUnformatted(TR("Are you sure you want to update?"));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    const float bw = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) / 2;
    if (TintButton(TR("Update"), kGood, bw)) {
      for (auto& v : views_)
        if (v.state.serial == confirmFor_ || Key(v) == confirmFor_) StartRun(v, false);
      confirmFor_.clear();
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (BigButton(TR("Cancel"), bw)) { confirmFor_.clear(); ImGui::CloseCurrentPopup(); }
    ImGui::EndPopup();
  }
  ImGui::End();
}

void Ui::DrawPicker(float width) {
  ImGui::TextUnformatted(TR("Select the dongle"));
  ImGui::Spacing();
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
  ImGui::BeginChild("picker", ImVec2(width, 0));   // scrolls with many dongles
  ImGui::PopStyleColor();
  const float inner = ImGui::GetContentRegionAvail().x;
  std::set<std::string> listed;
  for (auto& v : views_) {
    const std::string key = Key(v);
    if (!listed.insert(key).second) continue;
    // a receiver: all its radios in one entry
    int old = 0, radios = 0, oldRadios = 0;
    std::string label = v.label;
    for (const auto& x : views_) {
      if (Key(x) != key) continue;
      ++radios;
      oldRadios += x.firmwareOld;
      for (const auto& d : x.devices) old += d.outdated;
    }
    std::string sub;
    if (v.state.ReceiverRadio()) {
      const auto* board = lh::doorman_boards::Find(v.state.board, v.state.softdeviceVariant);
      label = (board ? std::string(board->display) : std::string(TR("Doorman Dongle"))) + "  " +
              lh::i18n::Fmt(TRN("%d radio", "%d radios", radios), radios);
      sub = oldRadios ? lh::i18n::Fmt(TRN("%d radio to update", "%d radios to update", oldRadios), oldRadios) : std::string(TR("Firmware up to date"));
    } else {
      sub = lh::i18n::Fmt(v.firmwareOld ? TR("Firmware %s, update available") : TR("Firmware %s, up to date"), Hex4(v.state.firmware).c_str());
    }
    if (old) sub += ", " + lh::i18n::Fmt(TRN("%d device to update", "%d devices to update", old), old);
    ImGui::PushID(key.c_str());
    const ImVec4 tint = oldRadios || old ? kWarn : kGood;
    if (TintButton(("##pick" + key).c_str(), tint, inner)) { selected_ = key; autoSelected_ = false; }
    const ImVec2 a = ImGui::GetItemRectMin();
    ImGui::GetWindowDrawList()->AddText(ImVec2(a.x + ImGui::GetFontSize() * 0.8f, a.y + ImGui::GetFontSize() * 0.25f), IM_COL32_WHITE,
                                        label.c_str());
    ImGui::GetWindowDrawList()->AddText(ImVec2(a.x + ImGui::GetFontSize() * 0.8f, a.y + ImGui::GetFontSize() * 1.35f),
                                        ImGui::GetColorU32(tint), sub.c_str());
    ImGui::PopID();
  }
  ImGui::EndChild();
}

void Ui::DrawDongle(DongleView& v, float width) {
  const float fs = ImGui::GetFontSize();
  const auto& st = v.state;
  ImGui::PushFont(nullptr, lh::ui::kTitleSize);
  ImGui::TextUnformatted(v.label.c_str());
  ImGui::PopFont();
  // The dongle's firmware.
  DongleJob job;
  {
    std::lock_guard lock(*jobMutex_);
    if (auto it = dongleJobs_.find(st.serial); it != dongleJobs_.end()) job = it->second;
  }
  const fs::path dongleDir = PackageFolder("dongle");
  const uint16_t packaged = dongleDir.empty() ? 0 : lh::dongle_firmware::PackageVersion(dongleDir);
  if (job.state == "holding") {
    ImGui::TextColored(kInfo, TR("Dongle firmware: getting the dongle from openhouse..."));
  } else if (job.state == "writing") {
    ImGui::TextColored(kInfo, TR("Dongle firmware: updating"));
    ImGui::ProgressBar(job.progress, ImVec2(-1, 0));
  } else if (job.state == "restarting") {
    ImGui::TextColored(kInfo, TR("Dongle firmware: restarting..."));
  } else if (job.state == "failed") {
    ImGui::TextColored(kBad, TR("Dongle update failed: %s"), job.error.c_str());
  } else if (!packaged) {
    ImGui::TextColored(kMuted, TR("Dongle firmware %s (no firmware files next to the app)"), Hex4(st.firmware).c_str());
  } else if (v.firmwareOld) {
    ImGui::TextColored(kWarn, TR("Dongle firmware %s, update to %s"), Hex4(st.firmware).c_str(), Hex4(packaged).c_str());
    if (!v.canUpdateHere)
      ImGui::TextColored(kMuted, "%s", st.SingleImageRadio() ? TR("Update it from openhouse-installer") : TR("Too old to update here: use openhouse-installer"));
  } else {
    ImGui::TextColored(kGood, TR("Dongle firmware %s, up to date"), Hex4(st.firmware).c_str());
  }
  if ((options_.automatic && !autoStarted_) || !options_.device.empty())
    ImGui::TextColored(kInfo, TR("Starting the update..."));
  ImGui::Spacing();
  ImGui::SeparatorText(TR("Devices"));
  // The list scrolls; the Update button stays at the bottom.
  const float footer = fs * 7.4f;
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
  ImGui::BeginChild("list", ImVec2(width, std::max(fs * 4, ImGui::GetContentRegionAvail().y - footer)));
  ImGui::PopStyleColor();
  const float inner = ImGui::GetContentRegionAvail().x;
  if (v.devices.empty()) ImGui::TextColored(kMuted, TR("Nothing paired"));
  for (const auto& d : v.devices) DrawDevice(v, d, inner);
  DrawRepeaters(v, inner);
  ImGui::EndChild();
  ImGui::Separator();
  ImGui::Spacing();
  // Update: every old radio, then the dongle.
  int old = 0, off = 0, offUnknown = 0;
  bool running = runs_[st.serial].active;
  for (const auto& d : v.devices) {
    old += d.outdated && d.update != "done";
    off += !d.on;
    offUnknown += !d.on && !d.radio;
    running |= d.update == "sending" || d.update == "checking" || d.update == "restarting";
  }
  const bool dongleOld = v.firmwareOld && v.canUpdateHere && job.state != "done";
  const bool something = dongleOld || old || offUnknown;
  if (!something && !running) {
    ImGui::TextColored(kGood, "%s", off ? TR("Everything that's on is up to date") : TR("Everything is up to date"));
    if (off) {
      ImGui::PushTextWrapPos(0);
      ImGui::TextColored(kMuted, "%s", TR("Turn on the devices that are off to check them too"));
      ImGui::PopTextWrapPos();
    }
    return;
  }
  if (off) ImGui::TextColored(kWarn, TRN("%d paired device is off", "%d paired devices are off", off), off);
  ImGui::BeginDisabled(running || job.state == "holding" || job.state == "writing" || job.state == "restarting");
  if (TintButton(running ? TR("Updating...") : TR("Update"), kGood, width)) StartRun(v, true);
  ImGui::EndDisabled();
  ImGui::PushTextWrapPos(0);
  ImGui::TextColored(kMuted, "%s", dongleOld && old ? TR("The devices first, then the dongle") : dongleOld ? TR("The dongle restarts: devices drop for a few seconds")
                                                                                                    : TR("Each device restarts when it's done"));
  ImGui::PopTextWrapPos();
}

void Ui::DrawSw3Install(const std::vector<DongleView*>& radios, const fs::path& dir) {
  if (options_.automatic || !options_.device.empty() || dir.empty() || Busy()) return;
  std::vector<const dongle::DongleState*> states;
  std::string identity;
  for (const auto* v : radios) {
    if (runs_[v->state.serial].active) return;
    states.push_back(&v->state);
    identity += "/" + v->state.serial;
  }
  const auto* sw3 = lh::doorman_boards::Named("sw3");
  if (!CanInstallSw3(states) || !sw3 || !lh::dongle_firmware::Has(dir, *sw3)) return;

  // Bind the confirmation to this hub and these exact radios.
  ImGui::PushID(selected_.c_str());
  ImGui::PushID(identity.c_str());
  if (ImGui::Button(TR("Install Tundra SW3 firmware..."))) ImGui::OpenPopup("sw3");
  if (ImGui::BeginPopupModal("sw3", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24);
    ImGui::TextColored(kWarn, "%s", TR("Is this a Tundra SW3?"));
    ImGui::TextUnformatted(TR("Only install this on a Tundra SW3. Other receivers can report the same board ID. "
                              "This changes the receiver firmware and leaves paired devices alone."));
    ImGui::PopTextWrapPos();
    for (const auto* r : states) ImGui::TextUnformatted(r->serial.c_str());
    if (ImGui::Button(TR("Cancel"))) ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    if (ImGui::Button(TR("Install on this SW3"))) {
      for (auto* v : radios)
        if (!v->state.Sw3Radio()) StartDongleUpdate(*v, true);
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  ImGui::PopID();
  ImGui::PopID();
}

void Ui::DrawReceiver(const std::vector<DongleView*>& radios, float width) {
  const float fs = ImGui::GetFontSize();
  const auto& first = radios.front()->state;
  const auto* board = lh::doorman_boards::Find(first.board, first.softdeviceVariant);
  ImGui::PushFont(nullptr, lh::ui::kTitleSize);
  ImGui::TextUnformatted(board ? board->display : TR("Doorman Dongle"));
  ImGui::PopFont();
  const fs::path dongleDir = PackageFolder("dongle");
  const uint16_t packaged = dongleDir.empty() ? 0 : lh::dongle_firmware::PackageVersion(dongleDir);
  std::map<std::string, DongleJob> jobs;
  {
    std::lock_guard lock(*jobMutex_);
    for (const auto* v : radios)
      if (auto it = dongleJobs_.find(v->state.serial); it != dongleJobs_.end()) jobs[v->state.serial] = it->second;
  }
  if ((options_.automatic && !autoStarted_) || !options_.device.empty()) ImGui::TextColored(kInfo, TR("Starting the update..."));
  ImGui::Spacing();
  // Each radio's firmware, then every device on the receiver: these scroll, the Update button stays at the bottom.
  const float footer = fs * 7.4f;
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
  ImGui::BeginChild("list", ImVec2(width, std::max(fs * 4, ImGui::GetContentRegionAvail().y - footer)));
  ImGui::PopStyleColor();
  const float inner = ImGui::GetContentRegionAvail().x;
  ImGui::SeparatorText(TR("Radios"));
  bool installer = false;
  for (const auto* v : radios) {
    const auto& st = v->state;
    const DongleJob& job = jobs[st.serial];
    ImVec4 c = kGood;
    std::string state;
    if (job.state == "holding") c = kInfo, state = TR("Getting it from openhouse...");
    else if (job.state == "writing") c = kInfo, state = lh::i18n::Fmt(TR("Updating %d%%"), int(job.progress * 100));
    else if (job.state == "restarting") c = kInfo, state = TR("Restarting");
    else if (job.state == "failed") c = kBad, state = lh::i18n::Fmt(TR("Update failed: %s"), job.error.c_str());
    else if (!packaged) c = kMuted;
    else if (v->firmwareOld) c = kWarn, state = lh::i18n::Fmt(TR("Update to %s"), Hex4(packaged).c_str()), installer |= !v->canUpdateHere;
    else state = TR("Up to date");
    ImGui::PushID(st.serial.c_str());
    CardBegin(inner);
    CardLine(c, lh::i18n::Fmt(TR("Radio %d"), st.hubPort), lh::i18n::Fmt(TR("firmware %s"), Hex4(st.firmware).c_str()), state);
    CardEnd();
    ImGui::PopID();
  }
  DrawSw3Install(radios, dongleDir);
  if (installer) ImGui::TextColored(kMuted, "%s", TR("Update it from openhouse-installer"));
  ImGui::SeparatorText(TR("Devices"));
  bool none = true;
  for (auto* v : radios) {
    ImGui::PushID(v->state.serial.c_str());
    for (const auto& d : v->devices) { DrawDevice(*v, d, inner); none = false; }
    DrawRepeaters(*v, inner);
    ImGui::PopID();
  }
  if (none) ImGui::TextColored(kMuted, TR("Nothing paired"));
  ImGui::EndChild();
  ImGui::Separator();
  ImGui::Spacing();
  // Update: on every radio, its devices first, then the radio.
  int old = 0, off = 0, offUnknown = 0;
  bool running = false, dongleOld = false, busy = false;
  for (const auto* v : radios) {
    running |= runs_[v->state.serial].active;
    const DongleJob& job = jobs[v->state.serial];
    dongleOld |= v->firmwareOld && v->canUpdateHere && job.state != "done";
    busy |= job.state == "holding" || job.state == "writing" || job.state == "restarting";
    for (const auto& d : v->devices) {
      old += d.outdated && d.update != "done";
      off += !d.on;
      offUnknown += !d.on && !d.radio;
      running |= d.update == "sending" || d.update == "checking" || d.update == "restarting";
    }
  }
  if (!(dongleOld || old || offUnknown) && !running) {
    ImGui::TextColored(kGood, "%s", off ? TR("Everything that's on is up to date") : TR("Everything is up to date"));
    if (off) {
      ImGui::PushTextWrapPos(0);
      ImGui::TextColored(kMuted, "%s", TR("Turn on the devices that are off to check them too"));
      ImGui::PopTextWrapPos();
    }
    return;
  }
  if (off) ImGui::TextColored(kWarn, TRN("%d paired device is off", "%d paired devices are off", off), off);
  ImGui::BeginDisabled(running || busy);
  if (TintButton(running ? TR("Updating...") : TR("Update"), kGood, width)) {
    if (off) confirmFor_ = selected_;   // asked once for the whole receiver
    else
      for (auto* v : radios) StartRun(*v, false);
  }
  ImGui::EndDisabled();
  ImGui::PushTextWrapPos(0);
  ImGui::TextColored(kMuted, "%s", dongleOld && old ? TR("The devices first, then the dongle") : dongleOld ? TR("The dongle restarts: devices drop for a few seconds")
                                                                                                    : TR("Each device restarts when it's done"));
  ImGui::PopTextWrapPos();
}

void Ui::DrawDevice(const DongleView& v, const DeviceRow& d, float width) {
  const float fs = ImGui::GetFontSize();
  (void)fs;
  ImGui::PushID(d.slot);
  CardBegin(width);
  ImVec4 c = !d.on ? kMuted : d.incompatible ? kBad : d.outdated ? kWarn : kGood;
  std::string state;
  if (d.update == "waiting") c = kWarn, state = TR("Waiting for the device to be turned on, please turn it on!");
  else if (d.update == "sending") c = kInfo, state = TR("Updating");
  else if (d.update == "checking") c = kInfo, state = TR("Checking the firmware");
  else if (d.update == "restarting") c = kInfo, state = TR("Restarting");
  else if (d.update == "turnOn") c = kWarn, state = TR("Turn on the device to verify the update");
  else if (d.update == "done" && !d.outdated) c = kGood, state = TR("Updated");
  else if (d.update == "failed") c = kBad, state = lh::i18n::Fmt(TR("Update failed: %s"), d.error.c_str());
  else if (!d.on && !d.radio) state = TR("Off, turn it on to check");
  else if (!d.on && d.outdated) c = kWarn, state = TR("Off, turn it on to update");
  else if (!d.on) state = TR("Off, up to date");
  else if (d.incompatible) state = TR("Update is required to use it with this version of openhouse. Update it");
  else if (d.outdated) state = TR("Update available");
  else state = TR("Up to date");
  const std::string where = v.state.ReceiverRadio() ? lh::i18n::Fmt(TR("radio %d, slot %d"), v.state.hubPort, d.slot + 1)
                                                    : lh::i18n::Fmt(TR("slot %d"), d.slot + 1);
  CardLine(c, d.name, where + (d.radio ? "  " + Hex8(d.radio) : ""), state);
  if (d.update == "sending") ImGui::ProgressBar(d.progress, ImVec2(-1, fs * 0.6f), "");
  CardEnd();
  ImGui::PopID();
}

// A device or repeater row: a bordered card, thinner than the default padding so ten fit.
void Ui::CardBegin(float width) {
  const float fs = ImGui::GetFontSize();
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(fs * 0.5f, fs * 0.12f));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(fs * 0.4f, fs * 0.15f));
  ImGui::BeginChild("card", ImVec2(width, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
}
// One line: a dot, the name and a muted note on the left, the state on the right; the state on a line of its own
// (wrapped) when it doesn't fit there.
void Ui::CardLine(const ImVec4& c, const std::string& name, const std::string& note, const std::string& state) {
  Dot(c);
  ImGui::TextUnformatted(name.c_str());
  if (!note.empty()) { ImGui::SameLine(); ImGui::TextColored(kMuted, "%s", note.c_str()); }
  if (state.empty()) return;
  const float right = ImGui::GetWindowContentRegionMax().x, w = ImGui::CalcTextSize(state.c_str()).x;
  ImGui::SameLine();
  const float x = ImGui::GetCursorPosX() + ImGui::GetFontSize() * 0.6f;
  if (x + w <= right) {
    ImGui::SameLine(right - w);
    ImGui::TextColored(c, "%s", state.c_str());
  } else {
    ImGui::NewLine();
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(c, "%s", state.c_str());
    ImGui::PopTextWrapPos();
  }
}
void Ui::CardEnd() {
  ImGui::EndChild();
  ImGui::PopStyleVar(2);
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.02f));
}

// --device: SteamVR's Update on that device or repeater. Its dongle older than the package: the whole run (its
// devices and repeaters, then the dongle, which they need to match). Otherwise just that one, right away.
// Waits (a few seconds at most) for the dongle that has it to show up.
void Ui::StartAsked(double now) {
  if (deviceT_ < 0) deviceT_ = now;
  const std::string want = options_.device;
  for (auto& v : views_) {
    int slot = -1, rep = -1;
    for (const auto& d : v.devices) if (!d.serial.empty() && d.serial == want) slot = d.slot;
    // a repeater: OHDG- and the first 8 digits of its serial, as SteamVR shows it
    auto id8 = [](std::string s) {
      if (s.rfind("OHDG-", 0) == 0) s = s.substr(5);
      for (auto& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
      return s.substr(0, 8);
    };
    for (int k = 0; k < dongle::kMaxRepeaters; ++k)
      if ((v.state.autoMask >> k) & 1 && !v.state.autoReps[size_t(k)].serial.empty() &&
          want.rfind("OHDG-", 0) == 0 && id8(v.state.autoReps[size_t(k)].serial) == id8(want)) rep = k;
    if (slot < 0 && rep < 0 && want != v.state.serial) continue;
    options_.device.clear();
    selected_ = Key(v); autoSelected_ = false;
    if (v.firmwareOld && v.canUpdateHere) { if (!runs_[v.state.serial].active) StartRun(v, false); return; }
    if (slot >= 0) {
      Run& run = runs_[v.state.serial];
      if (!run.active) { run = {}; run.active = true; }
      run.radios.insert(slot);
      StartRadio(v, slot);
    } else if (rep >= 0) {
      const std::string serial = v.state.autoReps[size_t(rep)].serial;
      { std::lock_guard lock(*jobMutex_); repJobs_[serial] = RepJob{"sending", "", 0}; }
      StartRepeater(v, rep, serial);
    }
    return;
  }
  if (now - deviceT_ > 15) options_.device.clear();   // not found: just the window
}

// A repeater of dongle v (id k) updated over the air, through v (firmware 0x0035+ on both).
void Ui::StartRepeater(const DongleView& v, int k, const std::string& serial) {
  const fs::path dongleDir = PackageFolder("dongle");
  auto mu = jobMutex_;
  v.dongle->RepeaterBankUpdate(
      k,
      [dongleDir](int board, bool sd, int bank) {
        std::vector<uint8_t> img;
        const auto* b = lh::doorman_boards::Find(board, sd);
        if (b) lh::dongle_firmware::Read(dongleDir, *b, lh::doorman_boards::BankEntry(bank), &img);
        return img;
      },
      [this, mu, serial](float f) { std::lock_guard l(*mu); repJobs_[serial].progress = f; },
      [this, mu, serial](bool ok, const std::string& msg) {
        std::lock_guard l(*mu);
        repJobs_[serial] = RepJob{ok ? "done" : "failed", ok ? "" : msg, 1};
      });
}

// The repeaters of v that can be updated over the air now: older than the package, not plugged in here (USB is
// the way then), 0x0035+ on both ends, not started yet. Started; how many.
int Ui::StartOldRepeaters(const DongleView& v) {
  const fs::path dongleDir = PackageFolder("dongle");
  const uint16_t packaged = dongleDir.empty() ? 0 : lh::dongle_firmware::PackageVersion(dongleDir);
  const auto& st = v.state;
  int n = 0;
  for (int k = 0; k < dongle::kMaxRepeaters; ++k) {
    if (!((st.autoMask >> k) & 1)) continue;
    const auto& r = st.autoReps[size_t(k)];
    if (r.serial.empty() || !packaged || !r.firmware || r.firmware >= packaged) continue;
    if (st.firmware < 0x0035 || r.firmware < 0x0035) continue;
    bool onUsb = false;
    for (const auto& o : views_) onUsb |= o.state.serial.find(r.serial) != std::string::npos;
    if (onUsb) continue;
    {
      std::lock_guard lock(*jobMutex_);
      RepJob& j = repJobs_[r.serial];
      if (!j.state.empty()) continue;   // running, done, or failed once: by hand from here
      j = RepJob{"sending", "", 0};
    }
    StartRepeater(v, k, r.serial);
    n++;
  }
  return n;
}

void Ui::DrawRepeaters(const DongleView& v, float width) {
  (void)width;
  const auto& st = v.state;
  std::vector<const dongle::DongleState::AutoRep*> reps;
  for (int k = 0; k < dongle::kMaxRepeaters; ++k)
    if ((st.autoMask >> k) & 1) reps.push_back(&st.autoReps[size_t(k)]);
  if (reps.empty()) return;
  const fs::path dongleDir = PackageFolder("dongle");
  const uint16_t packaged = dongleDir.empty() ? 0 : lh::dongle_firmware::PackageVersion(dongleDir);
  ImGui::SeparatorText(TR("Repeaters"));
  for (int k = 0; k < dongle::kMaxRepeaters; ++k) {
    if (!((st.autoMask >> k) & 1)) continue;
    const auto* r = &st.autoReps[size_t(k)];
    const bool old = packaged && r->firmware && r->firmware < packaged;
    // plugged in here by cable too: updated over USB, on its own page
    bool onUsb = false;
    for (const auto& o : views_) onUsb |= !r->serial.empty() && o.state.serial == r->serial;
    // wireless needs 0x0035+ on both ends
    const bool air = st.firmware >= 0x0035 && r->firmware >= 0x0035;
    RepJob j;
    {
      std::lock_guard lock(*jobMutex_);
      j = repJobs_[r->serial];
    }
    ImVec4 c = old ? kWarn : kGood;
    std::string state;
    if (j.state == "sending") c = kInfo, state = j.progress > 0 ? TR("Updating") : TR("Starting the update...");
    else if (j.state == "done") c = kGood, state = TR("Updated, restarting");
    else if (j.state == "failed") c = kBad, state = lh::i18n::Fmt(TR("Update failed: %s"), j.error.c_str());
    else if (!old) state = TR("Up to date");
    else if (onUsb) state = TR("Update available: update it on its own page");
    else if (!air) state = TR("Update available: plug it in here to update it");
    else state = TR("Update available");
    ImGui::PushID("repeater");   // (apart from the device cards, which use the slot number)
    ImGui::PushID(k);
    CardBegin(width);
    const bool button = old && air && !onUsb && j.state != "sending" && j.state != "done";
    CardLine(c, lh::i18n::Fmt(TR("Repeater %s"), dongle::ShortSerial(r->serial).c_str()), r->firmware ? Hex4(r->firmware) : "", button ? "" : state);
    if (button) {
      ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(TR("Update")).x - ImGui::GetStyle().FramePadding.x * 2);
      if (ImGui::SmallButton(j.state == NOTR("failed") ? TR("Retry") : TR("Update"))) {
        { std::lock_guard lock(*jobMutex_); repJobs_[r->serial] = RepJob{"sending", "", 0}; }
        StartRepeater(v, k, r->serial);
      }
    }
    if (button && j.state == "failed") {
      ImGui::PushTextWrapPos(0);
      ImGui::TextColored(kBad, "%s", state.c_str());
      ImGui::PopTextWrapPos();
    }
    if (j.state == "sending") ImGui::ProgressBar(j.progress, ImVec2(-1, ImGui::GetFontSize() * 0.6f), "");
    CardEnd();
    ImGui::PopID();
    ImGui::PopID();
  }
}

}  // namespace openhouse::updater
