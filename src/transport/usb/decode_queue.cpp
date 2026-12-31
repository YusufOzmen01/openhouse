#include <chrono>
#include <cstring>

#include "usb_transport.hpp"
#include "common/thread_priority.hpp"

namespace lh::usb {
namespace {
double Now() {
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}
}  // namespace

void DecodeQueue::Start() {
  if (thread_.joinable()) return;
  {
    std::lock_guard lock(mutex_);
    stop_ = false;
    threaded_ = true;
  }
  thread_ = std::thread([this] { Main(); });
}

void DecodeQueue::Stop() {
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  cv_.notify_all();
  if (thread_.joinable()) thread_.join();
  std::lock_guard lock(mutex_);
  threaded_ = false;
}

void DecodeQueue::Push(Item&& item, bool report) {
  {
    std::unique_lock lock(mutex_);
    if (threaded_) {
      // Full (the decoder stopped keeping up for seconds): the newest reports go, never a control step.
      if (report && queue_.size() >= kMaxQueued) { ++stats_.dropped; return; }
      queue_.push_back(std::move(item));
      stats_.maxDepth = std::max(stats_.maxDepth, queue_.size());
      if (queue_.size() == 1) { lock.unlock(); cv_.notify_one(); }
      return;
    }
  }
  std::set<uint16_t> touched;
  Run(item, &touched);
  Publish(touched);
}

void DecodeQueue::OnReport(double hostTime, uint16_t ep, bool last, const uint8_t* data, size_t len) {
  Item item;
  item.t = hostTime;
  item.ep = ep;
  item.last = last;
  item.n = uint8_t(std::min(len, sizeof item.buf));
  std::memcpy(item.buf, data, item.n);
  Push(std::move(item), true);
}

void DecodeQueue::AddEndpoint(const EndpointInfo& e) {
  Item item;
  item.ep = e.ep;
  item.fn = [e](ReportDecoder& d) { d.AddEndpoint(e); };
  Push(std::move(item), false);
}

void DecodeQueue::RemoveEndpoint(uint16_t ep) {
  Item item;
  item.ep = ep;
  item.fn = [ep](ReportDecoder& d) { d.RemoveEndpoint(ep); };
  Push(std::move(item), false);
  std::lock_guard lock(stateMutex_);
  states_.erase(ep);
}

void DecodeQueue::RequestVersion(uint16_t ep) {
  Item item;
  item.ep = ep;
  item.fn = [ep](ReportDecoder& d) {
    if (!d.Wireless(ep)) return;
    d.SetVersionNegotiation(ep);
    d.Wireless(ep)->SetPendingVersionRequest();
  };
  Push(std::move(item), false);
}

void DecodeQueue::Call(std::function<void(IInputSink*)> fn) {
  Item item;
  item.ep = 0xFFFF;
  item.fn = [fn = std::move(fn), sink = sink_](ReportDecoder&) { fn(sink); };
  Push(std::move(item), false);
}

DecodeQueue::EpState DecodeQueue::State(uint16_t ep) const {
  std::lock_guard lock(stateMutex_);
  auto it = states_.find(ep);
  return it == states_.end() ? EpState{} : it->second;
}

DecodeQueue::Stats DecodeQueue::TakeStats() {
  std::lock_guard lock(mutex_);
  Stats s = stats_;
  stats_ = Stats{};
  return s;
}

void DecodeQueue::Run(Item& item, std::set<uint16_t>* touched) {
  if (item.fn) item.fn(decoder_);
  else decoder_.OnReport(item.t, item.ep, item.last, item.buf, item.n);
  if (item.ep != 0xFFFF) touched->insert(item.ep);
}

void DecodeQueue::Publish(const std::set<uint16_t>& touched) {
  std::lock_guard lock(stateMutex_);
  for (uint16_t ep : touched) {
    auto* w = decoder_.Wireless(ep);
    if (!w) continue;
    EpState& s = states_[ep];
    s.wireless = true;
    s.generation = decoder_.WirelessGeneration(ep);
    s.protocolVersion = w->ProtocolVersion();
    s.lightPackets = w->LightPackets();
    s.imuPackets = w->ImuPackets();
    s.opticalSub = w->OpticalSub();
  }
}

void DecodeQueue::Main() {
  {
    const std::string got = RaiseThreadPriority(ThreadPriority::High);
    std::lock_guard lock(mutex_);
    priority_ = got;
  }
  std::vector<Item> batch;
  std::set<uint16_t> touched;
  for (;;) {
    {
      std::unique_lock lock(mutex_);
      cv_.wait(lock, [&] { return stop_ || !queue_.empty(); });
      if (queue_.empty()) { threaded_ = false; return; }   // stopping, all done: later calls run inline
      batch.swap(queue_);
    }
    const double start = Now();
    double maxLag = 0;
    uint64_t reports = 0;
    touched.clear();
    uint64_t stale = 0;
    for (auto& item : batch) {
      if (!item.fn) {
        const double lag = Now() - item.t;
        // Decoding fell this far behind (the machine starved this thread for a second): the data is
        // too old to track with, and working through it would only keep every pose late. Control
        // steps still run, so endpoints and detaches stay right.
        maxLag = std::max(maxLag, lag);
        if (lag > kMaxLag) { ++stale; continue; }
        ++reports;
      }
      Run(item, &touched);
    }
    batch.clear();
    Publish(touched);
    std::lock_guard lock(mutex_);
    stats_.reports += reports;
    stats_.stale += stale;
    stats_.maxLag = std::max(stats_.maxLag, maxLag);
    stats_.busy += Now() - start;
  }
}

}  // namespace lh::usb
