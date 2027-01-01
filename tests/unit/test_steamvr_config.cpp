#include "platform/steamvr_config.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

namespace {
using namespace lh::steamvr;
using json = nlohmann::json;

// An environment variable for the length of a test. Values are UTF-8, as lh::platform::Env reads
// them: on Windows through the wide environment, or a folder with a letter outside the system's
// code page wouldn't come back as it went in.
struct ScopedEnv {
  std::string key, old;
  bool present;
  ScopedEnv(std::string name, const std::string& value) : key(std::move(name)), old(lh::platform::Env(key.c_str())), present(std::getenv(key.c_str()) != nullptr) {
    Put(value);
  }
  ~ScopedEnv() {
    if (present) Put(old); else Clear();
  }
  void Put(const std::string& value) const {
#ifdef _WIN32
    _wputenv_s(lh::platform::FsPath(key).wstring().c_str(), lh::platform::FsPath(value).wstring().c_str());
#else
    setenv(key.c_str(), value.c_str(), 1);
#endif
  }
  void Clear() const {
#ifdef _WIN32
    _wputenv_s(lh::platform::FsPath(key).wstring().c_str(), L"");
#else
    unsetenv(key.c_str());
#endif
  }
};

// As vrpathreg writes it on Windows: tabs, Windows line ends, a space before each colon.
const char* const kVrPaths =
    "{\r\n\t\"config\" : \r\n\t[\r\n\t\t\"C:\\\\Program Files (x86)\\\\Steam\\\\config\"\r\n\t],\r\n"
    "\t\"external_drivers\" : \r\n\t[\r\n\t\t\"C:\\\\Drivers\\\\Gloves\"\r\n\t],\r\n"
    "\t\"jsonid\" : \"vrpathreg\",\r\n\t\"log\" : \r\n\t[\r\n\t\t\"C:\\\\Program Files (x86)\\\\Steam\\\\logs\"\r\n\t],\r\n"
    "\t\"runtime\" : \r\n\t[\r\n\t\t\"C:\\\\Program Files (x86)\\\\Steam\\\\steamapps\\\\common\\\\SteamVR\"\r\n\t],\r\n"
    "\t\"version\" : 1\r\n}\r\n";

TEST(SteamVRConfig, TellsTheRegisteredDriverByItsFileName) {
  using lh::platform::IsRegisteredDriverFile;
#ifdef _WIN32
  EXPECT_TRUE(IsRegisteredDriverFile("C:/Users/someone/AppData/Local/openhouse/driver/bin/win64/driver_openhouse.dll"));
  EXPECT_TRUE(IsRegisteredDriverFile("C:\\X\\DRIVER_OPENHOUSE.DLL"));   // Windows gives back whatever case it was asked with
  EXPECT_FALSE(IsRegisteredDriverFile("C:/SteamVR/drivers/lighthouse/bin/win64/driver_lighthouse.dll"));
  EXPECT_FALSE(IsRegisteredDriverFile("C:/X/driver_openhouse.dll.stock"));
#else
  EXPECT_TRUE(IsRegisteredDriverFile("/home/someone/.local/share/openhouse/driver/bin/linux64/driver_openhouse.so"));
  EXPECT_FALSE(IsRegisteredDriverFile("/steam/SteamVR/drivers/lighthouse/bin/linux64/driver_lighthouse.so"));
  EXPECT_FALSE(IsRegisteredDriverFile("/x/driver_openhouse.so.stock"));
#endif
  // A folder named like the driver isn't it: only the file's own name counts.
  EXPECT_FALSE(IsRegisteredDriverFile("/x/driver_openhouse.so/driver_lighthouse.so"));
  EXPECT_FALSE(IsRegisteredDriverFile(""));
}

TEST(SteamVRConfig, ReadsExternalDrivers) {
  EXPECT_EQ(ExternalDrivers(kVrPaths), std::vector<std::string>{"C:\\Drivers\\Gloves"});
  // SteamVR writes null for an empty list.
  EXPECT_TRUE(ExternalDrivers("{\"external_drivers\" : null, \"version\" : 1}").empty());
  EXPECT_TRUE(ExternalDrivers("{\"version\" : 1}").empty());
  EXPECT_TRUE(ExternalDrivers("").empty());
  EXPECT_TRUE(ExternalDrivers("{\"external_drivers\" : [").empty());   // cut short
  EXPECT_TRUE(ExternalDrivers("[\"C:/Drivers/Gloves\"]").empty());     // not SteamVR's file
  EXPECT_TRUE(HasExternalDriver(kVrPaths, "C:\\Drivers\\Gloves"));
  EXPECT_FALSE(HasExternalDriver(kVrPaths, "C:\\Drivers"));
  EXPECT_FALSE(HasExternalDriver(kVrPaths, "C:\\Drivers\\Gloves2"));
#ifdef _WIN32
  // The same folder however it's spelled.
  EXPECT_TRUE(HasExternalDriver(kVrPaths, "c:/drivers/GLOVES/"));
#else
  EXPECT_TRUE(HasExternalDriver("{\"external_drivers\":[\"/home/a/driver\"]}", "/home/a/driver/"));
  EXPECT_FALSE(HasExternalDriver("{\"external_drivers\":[\"/home/a/driver\"]}", "/home/A/driver"));
#endif
}

TEST(SteamVRConfig, AddsAndRemovesAnExternalDriverLikeVrpathreg) {
  const std::string ours = "C:\\Users\\Mattéo Du Pont\\AppData\\Local\\openhouse\\driver";
  const auto added = WithExternalDriver(kVrPaths, ours, true);
  ASSERT_TRUE(added);
  EXPECT_EQ(ExternalDrivers(*added), (std::vector<std::string>{"C:\\Drivers\\Gloves", ours}));
  // Everything else SteamVR keeps there is as it was.
  json before = json::parse(kVrPaths), after = json::parse(*added);
  before.erase("external_drivers");
  after.erase("external_drivers");
  EXPECT_EQ(before, after);
  // Windows line ends stay, and no line is left with a bare one.
  EXPECT_NE(added->find("\r\n"), std::string::npos);
  for (size_t at = added->find('\n'); at != std::string::npos; at = added->find('\n', at + 1)) {
    ASSERT_GT(at, 0u);
    EXPECT_EQ((*added)[at - 1], '\r');
  }
  EXPECT_EQ(added->back(), '\n');
  // Adding it again leaves one entry, whatever its spelling.
  const auto again = WithExternalDriver(*added, ours + "\\", true);
  ASSERT_TRUE(again);
#ifdef _WIN32
  EXPECT_EQ(ExternalDrivers(*again).size(), 2u);
#endif
  const auto removed = WithExternalDriver(*added, ours, false);
  ASSERT_TRUE(removed);
  EXPECT_EQ(ExternalDrivers(*removed), std::vector<std::string>{"C:\\Drivers\\Gloves"});
  // Removing the last one leaves a list, not a missing key.
  const auto none = WithExternalDriver(*removed, "C:\\Drivers\\Gloves", false);
  ASSERT_TRUE(none);
  EXPECT_TRUE(json::parse(*none)["external_drivers"].is_array());
  EXPECT_TRUE(ExternalDrivers(*none).empty());
  // null (no drivers yet) becomes a list.
  const auto first = WithExternalDriver("{\n\t\"external_drivers\" : null,\n\t\"version\" : 1\n}\n", "/home/a/driver", true);
  ASSERT_TRUE(first);
  EXPECT_EQ(ExternalDrivers(*first), std::vector<std::string>{"/home/a/driver"});
  EXPECT_EQ(first->find('\r'), std::string::npos);   // the file had none
  // A file that isn't SteamVR's is left alone.
  EXPECT_FALSE(WithExternalDriver("", ours, true));
  EXPECT_FALSE(WithExternalDriver("{\"external_drivers\" : [", ours, true));
  EXPECT_FALSE(WithExternalDriver("[]", ours, true));
}

// Windows' vrpathreg stores a folder name in the system's code page: "C:\Users\Иван" (code page
// 1251) is the four bytes C8 E2 E0 ED, which aren't UTF-8. Such an entry of another driver must
// neither hide the rest of the file nor be changed by an edit.
TEST(SteamVRConfig, KeepsBytesThatAreNotUtf8) {
  const std::string ansi = std::string("C:\\Users\\") + '\xC8' + '\xE2' + '\xE0' + '\xED' + "\\driver";
  const std::string vrpaths = "{\r\n\t\"external_drivers\" : \r\n\t[\r\n\t\t\"C:\\\\Users\\\\\xC8\xE2\xE0\xED\\\\driver\",\r\n\t\t\"C:\\\\Drivers\\\\Gloves\"\r\n\t],\r\n"
                              "\t\"runtime\" : \r\n\t[\r\n\t\t\"C:\\\\SteamVR\"\r\n\t]\r\n}\r\n";
  EXPECT_TRUE(json::parse(vrpaths, nullptr, false).is_discarded());   // what a plain read makes of it
  EXPECT_EQ(ExternalDrivers(vrpaths), (std::vector<std::string>{ansi, "C:\\Drivers\\Gloves"}));
  EXPECT_TRUE(HasExternalDriver(vrpaths, "C:\\Drivers\\Gloves"));
  const std::string ours = "C:\\Users\\\xD0\x98\xD0\xB2\xD0\xB0\xD0\xBD\\AppData\\Local\\openhouse\\driver";   // the same name, in UTF-8
  const auto added = WithExternalDriver(vrpaths, ours, true);
  ASSERT_TRUE(added);
  EXPECT_EQ(ExternalDrivers(*added), (std::vector<std::string>{ansi, "C:\\Drivers\\Gloves", ours}));
  EXPECT_NE(added->find("\xC8\xE2\xE0\xED"), std::string::npos);   // byte for byte
  EXPECT_EQ(added->find("\xEF\x9F"), std::string::npos);            // nothing of how it was carried is left
  const auto removed = WithExternalDriver(*added, ours, false);
  ASSERT_TRUE(removed);
  EXPECT_EQ(ExternalDrivers(*removed), (std::vector<std::string>{ansi, "C:\\Drivers\\Gloves"}));
  // SteamVR's settings with such a path in them can still have the drivers switched.
  const std::string settings = std::string("{\"steamvr\":{\"mirrorViewGeometry\":\"C:\\\\") + '\xC8' + '\xE2' + "\"}}";
  const auto on = WithDriverSwitches(settings, true);
  ASSERT_TRUE(on);
  EXPECT_NE(on->find(std::string("C:\\\\") + '\xC8' + '\xE2' + "\""), std::string::npos);
  ASSERT_TRUE(ReadDriverSwitches(*on));
  EXPECT_TRUE(ReadDriverSwitches(*on)->OpenhouseInUse());
  // Every byte value survives the round trip, and valid UTF-8 is never touched.
  std::string all;
  for (int c = 0x80; c <= 0xFF; ++c) all += char(c);
  EXPECT_EQ(Unguard(Guard(all)), all);
  EXPECT_NE(Guard(all), all);
  const std::string valid = "Matt\xC3\xA9o \xE3\x81\x8B\xE3\x82\x82 \xF0\x9F\x98\x80";
  EXPECT_EQ(Guard(valid), valid);
  // Text that already uses the characters the bytes are carried as is left alone.
  const std::string taken = std::string("\xEF\x9F\x80") + '\xC8';
  EXPECT_EQ(Guard(taken), taken);
}

TEST(SteamVRConfig, ReadsWhichLighthouseDriverSteamVRRuns) {
  // No file yet, or nothing said: SteamVR's own driver is on.
  for (const char* text : {"", "  \r\n", "{}", "{\"steamvr\" : {\"showAdvancedSettings\" : true}}", "{\"driver_lighthouse\" : {}}"}) {
    const auto s = ReadDriverSwitches(text);
    ASSERT_TRUE(s) << text;
    EXPECT_TRUE(s->stock) << text;
    EXPECT_TRUE(s->openhouse) << text;
    EXPECT_FALSE(s->blocked) << text;
    EXPECT_FALSE(s->OpenhouseInUse()) << text;
  }
  auto s = ReadDriverSwitches("{\"driver_lighthouse\" : {\"enable\" : false}}");
  ASSERT_TRUE(s);
  EXPECT_FALSE(s->stock);
  EXPECT_TRUE(s->OpenhouseInUse());
  s = ReadDriverSwitches("{\"driver_lighthouse\" : {\"enable\" : 0}}");   // a number reads as SteamVR reads it
  ASSERT_TRUE(s);
  EXPECT_FALSE(s->stock);
  s = ReadDriverSwitches("{\"driver_lighthouse\" : {\"enable\" : false}, \"driver_openhouse\" : {\"enable\" : false}}");
  ASSERT_TRUE(s);
  EXPECT_FALSE(s->openhouse);
  EXPECT_FALSE(s->OpenhouseInUse());
  s = ReadDriverSwitches("{\"driver_lighthouse\" : {\"enable\" : false}, \"driver_openhouse\" : {\"blocked_by_safe_mode\" : true}}");
  ASSERT_TRUE(s);
  EXPECT_TRUE(s->blocked);
  EXPECT_FALSE(s->OpenhouseInUse());
  // Another driver's switch isn't ours.
  s = ReadDriverSwitches("{\"driver_vrlink\" : {\"enable\" : false}}");
  ASSERT_TRUE(s);
  EXPECT_TRUE(s->stock);
  // A file caught half written, or not SteamVR's: no answer, rather than a wrong one.
  EXPECT_FALSE(ReadDriverSwitches("{\"driver_lighthouse\" : {\"enable\" : fal"));
  EXPECT_FALSE(ReadDriverSwitches("[]"));
}

TEST(SteamVRConfig, SwitchesTheLighthouseDriversAndBack) {
  // As SteamVR writes it: three spaces, Windows line ends, keys in order.
  const std::string settings =
      "{\r\n   \"driver_openhouse\" : {\r\n      \"blocked_by_safe_mode\" : true,\r\n      \"capture\" : \"C:\\\\captures\\\\a\",\r\n"
      "      \"enable\" : false\r\n   },\r\n   \"steamvr\" : {\r\n      \"installID\" : \"1737313172393191630\",\r\n"
      "      \"showAdvancedSettings\" : true,\r\n      \"supersampleScale\" : 1.5\r\n   }\r\n}\r\n";
  const auto on = WithDriverSwitches(settings, true);
  ASSERT_TRUE(on);
  auto s = ReadDriverSwitches(*on);
  ASSERT_TRUE(s);
  EXPECT_TRUE(s->OpenhouseInUse());
  json j = json::parse(*on);
  EXPECT_EQ(j["driver_lighthouse"], json({{"enable", false}}));
  EXPECT_EQ(j["driver_openhouse"], json({{"capture", "C:\\captures\\a"}}));   // the user's own key stays
  EXPECT_EQ(j["steamvr"], json::parse(settings)["steamvr"]);
  EXPECT_NE(on->find("\r\n"), std::string::npos);
  EXPECT_EQ(on->find("\n\n"), std::string::npos);
  // Nothing to change: the very same text, so nothing is written.
  EXPECT_EQ(*WithDriverSwitches(*on, true), *on);
  // And back: SteamVR's own driver on again, nothing of ours left but the user's key.
  const auto off = WithDriverSwitches(*on, false);
  ASSERT_TRUE(off);
  j = json::parse(*off);
  EXPECT_FALSE(j.contains("driver_lighthouse"));
  EXPECT_EQ(j["driver_openhouse"], json({{"capture", "C:\\captures\\a"}}));
  s = ReadDriverSwitches(*off);
  ASSERT_TRUE(s);
  EXPECT_TRUE(s->stock);
  EXPECT_EQ(*WithDriverSwitches(*off, false), *off);

  // No file yet: one is made with just the switch.
  const auto fresh = WithDriverSwitches("", true);
  ASSERT_TRUE(fresh);
  EXPECT_EQ(json::parse(*fresh), json({{"driver_lighthouse", {{"enable", false}}}}));
  EXPECT_EQ(*WithDriverSwitches("", false), "");
  // Other keys under driver_lighthouse (SteamVR keeps settings there) stay; the sections we emptied go.
  const auto kept = WithDriverSwitches("{\"driver_lighthouse\":{\"enable\":false,\"disableimu\":true},\"driver_openhouse\":{\"enable\":true}}", false);
  ASSERT_TRUE(kept);
  EXPECT_EQ(json::parse(*kept), json({{"driver_lighthouse", {{"disableimu", true}}}}));
  EXPECT_EQ(kept->find('\r'), std::string::npos);   // the text had none
  // Turning openhouse on leaves an "enable": true as it is.
  const std::string already = "{\"driver_lighthouse\":{\"enable\":false},\"driver_openhouse\":{\"enable\":true}}";
  EXPECT_EQ(*WithDriverSwitches(already, true), already);
  // Not what SteamVR writes: left alone.
  EXPECT_FALSE(WithDriverSwitches("{\"driver_lighthouse\" : {\"enable\" : fal", true));
  EXPECT_FALSE(WithDriverSwitches("{\"driver_lighthouse\" : 3}", true));
  EXPECT_FALSE(WithDriverSwitches("[]", false));
}

TEST(SteamVRConfig, FindsSteamVRsSettingsFile) {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / ("lh-steamvr-config-" + std::to_string(lh::platform::ProcessId()));
  fs::create_directories(dir);
  const std::string paths = lh::platform::PathUtf8(dir / "openvrpaths.vrpath");
  ScopedEnv registry("VR_PATHREG_OVERRIDE", paths);
  EXPECT_EQ(lh::platform::OpenVRPathsFile(), paths);
  ScopedEnv noOverride("VR_CONFIG_PATH", "");
  ScopedEnv steam("LH_STEAM_ROOT", "test-steam-root");
  // No openvrpaths.vrpath, or none with a config folder: Steam's own.
  EXPECT_EQ(ListedConfigDirectory(), "");
  EXPECT_EQ(SettingsFile(), "test-steam-root/config/steamvr.vrsettings");
  { std::ofstream(dir / "openvrpaths.vrpath", std::ios::binary) << "{\"config\" : null}"; }
  EXPECT_EQ(SettingsFile(), "test-steam-root/config/steamvr.vrsettings");
  { std::ofstream(dir / "openvrpaths.vrpath", std::ios::binary) << "{\"config\" : [\"D:\\\\Steam\\\\config\"], \"runtime\" : [\"D:\\\\SteamVR\"]}"; }
  EXPECT_EQ(SettingsFile(), "D:\\Steam\\config/steamvr.vrsettings");
  EXPECT_EQ(ListedConfigDirectory(), "D:\\Steam\\config");
  // Another driver that Windows' vrpathreg registered from a folder that isn't ASCII, as bytes that
  // aren't UTF-8: the folder is still found. The installer switches SteamVR's drivers in the file
  // found here, and it has to be the one SteamVR reads.
  { std::ofstream(dir / "openvrpaths.vrpath", std::ios::binary) << "{\"config\" : [\"D:\\\\Steam\\\\config\"], \"external_drivers\" : [\"C:\\\\Users\\\\\xC8\xE2\xE0\xED\\\\gloves\"]}"; }
  EXPECT_EQ(ListedConfigDirectory(), "D:\\Steam\\config");
  // Caught half written: what is there is made out.
  { std::ofstream(dir / "openvrpaths.vrpath", std::ios::binary) << "{\"config\" : [\"D:\\\\Steam\\\\config\"], \"external_drivers\" : [\"C:\\\\Us"; }
  EXPECT_EQ(ListedConfigDirectory(), "D:\\Steam\\config");
  {
    ScopedEnv config("VR_CONFIG_PATH", "E:/vr-config");   // SteamVR's own override wins
    EXPECT_EQ(SettingsFile(), "E:/vr-config/steamvr.vrsettings");
  }
  // A driver's name is its manifest's.
  { std::ofstream(dir / "driver.vrdrivermanifest", std::ios::binary) << "{\n\t\"alwaysActivate\": true,\n\t\"name\" : \"openhouse\"\n}\n"; }
  EXPECT_EQ(DriverNameIn(lh::platform::PathUtf8(dir)), "openhouse");
  EXPECT_EQ(DriverNameIn(lh::platform::PathUtf8(dir / "missing")), "");
  fs::remove_all(dir);
}
}  // namespace
