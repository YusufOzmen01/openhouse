// Doorman Dongle (6767:0727, nRF52840): up to 6 trackers over our own radio link
// (doorman: doorman/common/doorman_link.h, ai/doorman/protocol.md).
//
// The dongle streams each device's main-MCU frames (the radio SPI protocol shared by our
// Tracker 1.0 firmware and Valve's main firmwares on our radio). They are the wired reports with
// another first byte, so each is re-labelled and fed to the wired parsers:
//   'p' -> 0x20 IMU slot     'q' -> 0x21 LH1 light records   's' -> 0x28 LH2 stream
//   'Q' -> buttons 0x0100    'n' -> buttons 0x0700 (Index: input + 0xa1 record)
//   'V' -> other buttons-interface reports (0x0400 battery, ...)   'B' -> battery (ours)
//   'P' -> feature report replies (config read etc.; requests go down as 'P' frames)
// Identity: our tracker firmware sends 'H' (serial, IMU ranges, hw id); any other device is
// identified from itself: feature 0x01 (IMU ranges) and the config's device_serial_number.
// Each device becomes virtual wired endpoints (Imu + Optical + Buttons).
//
// Runs on the UsbTransport reader thread (Pump); config reads run on a worker thread, and opening
// the dongle and writing to it on threads of their own.
// Several dongles can run side by side: one DoormanDongle each, keyed by USB serial.
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../../common/radio_image.hpp"
#include "lh/input_sink.hpp"
#include "lh/log_level.hpp"
#include "doorman_homes.hpp"
#include "hid_list.hpp"
#include "raw_capture.hpp"

struct hid_device_;
struct hid_device_info;

namespace lh::usb {

class DecodeQueue;

// Tests: DoormanDongle opens the dongle and writes its commands from the calling thread (no opener
// or writer thread), so what was opened and written can be checked right after a reader pass.
extern bool g_doormanInlineIo;
// Tests: ScanDoormanDongles lists through hid_enumerate (theirs, fake) on Windows too.
extern bool g_doormanHidapiScan;
// Tests: no thread can be started for a dongle's hid_open_path (as when std::async throws).
extern bool g_doormanNoOpenThread;

// The dongle's USB data interfaces: interface 0 carries commands and replies, slot s streams on
// interface s % (its count) (dongle-fw usb_descriptors.c).
constexpr int kDoormanInterfaces = 5;   // the most a dongle has (2 in compatibility mode, 1 in the USB fail-safe)
// Older than the firmware this driver was built with (doorman/common/doorman_versions.h).
bool DongleOutdated(int firmware);
bool RadioOutdated(uint32_t radio);
// Where the radio images for over-the-air updates are (a package's firmwares/radio); "" none. Any thread.
void SetRadioImageDirectory(const std::string& dir);
// The image for a radio's family from there (nullptr: none, *error why).
std::shared_ptr<const radio::Image> RadioImageFor(uint32_t radio, std::string* error);

// A device radio's over-the-air update, as a dongle runs it (DoormanDongle::StartRadioUpdate).
enum class RadioUpdateState {
  None,
  WaitingForDevice,   // asked for while the device is off: starts once it's on
  Sending,            // the image going over the air (progress)
  Checking,           // the radio checking what it got
  Restarting,         // the radio restarting into it (the device stays on)
  TurnOn,             // the device is off (or didn't come back on its own): it installs when turned on
  Done,
  Failed,             // error says why
};
const char* RadioUpdateStateName(RadioUpdateState s);   // "sending", "turnOn", ... (telemetry)
// One Doorman Dongle as hidapi lists it: its interfaces, all with the same USB serial.
struct DoormanDongleFound {
  std::string serial;  // "OHDG-" + USB serial: the dongle's receiver name
  std::array<std::string, kDoormanInterfaces> paths;   // by interface number; paths[0] takes commands ("" past its count)
};
// The Doorman Dongles in an enumeration, by serial: a dongle once every interface of its USB
// serial is listed, wherever each is in the list. A serial carried by more than one interface
// of a number (an empty serial counts as one) can't be matched: it is left out, and *shared
// gets it with how many dongles share it.
// An interface whose product string is known and isn't "Doorman ..." is left out; an unknown
// (empty) one is taken, 6767:0727 being the Doorman's own.
std::vector<DoormanDongleFound> FindDoormanDongles(const std::vector<HidEntry>& list,
                                                   std::map<std::string, int>* shared = nullptr);
std::vector<DoormanDongleFound> FindDoormanDongles(const hid_device_info* list,
                                                   std::map<std::string, int>* shared = nullptr);
// The dongle's USB id listed, then FindDoormanDongles. Windows: ListHid, which asks the devices
// nothing (hid_enumerate reads each interface's strings from the dongle: one that stopped
// answering them held every probe pass 60-75 s). Elsewhere hid_enumerate, which reads sysfs.
std::vector<DoormanDongleFound> ScanDoormanDongles(std::map<std::string, int>* shared = nullptr);

// Which dongle carries each device. A device paired to several dongles can show up on two at
// once (it moves between them): the first keeps it, the others wait until it lets go, so a
// device is never set up twice. Reader thread only (and Stop, after the reader has ended).
class DoormanCarriers {
 public:
  struct Carrier { std::string dongle; int slot = -1; };
  // Takes `device` for dongle/slot; if another dongle or slot has it, that one (nothing taken).
  std::optional<Carrier> Take(const DeviceId& device, const std::string& dongle, int slot);
  void Release(const DeviceId& device, const std::string& dongle, int slot);
  // A device plugged in by USB: it's carried by its cable, and a dongle slot it's also linked on lets
  // go of it (both feeding one device doubled its light and mixed two IMU paths). Counted per open
  // interface: a device can be opened more than once.
  void AddWired(const DeviceId& device) { ++wired_[device]; }
  void RemoveWired(const DeviceId& device) {
    const auto it = wired_.find(device);
    if (it != wired_.end() && --it->second <= 0) wired_.erase(it);
  }
  bool Wired(const DeviceId& device) const { return wired_.count(device) != 0; }

