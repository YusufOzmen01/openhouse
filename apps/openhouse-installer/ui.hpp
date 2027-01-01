// openhouse-installer's window: the home screen (install, uninstall, flash, restore) and each
// guided flow. Long work (copying, flashing, looking for devices) runs on worker threads; the
// UI only draws their state.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "common/nordic_dfu.hpp"
#include "device_type.hpp"
#include "drives.hpp"
#include "driver_install.hpp"
#include "radio.hpp"

namespace openhouse::installer {

// One piece of long work, on its own thread.
class Job {
 public:
  ~Job() { Join(); }
  // devices: it talks to devices, so it waits for a scan in progress. Work that only touches files
  // (install, uninstall, downloads) doesn't: a scan of slow slots held it up for seconds.
  void Start(std::function<bool(Job&)> work, bool devices = true);
  bool Running() const { return running_; }
  bool Finished() const { return finished_; }
  bool Ok() const { return ok_; }
  void Reset() { Join(); finished_ = false; ok_ = false; std::lock_guard l(m_); log_.clear(); status_.clear(); error_.clear(); progress_ = 0; }
  // From the work:
  void Log(const std::string& line) { std::lock_guard l(m_); log_.push_back(line); }
  void Status(float progress, const std::string& text) { std::lock_guard l(m_); progress_ = progress; status_ = text; }
  void Fail(const std::string& error) { std::lock_guard l(m_); error_ = error; }
  // For the UI:
  std::vector<std::string> LogLines() const { std::lock_guard l(m_); return log_; }
  std::string StatusText() const { std::lock_guard l(m_); return status_; }
  std::string Error() const { std::lock_guard l(m_); return error_; }
  float Progress() const { std::lock_guard l(m_); return progress_; }

