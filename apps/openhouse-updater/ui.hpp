// openhouse-updater's window: the Doorman Dongles plugged in, each with its firmware, the devices
// paired to it with their radio firmware, and its repeaters; updates for all of it.
//
// With the openhouse driver running (its telemetry), device radios are updated by the driver (it has
// the dongle and already reads their answers); without it, through the dongle here. The dongle's own
// firmware is always updated from here (it restarts into its other bank, lh/dongle_bank.hpp).
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "dongle.hpp"
#include "imgui.h"
#include "telemetry_client.hpp"

namespace openhouse::updater {

namespace fs = std::filesystem;

struct Options {
  bool automatic = false;     // --auto: update everything that needs it, without asking
  std::string dongle;         // --dongle OHDG-...: open on that dongle
  std::string device;         // --device SERIAL (SteamVR's Update on a device or repeater): updates it at once
};

// One paired slot as the window shows it.
struct DeviceRow {
  int slot = 0;
  std::string pairId;          // the radio's id: a spare taking the slot is another device
  bool on = false;
  std::string name;
  std::string serial;          // the device's (LHR-...), when the driver knows it
  uint32_t radio = 0;          // its radio, or what the dongle remembers while it's off (0 unknown)
  bool incompatible = false;   // too old to track with
  bool outdated = false;
  // its update: "" none, "waiting", "sending", "checking", "restarting", "turnOn", "done", "failed"
  std::string update;
  float progress = 0;
  std::string error;
};

class Ui {
 public:
  explicit Ui(Options options);
  ~Ui();
  static void SetUpImGui(float k);
  void SetLogo(uint64_t texture) { logo_ = texture; }
  void Poll(double now);
  // Another launch handed over to this window (one window at a time): --auto there turns it on here.
  void SetAutomatic() { options_.automatic = true; autoSelected_ = true; }   // (back to the main page if several need it)
  // ... or its --device: that one updated at once.
  void SetDevice(const std::string& serial) { options_.device = serial; deviceT_ = -1; }
  void Draw(float width, float height);
  // Something is being updated (closing asks first).
  bool Busy() const;

 private:
  struct DongleView {
    std::shared_ptr<dongle::Dongle> dongle;
    dongle::DongleState state;
    std::string label;
    bool firmwareOld = false, canUpdateHere = false;
    std::vector<DeviceRow> devices;
  };
  // The dongle's own firmware update.
  struct DongleJob {
    std::string state;   // "", "holding" (the driver letting go of it), "writing", "restarting", "done", "failed"
    float progress = 0;
    std::string error;
    double startT = 0;
    bool held = false;   // asked the driver to let go of it (given back when it's over)
    bool valve = false;  // an Index or NekoVR radio moving onto its bank build through Valve's bootloader
    int sw3Bank = 0;   // expected bank after an explicit conversion or a regular SW3 update
    uint16_t sw3Version = 0;
  };
  // A radio update run here (no driver): the dongle's worker sends it, then we watch the slot.
  struct LocalRadioJob {
    std::string state;   // as DeviceRow::update
    float progress = 0;
    std::string error;
    uint32_t target = 0;
    double sentT = 0;
    bool left = false;
    double backT = -1;   // when it came back after going away (-1: not back yet)
    std::string pairId;  // the device it's for: another one on the slot (a spare) drops it
  };
  // The Update button's run over one dongle: radios first, then the dongle.
  struct Run {
    bool active = false;
    std::set<int> radios;       // slots whose radio is being (or waiting to be) updated
    bool dongleNext = false;    // the dongle's firmware after them
    bool dongleStarted = false;
  };

  void Refresh(double now);
  void DrawPicker(float width);
  void DrawDongle(DongleView& v, float width);
  // A NekoVR receiver's radios as one: picked, shown and updated together (selected_ is its Key).
  void DrawReceiver(const std::vector<DongleView*>& radios, float width);
  static std::string Key(const DongleView& v);   // what selects it: its serial, or for a receiver's radio the receiver
  void DrawDevice(const DongleView& v, const DeviceRow& d, float width);
  void DrawRepeaters(const DongleView& v, float width);
  void StartRepeater(const DongleView& v, int k, const std::string& serial);
  int StartOldRepeaters(const DongleView& v);
  void StartAsked(double now);
  void CardBegin(float width);
  void CardEnd();
  void LoadNames();
  void RememberName(const std::string& pairId, const std::string& name);
  std::map<std::string, std::string> names_;   // device names by pair id (remembered)
  void CardLine(const ImVec4& c, const std::string& name, const std::string& note, const std::string& state);
  double deviceT_ = -1;   // when the --device request came
  void StartRun(DongleView& v, bool ask, bool automatic = false);
  void StartRadio(DongleView& v, int slot);
  void DrawSw3Install(const std::vector<DongleView*>& radios, const fs::path& dir);
  void StartDongleUpdate(DongleView& v, bool installSw3 = false);
  void WriteDongle(DongleView& v);
  void MigrateRadio(DongleView& v);
  void ReleaseDongle(const std::string& serial);
  void AdvanceRuns(double now);
  void Notify(const std::string& text);
  bool DriverRunning() const { return telemetry_.Connected() && telemetry_.HaveState(); }
  fs::path PackageFolder(const char* sub) const;

  Options options_;
  uint64_t logo_ = 0;
  dongle::DongleManager manager_;
  viewer::TelemetryClient telemetry_;
  std::vector<DongleView> views_;
  bool autoSelected_ = false;        // selected_ was picked because it was the only dongle (not by hand)
  std::string selected_;               // the dongle shown ("": the list, with several)
  std::map<std::string, DongleJob> dongleJobs_;                 // by dongle serial
  std::map<std::string, std::array<LocalRadioJob, dongle::kSlots>> radioJobs_;   // by dongle serial
  std::map<std::string, Run> runs_;
  std::shared_ptr<std::mutex> jobMutex_ = std::make_shared<std::mutex>();   // dongleJobs_/radioJobs_ (worker callbacks)
  // Wireless repeater updates, by repeater serial: "", "sending", "done", "failed"
  struct RepJob { std::string state, error; float progress = 0; };
  std::map<std::string, RepJob> repJobs_;
  std::string confirmFor_;             // the dongle the "devices off" question is about
  std::string valvePackage_;           // SteamVR's Index radio package (the Valve radios' signed reference), "" none
  double valvePackageT_ = -100;
  bool autoStarted_ = false;
  std::set<std::string> autoTried_;   // --auto: what it started already ("serial/slot", "serial"): once each
  std::map<std::string, int> lastKey_;   // --auto: each device's link-key state last seen ("serial/slot/pairId")
  double startT_ = -1;
  std::set<std::string> notified_;
  double now_ = 0;
};

}  // namespace openhouse::updater
