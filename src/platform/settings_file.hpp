#pragma once
#include <cerrno>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#endif
#include <set>
#include <nlohmann/json.hpp>
#include "platform.hpp"

namespace lh::platform {

inline std::optional<nlohmann::json> ReadSettingsFile(const std::string& file, const std::atomic<bool>* cancel = nullptr) {
  const auto path = FsPath(file);
  auto in = OpenExternalFile(path, cancel);
  if (!in) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec) || ec) return std::nullopt;
    return nlohmann::json::object();
  }
  nlohmann::json j = nlohmann::json::parse(in.get(), nullptr, false);
  if (std::ferror(in.get()) || !j.is_object()) return std::nullopt;
  return j;
}

// All three device preferences are opt-out lists. Only change the requested serial.
inline bool SetDevicePreference(nlohmann::json& settings, const char* key, const std::string& serial, bool enabled) {
  auto devices = settings.value(key, std::set<std::string>{});
  if (enabled ? !devices.erase(serial) : !devices.insert(serial).second) return false;
  settings[key] = devices;
  return true;
}

// The manager and driver must read and replace under the same cross-process lock.
template<class Change>
std::optional<nlohmann::json> EditSettingsFile(const std::string& file, const Change& change,
                                               const std::atomic<bool>* cancel = nullptr) {
  const auto path = FsPath(file);
  if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
  SettingsLock lock;
  if (!lock.Acquire(std::chrono::seconds(1), cancel, path.parent_path())) {
    if (cancel && *cancel) return {};
    throw std::runtime_error("settings busy: " + file);
  }
  auto contents = ReadSettingsFile(file, cancel);
  if (cancel && *cancel) return {};
  if (!contents) throw std::runtime_error(file + " is unreadable or invalid: not changed");
  if (!change(*contents)) return contents;
  const auto text = contents->dump(2) + "\n";
  std::filesystem::path temp;
  FILE* out = nullptr;
  for (unsigned n = 0; !out; ++n) {
    temp = path;
    temp += n ? ".tmp." + std::to_string(n) : ".tmp";
#ifdef _WIN32
    const int fd = _wopen(temp.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
    if (fd >= 0) {
      out = _fdopen(fd, "wb");
      if (!out) { _close(fd); std::filesystem::remove(temp); }
    }
#else
    out = std::fopen(temp.c_str(), "wbx");
#endif
    if (!out && errno != EEXIST) throw std::runtime_error("cannot create " + PathUtf8(temp));
    if (!out && cancel && *cancel) return {};
  }
  const bool written = std::fwrite(text.data(), 1, text.size(), out) == text.size();
  const bool ok = std::fclose(out) == 0 && written;
  try {
    if (!ok) throw std::runtime_error("cannot write " + PathUtf8(temp));
    if (cancel && *cancel) {
      std::filesystem::remove(temp);
      return {};
    }
    ReplaceFile(temp, path);
  } catch (...) {
    std::error_code ec;
    std::filesystem::remove(temp, ec);
    throw;
  }
  return contents;
}

}  // namespace lh::platform