 private:
  void Join() { if (thread_.joinable()) thread_.join(); }
  std::thread thread_;
  std::atomic<bool> running_{false}, finished_{false}, ok_{false};
  mutable std::mutex m_;
  std::vector<std::string> log_;
  std::string status_, error_;
  float progress_ = 0;
};

// Held by scans and jobs while they talk to devices: a scan that's still finishing never talks to a
// device a job is using.
inline std::mutex g_deviceMutex;

// Runs `look` every `seconds` on a thread, keeping the latest result. Stop() doesn't wait for a
// look in progress (a wireless scan can take seconds): it finishes on its own, under g_deviceMutex.
// A device Flash Valve DFU can flash: a radio on Valve's firmware, one in Valve's bootloader, or a Doorman build
// for that bootloader (it goes in by itself).
struct ValveDfuDevice {
  std::string serial;
  std::string what;         // what runs on it now
  std::string where;        // a NekoVR or Tundra receiver's radio: which ("" none)
  bool doorman = false;
  DoormanDongleInfo dongle; // doorman: how it goes into the bootloader
};

template <class T>
class Watcher {
 public:
  ~Watcher() { Stop(); }
  // keepLast: until its first look, it shows what the last run had (the home page's dongle
  // check: back on the page, its badge was empty for the length of a scan).
  void Start(std::function<T()> look, double seconds, bool keepLast = false) {
    Stop();
    auto state = std::make_shared<State>();
    if (keepLast && haveLast_) {
      state->value = last_;
      state->have = true;
    }
    state_ = state;
    std::thread([state, look, seconds] {
      t_scan = true;
      while (!state->stop) {
        T value;
        {
          std::lock_guard d(g_deviceMutex);
          if (state->stop) break;
          value = look();
        }
        { std::lock_guard l(state->m); state->value = std::move(value); state->have = true; }
        for (int i = 0; i < int(seconds * 10) && !state->stop; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
    }).detach();
  }
  void Stop() {
    if (state_) {
      state_->stop = true;
      std::lock_guard l(state_->m);
      if (state_->have) {
        last_ = state_->value;
        haveLast_ = true;
      }
    }
    state_.reset();
  }
  T Value() const {
    if (!state_) return T{};
    std::lock_guard l(state_->m);
    return state_->value;
  }
  bool Active() const { return state_ != nullptr; }
  bool Have() const { return state_ && state_->have; }

 private:
  struct State {
    std::atomic<bool> stop{false}, have{false};
    std::mutex m;
    T value{};
  };
  std::shared_ptr<State> state_;
  T last_{};
  bool haveLast_ = false;
};

class Ui {
 public:
  Ui();
  static void SetUpImGui(float k = 1.0f);
  void SetLogo(uint64_t texture) { logo_ = texture; }
  void SetScaleDrawer(std::function<void()> drawer) { drawScale_ = std::move(drawer); }
  void Draw(float width, float height);
  // Testing (OPENHOUSE_INSTALLER_PAGE): the page shown first. "kuroshin": its DFU instructions.
  void ShowForTest(const std::string& page);
  // --update: downloads the latest release and starts its installer with --install.
  void StartSelfUpdate();
  // --install: installs right away (closing SteamVR), then offers a dongle update if one is due.
  void StartAutoInstall();
  void StartAutoUninstall();  // --uninstall: the same, uninstalling
  void StartDongleUpdate();   // --dongles: the dongle update page, closing SteamVR / Monado when it needs to
  bool QuitRequested() const { return quit_; }

 private:
  enum class Page {
    Home, Install, Uninstall, FlashMenu, BaseStation, DoormanMenu, ReceiverMenu, MultiDongleMenu, Dongle, RadioMenu, RadioWired, RadioWireless,
    RestoreMenu, RestoreBase, RestoreRadioMenu, RestoreRadio, RestoreRadioWireless, DeviceType,
    DongleUpdatePick, DongleUpdate, Advanced, SetupGuide, SelfUpdate, ValveDfu, PairGuide
  };
  void Go(Page page);
  void Header();
  void Footer();
  void SteamVRPrompt();
  bool RuntimesClosed();
  bool DeviceAccess();  // Linux: draws the udev notice; true when this user can open devices  // draws the "close SteamVR" notice; true when nothing is running
  void Back(Page to);
  // The back action for this page/step, drawn as one button pinned to the top of the page (Draw), so it
  // keeps the same spot no matter how far the content below it runs. Pages register it where they used to
  // draw their own back button; the last registration in a frame wins.
  void RegisterBack(std::function<void()> action, const char* label = nullptr);
  std::function<void()> backAction_;
  const char* backLabel_ = nullptr;

  void Home();
  void InstallPage(bool install);
  void StartInstall(bool install);   // the install (or uninstall) job
  void InstallBack(bool install);
  InstallMode Mode() const;          // which way this install puts the driver in
  void MonadoChoice();               // Linux: the install page's box for Monado and WiVRn
  void GuideContinue();
  void SelfUpdatePage();
  void DongleUpdateOffer();
  void FlashMenu();
  void DoormanMenu();
  void ReceiverMenu();       // Flash Receiver: a dongle or another receiver (the guided setup's first Doorman step)
  void MultiDongleMenu();
  void RadioMenu();          // Flash Controller/Tracker (the guided setup's second)
  const char* DongleTitle() const;
  void PairGuidePage();      // the guided setup, after the devices: how to pair them, and what comes next
  void ValveDfuPage();       // Advanced: any device in (or with) Valve's bootloader, Doorman or stock firmware on it
  void RestoreMenu();
  void BaseStationPage(bool restore);
  void DonglePage();
  void RadioWiredPage(bool restore);
  void RadioWirelessPage(bool restore);
  void RestoreRadioMenu();
  void DeviceTypePage();
  void DongleUpdatePick();
  void AdvancedPage();
  void SetupGuidePage();
  void FinishFlashing();   // done: back to the guided setup's choice, or Home
  void StartGuide();   // the guided setup from its first page (Home's button; first run opens it by itself)
  // A confirmation tick. In the guided setup (or with wait) it can be ticked only after 5 s on the page, with the
  // seconds left beside it, so the warning above it gets read.
  bool Accept(const char* label, bool* value, bool wait = false);
  std::map<std::string, double> acceptShown_;   // label -> when it was first drawn on this page (Go clears it)
  void DongleUpdatePage();
  void StartDongleUpdate(const std::vector<DongleSlot>& slots);

  void RefreshStatus();

  Page page_ = Page::Home;
  uint64_t logo_ = 0;
  std::function<void()> drawScale_;
  SteamVR steamvr_;
  DriverStatus status_;
  bool askSteamVR_ = false;
  bool desktop_ = true;     // Windows: on the desktop too (WantDesktop)
  bool shortcuts_ = true;   // Install makes shortcuts: the last install's choice (WantShortcuts)
  char steamvrInput_[1024] = {};
  std::string steamvrError_;
  std::vector<std::string> running_;
  double runningChecked_ = -1, accessChecked_ = -1;
  bool haveAccess_ = true;
  Job job_, closeJob_;
  MonadoCheck monadoCheck_ = InstalledMonadoCheck();   // Linux: Envision plugin, systemd service or neither
  // Which way the driver goes in (driver_install.hpp): as a driver of its own, or in the place of SteamVR's
  // driver file, which is how Monado and WiVRn get it (Linux: the install page's box, MonadoChoice).
  InstallMode installMode_ = WantedInstallMode();
  bool modePicked_ = false;   // that box was clicked: the pick is kept for repairs and updates
  bool autoInstall_ = false, autoStarted_ = false, autoClosed_ = false;
  // The guided setup: the welcome, then (after the driver's install page) how openhouse is used: done, Doorman or lhbs.
  // Every page it opens comes back to that choice.
  enum class GuideStep { Welcome, Choose } guideStep_ = GuideStep::Welcome;
  bool inSetupGuide_ = false;
  bool skipAsked_ = false;          // the "skip the guided setup?" popup is to open
  bool doormanAccepted_ = false;    // Doorman's notice read, for this visit (Go to a page outside Doorman's clears it)
  bool deviceTypeAccepted_ = false; // Convert Device Config's warning read, for this visit
  bool receiverTundra_ = false;     // the receiver page lists Tundra receivers (else NekoVR ones)
  std::atomic<bool> quit_{false};  // set by the update job
  std::string updateTag_;
  bool statusFresh_ = true;
  int installAction_ = 0;  // 0 install, 1 update, 2 reinstall
  // Whether this package is newer than the installed driver (lh::CompareBuilds: a GitHub
  // compare for two builds of one version, on a thread). Only a confirmed newer one is an update.
  bool PackageNewer();
  // openhouse was installed, but its driver isn't in place any more (a SteamVR update or
  // "verify files" put SteamVR's back): Repair, and Uninstall cleans up what's left.
  bool Replaced() const;
  int InstallAction();  // 0 install, 1 update, 2 reinstall, 3 repair
  std::string orderFor_;                                  // the installed version it's for
  std::shared_ptr<std::atomic<int>> order_;               // lh::BuildOrder, -1 while asking

  // Base station flow
  enum class BaseStep { Warning, Waiting, Ready, Writing, Replug, Verifying, Done } baseStep_ = BaseStep::Warning;
  bool confirmed10_ = false;
  std::string baseImage_;      // what's written
  std::string baseImageName_;
  bool alreadyInstalled_ = false;
  Watcher<std::vector<Drive>> baseDrives_;
  Drive baseDrive_;
  bool sawUnplug_ = false;

  // Dongle flow
  enum class DongleStep { Board, Other, SlimeVr, IndexWarning, Detect, Neko, Flashing } dongleStep_ = DongleStep::Board;
  bool confirmedIndex_ = false;        // the Index warning accepted
  bool confirmedIndexFlash_ = false;   // and again when flashing it
  int dongleBoard_ = 0;  // board picked: 0 UF2, 1 Holyiot 21017, 2 PCA10059 (DoormanDongleInfo::board)
  struct DongleSeen {
    std::vector<Uf2Drive> drives;
    std::vector<lh::dfu::BootloaderPort> ports;
    std::vector<lh::dfu::SlimeVrPort> slimeReceivers;
    std::vector<DoormanDongleInfo> dongles;
    std::vector<std::string> indexRadios, indexBootloaders;   // the Index's stock radios, and radios in Valve's bootloader
    std::vector<NekoVrRadio> neko;                            // every receiver's radios (the Index page: the ones it leaves out)
  };
  std::function<bool(Job&)> indexFlash_;   // waits for the Index (or NekoVR) popup's Continue
  bool indexRestore_ = false;              // ...and it puts SteamVR's radio firmware back
  bool indexRestoreOnly_ = false;          // the Index or NekoVR page from Restore Firmware: restore buttons only
  int nekoCount_ = 0;                      // radios the NekoVR popup is about
  uint16_t nekoVersion_ = 0;               // the packaged Doorman for Index radios, read as the NekoVR list opens
  bool nekoJob_ = false;                   // the job running or done is the NekoVR list's: Flash Again goes back there
  std::optional<bool> nekoPicked_;        // NekoVR: the version picked on its page (synced: Valve VR Radio), none yet
  std::optional<bool> nekoChosen_;         // the user's answer to nekoAsk_: synced or not (none: read the radios)
  std::atomic<bool> nekoAsk_{false};       // it wrote nothing: no radio said which firmware the receiver came with
  void WatchNekoVr();
  void WatchDongles(int board);
  void DetectedSlimeVrReceivers();
  void StartSlimeVrFlash(const lh::dfu::SlimeVrPort& receiver, const lh::doorman_boards::Board& board);
  void StartDongleFlash(std::function<bool(Job&)> work);
  Watcher<DongleSeen> dongleSeen_;
  std::string dongleResult_;

  // Flash Valve DFU (Advanced): warning, the devices, Doorman or stock, which firmware, flashing.
  enum class ValveDfuStep { Warning, Pick, Kind, Firmware, Flashing } valveDfuStep_ = ValveDfuStep::Warning;
  bool valveDfuDoorman_ = true;            // Flash Doorman (else the stock firmwares)
  Watcher<std::vector<ValveDfuDevice>> valveDfu_;
  std::vector<ValveDfuDevice> valveDfuPicked_;
  int valveDfuImage_ = -1;                 // the firmware asked about (its confirm popup)

  // Radio flows
  enum class RadioStep { Choose, Flashing, Done } radioStep_ = RadioStep::Choose;
  Watcher<std::vector<WiredDevice>> wired_;
  Watcher<std::vector<WirelessDevice>> wireless_;
  std::set<std::string> checked_;
  std::vector<StockModel> stockModels_;
  std::map<std::string, int> stockChoice_;  // doorman-dongle-manager device -> stockModels_ index
  std::vector<std::pair<std::string, std::string>> results_;  // device, result
  std::atomic<int> current_{0};
  int total_ = 0;

  // Device type flow: each wired device's type, read once from its config (kindJob_).
  Job kindJob_;
  std::mutex kindsMutex_;
  std::map<std::string, std::string> kinds_;  // serial -> "controller", "tracker", "headset", or why it's unreadable
  std::string kindTarget_;                    // the device being switched

  // Dongle update (Home's "Update Dongles"): the devices' radios first, then the dongle.
  Watcher<std::vector<DoormanDongleInfo>> homeDongles_;   // Home: is any dongle on other firmware?
  bool homeWatching_ = false;
  bool testOnly_ = false;   // ShowForTest("update"): draws the page, never starts the update
  Watcher<std::vector<DongleSlot>> updateSlots_;
  DoormanDongleInfo updateDongle_;
  struct SlotResult { int state = 0; std::string text; };   // state: 0 waiting, 1 working, 2 done, 3 failed
  std::mutex updateMutex_;
  std::map<int, SlotResult> updateResults_;                // slot -> what happened (-1: the dongle)
  std::vector<DongleSlot> updateSnapshot_;                 // the slots as they were when it started
};

}  // namespace openhouse::installer
