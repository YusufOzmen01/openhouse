#include <gtest/gtest.h>
#include <zlib.h>
#include <cstring>
#include <algorithm>
#include <vector>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include "device_config.hpp"
#include "usb_transport.hpp"

TEST(DeviceConfig, ReadsAndInflatesFeatureStream) {
  const std::string text = R"({"lighthouse_config":{"modelPoints":[[1,2,3]]}})";
  std::vector<uint8_t> compressed(compressBound(text.size()));
  uLongf size = compressed.size();
  ASSERT_EQ(compress(compressed.data(), &size, reinterpret_cast<const Bytef*>(text.data()), text.size()), Z_OK);
  compressed.resize(size);
  size_t offset = 0;
  auto read = [&](uint8_t* report, size_t capacity) {
    EXPECT_EQ(capacity, 64u);
    if (report[0] == 0x10) {
      offset = 0; report[1] = uint8_t(size >> 8); report[2] = uint8_t(size); return 3;
    }
    EXPECT_EQ(report[0], 0x11);
    const size_t n = std::min(size_t(13), compressed.size() - offset);
    report[1] = uint8_t(n);
    std::memcpy(report + 2, compressed.data() + offset, n); offset += n;
    return int(n + 2);
  };
  std::string result, error;
  ASSERT_TRUE(lh::usb::ReadDeviceConfig(read, &result, &error)) << error;
  EXPECT_EQ(text, result);
}

TEST(DeviceConfig, RejectsTruncationAndInvalidLengthsWithoutChangingOutput) {
  std::string output = "unchanged";
  const auto truncated = [](uint8_t* report, size_t) {
    if (report[0] == 0x10) { report[1] = 0; report[2] = 10; return 3; }
    report[1] = 0; return 2;
  };
  EXPECT_FALSE(lh::usb::ReadDeviceConfig(truncated, &output));
  EXPECT_EQ(output, "unchanged");
  const auto malformed = [](uint8_t* report, size_t) {
    if (report[0] == 0x10) { report[1] = 0; report[2] = 0; return 3; }
    report[1] = 63; return 64;
  };
  EXPECT_FALSE(lh::usb::ReadDeviceConfig(malformed, &output));
  EXPECT_EQ(output, "unchanged");
}

// Over Doorman a chunk read can time out after the device already handed the chunk over (its answer
// came late). Asking again then gets the next chunk, and the stream comes out short. With
// restartOnLoss the stream starts over from 0x10 and the config still arrives whole.
TEST(DeviceConfig, AChunkLostOnTheWayRestartsTheStream) {
  std::string text = R"({"lighthouse_config":{"modelPoints":[)";
  for (int i = 0; i < 200; ++i) text += "[" + std::to_string(i) + ",2,3],";
  text += "[0,0,0]]}}";
  std::vector<uint8_t> compressed(compressBound(text.size()));
  uLongf size = compressed.size();
  ASSERT_EQ(compress(compressed.data(), &size, reinterpret_cast<const Bytef*>(text.data()), text.size()), Z_OK);
  compressed.resize(size);
  size_t offset = 0;
  int chunkReads = 0, starts = 0;
  auto read = [&](uint8_t* report, size_t) {
    if (report[0] == 0x10) {
      ++starts; offset = 0; report[1] = uint8_t(size >> 8); report[2] = uint8_t(size); return 3;
    }
    const size_t n = std::min(size_t(58), compressed.size() - offset);
    offset += n;                                    // the device hands the chunk over either way
    if (++chunkReads == 3) return -1;               // ... but its answer never arrives
    report[1] = uint8_t(n);
    std::memcpy(report + 2, compressed.data() + offset - n, n);
    return int(n + 2);
  };
  std::string result, error;
  EXPECT_FALSE(lh::usb::ReadDeviceConfig(read, &result, &error)) << "retried in place: a chunk is skipped";
  offset = 0; chunkReads = 0; starts = 0;
  ASSERT_TRUE(lh::usb::ReadDeviceConfig(read, &result, &error, true)) << error;
  EXPECT_EQ(result, text);
  EXPECT_EQ(starts, 2);
}

