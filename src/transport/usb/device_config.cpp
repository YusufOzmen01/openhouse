#include "device_config.hpp"

#include <nlohmann/json.hpp>
#include <zlib.h>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include "platform/platform.hpp"
#include <chrono>
#include <thread>
#include <cstdio>
#include <array>
#include <vector>

namespace lh::usb {

bool ReadDeviceConfig(const FeatureReader& rawRead, std::string* json, std::string* error, bool restartOnLoss) {
  const auto fail = [&](const char* text) { if (error) *error = text; return false; };
  if (!rawRead || !json) return fail("invalid config reader/output");
  // As stock HidDevice_GetFeature(..., 100 ms): a request the radio can't answer yet
  // fails (wireless devices behind a dongle); retry it for up to 100 ms.
  const auto read = [&](uint8_t* data, size_t size) {
    const uint8_t id = data[0];
    int n = -1;
    for (int attempt = 0; attempt < 20; ++attempt) {
      data[0] = id;
      n = rawRead(data, size);
      if (n > 0) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return n;
  };
  // restartOnLoss: every 0x11 read hands over the device's next chunk, whether or not its answer
  // reaches us. Over Doorman an answer can come after the read gave up (8 trackers reading at once on a
  // Kuroshin: 7 of 8 first reads came out short), and asking again then skips a chunk. So a chunk that
  // didn't arrive starts the stream over from 0x10.
  const int kStreamAttempts = restartOnLoss ? 5 : 1;
  const char* lastError = "config stream did not terminate";
  static thread_local char text[96];
  for (int attempt = 0; attempt < kStreamAttempts; ++attempt) {
    std::array<uint8_t, 64> report{};
    report[0] = 0x10;  // start/reset the configuration stream (GET_FEATURE)
    int n = read(report.data(), report.size());
    if (n < 3 || n > int(report.size()) || report[0] != 0x10) {
      std::snprintf(text, sizeof text, "config readmode failed (%d bytes, %02x %02x %02x)", n, report[0], report[1], report[2]);
      lastError = text;
      continue;
    }
    const size_t expected = size_t(report[1]) * 256 + report[2];
    std::vector<uint8_t> compressed;
    bool restart = false;
    for (int chunks = 0; chunks < 2048 && !restart; ++chunks) {
      report.fill(0); report[0] = 0x11;
      n = restartOnLoss ? rawRead(report.data(), report.size()) : read(report.data(), report.size());
      if (n <= 0) { lastError = "config chunk lost"; restart = true; break; }
      if (n < 2 || n > int(report.size()) || report[0] != 0x11 || report[1] > n - 2) {
        lastError = "invalid config chunk";
        restart = true;
        break;
      }
      const size_t length = report[1];
      if (length == 0) {
        if (compressed.empty() || compressed.size() < expected) { lastError = "truncated config stream"; restart = true; break; }
        std::string output(65536, '\0');
        uLongf size = output.size();
        const int result = uncompress(reinterpret_cast<Bytef*>(output.data()), &size,
                                      compressed.data(), compressed.size());
        if (result != Z_OK) { lastError = "invalid/oversized compressed config"; restart = true; break; }
        output.resize(size);
        const auto begin = output.find_first_not_of(" \t\r\n");
        if (begin == std::string::npos || output[begin] != '{') return fail("config is not a JSON object");
        *json = std::move(output);
        if (error) error->clear();
        return true;
      }
      if (compressed.size() + length > 65536) return fail("config stream too large");
      compressed.insert(compressed.end(), report.begin() + 2, report.begin() + 2 + length);
    }
    if (!restart) return fail("config stream did not terminate");
  }
  return fail(lastError);
}

namespace {
bool IsLhrSerial(const std::string& s) {
  if (s.size() != 12 || (s.compare(0, 4, "LHR-") != 0 && s.compare(0, 4, "lhr-") != 0)) return false;
  return std::all_of(s.begin() + 4, s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}
std::string Upper(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::toupper(c)); });
  return s;
}
// Writes text to file through a temp file of its own (two carriers of one device can save at once).
void WriteReplacing(const std::filesystem::path& file, const std::string& text) {
  namespace fs = std::filesystem;
  const fs::path temp = file.parent_path() /
      (file.filename().string() + ".tmp-" + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id())) + "-" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  try {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    if (!out) throw std::runtime_error("cannot write " + platform::PathUtf8(temp));
    fs::rename(temp, file);
  } catch (...) {
    fs::remove(temp, ec);
    throw;
  }
}
}  // namespace

