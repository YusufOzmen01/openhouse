// openhouse-overlay's window: one UI for both the SteamVR dashboard overlay and the desktop
// window. It talks to the running driver over its telemetry (lh/telemetry.hpp): the state
// and log it streams, and commands for settings and actions.
#pragma once
#include <set>
#include <array>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>

#include "base_channels.hpp"
#include "log_view.hpp"
#include "telemetry_client.hpp"
#include "views.hpp"
#include "update_check.hpp"

namespace openhouse::overlay {

class Ui {
 public:
  explicit Ui(int port);
  ~Ui();
  // k: the pixel font at 13 * k px (sharp at whole multiples), sizes to match.
  static void SetUpImGui(float k);
  void SetLogo(uint64_t texture) { logo_ = texture; }  // an ImTextureID (GL texture)
  void SetScaleDrawer(std::function<void()> drawer) { drawScale_ = std::move(drawer); }
  void SetInVR(bool inVR) { inVR_ = inVR; }
  void SetNameKeyboard(std::function<bool(const char*, uint64_t)> keyboard) { nameKeyboard_ = std::move(keyboard); }
  void CommitTrackerName(std::string_view name, uint64_t edit);
  void CancelTrackerName(uint64_t edit);

  void Poll(double now, bool hidden = false);  // telemetry, replies
  void Draw(float width, float height);  // one frame, inside ImGui::NewFrame/Render
  bool QuitRequested() const { return quit_; }
  // Repeaters with low signal that aren't helping for 5 s ("X and Y have low signal, bring them closer"), once
  // each per 10 min:
  // the caller shows them (SteamVR notification, desktop notification).
  std::vector<std::string> TakeAlerts() { return std::exchange(alerts_, {}); }
  void CheckBaseWaking(const viewer::State& s);
  bool baseWaking_ = false;
  std::set<std::string> failsafeTold_;   // dongles in the USB fail-safe already announced
  void CheckUsbFailsafe(const viewer::State& s);
  void SaveSettings() const;

 private:
  enum class Page { Overview, Devices, Estimation, Bases, Dongles, Map, Settings, Debug, About };
  void Sidebar(float height);
  void Overview();
  void Devices();
  // Tracker estimation: covered trackers kept and moved with the body (holdCovered*, moveCovered*, body roles)
  void Estimation();
  void EstimationIntro();
  void EstimationSetup();
  void UpdateMotion(const viewer::State& s);
  bool EstimationOn(const viewer::State& s) const;
  void SetEstimation(bool on);
  void RoleCombo(const viewer::State& s, const viewer::Device& d, float width);
  bool TrackerRow(const viewer::State& s, const viewer::Device& d, float width);
  void BodyFigure(const viewer::State& s, ImVec2 size);
  void Readiness(const viewer::State& s);
  struct Motion { std::array<double, 4> q{1, 0, 0, 0}; double t = -1, level = 0; };
  std::map<std::string, Motion> motion_;   // serial -> how much it moves now, 0 to 1
  std::string hoveredTracker_;
  bool estimationIntro_ = false, setupOpen_ = false;
  int setupStep_ = 0;
  int setupMode_ = -1;        // the setup's first step: 0 from VRChat, 1 by hand
  double setupWaitFrom_ = 0;  // unix time a step started waiting for VRChat or the body calibration
  float setupHeight_ = 175;
  void Bases();
  void BaseChannelControls(const viewer::Base& base);
  void PollBaseChannels();
  void SetBaseChannel(BaseChannelChange change, bool automatic = false);
  void CancelBaseChannelChange(const std::string& error);
  void Dongles();
  struct RepeaterView {
    std::string key, name, main;   // key: short serial (or main/id); name "Pro Micro 1041EDCB"; main: its dongle's name
    bool wired = false, weak = false, notAnswering = false, useless = false, relaying = false;
    int state = -1, hearsMain = 0, heard = 0;
    double answersPerSec = 0, answeredShare = -1;   // share of the main's asks it answers, -1 too few to say
  };
  std::vector<RepeaterView> Repeaters(const viewer::State& s) const;
  void RepeaterLine(const RepeaterView& v);
  void CheckRepeaters(const viewer::State& s);
  std::map<std::string, double> weakSince_, weakTold_;
  // Interference at a dongle: strong signal both ways, high loss (per dongle: loss averaged over ~30 s)
  void CheckInterference(const viewer::State& s);
  std::map<std::string, double> lossAvg_, lossSeen_;
  // A NekoVR receiver's radios, by dongle serial: its hub and the radio's number (port), looked up every few seconds.
  std::map<std::string, std::pair<std::string, int>> hubs_;
  double hubsT_ = -100;
  void ReceiverCard(const std::string& hub, const std::vector<std::string>& radios,
                    const std::map<std::string, std::vector<const viewer::Receiver*>>& doorman);
  double interferenceTold_ = -1e9, interferenceT_ = -1;
  std::vector<std::string> alerts_;
  void Map();
  void SettingsPage();
  void FingerTracking();
  void FingerInterrupted();
  void FingerSteps(const viewer::FingerState* active, bool enabled, bool stale);
  void FingerCommand(const char* action, int step = -1);
  struct HandView {
    std::string serial;
    uint64_t sequence = 0, generation = 0, epoch = 0, connection = 0;
    bool preview = false;
    lh::openvr::FingerOverrides overrideDraft;
    double received = 0;
    viewer::FingerState::Joints from{}, to{};
  } hands_[2];
  bool fingerPage_ = false;
  bool touchMapEnabled_ = false, touchMapVisible_ = false;
  int touchMapSide_ = 0;
  std::string touchMapSerial_, touchMapStatus_;
  std::shared_ptr<lh::TouchMapSample> touchMap_;
  uint64_t touchMapPending_ = 0;
  double touchMapNext_ = 0, touchMapReceived_ = 0;
  void StopTouchMap();
  void PollTouchMap(bool hidden);
  void DrawTouchMap(int side);
  std::string fingerSerial_, fingerAction_;
  uint64_t fingerGeneration_ = 0, fingerEpoch_ = 0, fingerPending_ = 0;
  viewer::FingerGuide fingerGuide_;
  viewer::FingerReset fingerReset_;
  void ConfirmFingerReset(bool valid = false, bool open = false);
  double fingerSent_ = 0, fingerAlive_ = 0;
  void Debug();
  void About();
  void StatusBar();
  void UpdateCard();
  void ReplacedBanner();
  void FirmwareCard();
  void NoticePopups();
  bool confirm_ = false, offered_ = false, uninstall_ = false;  // uninstall_: the confirmation is for uninstalling
  void FloorCalibration();  // the Room map page's "put your controllers down" countdown
  void RoomActions();      // Record / Reset room, in the sidebar

