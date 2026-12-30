// Raw HID capture format (.lhraw).
//
// Stores HID reports byte-for-byte with host read time, so captures can be
// re-decoded by improved parsers and replayed into the tracker exactly as a live
// device would feed it.
//
// Written gzip-compressed as it's recorded (zlib level 1: the zip a bug report puts it in then stores it
// as it is, instead of compressing 100+ MB after recording stopped). Read either way: plain files from
// before still open. Several such files joined end to end (gzip members, each "LHRAW001" and its
// endpoints) read as one: the recent capture's segments (SetRecent) are saved that way.
//
// The recent capture is kept in memory (~20 MB for 5 minutes of 7 devices), never on disk while it records:
// the reader threads write it, and a file write held up (an antivirus scanning the new segment, a busy disk)
// stopped every device's reads with it, for seconds.
//
// File: "LHRAW001" then records:
//   u8 type
//   type 1 (Endpoint):  u16 ep, u16 vid, u16 pid, u8 iface, u8 kind, str serial,
//                       i8 gyroRange, i8 accelRange, str configJson
//   type 2 (Report):    f64 hostTime, u16 ep, u8 lastInBatch, u16 len, bytes
// str = u32 len + bytes. Little endian.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace lh::usb {

// Buttons: a wired device's input interface (iface 2; libsurvive's TRACKER*_BUTTONS).
enum class EndpointKind : uint8_t { Imu = 0, Optical = 1, Wireless = 2, Buttons = 3 };

struct EndpointInfo {
  uint16_t ep = 0;
  uint16_t vid = 0, pid = 0;
  uint8_t iface = 0;
  EndpointKind kind = EndpointKind::Imu;
  std::string serial;
  int8_t gyroRange = -1, accelRange = -1;
  std::string configJson;
};

struct RawReport {
  double hostTime = 0;
  uint16_t ep = 0;
  bool lastInBatch = false;
  std::vector<uint8_t> data;
};

class RawCaptureWriter {
 public:
  RawCaptureWriter();
  RawCaptureWriter(const RawCaptureWriter&) = delete;
  RawCaptureWriter& operator=(const RawCaptureWriter&) = delete;
  ~RawCaptureWriter();
  bool Open(const std::string& path);
  void Close();
  // As Open (a path) or Close (empty), but only queued: the USB reader never waits for the disk. What's written
  // after it goes into the new file.
  void Request(const std::string& path);
  // Whether a Request couldn't open its file, once.
  bool TakeOpenFailure() { return openFailed_.exchange(false); }
  // Waits until everything queued so far is written.
  bool Drain(double timeout = -1);
  void WriteEndpoint(const EndpointInfo& e);
  void RemoveEndpoints(std::initializer_list<uint16_t> eps);
  void WriteReport(double hostTime, uint16_t ep, bool last, const uint8_t* data, size_t len);
  bool IsOpen() const;
  // WriteEndpoint, WriteReport and Request only queue: the compressing and any file writes are a thread of the
  // writer's own, so a reader thread never waits on the disk. Past kMaxQueued bytes behind, reports are
  // dropped (the recording has a hole; the devices' reads don't stop).
  static constexpr size_t kMaxQueued = 64u << 20;
  // Includes dropped reports and buffered write/close failures; safe to poll from another thread.
  bool Healthy() const { return !failed_.load(); }

  // The recent capture: besides any Open() file, always the last `keep` segments of `seconds` each, in
  // memory, each starting with every endpoint seen so far. seconds <= 0: off.
  void SetRecent(double seconds = 60, int keep = 6);
  // The recent capture so far (oldest segment first), as one file; false when there's none. The file is
  // written with no lock held: recording goes on meanwhile. What's kept stays as it was, for the next save.
  bool SaveRecent(const std::string& path, std::string* error = nullptr);

 private:
  struct File {  // one gzip output
    void* gz = nullptr;  // gzFile
    std::string path;
    ~File();
  };
  struct Segment;  // one gzip member being compressed into memory
  struct Item {  // one queued record
    enum Kind { Report, Attach, Detach, Request, Gap } kind = Report;
    EndpointInfo e;     // endpoint
    std::string path;   // request
    double hostTime = 0;  // report
    std::string record;   // report: the encoded record
  };
  void Run();
  void Apply(Item& item);  // under mutex_
  bool OpenFile(const std::string& path);  // under mutex_
  void CloseFile();                        // under mutex_
  void Put(File& f, const void* data, size_t n);
  void Rotate(double hostTime);
  void EndSegment();
  std::mutex queueMutex_;
  std::condition_variable queueCv_, drainedCv_;
  std::vector<Item> queue_;
  size_t queuedBytes_ = 0;
  uint64_t queued_ = 0, written_ = 0;  // items, ever
  bool stop_ = false;
  std::atomic<bool> recording_{false}, keepRecent_{false};  // producer state, independent of writer lag
  std::thread thread_;
  mutable std::mutex mutex_;  // what's recorded: the writer's thread, and Open/Close/SetRecent/SaveRecent
  std::unique_ptr<File> main_;
  std::unique_ptr<Segment> recent_;
  std::map<uint16_t, EndpointInfo> endpoints_;  // active endpoints seed new files and recent segments
  double recentSeconds_ = 0, recentStart_ = -1;
  int recentKeep_ = 6, incompleteSegments_ = 0;
  std::deque<std::shared_ptr<const std::string>> recentDone_;  // finished segments, oldest first
  std::atomic<bool> failed_{false}, openFailed_{false};
};

class RawCaptureReader {
 public:
  RawCaptureReader() = default;
  RawCaptureReader(const RawCaptureReader&) = delete;
  RawCaptureReader& operator=(const RawCaptureReader&) = delete;
  ~RawCaptureReader();
  bool Open(const std::string& path);
  // Calls onEndpoint / onReport in file order. Returns false on format error.
  bool ReadAll(const std::function<void(const EndpointInfo&)>& onEndpoint,
               const std::function<void(const RawReport&)>& onReport);

 private:
  void* gz_ = nullptr;  // gzFile
};

}  // namespace lh::usb
