#include "raw_capture.hpp"
#include "platform/platform.hpp"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>

namespace lh::usb {
namespace {
constexpr char kMagic[8] = {'L', 'H', 'R', 'A', 'W', '0', '0', '1'};

gzFile OpenGz(const std::string& path, const char* mode) {
#ifdef _WIN32
  return gzopen_w(std::filesystem::u8path(path).wstring().c_str(), mode);
#else
  return gzopen(path.c_str(), mode);
#endif
}

template <typename T>
void Append(std::string& out, T v) { out.append(reinterpret_cast<const char*>(&v), sizeof v); }
void AppendString(std::string& out, const std::string& s) {
  Append<uint32_t>(out, uint32_t(s.size()));
  out += s;
}

template <typename T>
bool R(gzFile f, T& v) { return gzread(f, &v, sizeof v) == int(sizeof v); }
bool RS(gzFile f, std::string& s) {
  uint32_t n;
  if (!R(f, n) || n > (64u << 20)) return false;
  s.resize(n);
  return n == 0 || gzread(f, s.data(), n) == int(n);
}

std::string EndpointRecord(const EndpointInfo& e) {
  std::string r;
  Append<uint8_t>(r, 1);
  Append(r, e.ep); Append(r, e.vid); Append(r, e.pid); Append(r, e.iface); Append(r, uint8_t(e.kind));
  AppendString(r, e.serial);
  Append(r, e.gyroRange); Append(r, e.accelRange);
  AppendString(r, e.configJson);
  return r;
}
}  // namespace

// A gzip member compressed into memory as it's written (level 1, as the files).
struct RawCaptureWriter::Segment {
  z_stream z{};
  std::string out;
  bool ok = false;
  Segment() { ok = deflateInit2(&z, 1, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK; }
  // The same member so far, to be finished on its own while this one goes on.
  Segment(const Segment& o) : out(o.out) { ok = o.ok && deflateCopy(&z, const_cast<z_stream*>(&o.z)) == Z_OK; }
  Segment& operator=(const Segment&) = delete;
  ~Segment() { if (ok) deflateEnd(&z); }
  void Deflate(const void* data, size_t n, int flush) {
    if (!ok) return;
    z.next_in = reinterpret_cast<Bytef*>(const_cast<void*>(data));
    z.avail_in = uInt(n);
    do {
      const size_t at = out.size();
      const size_t room = std::max<size_t>(n / 2 + 64, 16384);
      if (out.capacity() < at + room) out.reserve(std::max(out.capacity() * 2, at + room));
      out.resize(at + room);
      z.next_out = reinterpret_cast<Bytef*>(out.data() + at);
      z.avail_out = uInt(room);
      const int r = deflate(&z, flush);
      out.resize(at + room - z.avail_out);
      if (r == Z_STREAM_END) break;
      if (r != Z_OK) { deflateEnd(&z); ok = false; return; }
      if (flush == Z_NO_FLUSH && !z.avail_in) break;
    } while (true);
  }
  void Put(const void* data, size_t n) { Deflate(data, n, Z_NO_FLUSH); }
  std::string Finish() {
    Deflate(nullptr, 0, Z_FINISH);
    return ok ? std::move(out) : std::string();
  }
};

RawCaptureWriter::File::~File() {
  if (gz) gzclose(gzFile(gz));
}

RawCaptureWriter::RawCaptureWriter() : thread_([this] { Run(); }) {}

RawCaptureWriter::~RawCaptureWriter() {
  Close();
  SetRecent(0);
  {
    std::lock_guard l(queueMutex_);
    stop_ = true;
  }
  queueCv_.notify_all();
  thread_.join();
}

void RawCaptureWriter::Run() {
  std::vector<Item> batch;
  std::unique_lock l(queueMutex_);
  while (true) {
    queueCv_.wait(l, [&] { return stop_ || !queue_.empty(); });
    if (queue_.empty()) return;  // stopping, all written
    batch.swap(queue_);
    queuedBytes_ = 0;
    l.unlock();
    {
      std::lock_guard w(mutex_);
      for (auto& item : batch) Apply(item);
    }
    const size_t n = batch.size();
    batch.clear();
    l.lock();
    written_ += n;
    drainedCv_.notify_all();
  }
}

bool RawCaptureWriter::Drain(double timeout) {
  std::unique_lock l(queueMutex_);
  const auto done = [this, until = queued_] { return written_ >= until; };
  if (timeout >= 0) return drainedCv_.wait_for(l, std::chrono::duration<double>(timeout), done);
  drainedCv_.wait(l, done);
  return true;
}

void RawCaptureWriter::Apply(Item& item) {
  if (item.kind == Item::Request) {
    CloseFile();
    if (item.path.empty()) return;
    if (!OpenFile(item.path)) { openFailed_ = true; return; }
    // As for a recent segment, include earlier USB and Doorman attachments in queue order.
    for (const auto& [ep, e] : endpoints_) {
      const auto record = EndpointRecord(e);
      Put(*main_, record.data(), record.size());
    }
    return;
  }
  if (item.kind == Item::Detach) {
    endpoints_.erase(item.e.ep);
    return;
  }
  if (item.kind == Item::Attach) {
    endpoints_[item.e.ep] = item.e;
    const std::string r = EndpointRecord(item.e);
    if (main_) Put(*main_, r.data(), r.size());
    if (recent_) recent_->Put(r.data(), r.size());
    return;
  }
  if (!main_ && recentSeconds_ <= 0) return;
  const double t = item.hostTime;
  // Sensors in one batch carry different latency corrections. Only a larger rewind starts a new clock epoch.
  if (recentSeconds_ > 0 && (!recent_ || t - recentStart_ >= recentSeconds_ || t < recentStart_ - 0.1)) Rotate(t);
  if (item.kind == Item::Gap) {
    if (main_) failed_ = true;
    if (recent_) incompleteSegments_ = recentKeep_;
    return;
  }
  if (main_) Put(*main_, item.record.data(), item.record.size());
  if (recent_) recent_->Put(item.record.data(), item.record.size());
}

bool RawCaptureWriter::IsOpen() const {
  std::lock_guard lock(mutex_);
  return main_ != nullptr;
}

void RawCaptureWriter::Put(File& f, const void* data, size_t n) {
  if (!f.gz) return;
  if (gzwrite(gzFile(f.gz), data, unsigned(n)) != int(n)) failed_ = true;
}

bool RawCaptureWriter::Open(const std::string& path) {
  Close();
  std::lock_guard lock(mutex_);
  const bool ok = OpenFile(path);
  recording_ = ok;
  return ok;
}

bool RawCaptureWriter::OpenFile(const std::string& path) {
  failed_ = false;
  auto f = std::make_unique<File>();
  f->path = path;
  f->gz = OpenGz(path, "wb1");  // fast: a few % of one core at the highest rate devices send
  if (!f->gz) { failed_ = true; return false; }
  Put(*f, kMagic, 8);
  if (failed_) return false;
  main_ = std::move(f);
  return true;
}

void RawCaptureWriter::Close() {
  Drain();
  std::lock_guard lock(mutex_);
  CloseFile();
  recording_ = false;
}

void RawCaptureWriter::CloseFile() {
  if (main_ && main_->gz && gzclose(gzFile(main_->gz)) != Z_OK) failed_ = true;
  if (main_) main_->gz = nullptr;
  main_.reset();
}

void RawCaptureWriter::Request(const std::string& path) {
  Item item;
  item.kind = Item::Request;
  item.path = path;
  {
    std::lock_guard l(queueMutex_);
    queue_.push_back(std::move(item));
    ++queued_;
    recording_ = !path.empty();
  }
  queueCv_.notify_one();
}

// Endpoints are always queued (kept for the recent segments and a file opened later), never dropped.
void RawCaptureWriter::WriteEndpoint(const EndpointInfo& e) {
  Item item;
  item.kind = Item::Attach;
  item.e = e;
  {
    std::lock_guard l(queueMutex_);
    queue_.push_back(std::move(item));
    ++queued_;
  }
  queueCv_.notify_one();
}

void RawCaptureWriter::RemoveEndpoints(std::initializer_list<uint16_t> eps) {
  {
    std::lock_guard l(queueMutex_);
    for (auto ep : eps) {
      auto& item = queue_.emplace_back();
      item.kind = Item::Detach;
      item.e.ep = ep;
      ++queued_;
    }
  }
  queueCv_.notify_one();
}

void RawCaptureWriter::WriteReport(double hostTime, uint16_t ep, bool last, const uint8_t* data, size_t len) {
  if (!recording_ && !keepRecent_) return;
  if (len > std::numeric_limits<uint16_t>::max()) { failed_ = true; return; }
  Item item;
  item.hostTime = hostTime;
  std::string& r = item.record;
  r.reserve(len + 16);
  Append<uint8_t>(r, 2);
  Append(r, hostTime); Append(r, ep); Append<uint8_t>(r, last ? 1 : 0); Append<uint16_t>(r, uint16_t(len));
  r.append(reinterpret_cast<const char*>(data), len);
  {
    std::lock_guard l(queueMutex_);
    if (queuedBytes_ + r.size() > kMaxQueued) {
      // Mark the hole in order, so even a delayed open or stop attributes it to the right file.
      if (queue_.back().kind == Item::Gap) return;
      auto& gap = queue_.emplace_back();
      gap.kind = Item::Gap;
      gap.hostTime = hostTime;
    } else {
      queuedBytes_ += r.size();
      queue_.push_back(std::move(item));
    }
    ++queued_;
  }
  queueCv_.notify_one();
}

// The segment being written, finished and kept; the oldest dropped past recentKeep_ (under mutex_).
void RawCaptureWriter::EndSegment() {
  if (!recent_) return;
  std::string done = recent_->Finish();
  recent_.reset();
  if (done.empty()) {
    incompleteSegments_ = recentKeep_;  // Rotate counts this missing minute before advancing
    return;
  }
  recentDone_.push_back(std::make_shared<const std::string>(std::move(done)));
  while (int(recentDone_.size()) > recentKeep_) recentDone_.pop_front();
}

// The next recent segment (under mutex_).
void RawCaptureWriter::Rotate(double hostTime) {
  EndSegment();
  // The one being written counts against recentKeep_ too.
  while (!recentDone_.empty() && int(recentDone_.size()) >= recentKeep_) recentDone_.pop_front();
  recent_ = std::make_unique<Segment>();
  recentStart_ = hostTime;
  if (incompleteSegments_) --incompleteSegments_;
  recent_->Put(kMagic, 8);
  for (const auto& [ep, e] : endpoints_) { const std::string r = EndpointRecord(e); recent_->Put(r.data(), r.size()); }
}

void RawCaptureWriter::SetRecent(double seconds, int keep) {
  Drain();
  std::lock_guard lock(mutex_);
  recent_.reset();
  recentDone_.clear();
  incompleteSegments_ = 0;
  recentSeconds_ = seconds;
  recentKeep_ = std::max(keep, 2);
  recentStart_ = -1;
  keepRecent_ = seconds > 0;
}

bool RawCaptureWriter::SaveRecent(const std::string& path, std::string* error) {
  std::vector<std::shared_ptr<const std::string>> segments;
  Drain();  // what came in before the save is in it
  {
    std::lock_guard lock(mutex_);
    // The segment being written is finished in a copy and goes on itself: ending it at every save made each one
    // take a place in what's kept, and push the oldest minute out.
    if (incompleteSegments_) {
      if (error) *error = "recording incomplete (reports dropped)";
      return false;
    }
    segments.assign(recentDone_.begin(), recentDone_.end());
    if (recent_) {
      std::string now = Segment(*recent_).Finish();
      if (now.empty()) {
        if (error) *error = "couldn't compress recent recording";
        return false;
      }
      segments.push_back(std::make_shared<const std::string>(std::move(now)));
    }
    if (segments.empty()) {
      if (error) *error = "nothing recorded yet";
      return false;
    }
  }
  const auto file = platform::FsPath(path);
  std::ofstream out(file, std::ios::binary);
  const bool opened = out.is_open();
  for (const auto& seg : segments) out.write(seg->data(), std::streamsize(seg->size()));
  out.close();
  if (!out) {
    std::error_code ec;
    if (opened && std::filesystem::is_regular_file(file, ec)) std::filesystem::remove(file, ec);
    if (error) *error = "couldn't write " + path;
    return false;
  }
  return true;
}

RawCaptureReader::~RawCaptureReader() {
  if (gz_) gzclose(gzFile(gz_));
}

bool RawCaptureReader::Open(const std::string& path) {
  if (gz_) gzclose(gzFile(gz_));
  gzFile f = OpenGz(path, "rb");  // plain files too (gzread passes them through)
  gz_ = f;
  if (!f) return false;
  gzbuffer(f, 1 << 18);
  char m[8];
  if (gzread(f, m, 8) == 8 && std::memcmp(m, kMagic, 8) == 0) return true;
  gzclose(f);
  gz_ = nullptr;
  return false;
}

bool RawCaptureReader::ReadAll(const std::function<void(const EndpointInfo&)>& onEndpoint,
                               const std::function<void(const RawReport&)>& onReport) {
  if (!gz_) return false;
  gzFile f = gzFile(gz_);
  std::map<uint16_t, std::string> seen;  // ep -> its record: a joined file repeats them at every segment
  uint8_t type;
  while (R(f, type)) {
    if (type == uint8_t(kMagic[0])) {  // the next joined file's header
      char m[7];
      if (gzread(f, m, 7) != 7 || std::memcmp(m, kMagic + 1, 7) != 0) return false;
    } else if (type == 1) {
      EndpointInfo e;
      uint8_t kind;
      if (!(R(f, e.ep) && R(f, e.vid) && R(f, e.pid) && R(f, e.iface) && R(f, kind) && RS(f, e.serial) &&
            R(f, e.gyroRange) && R(f, e.accelRange) && RS(f, e.configJson)))
        return false;
      if (kind > uint8_t(EndpointKind::Buttons) || e.gyroRange < -1 || e.gyroRange > 3 ||
          e.accelRange < -1 || e.accelRange > 3) return false;
      e.kind = EndpointKind(kind);
      std::string record = EndpointRecord(e);
      auto& before = seen[e.ep];
      if (before == record) continue;  // the same endpoint again
      before = std::move(record);
      onEndpoint(e);
    } else if (type == 2) {
      RawReport r;
      uint8_t last;
      uint16_t len;
      if (!(R(f, r.hostTime) && R(f, r.ep) && R(f, last) && R(f, len))) return false;
      if (!std::isfinite(r.hostTime) || last > 1) return false;
      r.lastInBatch = last != 0;
      r.data.resize(len);
      if (len && gzread(f, r.data.data(), len) != int(len)) return false;
      onReport(r);
    } else {
      return false;
    }
  }
  int err = Z_OK;
  gzerror(f, &err);
  return err == Z_OK || err == Z_BUF_ERROR;  // a recording cut short (vrserver killed) ends mid-record
}

}  // namespace lh::usb