  // A command to the driver; `what` is what the status bar says about it.
  void Send(const std::string& json, const std::string& what);
  void BaseManagementBar();
  void BasePowerSummary(const std::function<std::string(const std::string&)>& next);
  void BasePowerControls(const viewer::Base& base);
  void Toast(const std::string& text, bool error = false);

  viewer::TelemetryClient client_;
  const bool haveChannelBackend_ = HaveBaseChannelBackend();
  bool autoChannels_ = false;
  BaseChannelChange channelChange_;
  bool automaticChannelChange_ = false;
  uint64_t channelConnection_ = 0, autoChannelConnection_ = 0;
  std::shared_ptr<BaseChannelLock> channelLock_;
  std::future<BaseChannelDiscovery> channelDiscovery_;
  struct ChannelWriteResult {
    std::string error;
    double completedAt;
  };
  std::future<ChannelWriteResult> channelWrite_;
  double channelConfirmationDeadline_ = 0, channelConfirmationAfter_ = 0;
  viewer::LogView logs_;
  viewer::Detail detail_ = viewer::Detail::Basic;
  UpdateCheck update_;
  Page page_ = Page::Overview;
  std::string selectedDevice_, selectedBase_, renameSerial_;
  std::array<char, 256> trackerName_{};
  std::function<bool(const char*, uint64_t)> nameKeyboard_;
  uint64_t renameConnection_ = 0, renameEdit_ = 0;
  uint64_t reportCount_ = UINT64_MAX;  // the driver's report count last seen (MAX: none yet)
  std::string reportPath_, reportError_;
  bool showReport_ = false;
  void ReportPopup();
  void CopyServerLog();  // vrserver.txt to the clipboard
  std::string logCopyResult_;
  bool showLogCopy_ = false;
  double floorAt_ = 0;  // when the floor calibration happens (0: none under way)
  std::map<uint64_t, std::string> pending_;  // command id -> what it does
  std::string toast_;
  bool toastError_ = false;
  double toastUntil_ = 0, now_ = 0;
  uint64_t logo_ = 0;
  std::function<void()> drawScale_;
  bool inVR_ = false, quit_ = false;
};

}  // namespace openhouse::overlay