// SteamVR's device config cache (<dir>/lhr-xxxxxxxx/config.json): the stock driver keeps one per
// device it has seen, and LoadSteamConfig falls back to it. A config read from the device is saved
// there when SteamVR has none, compared when it has one, and never replaces it.
namespace {
struct TempDir {
  std::filesystem::path path;
  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("lh-steamcfg-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(path);
  }
  ~TempDir() { std::error_code ec; std::filesystem::remove_all(path, ec); }
  std::string Read(const std::string& rel) const {
    std::ifstream f(path / rel, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
  }
  void Write(const std::string& rel, const std::string& text) const {
    std::filesystem::create_directories((path / rel).parent_path());
    std::ofstream(path / rel, std::ios::binary) << text;
  }
};
const std::string kConfig =
    R"({"device_class":"controller","device_serial_number":"LHR-0A1B2C3D","imu":{"acc_bias":[0.1,0.2,0.3]}})";
}  // namespace

TEST(SteamConfigCache, SavesTheDevicesConfigWhenSteamHasNone) {
  TempDir dir;
  const auto r = lh::usb::KeepSteamConfig(dir.path.string(), "LHR-0A1B2C3D", kConfig);
  EXPECT_EQ(r.state, lh::usb::CachedConfig::Saved) << r.detail;
  EXPECT_EQ(dir.Read("lhr-0a1b2c3d/config.json"), kConfig);  // the device's bytes, as read
  EXPECT_EQ(lh::usb::UsbTransport::LoadSteamConfig(dir.path.string(), "LHR-0A1B2C3D"), kConfig);
}

TEST(SteamConfigCache, SameConfigInOtherFormattingMatches) {
  TempDir dir;
  dir.Write("lhr-0a1b2c3d/config.json",
            "{\n   \"device_class\" : \"controller\",\n   \"device_serial_number\" : \"LHR-0A1B2C3D\",\n"
            "   \"imu\" : {\n      \"acc_bias\" : [ 0.1, 0.2, 0.3 ]\n   }\n}\n");
  const std::string before = dir.Read("lhr-0a1b2c3d/config.json");
  const auto r = lh::usb::KeepSteamConfig(dir.path.string(), "LHR-0A1B2C3D", kConfig);
  EXPECT_EQ(r.state, lh::usb::CachedConfig::Same) << r.detail;
  EXPECT_EQ(dir.Read("lhr-0a1b2c3d/config.json"), before);
}

namespace {
std::vector<std::string> Backups(const std::filesystem::path& folder) {
  std::vector<std::string> names;
  for (const auto& e : std::filesystem::directory_iterator(folder))
    if (e.path().filename().string().rfind("config.json.bak-", 0) == 0) names.push_back(e.path().filename().string());
  return names;
}
}  // namespace

// The device's config is the one in use, and Doorman attaches from the cache: a copy that differs
// (a type switch rewrote the device's config) follows the device, the old one kept beside it.
TEST(SteamConfigCache, ADifferentCopyIsUpdatedAndTheOldOneKept) {
  TempDir dir;
  const std::string cached =
      R"({"device_class":"controller","device_serial_number":"LHR-0A1B2C3D","imu":{"acc_bias":[0.4,0.2,0.3]}})";
  dir.Write("lhr-0a1b2c3d/config.json", cached);
  const auto r = lh::usb::KeepSteamConfig(dir.path.string(), "LHR-0A1B2C3D", kConfig);
  EXPECT_EQ(r.state, lh::usb::CachedConfig::Differs);
  EXPECT_EQ(r.detail.rfind("imu; old copy kept as config.json.bak-", 0), 0u) << r.detail;
  EXPECT_EQ(dir.Read("lhr-0a1b2c3d/config.json"), kConfig);
  const auto backups = Backups(dir.path / "lhr-0a1b2c3d");
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(dir.Read("lhr-0a1b2c3d/" + backups[0]), cached);
  bool warn = false;
  EXPECT_NE(lh::usb::DescribeCachedConfig("LHR-0A1B2C3D", r, &warn), "");
  EXPECT_TRUE(warn);
}

TEST(SteamConfigCache, ADamagedCopyIsReplacedAndKept) {
  TempDir dir;
  dir.Write("lhr-0a1b2c3d/config.json", "{\"device_class\" : \"contr");
  const auto r = lh::usb::KeepSteamConfig(dir.path.string(), "LHR-0A1B2C3D", kConfig);
  EXPECT_EQ(r.state, lh::usb::CachedConfig::Differs);
  EXPECT_EQ(dir.Read("lhr-0a1b2c3d/config.json"), kConfig);
  const auto backups = Backups(dir.path / "lhr-0a1b2c3d");
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(dir.Read("lhr-0a1b2c3d/" + backups[0]), "{\"device_class\" : \"contr");
}

// Doorman reads a device again every few seconds until it's usable: one result per device.
TEST(SteamConfigCache, OncePerDeviceAndFolder) {
  TempDir dir;
  EXPECT_EQ(lh::usb::KeepSteamConfig(dir.path.string(), "LHR-0A1B2C3D", kConfig).state, lh::usb::CachedConfig::Saved);
  EXPECT_EQ(lh::usb::KeepSteamConfig(dir.path.string(), "lhr-0a1b2c3d", kConfig).state, lh::usb::CachedConfig::Skipped);
}

TEST(SteamConfigCache, OnlyAnLhrSerialBecomesAPath) {
  TempDir dir;
  for (const std::string serial : {"IMMRSV-GLV-LEFT", "../LHR-0A1B2C3", "LHR-0A1B2C3G", "LHR-0A1B2C3D/x"}) {
    std::string config = kConfig;
    config.replace(config.find("LHR-0A1B2C3D"), 12, serial);
    EXPECT_EQ(lh::usb::KeepSteamConfig(dir.path.string(), serial, config).state, lh::usb::CachedConfig::Skipped) << serial;
  }
  EXPECT_TRUE(std::filesystem::is_empty(dir.path));
}

TEST(SteamConfigCache, ASerialThatIsNotAStringIsSkippedNotThrown) {
  TempDir dir;
  bool warn = true;
  const auto r = lh::usb::KeepSteamConfig(dir.path.string(), "LHR-0A1B2C3D", R"({"device_serial_number":12})");
  EXPECT_EQ(r.state, lh::usb::CachedConfig::Skipped);
  EXPECT_EQ(lh::usb::DescribeCachedConfig("LHR-0A1B2C3D", r, &warn), "");
  EXPECT_FALSE(warn);
  EXPECT_TRUE(std::filesystem::is_empty(dir.path));
}

TEST(SteamConfigCache, NothingIsWrittenForAConfigThatIsNotThatDevices) {
  TempDir dir;
  // another serial in the config, no serial, not JSON: nothing saved
  EXPECT_EQ(lh::usb::KeepSteamConfig(dir.path.string(), "LHR-99999999", kConfig).state, lh::usb::CachedConfig::Skipped);
  EXPECT_EQ(lh::usb::KeepSteamConfig(dir.path.string(), "LHR-0A1B2C3D", R"({"device_class":"controller"})").state,
            lh::usb::CachedConfig::Skipped);
  EXPECT_EQ(lh::usb::KeepSteamConfig(dir.path.string(), "LHR-0A1B2C3D", "{nope").state, lh::usb::CachedConfig::Skipped);
  EXPECT_TRUE(std::filesystem::is_empty(dir.path));
}

TEST(SteamConfigCache, NoSteamFolderNoWrite) {
  TempDir dir;
  const std::string missing = (dir.path / "no-steam").string();
  EXPECT_EQ(lh::usb::KeepSteamConfig(missing, "LHR-0A1B2C3D", kConfig).state, lh::usb::CachedConfig::Skipped);
  EXPECT_EQ(lh::usb::KeepSteamConfig("", "LHR-0A1B2C3D", kConfig).state, lh::usb::CachedConfig::Skipped);
  EXPECT_FALSE(std::filesystem::exists(missing));
}
