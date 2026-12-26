// Whether the driver registered as SteamVR's driver "openhouse" runs or stays out of the way
// (src/openvr/install_mode.hpp): what SteamVR answers for driver_lighthouse / enable, checked
// against the settings file SteamVR read it from. That file is one of the test's own
// (VR_CONFIG_PATH names its folder), so no SteamVR on this computer is asked.
#include "openvr/install_mode.hpp"

#include "platform/platform.hpp"
#include "platform/steamvr_config.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace {
namespace fs = std::filesystem;
using lh::openvr::StockDriverOn;

// SteamVR's settings, answering one thing for driver_lighthouse / enable.
struct FakeSettings : vr::IVRSettings {
  bool value = false;
  vr::EVRSettingsError error = vr::VRSettingsError_None;
  int asked = 0;
  FakeSettings(bool v, vr::EVRSettingsError e) : value(v), error(e) {}
  const char* GetSettingsErrorNameFromEnum(vr::EVRSettingsError) override { return "error"; }
  void SetBool(const char*, const char*, bool, vr::EVRSettingsError*) override {}
  void SetInt32(const char*, const char*, int32_t, vr::EVRSettingsError*) override {}
  void SetFloat(const char*, const char*, float, vr::EVRSettingsError*) override {}
  void SetString(const char*, const char*, const char*, vr::EVRSettingsError*) override {}
  bool GetBool(const char* section, const char* key, vr::EVRSettingsError* e) override {
    EXPECT_STREQ(section, "driver_lighthouse");
    EXPECT_STREQ(key, "enable");
    ++asked;
    if (e) *e = error;
    return value;
  }
  int32_t GetInt32(const char*, const char*, vr::EVRSettingsError*) override { return 0; }
  float GetFloat(const char*, const char*, vr::EVRSettingsError*) override { return 0; }
  void GetString(const char*, const char*, char* v, uint32_t n, vr::EVRSettingsError*) override { if (n) v[0] = 0; }
  void RemoveSection(const char*, vr::EVRSettingsError*) override {}
  void RemoveKeyInSection(const char*, const char*, vr::EVRSettingsError*) override {}
};

// A folder for SteamVR's settings file, named by VR_CONFIG_PATH while the test runs.
struct ConfigFolder {
  fs::path folder;
  std::string old;
  bool had;
  ConfigFolder() : folder(fs::temp_directory_path() / ("lh install mode test " + std::to_string(lh::platform::ProcessId()))),
                   old(lh::platform::Env("VR_CONFIG_PATH")), had(std::getenv("VR_CONFIG_PATH") != nullptr) {
    fs::remove_all(folder);
    fs::create_directories(folder);
    Set(lh::platform::PathUtf8(folder));
  }
  ~ConfigFolder() {
    if (had) Set(old); else Clear();
    std::error_code ec;
    fs::remove_all(folder, ec);
  }
  static void Set(const std::string& value) {
#ifdef _WIN32
    _wputenv_s(L"VR_CONFIG_PATH", lh::platform::FsPath(value).wstring().c_str());   // value is UTF-8
#else
    setenv("VR_CONFIG_PATH", value.c_str(), 1);
#endif
  }
  static void Clear() {
#ifdef _WIN32
    _wputenv_s(L"VR_CONFIG_PATH", L"");
#else
    unsetenv("VR_CONFIG_PATH");
#endif
  }
  void Settings(const std::string& text) const { std::ofstream(folder / "steamvr.vrsettings", std::ios::binary | std::ios::trunc) << text; }
};

TEST(InstallMode, SteamVRsOwnDriverCountsAsOnUnlessSteamVRSaysOff) {
  ConfigFolder config;
  ASSERT_EQ(lh::platform::FsPath(lh::steamvr::SettingsFile()), config.folder / "steamvr.vrsettings");
  // The file says off, but it is SteamVR's answer that counts: it read the file when it started.
  config.Settings("{\"driver_lighthouse\" : {\"enable\" : false}}");
  EXPECT_TRUE(StockDriverOn(nullptr));
  FakeSettings on(true, vr::VRSettingsError_None);
  EXPECT_TRUE(StockDriverOn(&on));
  EXPECT_EQ(on.asked, 1);
  // No answer (a host with no such setting): on, as SteamVR makes of a missing one.
  FakeSettings unset(false, vr::VRSettingsError_UnsetSettingHasNoDefault);
  EXPECT_TRUE(StockDriverOn(&unset));
  FakeSettings broken(false, vr::VRSettingsError_ReadFailed);
  EXPECT_TRUE(StockDriverOn(&broken));
}

TEST(InstallMode, OffTakesSteamVRAndItsSettingsFileBothSayingSo) {
  ConfigFolder config;
  FakeSettings off(false, vr::VRSettingsError_None);
  // As the installer leaves it, the way SteamVR writes the file.
  config.Settings("{\r\n   \"driver_lighthouse\" : {\r\n      \"enable\" : false\r\n   },\r\n   \"steamvr\" : {\r\n      \"supersampleScale\" : 1.5\r\n   }\r\n}\r\n");
  EXPECT_FALSE(StockDriverOn(&off));
  // "false" for a key the file doesn't have isn't the user's choice: SteamVR's own driver runs.
  config.Settings("{\"steamvr\" : {\"supersampleScale\" : 1.5}}");
  EXPECT_TRUE(StockDriverOn(&off));
  config.Settings("{\"driver_lighthouse\" : {\"enable\" : true}}");
  EXPECT_TRUE(StockDriverOn(&off));
  config.Settings("{}");   // settings with nothing set: SteamVR's defaults
  EXPECT_TRUE(StockDriverOn(&off));
  // A file that can't be read, has nothing in it or isn't whole (SteamVR may be writing it) has
  // nothing to add to what SteamVR said.
  config.Settings("");
  EXPECT_FALSE(StockDriverOn(&off));
  config.Settings("{\"driver_lighthouse\" : {\"ena");
  EXPECT_FALSE(StockDriverOn(&off));
  fs::remove(config.folder / "steamvr.vrsettings");
  EXPECT_FALSE(StockDriverOn(&off));
}

// The test program isn't a driver SteamVR registered: everything keeps to the names of the driver
// in SteamVR's own place.
TEST(InstallMode, TellsTheInstallFromTheDriversFileName) {
  EXPECT_FALSE(lh::openvr::DriverFile().empty());
  EXPECT_FALSE(lh::openvr::RegisteredDriver());
  EXPECT_STREQ(lh::openvr::OwnIconRoot(), "{lighthouse}");
  EXPECT_TRUE(lh::platform::IsRegisteredDriverFile(fs::path("openhouse") / "bin" / lh::platform::kDriverPlatform / lh::platform::kRegisteredDriverFile));
  EXPECT_FALSE(lh::platform::IsRegisteredDriverFile(fs::path("lighthouse") / "bin" / lh::platform::kDriverPlatform / "driver_lighthouse.dll"));
}
}  // namespace