 private:
  std::map<DeviceId, Carrier> carriers_;
  std::map<DeviceId, int> wired_;
};

class DoormanDongle {
 public:
  static constexpr int kSlots = 10;   // the most a dongle has (DML_SLOTS); older ones have 8 and never report the rest
  using LogFn = std::function<void(LogLevel, const std::string&)>;
  // serial: "OHDG-..." (DoormanDongleFound::serial). carriers: shared by every dongle of one
  // transport (nullptr: no check).
  DoormanDongle(std::string serial, IInputSink* sink, DecodeQueue* decoder, RawCaptureWriter* capture,
                std::atomic<uint16_t>* nextEp, std::string steamConfigDir, LogFn log, DoormanCarriers* carriers = nullptr);
  ~DoormanDongle();

  // Reader thread. Starts opening the dongle's interfaces on a thread of its own (at most one
  // attempt every 2 s); Pump takes the dongle once they're open. True if open.
  bool Open(const DoormanDongleFound& found, double now);
  bool IsOpen() const { return dev_ != nullptr; }   // reader thread
  void Pump(double now);   // reader thread: read/dispatch; closes the dongle on a read or write error
  void Close();            // detaches every tracker
  std::vector<EndpointInfo> Endpoints() const;
  // A feature report (SET) for a device on this dongle, report id first. [0xff][cmd][len]...
  // reports are sized by their len byte, others by `size`. False: not ours.
  bool Command(const DeviceId& serial, const std::array<uint8_t, 64>& report, const char** status, size_t size = 0);
  // Reads a feature report (data[0] = id) from `serial`'s main MCU over the air; returns bytes read or -1.
  int ReadDeviceFeature(const DeviceId& serial, uint8_t* data, size_t size);
  // Pairing mode; slot >= 0: into that slot (replacing what's paired there; dongle fw >= 4),
  // -1: the dongle's first free slot. False while the dongle isn't open.
  bool Pair(int milliseconds, int slot = -1);
  // The user's name for a slot's device, kept on the dongle (firmware 0x0025+, cmd 0x34). Any
  // thread; false if the dongle isn't open.
  bool SetName(int slot, const std::string& name);
  // The channels this dongle may hop on (cmd 0x36, bit k: hop channel k), set by the transport so
  // dongles side by side don't share a channel: 0xFFFF all 16. Sent once its firmware is known,
  // and again on every open (a dongle keeps it until it's unplugged). Any thread.
  // `own` (0: they're fixed): the channels are this dongle's own until it shares them out over the air with the dongles
  // of other PCs, and how many dongles here got such. Firmware without it takes them as fixed.
  void SetHome(uint16_t mask, int own = 0) { wantHome_ = uint32_t(mask) | uint32_t(own) << 16; }
  // Its firmware takes a home of `channels` (0x002F+, at least DoormanMinHomeChannels). False until it
  // says its firmware. Any thread.
  bool TakesHome(int channels) const;
  // Its firmware shares the channels out with every dongle it hears, on other PCs too, while its home is all 16.
  // False until it answered a home. Any thread.
  bool SharesChannels() const { return sharesChannels_; }
  // Adaptive-hopping thresholds (cmd 0x30, firmware 0x0034+, RAM only). Sent once firmware is known
  // and re-sent on every open. Any thread.
  void SetHopTuning(const DoormanChannelPolicy::HopTuning& tuning);
  bool TakesHopTuning() const { return firmware_ >= 0x0034; }
  int Firmware() const { return firmware_; }   // any thread; 0 until it says
  // Its channel report (cmd 0x27), asked every 2 s while `on` (the transport plans homes with it).
  // TakeChannels: the newest one not taken yet. Any thread.
  struct ChannelReport { uint16_t mask = 0; std::array<uint8_t, kDoormanChannels> loss{}; };
  void WatchChannels(bool on) { watchChannels_ = on; }
  bool TakeChannels(ChannelReport* out);
  const std::string& Serial() const { return serial_; }   // any thread; also while it isn't open
  std::vector<DeviceId> Connected() const;
  // The device was reported gone: its slot shows none until the next stats refresh says otherwise.
  void DeviceGone(const DeviceId& serial);
  // Link stats of each paired slot (dongle command 0x23, polled each second). Any thread.
  struct SlotStat {
    int slot = 0; bool used = false, active = false; DeviceId serial;
    bool off = false;   // compatibility mode: the slot takes no device (its pairing stays)
    double kBytesPerSec = 0, framesPerSec = 0, lossPercent = -1, dropsPerSec = 0;
    int rssiDongle = 0, rssiDevice = 0, devicesOnDongle = 0;
    std::string name; bool haveName = false;   // the name kept on the dongle (haveName: it keeps names)
    int dongleFirmware = 0;                    // the dongle's firmware, 0 until it says
    uint32_t radio = 0;                        // the device's radio firmware (remembered by the dongle when off), 0 unknown
    bool dongleOld = false, radioOld = false;  // older than the firmware this driver came with
    // On a main with repeaters in use (else -1): answers per second taken from a repeater, their share of the
    // slot's answers, and the loss there would be without them (lossPercent is the loss with them).
    double viaRepeaterPerSec = -1, viaRepeaterPercent = -1, lossAlonePercent = -1;
    bool radioIncompatible = false;            // too old for this driver's dongles: its device isn't tracked
    bool keyOther = false;                     // it has another dongle's link key: this one can't update it
    int repairs = 0;                           // paired again since (from another dongle's key to this one's)
    RadioUpdateState update = RadioUpdateState::None;
    float updateProgress = 0;                  // 0..1 while sending
    std::string updateError;                   // Failed: why
    std::string diag;                          // for bug reports: counters, last IMU/light, recoveries
  };
  std::vector<SlotStat> SlotStats() const;
  // The dongle's repeater role and status (role -1: firmware without repeaters). Safe from any thread.
  DoormanRepeaterStatus Repeater() const;
  // Updates a slot's device radio over the air to the image for its family (SetRadioImageDirectory).
  // A device that's off is updated once it's turned on. Any thread; false: no such slot.
  bool StartRadioUpdate(int slot);
  // Devices whose radio isn't this openhouse's (radio::Outdated: older or newer) get their update started on their own.
  void SetAutoRadioUpdate(bool on) { autoRadioUpdate_ = on; }
  void SetSaveSteamConfig(bool on) { saveSteamConfig_ = on; }   // KeepSteamConfig after a config read

