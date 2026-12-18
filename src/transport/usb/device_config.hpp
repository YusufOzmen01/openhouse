// Read the standard Lighthouse compressed configuration feature stream.
// Injectable feature reader keeps protocol tests independent of hardware/hidapi.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace lh::usb {
using FeatureReader = std::function<int(uint8_t* report, size_t capacity)>;
// restartOnLoss: a read that got no answer may still have taken a chunk (a request that reached the
// device, answer lost: Doorman), so the stream starts over instead of asking again. Off: the read is
// retried as stock does (a Watchman radio not ready yet fails without taking one).
bool ReadDeviceConfig(const FeatureReader& read, std::string* json, std::string* error = nullptr, bool restartOnLoss = false);

// SteamVR's device config cache (<dir>/lhr-xxxxxxxx/config.json): the stock driver keeps a copy for every
// device it has seen, and UsbTransport::LoadSteamConfig falls back to it (Doorman attaches from it first).
// KeepSteamConfig takes a config just read from the device: saved, byte for byte, when SteamVR has no copy
// (a device first seen under this driver); compared when it has one, and a copy that differs is updated
// with the old one kept as config.json.bak-<unix time>. Once per device and folder in a process; never throws.
enum class CachedConfig {
  Saved,    // no copy yet: the device's config was saved (detail: the file)
  Same,     // the copy holds the same config (formatting aside)
  Differs,  // the copy differed or wasn't JSON: updated (detail: the top-level keys that differed, the backup)
  Skipped,  // nothing done (detail: why): no SteamVR folder, not an LHR serial, not this device's config, done earlier
  Failed,   // reading or writing failed (detail: the error)
};
struct CachedConfigResult {
  CachedConfig state = CachedConfig::Skipped;
  std::string detail;
};
CachedConfigResult KeepSteamConfig(const std::string& dir, const std::string& serial, const std::string& json);
// One log line for a result ("" when there's nothing worth saying); warn: log it as a warning.
std::string DescribeCachedConfig(const std::string& serial, const CachedConfigResult& result, bool* warn);
}  // namespace lh::usb
