// The folder an update is downloaded to and unpacked in.
#pragma once
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace openhouse::installer {

// A new, empty folder in `root`; what earlier updates left there is deleted. An app still running from one of them
// (the dongle manager, opened from the installer that update started) keeps its files on Windows: that folder stays
// until a later update, instead of being unpacked over, which failed.
inline std::filesystem::path NewUpdateFolder(const std::filesystem::path& root, std::error_code& ec) {
  namespace fs = std::filesystem;
  std::vector<fs::path> old;
  for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) old.push_back(it->path());
  for (const fs::path& path : old) fs::remove_all(path, ec);
  fs::create_directories(root, ec);
  for (int n = 1; !ec; ++n) {
    const fs::path folder = root / std::to_string(n);
    if (fs::create_directory(folder, ec)) return folder;   // false without an error: that one is still there
  }
  return {};
}

}  // namespace openhouse::installer