 private:
  struct Slot {
    bool used = false, active = false;
    std::set<uint8_t> unknownSeen;   // frame kinds already logged as unhandled
    std::array<uint8_t, 8> pairId{}; bool havePairId = false;   // the paired device (0x25): a new one resets the slot
    int identSeq = -1;     // seq of the pending ident request
    double identAskT = 0;
    int identTries = 0;
    bool noIdent = false;  // no 'H' identity: identify from feature 0x01 + config
    bool attached = false;
    // Its device is on another dongle or slot (DoormanCarriers): set up here once that one
    // lets go, with this config.
    bool waiting = false;
    std::string waitConfig;
    DeviceId serial;
    int8_t gyro = -1, accel = -1;
    int sensorType = -1;
    uint16_t epImu = 0, epOpt = 0, epBtn = 0;
    std::array<std::array<uint8_t, 17>, 3> ring{};
    int ringN = 0, ringPos = 0;
    // SteamVR's cached config, read off the reader thread: a slow disk held up every other device's reads
    std::future<std::string> lookup;
    DeviceId lookupSerial;
    std::string config;    // what it was attached with
    // config read over the radio
    std::thread worker;
    std::atomic<bool> workerDone{false};
    DeviceId workerSerial;   // whose (empty: not identified yet)
    std::string fetchedConfig, fetchedSerial;
    int8_t fetchedGyro = -1, fetchedAccel = -1;
    int fetchedSensorType = -1;
    // link stats: last raw 0x23 counters and the rates derived from them
    bool haveStats = false; double statsT = 0;
    uint32_t polls = 0, respOk = 0, framesUp = 0, bytesUp = 0, drops = 0;
    double kBps = 0, fps = 0, loss = -1, dps = 0, pollsPs = 0, okPs = 0; int rssiD = 0, rssiT = 0;
    double relayedPs = -1, takenPs = -1;   // 0x3E page 1, per second: answers relayed by a repeater, and taken
    // loss: over the last kLossWindow reads (~1 s apart): one second alone flashed red on a short burst the
    // tracking never noticed
    static constexpr int kLossWindow = 5;
    std::array<uint32_t, kLossWindow> lossPolls{}, lossOk{};
    int lossAt = 0, lossN = 0;
    uint32_t taken = 0, logTaken = 0; bool haveTaken = false;   // its total of answers taken, and at the 30 s line
    std::array<uint32_t, 15> raw{};   // the last 0x23 reply as is
    // Silent while connected: data stopped but the slot still answers. Logged (with the radio's own
    // status) and then made to rejoin, so the cause shows in the log.
    double lastDataT = 0, hostBusyT = -1e9; bool streamed = false;
    std::string name; bool haveName = false; int nameSeq = -1;   // its name on the dongle (0x35)
    uint32_t radio = 0; double radioAskT = -1e9; int radioTries = 0;   // its radio's firmware ('X' status)
    uint32_t storedRadio = 0;   // what the dongle remembers for the slot (cmd 0x38, fw 0x002C+), the device off too
    bool incompatibleLogged = false;
    // Its link key with this dongle (cmd 0x29): 4 = another dongle's, so its radio refuses this dongle's updates.
    // repairs counts the times it went from that to this dongle's key (paired again): its update is due again.
    int keyState = 0, repairs = 0;
    // Its radio's update over the air (RunRadioUpdate)
    struct RadioJob {
      RadioUpdateState state = RadioUpdateState::None;
      std::shared_ptr<const radio::Image> image;
      std::string padded;          // the image padded to 4 bytes
      size_t offset = 0;           // sent and taken so far
      std::string request;         // the last air request, resent until it's answered
      int tries = 0;
      double sentT = 0, endT = -1e9, rebootT = 0;   // (rebootT: the device reboot last sent, after a radio update)
      bool automatic = false;
      bool left = false;           // the device went away since the restart (so its next radio version is new)
      double backT = -1;           // when it came back after going away (-1: not back yet)
      // Lost while sending: it waits for the device and continues where the radio got to (ResumeRadioUpdate).
      bool resume = false;         // waiting to continue (WaitingForDevice)
      bool resync = false;         // the first block after coming back: the radio's offset is taken from its answer
      int resumes = 0;
      // Its '[' was refused only after a resend, or never answered: committed or not, the version it restarts with
      // tells. (Its answer can be lost on the way back; an older radio refuses the resend of a '[' that committed.)
      bool unsure = false;
      bool restartedOld = false;   // (unsure) it said it restarted on its old radio: it hadn't committed
      double askT = 0;             // (unsure) its version last asked while waiting
      std::string error;
    } job;
    // IMU sample timestamps out of step (the air codec garbling them): count in a row, and the last.
    uint32_t lastImuTicks = 0; bool haveImuTicks = false; int garbledImu = 0; double garbledRejoinT = -1e9;
    int silentStage = 0; std::array<uint32_t, 15> silentRaw{};
    double lastLightT = 0, lightRejoinT = -1e9; bool streamedLight = false; int lightRejoins = 0;
    double mcuBusyT = -1e9;   // last feature read sent: its main MCU busy answering
    bool lightRejoined = false;   // made to rejoin for no light, and none since
    bool lightOnLink = false;     // light since this link (re)started: dark after it is a cover, not a stuck radio
    bool darkRejoined = false;    // made to rejoin after going dark that way, and no light since
    int silentRejoins = 0, garbledRejoins = 0;
    uint32_t logPolls = 0, logOk = 0, logBytes = 0, logDrops = 0; double logT = 0; bool logHave = false;   // the log line's last counters   // from feature 0x05 (devices without 'H', e.g. stock main firmware)
  };
  struct FeatureWait {
    int slot = -1;
    uint8_t id = 0, tag = 0;
    bool sent = false, done = false;
    std::vector<uint8_t> reply;
  };

