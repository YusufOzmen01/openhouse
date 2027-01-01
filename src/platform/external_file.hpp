#pragma once

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#ifdef __linux__
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace lh::platform {

// A Linux write lease can block open past the host's shutdown deadline.
// Workers can wait briefly for a lease. Synchronous readers skip unavailable files.
inline auto OpenExternalFile(const std::filesystem::path& path, const std::atomic<bool>* cancel = nullptr) {
  std::unique_ptr<FILE, decltype(&std::fclose)> in(nullptr, std::fclose);
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) return in;
#ifdef __linux__
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (!cancel || !*cancel) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0) {
      in.reset(::fdopen(fd, "rb"));
      if (!in) ::close(fd);
      break;
    }
    if (!cancel || errno != EAGAIN || std::chrono::steady_clock::now() >= until) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
#elif defined(_WIN32)
  in.reset(_wfopen(path.c_str(), L"rb"));
#else
  in.reset(std::fopen(path.c_str(), "rb"));
#endif
  return in;
}

// Missing optional metadata is empty. An incomplete read cannot establish a log baseline.
inline std::optional<std::string> ReadDiscoveryFile(const std::filesystem::path& path,
                                                    const std::atomic<bool>* cancel = nullptr,
                                                    size_t limit = 4u << 20, bool waitForLease = true) {
  if (cancel && *cancel) return std::nullopt;
  auto in = OpenExternalFile(path, waitForLease ? cancel : nullptr);
  if (!in) {
    std::error_code ec;
    const auto type = std::filesystem::status(path, ec).type();
    if (type == std::filesystem::file_type::regular || (ec && type != std::filesystem::file_type::not_found)) return std::nullopt;
    return std::string();
  }
  std::string text;
  char chunk[16384];
  while (!cancel || !*cancel) {
    const auto n = std::fread(chunk, 1, sizeof chunk, in.get());
    if (std::ferror(in.get()) || text.size() + n > limit) return std::nullopt;
    text.append(chunk, n);
    if (std::feof(in.get())) return text;
  }
  return std::nullopt;
}

}  // namespace lh::platform
