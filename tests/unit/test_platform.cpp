#include <gtest/gtest.h>
#include "platform/platform.hpp"
#include <fstream>
#include <sstream>
#ifdef __linux__
#include <sys/wait.h>
#include "common/doorman_channel_settings.hpp"
#endif

namespace {
struct ScopedEnv {
  std::string key, old;
  bool present;
  ScopedEnv(std::string name, const std::string& value) : key(std::move(name)), old(lh::platform::Env(key.c_str())), present(std::getenv(key.c_str()) != nullptr) {
#ifdef _WIN32
    _putenv_s(key.c_str(), value.c_str());
#else
    setenv(key.c_str(), value.c_str(), 1);
#endif
  }
  ~ScopedEnv() {
#ifdef _WIN32
    _putenv_s(key.c_str(), present ? old.c_str() : "");
#else
    if (present) setenv(key.c_str(), old.c_str(), 1); else unsetenv(key.c_str());
#endif
  }
};

#ifdef __linux__
TEST(Platform, ManagerRetriesAnUnreadablePolicyBeforeEditing) {
  using namespace lh::doorman_channels;
  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path() / ("lh-policy-" + std::to_string(getpid()));
  ScopedEnv config("XDG_CONFIG_HOME", root.string());
  const auto path = DriverSettingsPath();
  fs::create_directories(path.parent_path());
  std::optional<lh::DoormanChannelPolicy> policy = LoadPolicyFromSettings();
  ASSERT_TRUE(policy);
  EXPECT_TRUE(IsDefaultPolicy(*policy));
  std::ofstream(path) << "{";
  policy = LoadPolicyFromSettings();
  EXPECT_FALSE(policy);
  std::ofstream(path) << R"({"doormanChannels":{"blacklist":[2404],"tuning":{"badLossDelta":14}}})";
  if (!policy) policy = LoadPolicyFromSettings();
  ASSERT_TRUE(policy);
  policy->fourWaySplit = true;
  ASSERT_TRUE(SavePolicyToSettings(*policy));
  policy = LoadPolicyFromSettings();
  ASSERT_TRUE(policy);
  EXPECT_TRUE(policy->fourWaySplit);
  EXPECT_EQ(policy->globalBlacklist, 1);
  EXPECT_EQ(policy->tuning.badPct, 14);
  fs::remove_all(root);
}

TEST(Platform, ManagerAndDriverSerializeSettingsEdits) {
  using namespace lh;
  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path() / ("lh-manager-" + std::to_string(getpid()));
  ScopedEnv config("XDG_CONFIG_HOME", root.string());
  const auto path = doorman_channels::DriverSettingsPath();
  fs::create_directories(path.parent_path());
  std::ofstream(path) << R"({"keep":42,"vrchatCalibration":false})";
  std::ofstream(path.string() + ".tmp") << "reserved";
  fs::permissions(path, fs::perms::none);
  if (access(path.c_str(), R_OK) != 0) { EXPECT_FALSE(doorman_channels::SavePolicyToSettings({})); }
  fs::permissions(path, fs::perms::owner_all);
  // Start the manager while the other process is between read and replace.
  int start[2];
  ASSERT_EQ(pipe(start), 0);
  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (!child) {
    close(start[1]);
    char byte;
    if (read(start[0], &byte, 1) != 1) _exit(2);
    DoormanChannelPolicy policy;
    policy.globalBlacklist = 1;
    _exit(doorman_channels::SavePolicyToSettings(policy) ? 0 : 1);
  }
  close(start[0]);
  platform::EditSettingsFile(path.string(), [&](auto& j) {
    EXPECT_EQ(write(start[1], "x", 1), 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    j["holdCoveredTrackers"] = true;
    return true;
  });
  close(start[1]);
  int status;
  ASSERT_EQ(waitpid(child, &status, 0), child);
  ASSERT_EQ(status, 0);
  auto saved = nlohmann::json::parse(std::ifstream(path));
  EXPECT_EQ(saved.at("keep"), 42);
  EXPECT_EQ(saved.at("vrchatCalibration"), false);
  EXPECT_EQ(saved.at("holdCoveredTrackers"), true);
  const auto policy = doorman_channels::LoadPolicyFromSettings();
  ASSERT_TRUE(policy);
  EXPECT_EQ(policy->globalBlacklist, 1);
  std::string temp;
  std::ifstream(path.string() + ".tmp") >> temp;
  EXPECT_EQ(temp, "reserved");
  fs::remove_all(root);
}
#endif

TEST(Platform, UsesPlatformConfigurationAndSteamOverrides) {
#ifdef _WIN32
  ScopedEnv config("APPDATA", "C:/lh-test-config");
  EXPECT_EQ(lh::platform::ConfigDirectory(), "C:/lh-test-config/lh");
#else
  ScopedEnv config("XDG_CONFIG_HOME", "/tmp/lh-test-config");
  EXPECT_EQ(lh::platform::ConfigDirectory(), "/tmp/lh-test-config/lh");
#endif
  ScopedEnv root("LH_STEAM_ROOT", "test-steam-root");
  ScopedEnv explicitConfig("LH_STEAM_CONFIG_DIR", "test-lighthouse-config");
  ScopedEnv vr("STEAMVR_PATH", "test-steamvr-path");
  EXPECT_EQ(lh::platform::SteamRoot(), "test-steam-root");
  EXPECT_EQ(lh::platform::SteamConfigDirectory(), "test-lighthouse-config");
  EXPECT_EQ(lh::platform::SteamVRDirectory(), "test-steamvr-path");
  EXPECT_GT(lh::platform::ProcessId(), 0u);
}

TEST(Platform, ReplacesExistingFileWithoutDeletingItOnFailure) {
  namespace fs = std::filesystem;
  const auto dir = fs::temp_directory_path() / ("lh-atomic-" + std::to_string(lh::platform::ProcessId()));
  fs::create_directories(dir);
  const auto target = dir / "settings.json", temp = dir / "settings.tmp";
  { std::ofstream f(target); f << "old"; }
  { std::ofstream f(temp); f << "new"; }
  ASSERT_NO_THROW(lh::platform::ReplaceFile(temp, target));
  auto text = [&] { std::ifstream f(target); std::ostringstream s; s << f.rdbuf(); return s.str(); };
  EXPECT_EQ(text(), "new");
  EXPECT_FALSE(fs::exists(temp));
  EXPECT_THROW(lh::platform::ReplaceFile(dir / "missing", target), std::system_error);
  EXPECT_EQ(text(), "new");
  fs::remove_all(dir);
}

TEST(Platform, ReadsValuesOfAKeyFromSteamKeyValuesText) {
  // A comment holding "path", a label whose value is the word "path", an empty block, an escaped
  // backslash and quote, and a block key without a value.
  const std::string text =
      "\"libraryfolders\"\n{\n"
      "  // a comment with \"path\" \"/not/this\"\n"
      "  \"0\" { \"label\" \"path\"  \"path\" \"/lib/zero\"  \"apps\" { } }\n"
      "  \"1\" { \"path\" \"D:\\\\Games\\\\Steam \\\"x\\\"\"  \"apps\" { \"250820\" \"1\" } }\n"
      "}\n";
  const auto paths = lh::platform::VdfValuesOfKey(text, "path");
  ASSERT_EQ(paths.size(), 2u);
  EXPECT_EQ(paths[0], "/lib/zero");
  EXPECT_EQ(paths[1], "D:\\Games\\Steam \"x\"");
  EXPECT_TRUE(lh::platform::VdfValuesOfKey("", "path").empty());
  EXPECT_TRUE(lh::platform::VdfValuesOfKey("\"unterminated { \"path", "path").empty());
}

TEST(Platform, FindsSteamVRInTheLibraryThatHasIt) {
  namespace fs = std::filesystem;
  const auto dir = fs::temp_directory_path() / ("lh-libs-" + std::to_string(lh::platform::ProcessId()));
  fs::remove_all(dir);
  fs::create_directories(dir / "first");  // a library without SteamVR
  fs::create_directories(dir / "second/steamapps/common/SteamVR/drivers/lighthouse");
  // Real libraryfolders.vdf files escape backslashes (C:\\Steam), so do the same here.
  const auto vdfPath = [](const fs::path& p) {
    std::string out;
    for (const char c : p.string()) {
      if (c == '\\') out += '\\';
      out += c;
    }
    return out;
  };
  const std::string vdf = "\"libraryfolders\" { \"0\" { \"path\" \"" + vdfPath(dir / "first") +
                          "\" } \"1\" { \"path\" \"" + vdfPath(dir / "second") + "\" } }";
  // On Windows the two sides can differ only in separator style (\ vs /), so normalize both.
  EXPECT_EQ(fs::path(lh::platform::SteamVRFromLibraryFoldersText(vdf)).lexically_normal().string(),
            (dir / "second/steamapps/common/SteamVR").lexically_normal().string());
  EXPECT_EQ(lh::platform::SteamVRFromLibraryFoldersText(""), "");
  fs::remove_all(dir);
}

#ifndef _WIN32
TEST(Platform, StockDriverIsSteamVRsOwnAndNeverOurs) {
  namespace fs = std::filesystem;
  const auto steamvr = fs::temp_directory_path() / ("lh-stock-" + std::to_string(lh::platform::ProcessId()));
  const auto bin = steamvr / "drivers/lighthouse/bin/linux64";
  fs::remove_all(steamvr);
  fs::create_directories(bin);
  auto write = [&](const char* name, const char* content) { std::ofstream(bin / name, std::ios::binary) << content; };
  EXPECT_EQ(lh::platform::FindStockDriver(steamvr.string()), "");  // no driver at all
  write("driver_lighthouse.so", "openhouse 1.0: liblh session started (live USB)");
  EXPECT_EQ(lh::platform::FindStockDriver(steamvr.string()), "");  // ours installed without a backup: never load it
  write("driver_lighthouse.so", "Valve's own driver");
  EXPECT_EQ(lh::platform::FindStockDriver(steamvr.string()), (bin / "driver_lighthouse.so").string());
  write("driver_lighthouse.so.stock", "Valve's backup");
  EXPECT_EQ(lh::platform::FindStockDriver(steamvr.string()), (bin / "driver_lighthouse.so.stock").string());  // the installer's copy wins
  fs::remove_all(steamvr);
}
#endif
}