  void Drop();
  void Send(uint8_t cmd, const uint8_t* args, size_t n);
  void OnReport(double t, const uint8_t* r, int n, bool last);
  void OnFrame(int slot, double t, const uint8_t* f, int n, bool last);
  void WatchSilent(int slot, double now);
  void WatchLight(int slot, double now);
  void OnRadioStatus(int slot, const uint8_t* f, int n);
  void OnAirReply(int slot, double now, const uint8_t* f, int n);
  void RunRadioUpdate(int slot, double now);
  void BeginRadioUpdate(int slot, double now);
  bool WaitToResume(int slot, double now);      // lost while sending: wait, then ResumeRadioUpdate
  void ResumeRadioUpdate(int slot, double now);
  void RestartIntoRadio(int slot, double now);
  void AirSend(int slot, double now, const std::string& request);
  void EndRadioUpdate(int slot, double now, RadioUpdateState state, const std::string& error = {});
  void CheckImuStream(int slot, double now, const uint8_t* f);
  void OnIdent(int slot, const uint8_t* f, int n);
  void Attach(int slot, const std::string& config);
  void Detach(int slot, bool handedOver = false);   // handedOver: its USB cable carries it now
  void StartLookup(int slot);
  void TakeLookup(int slot);
  void StartConfigFetch(int slot);
  int FeatureRead(int slot, uint8_t* data, size_t size);  // worker thread
  void Downlink(int slot, const uint8_t* frame, size_t n);
  void RefreshStatsCache(double now);
  void PollRepeater(double now);
  void OnRepeaterReply(double t, uint8_t cmd, int kind, const uint8_t* d);
  void LogRepeaters(double now);
  // Turns u32 totals into per-second rates since the same page's previous reply. No rates (false) the first
  // time, when a total went down (the dongle restarted, or a repeater was newly turned on), or when the role
  // changed.
  struct Totals { bool have = false; int role = -1; double t = 0; std::array<uint32_t, 16> v{}; };
  bool Rates(Totals& last, double t, const uint32_t* v, int n, double* rates);

