// The settings files as the driver thread reads them. That thread also hands SteamVR its poses, and it read
// settings.json twice a second: with the disk busy, every device stood still until the read was done. A thread of its own reads them here, and the driver thread takes the last contents.
#pragma once
#include <nlohmann/json.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace lh::openvr {

class SettingsCache {
 public:
  // A file's contents (an empty object: no such file). Nothing when it's there but can't be read whole now (half
  // written, held open): the contents before it stay.
  using Reader = std::function<std::optional<nlohmann::json>(const std::string& path)>;

  explicit SettingsCache(Reader read, std::chrono::milliseconds every = std::chrono::milliseconds(500))
      : read_(std::move(read)), every_(every) {}
  ~SettingsCache() { Clear(); }
  SettingsCache(const SettingsCache&) = delete;
  SettingsCache& operator=(const SettingsCache&) = delete;

  // The first call for a file reads it here and now; from then on it's kept up to date.
  // loaded distinguishes an unreadable first file from a valid empty (or absent) one.
  nlohmann::json Get(const std::string& path, bool* loaded = nullptr) {
    {
      std::lock_guard lock(mutex_);
      if (const auto it = files_.find(path); it != files_.end()) {
        Watch();   // it can be here from a Put alone, with no thread yet
        if (loaded) *loaded = bool(it->second.contents);
        return it->second.contents ? *it->second.contents : nlohmann::json::object();
      }
    }
    std::shared_ptr<const nlohmann::json> contents;
    try {
      if (auto j = read_(path)) contents = std::make_shared<const nlohmann::json>(std::move(*j));
    } catch (...) {}   // retry in the background
    std::lock_guard lock(mutex_);
    const auto it = files_.emplace(path, File{contents, 0}).first;
    Watch();
    if (loaded) *loaded = bool(it->second.contents);
    return it->second.contents ? *it->second.contents : nlohmann::json::object();
  }

  // The driver wrote the file itself: seen at once, also over a read that began before.
  void Put(const std::string& path, nlohmann::json contents) {
    std::lock_guard lock(mutex_);
    File& f = files_[path];
    f.contents = std::make_shared<const nlohmann::json>(std::move(contents));
    ++f.written;
  }

  // Forgets everything and ends the thread; the next Get reads again.
  void Clear() {
    {
      std::lock_guard lock(mutex_);
      stop_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
    std::lock_guard lock(mutex_);
    files_.clear();
    stop_ = false;
  }

 private:
  struct File {
    std::shared_ptr<const nlohmann::json> contents;
    uint64_t written = 0;   // Put calls
  };
  void Watch() {   // mutex_ held
    if (!thread_.joinable()) thread_ = std::thread([this] { Main(); });
  }
  void Main() {
    std::unique_lock lock(mutex_);
    while (!wake_.wait_for(lock, every_, [&] { return stop_; })) {
      std::vector<std::pair<std::string, uint64_t>> files;
      for (const auto& [path, f] : files_) files.push_back({path, f.written});
      for (const auto& [path, written] : files) {
        lock.unlock();
        std::optional<nlohmann::json> contents;
        try { contents = read_(path); } catch (...) {}   // as unreadable
        lock.lock();
        if (stop_) return;
        File& f = files_[path];
        if (contents && f.written == written) f.contents = std::make_shared<const nlohmann::json>(std::move(*contents));
      }
    }
  }

  Reader read_;
  std::chrono::milliseconds every_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::map<std::string, File> files_;
  std::thread thread_;
  bool stop_ = false;
};

}  // namespace lh::openvr