CachedConfigResult KeepSteamConfig(const std::string& dir, const std::string& serial, const std::string& json) {
  namespace fs = std::filesystem;
  const auto result = [](CachedConfig state, std::string detail = {}) { return CachedConfigResult{state, std::move(detail)}; };
  try {
    std::error_code ec;
    if (dir.empty() || !fs::is_directory(platform::FsPath(dir), ec)) return result(CachedConfig::Skipped, "no SteamVR config folder");
    // The cache is keyed by the radio serial (LHR-xxxxxxxx), as LoadSteamConfig reads it; nothing else
    // becomes a path.
    if (!IsLhrSerial(serial)) return result(CachedConfig::Skipped, "not an LHR serial");
    const nlohmann::json device = nlohmann::json::parse(json, nullptr, false);
    if (!device.is_object()) return result(CachedConfig::Skipped, "not a JSON object");
    // Only a config naming this device: a file saved under the wrong serial would be loaded for another one.
    const auto named = device.find("device_serial_number");
    if (named == device.end() || !named->is_string() || Upper(named->get<std::string>()) != Upper(serial))
      return result(CachedConfig::Skipped, "the config doesn't name " + serial);
    // Once per device and folder in a process: Doorman re-reads a device every few seconds until it's usable.
    {
      static std::mutex mutex;
      static std::set<std::string> done;
      std::lock_guard lock(mutex);
      if (!done.insert(dir + "|" + Upper(serial)).second) return result(CachedConfig::Skipped, "done earlier");
    }
    std::string lower = serial;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    const fs::path folder = platform::FsPath(dir) / lower, file = folder / "config.json";
    const bool exists = fs::exists(file, ec);
    if (ec) return result(CachedConfig::Failed, "cannot check " + platform::PathUtf8(file) + ": " + ec.message());
    if (!exists) {
      fs::create_directories(folder);
      WriteReplacing(file, json);
      return result(CachedConfig::Saved, platform::PathUtf8(file));
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) return result(CachedConfig::Failed, "cannot read " + platform::PathUtf8(file));
    const std::string cached((std::istreambuf_iterator<char>(in)), {});
    in.close();
    const nlohmann::json copy = nlohmann::json::parse(cached, nullptr, false);
    if (copy == device) return result(CachedConfig::Same);
    std::string detail;
    if (!copy.is_object()) {
      detail = "everything (the copy isn't a JSON object)";
    } else {
      std::set<std::string> keys;
      for (const auto& [k, v] : device.items()) if (!copy.contains(k) || copy[k] != v) keys.insert(k);
      for (const auto& [k, v] : copy.items()) if (!device.contains(k)) keys.insert(k);
      for (const auto& k : keys) detail += (detail.empty() ? "" : ", ") + k;
    }
    // The device's config is the one in use (and Doorman attaches from the cache): the copy follows it,
    // as the stock driver's does. The old copy is kept beside it.
    const auto stamp = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const fs::path backup = folder / ("config.json.bak-" + std::to_string(stamp));
    fs::copy_file(file, backup, fs::copy_options::skip_existing);
    WriteReplacing(file, json);
    return result(CachedConfig::Differs, detail + "; old copy kept as " + platform::PathUtf8(backup.filename()));
  } catch (const std::exception& e) {
    return result(CachedConfig::Failed, e.what());
  } catch (...) {
    return result(CachedConfig::Failed, "unknown error");
  }
}

std::string DescribeCachedConfig(const std::string& serial, const CachedConfigResult& r, bool* warn) {
  *warn = false;
  switch (r.state) {
    case CachedConfig::Saved: return serial + ": saved its config to SteamVR's device cache (" + r.detail + ")";
    case CachedConfig::Same: return serial + ": config matches SteamVR's cached copy";
    case CachedConfig::Differs:
      *warn = true;
      return serial + ": config differs from SteamVR's cached copy in " + r.detail + "; copy updated";
    case CachedConfig::Failed: *warn = true; return serial + ": saving its config to SteamVR's device cache failed: " + r.detail;
    case CachedConfig::Skipped: return {};
  }
  return {};
}

}  // namespace lh::usb