  const std::string serial_;
  IInputSink* sink_;
  DecodeQueue* decoder_;
  RawCaptureWriter* capture_;
  std::atomic<uint16_t>* nextEp_;
  std::string steamConfigDir_;
  LogFn log_;
  DoormanCarriers* carriers_;

  hid_device_* dev_ = nullptr;
  std::array<hid_device_*, kDoormanInterfaces> devs_{};   // every interface; dev_ is devs_[0]
  // Commands go out on a thread of their own, through a second handle on interface 0: a write waits
  // until the dongle takes it (busy with eight devices, several ms), and written from the reader
  // thread a config read's stream of commands kept it from reading; the dongle's queues filled and
  // dropped the config replies themselves, so the read failed and was retried, over and over.
  hid_device_* writeDev_ = nullptr;
  std::thread writer_;
  std::mutex writeMutex_;
  std::condition_variable writeCv_;
  std::deque<std::array<uint8_t, 65>> writes_;
  bool writerStop_ = false;
  std::atomic<bool> writeFailed_{false};
  bool outSuspect_ = false;             // a write failed, no info reply since: an unasked usb report counts before one
  void StartWriter();
  void StopWriter();
  // Opening runs on a thread of its own too: hid_open_path takes as long as the system does (half a
  // minute for a dongle that stopped answering), and on the reader thread every device's data waited.
  std::thread opener_;
  std::atomic<bool> openerDone_{false};
  std::array<hid_device_*, kDoormanInterfaces> openedDevs_{};   // the opener's result: every interface or none
  hid_device_* openedWriteDev_ = nullptr;
  std::string openedSlow_;   // the opener's opens that took over a second, logged when it's taken
  bool TakeOpened();   // reader thread: the dongle, once the opener has opened it
  double nextOpen_ = 0, nextLive_ = 0, nextStats_ = 0, nextLinkLog_ = 0;
  int statsSlot_ = 0, statsSeq_ = -1;
  int idsSeq_[2] = {-1, -1};    // the slots (0x25) requests in flight
  double nextIds_ = 0;
  void ResetSlot(int slot);     // its device left or was replaced: identify what comes next afresh
  int liveSeq_[2] = {-1, -1};   // the live (0x29) requests in flight: slots 0-5 and 6-7
  uint8_t seq_ = 0;
  Slot slots_[kSlots];
  std::vector<uint8_t> frag_[kSlots];   // a frame split over several stream reports, per slot
  int packSeq_[kSlots]{};
  std::atomic<int> firmware_{0};        // the dongle's firmware version (info), 0 until it says
  bool logBoot_ = false;                // its next info reply logs its uptime, reset reason and crash record
  std::array<int, 4> usbLogged_{};      // the USB counters last logged (0x02); -1: none since it opened
  std::atomic<uint32_t> wantHome_{0xFFFF};   // the channels; from bit 16: `own`
  std::atomic<bool> sharesChannels_{false};
  int sentHome_ = -1;                   // what it was told since it opened (-1: nothing yet)
  DoormanChannelPolicy::HopTuning wantTuning_;   // under mutex_
  DoormanChannelPolicy::HopTuning sentTuning_;   // reader thread
  bool haveSentTuning_ = false;
  bool warnedOldTuning_ = false;
  std::atomic<bool> watchChannels_{false};
  double nextChannels_ = 0;
  std::mutex channelsMutex_;
  std::optional<ChannelReport> channels_;
  // 30 s per-channel log accumulators (reader thread only, populated from cmd 0x27).
  uint16_t chLogLastMask_ = 0;
  int chLogSamples_ = 0;
  std::array<uint32_t, kDoormanChannels> chLogLossSum_{};
  std::array<uint16_t, kDoormanChannels> chLogOnCount_{};
  int slotCount_ = 8;                   // the slots this dongle has (info byte 60, firmware 0x002A+); 8 until it says                 // packed reports (0x82): the next seq expected, -1 = not in step

