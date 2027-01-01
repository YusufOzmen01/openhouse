// The driver's file writes, in order, on a thread of their own: the driver thread hands SteamVR its poses, and with
// the disk busy every device stood still until a write was done. Before Start and after Stop a job runs where it's
// posted.
#pragma once
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace lh::openvr {

class BackgroundWriter {
 public:
  using Job = std::function<void()>;
  static constexpr size_t kMaxBytes = 64u << 20;   // waiting, of what may be dropped

  BackgroundWriter() = default;
  BackgroundWriter(const BackgroundWriter&) = delete;
  BackgroundWriter& operator=(const BackgroundWriter&) = delete;
  ~BackgroundWriter() { Stop(); }

  void Start() {
    std::lock_guard lock(mutex_);
    if (running_) return;
    stop_ = false;
    thread_ = std::thread([this] { Main(); });
    running_ = true;
  }

  // `bytes`: a line that's dropped when the disk is that far behind (false). 0: never dropped.
  bool Post(Job job, size_t bytes = 0) {
    {
      std::lock_guard lock(mutex_);
      if (running_) {
        if (bytes && bytes_ + bytes > kMaxBytes) return false;
        bytes_ += bytes;
        jobs_.emplace_back(std::move(job), bytes);
        ++posted_;
        wake_.notify_one();
        return true;
      }
    }
    Do(job);
    return true;
  }

  // Waits until everything posted so far is done. Not from a job.
  void Drain() {
    std::unique_lock lock(mutex_);
    idle_.wait(lock, [&, until = posted_] { return done_ >= until; });
  }

  // Does what's left and ends the thread. Not from a job.
  void Stop() {
    {
      std::lock_guard lock(mutex_);
      if (!running_) return;
      stop_ = true;
    }
    wake_.notify_one();
    thread_.join();
  }

 private:
  static void Do(Job& job) {
    try { job(); } catch (...) {}   // a job reports its own failures
  }
  void Main() {
    std::unique_lock lock(mutex_);
    while (true) {
      wake_.wait(lock, [&] { return stop_ || !jobs_.empty(); });
      if (jobs_.empty()) {
        running_ = false;
        return;
      }
      auto [job, bytes] = std::move(jobs_.front());
      jobs_.pop_front();
      lock.unlock();
      Do(job);
      job = nullptr;
      lock.lock();
      bytes_ -= bytes;
      ++done_;
      idle_.notify_all();
    }
  }

  std::mutex mutex_;
  std::condition_variable wake_, idle_;
  std::deque<std::pair<Job, size_t>> jobs_;
  size_t bytes_ = 0;
  uint64_t posted_ = 0, done_ = 0;
  bool running_ = false, stop_ = false;
  std::thread thread_;
};

}  // namespace lh::openvr