  mutable std::mutex mutex_;          // featureWaits_, downlinks_, pairMs_, opened_, slot serials
  bool opened_ = false;
  std::condition_variable cv_;
  std::deque<std::shared_ptr<FeatureWait>> featureWaits_;
  uint8_t nextTag_ = 0;
  std::array<double, kSlots> readsAfter_{};   // Pump thread
  std::deque<std::pair<int, std::vector<uint8_t>>> downlinks_;
  std::optional<int> pairMs_;
  std::vector<std::pair<int, std::string>> nameWrites_;   // SetName, sent by Pump; under mutex_
  double nextNames_ = 0;
  int pairSlot_ = -1;
  std::vector<EndpointInfo> eps_;
  std::vector<SlotStat> statsCache_;   // under mutex_
  std::array<bool, kSlots> wantRadioUpdate_{};   // under mutex_: StartRadioUpdate, taken by Pump
  std::atomic<bool> autoRadioUpdate_{false};
  std::atomic<bool> saveSteamConfig_{false};
  // Repeaters (dongle firmware 0x0031+): 0x3F is probed once after the dongle opens; if it answers status 1
  // (upstream firmware), nothing more is sent. The role is read again after a restart or role change, and the
  // status every second.
  int repFw_ = -1, roleTries_ = 0, roleSeq_ = -1;   // repFw_: -1 not known yet, 0 no, 1 answers 0x3F
  bool readRole_ = true;
  std::array<int, 4> repSeq_{-1, -1, -1, -1};       // pending seq: 0x3D p0; 0x3E p0 or 0x3D p1; 0x3E p1; 0x3E p2
  int relayFirst_ = 0;
  int autoMask_ = 0;
  // Compatibility mode and the USB fail-safe (kCmdCompat), read on each open. Under mutex_.
  struct UsbMode { bool compat = false; int mode = -1, slotsLive = 0, failsafeWhy = 0; };
  UsbMode usb_;
  bool reopen_ = false;   // reader thread: fewer interfaces open than it has
  std::atomic<int> board_{-1};                      // info byte 57                                // repeaters that joined on their own (0x3E byte 38)
  struct AutoInfo { uint32_t base = 0; std::string serial; int board = -1, firmware = 0, state = -1, hearsMain = 0, paired = -1; };
  std::array<AutoInfo, 2> autoInfo_{};              // 0x3E page 2, per repeater id                              // first slot of the last 0x3E page 1 request: 0 or 4
  double nextRep_ = 0;
  DoormanRepeaterStatus rep_;                       // the reader thread's
  Totals satTotals_, slotTotals_[2], heardTotals_;
  DoormanRepeaterStatus repCache_;                  // copy for other threads, under mutex_
  // A main's repeaters in the log: the state last logged (repeaters in use, the net base of each that joined on
  // its own, relaying), at most once in 30 s; and whether any were in use since the last 30 s link line.
  struct RepLog { int mask = 0; bool relaying = false; std::array<uint32_t, 2> base{}; std::array<std::string, 2> serial; };
  RepLog repLogged_;
  std::array<uint32_t, 2> autoBase_{};              // 0x3E page 0: each auto repeater's net base, 0 none
  bool repPage0_ = false;                           // a 0x3E page 0 read since the role was read
  double repLogNext_ = 0, repNoSerialT_ = -1;   // repNoSerialT_: since when one that joined on its own has no serial
  bool repInWindow_ = false;
  // In step with other dongles (cmd 0x44, firmware 0x0035+): read once a second, changes logged, so a report shows
  // whether loss on every slot at once lines up with the dongles losing step.
  void OnSyncStatus(double now, const uint8_t* d);
  int syncSeq_ = -1, syncMode_ = -1;
  double nextSync_ = 0, nextSyncLog_ = 0;
  struct SyncCounts { uint32_t windows = 0, heard = 0, lost = 0, behind = 0; };
  SyncCounts syncCounts_, syncLogBase_;   // latest reply and the baseline for the 30 s line
  struct SyncTiming {
    uint8_t latest = 0, low = 0, high = 0;   // in 8 us units
    unsigned changes = 0;
    void Observe(uint8_t value);
  };
  SyncTiming syncSlot_, syncReserve_;
  uint32_t syncRoot_ = 0;
  bool haveSync_ = false;
};

}  // namespace lh::usb
