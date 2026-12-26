// openhouse-installer's steps for the driver "openhouse" (apps/openhouse-installer/registered_driver.hpp),
// run on folders of their own: SteamVR's list of driver folders is the file VR_PATHREG_OVERRIDE
// names and its vrpathreg is tests/unit/fake_vrpathreg.cpp, so nothing of a SteamVR installed on
// this computer is read or written.
#include "registered_driver.hpp"

#include "platform/steamvr_config.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <sys/resource.h>

#include <csignal>
#endif

namespace {
using namespace openhouse::installer;
namespace sv = lh::steamvr;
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

std::string Read(const fs::path& p) {
  std::string text;
  return ReadFile(p, &text) ? text : std::string();
}
void Write(const fs::path& p, const std::string& text) {
  fs::create_directories(p.parent_path());
  std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
}
bool Ascii(const fs::path& p) {
  for (const char c : Utf8(p))
    if (static_cast<unsigned char>(c) >= 0x80) return false;
  return true;
}
// A folder and all in it. On Windows a file another program still has open for a moment (a virus
// scanner, a program that has just ended) goes a little later, so this tries for a few seconds.
void RemoveFolder(const fs::path& folder) {
  std::error_code ec;
  for (int i = 0; i < 50; ++i) {
    fs::remove_all(folder, ec);
    if (!fs::exists(folder, ec)) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}
size_t FilesIn(const fs::path& folder) {
  size_t files = 0;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(folder, ec))
    if (e.is_regular_file(ec)) ++files;
  return files;
}

// SteamVR's own lighthouse driver, as far as an installer can tell one: a library of this platform
// with no openhouse marker in it. `version` tells one from another.
#ifdef _WIN32
constexpr const char* kStockFile = "driver_lighthouse.dll";
constexpr const char* kLibraryMagic = "MZ";
#else
constexpr const char* kStockFile = "driver_lighthouse.so";
constexpr const char* kLibraryMagic = "\x7f" "ELF";
#endif
std::string StockDriver(char version) { return kLibraryMagic + std::string(8000, version); }

// A SteamVR folder, openhouse's data folder and SteamVR's two files, all under one temporary folder.
struct Sandbox {
  fs::path root, steamvr, data, config, vrpaths, library, libraries;
  ScopedEnv registry, mode;
  std::vector<std::string> log;
  LogLine logger = [this](const std::string& line) { log.push_back(line); };

  explicit Sandbox(const std::string& dataName = "data")
      : root(fs::temp_directory_path() / ("lh installer test " + std::to_string(lh::platform::ProcessId()))),
        steamvr(root / "Steam" / "steamapps" / "common" / "SteamVR"),
        data(root / Path(dataName) / "openhouse"),
        config(root / "Steam" / "config"),
        vrpaths(root / "openvr" / "openvrpaths.vrpath"),
        library(root / "package" / "driver_lighthouse.bin"),
        libraries(root / "package" / "lh-libs"),
        registry("VR_PATHREG_OVERRIDE", Utf8(root / "openvr" / "openvrpaths.vrpath")),
        mode("FAKE_VRPATHREG", "") {
    RemoveFolder(root);
    fs::remove_all(root);   // what still can't go is said, rather than tested on top of
    fs::create_directories(steamvr);
    fs::create_directories(config);
    Write(library, "the package's driver: liblh session started openhouse-version:9.9.9;");
    Write(libraries / "libusb.so", "a library the driver needs");
    // As vrpathreg writes it on Windows, with another driver registered.
    Write(vrpaths, "{\r\n\t\"config\" : \r\n\t[\r\n\t\t\"" + Escaped(config) + "\"\r\n\t],\r\n\t\"external_drivers\" : \r\n\t[\r\n\t\t\"" +
                       Escaped(root / "Gloves") + "\"\r\n\t],\r\n\t\"jsonid\" : \"vrpathreg\",\r\n\t\"runtime\" : \r\n\t[\r\n\t\t\"" +
                       Escaped(steamvr) + "\"\r\n\t],\r\n\t\"version\" : 1\r\n}\r\n");
    Write(root / "Gloves" / "driver.vrdrivermanifest", "{\"name\" : \"gloves\"}");
    Write(steamvr / "drivers" / "lighthouse" / "bin" / lh::platform::kDriverPlatform / kStockFile, StockDriver('1'));
  }
  ~Sandbox() { RemoveFolder(root); }
  static std::string Escaped(const fs::path& p) { return json(Utf8(p)).dump().substr(1, json(Utf8(p)).dump().size() - 2); }

  RegisteredDriver Driver() const {
    RegisteredDriver d = RegisteredDriverPaths(steamvr, data, config);
    // The one thing these tests must never do is edit this computer's own SteamVR files.
    EXPECT_EQ(d.vrpaths, vrpaths);
    EXPECT_EQ(Utf8(d.settings).rfind(Utf8(root), 0), 0u);
    EXPECT_EQ(Utf8(d.vrpathreg).rfind(Utf8(root), 0), 0u);
    if (d.vrpaths != vrpaths) d.vrpaths = vrpaths;
    return d;
  }
  // The driver's files of an install here: SteamVR's own lighthouse driver is in its place.
  DriverFiles Files() const {
    DriverFiles f;
    f.steamvr = steamvr;
    f.directory = steamvr / "drivers" / "lighthouse" / "bin" / lh::platform::kDriverPlatform;
    f.target = f.directory / kStockFile;
    f.backup = f.target;
    f.backup += ".stock";
    f.registered = Driver();
    return f;
  }
  // SteamVR's vrpathreg in that SteamVR folder: the fake one.
  void AddVrpathreg() const {
    const RegisteredDriver d = Driver();
    fs::create_directories(d.vrpathreg.parent_path());
    fs::copy_file(Path(LH_FAKE_VRPATHREG), d.vrpathreg, fs::copy_options::overwrite_existing);
  }
  std::vector<std::string> Calls() const {
    std::vector<std::string> calls;
    std::istringstream in(Read(Path(Utf8(vrpaths) + ".calls")));
    for (std::string line; std::getline(in, line);) calls.push_back(line);
    return calls;
  }
  std::vector<std::string> Listed() const { return sv::ExternalDrivers(Read(vrpaths)); }
  bool Logged(const std::string& part) const {
    for (const auto& line : log)
      if (line.find(part) != std::string::npos) return true;
    return false;
  }
};

TEST(RegisteredDriver, WritesTheFolderSteamVRLoads) {
  Sandbox s;
  const RegisteredDriver d = s.Driver();
  EXPECT_EQ(d.folder, s.data / "driver");
  EXPECT_EQ(d.file, s.data / "driver" / "bin" / lh::platform::kDriverPlatform / lh::platform::kRegisteredDriverFile);
  WriteDriverFolder(d, s.library, s.libraries);
  // A driver SteamVR knows by the name the settings and the resource paths use.
  EXPECT_EQ(sv::DriverNameIn(Utf8(d.folder)), lh::platform::kRegisteredDriverName);
  const json manifest = json::parse(Read(d.folder / "driver.vrdrivermanifest"));
  EXPECT_EQ(manifest["alwaysActivate"], true);    // its devices are added whichever driver has the headset
  EXPECT_EQ(manifest["resourceOnly"], false);
  EXPECT_FALSE(manifest["hmd_presence"].empty()); // SteamVR's status window finds a headset before it starts
  const json defaults = json::parse(Read(d.folder / "resources" / "settings" / "default.vrsettings"));
  ASSERT_TRUE(defaults.contains(sv::OwnSection()));
  EXPECT_EQ(defaults[sv::OwnSection()]["enable"], true);
  EXPECT_GT(defaults[sv::OwnSection()]["loadPriority"].get<int>(), 0);   // ahead of SteamVR's own lighthouse driver (0)
  // The package's library under the name SteamVR looks for.
  EXPECT_EQ(Read(d.file), Read(s.library));
  EXPECT_TRUE(lh::platform::IsRegisteredDriverFile(d.file));
#ifndef _WIN32
  EXPECT_EQ(Read(d.directory / "lh-libs" / "libusb.so"), "a library the driver needs");
#endif
  // Again over itself (an update): the new library, nothing left of the old or of the copying.
  Write(s.library, "a newer driver: liblh session started openhouse-version:9.9.10;");
  Write(d.directory / "driver_openhouse.old-123", "moved aside by an earlier install");
  WriteDriverFolder(d, s.library, s.libraries);
  EXPECT_EQ(Read(d.file), Read(s.library));
  EXPECT_FALSE(fs::exists(d.directory / "driver_openhouse.old-123"));
  EXPECT_EQ(FilesIn(d.directory), 1u);
  RemoveDriverFolder(d);
  EXPECT_FALSE(fs::exists(d.folder));
  EXPECT_TRUE(fs::exists(s.data));   // the user's recordings are in there
  // A package without its driver: said, and nothing written.
  EXPECT_THROW(WriteDriverFolder(d, s.root / "package" / "missing", s.libraries), std::runtime_error);
  EXPECT_FALSE(fs::exists(d.folder));
}

TEST(RegisteredDriver, RegistersWithVrpathreg) {
  Sandbox s;
  s.AddVrpathreg();
  const RegisteredDriver d = s.Driver();
  if (!Ascii(d.folder)) GTEST_SKIP() << "this computer's temporary folder isn't plain ASCII: vrpathreg isn't used for it";
  WriteDriverFolder(d, s.library, s.libraries);
  EXPECT_FALSE(ReadRegisteredState(d).listed);
  RegisterDriver(d, s.logger);
  // One call, with the folder as one argument although it has spaces in it.
  EXPECT_EQ(s.Calls(), std::vector<std::string>{"adddriver|" + Utf8(d.folder)});
  EXPECT_EQ(s.Listed(), (std::vector<std::string>{Utf8(s.root / "Gloves"), Utf8(d.folder)}));
  EXPECT_TRUE(s.Logged("vrpathreg adddriver"));
  EXPECT_TRUE(ReadRegisteredState(d).listed);
  // A repair or an update: already there, so SteamVR's list is left alone.
  RegisterDriver(d, s.logger);
  EXPECT_EQ(s.Calls().size(), 1u);
  UnregisterDriver(d, s.logger);
  EXPECT_EQ(s.Calls(), (std::vector<std::string>{"adddriver|" + Utf8(d.folder), "removedriver|" + Utf8(d.folder)}));
  EXPECT_EQ(s.Listed(), std::vector<std::string>{Utf8(s.root / "Gloves")});
  EXPECT_FALSE(ReadRegisteredState(d).listed);
  UnregisterDriver(d, s.logger);   // not there: nothing to do
  EXPECT_EQ(s.Calls().size(), 2u);
}

// vrpathreg reports nothing, so what it did is read back; when the list is as it was (or there's no
// vrpathreg in that SteamVR), the installer writes the entry itself.
TEST(RegisteredDriver, WritesTheListItselfWhenVrpathregDoesNot) {
  {
    Sandbox s;
    s.AddVrpathreg();
    ScopedEnv idle("FAKE_VRPATHREG", "idle");
    const RegisteredDriver d = s.Driver();
    RegisterDriver(d, s.logger);
    EXPECT_EQ(s.Listed(), (std::vector<std::string>{Utf8(s.root / "Gloves"), Utf8(d.folder)}));
    EXPECT_TRUE(s.Logged("openvrpaths.vrpath"));
    EXPECT_FALSE(s.Logged("vrpathreg adddriver"));
    // Everything else in SteamVR's file is as it was.
    const json j = json::parse(Read(s.vrpaths));
    EXPECT_EQ(j["runtime"], json::array({Utf8(s.steamvr)}));
    EXPECT_EQ(j["config"], json::array({Utf8(s.config)}));
    EXPECT_EQ(j["version"], 1);
    UnregisterDriver(d, s.logger);
    EXPECT_EQ(s.Listed(), std::vector<std::string>{Utf8(s.root / "Gloves")});
  }
  {
    Sandbox s;   // no vrpathreg at all
    const RegisteredDriver d = s.Driver();
    RegisterDriver(d, s.logger);
    EXPECT_TRUE(ReadRegisteredState(d).listed);
    EXPECT_TRUE(s.Calls().empty());
    // No list and no vrpathreg to make one: said, with what to do.
    fs::remove(s.vrpaths);
    try {
      RegisterDriver(d, s.logger);
      ADD_FAILURE() << "registered without a list";
    } catch (const std::runtime_error& e) {
      EXPECT_NE(std::string(e.what()).find("Start SteamVR once"), std::string::npos) << e.what();
    }
    EXPECT_NO_THROW(UnregisterDriver(d, s.logger));
    // A file that isn't SteamVR's is left as it is.
    Write(s.vrpaths, "not json");
    EXPECT_THROW(RegisterDriver(d, s.logger), std::runtime_error);
    EXPECT_EQ(Read(s.vrpaths), "not json");
  }
}

// SteamVR's vrpathreg opens SteamVR when it adds a driver (with no headset plugged in and SteamVR
// closed), and that SteamVR stays open. The install goes on once vrpathreg itself is done.
TEST(RegisteredDriver, DoesNotWaitForWhatVrpathregLeavesRunning) {
  Sandbox s;
  s.AddVrpathreg();
  const RegisteredDriver d = s.Driver();
  if (!Ascii(d.folder)) GTEST_SKIP() << "this computer's temporary folder isn't plain ASCII: vrpathreg isn't used for it";
  ScopedEnv stays("FAKE_VRPATHREG_STAYS", "8");
  const auto start = std::chrono::steady_clock::now();
  RegisterDriver(d, s.logger);
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  EXPECT_TRUE(s.Logged("vrpathreg adddriver"));
  EXPECT_TRUE(ReadRegisteredState(d).listed);
  EXPECT_LT(took, 4.0) << "waited for the program vrpathreg left running";
}

// Windows' vrpathreg takes its arguments in the system's code page and stores them as they came: a
// user folder like C:\Users\Иван would be registered under a name SteamVR can't find. Such a
// folder never goes through it.
TEST(RegisteredDriver, KeepsAFolderNameVrpathregWouldGarbleOutOfIt) {
  Sandbox s("\xD0\x98\xD0\xB2\xD0\xB0\xD0\xBD \xE3\x81\x8B");   // "Иван か"
  s.AddVrpathreg();
  const RegisteredDriver d = s.Driver();
  WriteDriverFolder(d, s.library, s.libraries);
  RegisterDriver(d, s.logger);
  EXPECT_EQ(s.Listed(), (std::vector<std::string>{Utf8(s.root / "Gloves"), Utf8(d.folder)}));
  EXPECT_NE(Read(s.vrpaths).find("\xD0\x98\xD0\xB2\xD0\xB0\xD0\xBD \xE3\x81\x8B"), std::string::npos);   // as UTF-8
  EXPECT_TRUE(ReadRegisteredState(d).listed);
  EXPECT_EQ(sv::DriverNameIn(s.Listed().back()), lh::platform::kRegisteredDriverName);   // and SteamVR finds the driver there
#ifdef _WIN32
  EXPECT_TRUE(s.Calls().empty());
#else
  EXPECT_EQ(s.Calls().size(), 1u);   // bytes in, bytes out: nothing to garble
#endif
  UnregisterDriver(d, s.logger);
  EXPECT_EQ(s.Listed(), std::vector<std::string>{Utf8(s.root / "Gloves")});
}

// SteamVR loads the first driver of a name and skips the rest: an older install's folder, or a
// build registered by hand, would run instead of the one just installed.
TEST(RegisteredDriver, TakesOtherCopiesOfTheDriverOutOfSteamVRsList) {
  Sandbox s;
  s.AddVrpathreg();
  const RegisteredDriver d = s.Driver();
  const fs::path build = s.root / "build" / "openvr" / "openhouse";
  Write(build / "driver.vrdrivermanifest", "{\n\t\"alwaysActivate\": true,\n\t\"name\": \"openhouse\"\n}\n");
  const auto listed = sv::WithExternalDriver(Read(s.vrpaths), Utf8(build), true);
  ASSERT_TRUE(listed);
  Write(s.vrpaths, *listed);
  ASSERT_EQ(s.Listed().size(), 2u);
  WriteDriverFolder(d, s.library, s.libraries);
  RegisterDriver(d, s.logger);
  EXPECT_EQ(s.Listed(), (std::vector<std::string>{Utf8(s.root / "Gloves"), Utf8(d.folder)}));
  EXPECT_TRUE(s.Logged(Utf8(build)));
}

TEST(RegisteredDriver, SwitchesSteamVRsLighthouseDriverOffAndBackOn) {
  Sandbox s;
  const RegisteredDriver d = s.Driver();
  RegisterDriver(d, s.logger);
  // SteamVR hasn't written its settings yet: its own driver is on, openhouse's stays out of the way.
  RegisteredState state = ReadRegisteredState(d);
  EXPECT_TRUE(state.listed);
  EXPECT_TRUE(state.stockOn);
  EXPECT_FALSE(state.InUse());
  SwitchDrivers(d, false, s.logger);
  EXPECT_FALSE(fs::exists(d.settings));   // nothing to say: no file made
  SwitchDrivers(d, true, s.logger);
  EXPECT_EQ(json::parse(Read(d.settings)), json({{"driver_lighthouse", {{"enable", false}}}}));
  EXPECT_TRUE(ReadRegisteredState(d).InUse());
  // As SteamVR writes it, with the user's settings and openhouse blocked by safe mode.
  Write(d.settings, "{\r\n   \"driver_openhouse\" : {\r\n      \"blocked_by_safe_mode\" : true\r\n   },\r\n   \"steamvr\" : {\r\n"
                    "      \"showAdvancedSettings\" : true,\r\n      \"supersampleScale\" : 1.5\r\n   }\r\n}\r\n");
  state = ReadRegisteredState(d);
  EXPECT_TRUE(state.stockOn);
  EXPECT_TRUE(state.turnedOff);
  EXPECT_FALSE(state.InUse());
  s.log.clear();
  SwitchDrivers(d, true, s.logger);
  EXPECT_EQ(s.log.size(), 1u);
  EXPECT_TRUE(ReadRegisteredState(d).InUse());
  json j = json::parse(Read(d.settings));
  EXPECT_EQ(j["steamvr"], json({{"showAdvancedSettings", true}, {"supersampleScale", 1.5}}));
  EXPECT_FALSE(j.contains("driver_openhouse"));
  // Already so (a repair): the file isn't written again, and nothing is said.
  const auto written = fs::last_write_time(d.settings);
  const std::string text = Read(d.settings);
  s.log.clear();
  SwitchDrivers(d, true, s.logger);
  EXPECT_TRUE(s.log.empty());
  EXPECT_EQ(fs::last_write_time(d.settings), written);
  EXPECT_EQ(Read(d.settings), text);
  // Turned off in SteamVR's add-on list.
  j["driver_openhouse"]["enable"] = false;
  Write(d.settings, j.dump(3));
  EXPECT_TRUE(ReadRegisteredState(d).turnedOff);
  // Uninstall: SteamVR's driver back on, the user's settings as they were.
  SwitchDrivers(d, false, s.logger);
  state = ReadRegisteredState(d);
  EXPECT_TRUE(state.stockOn);
  EXPECT_FALSE(state.turnedOff);
  j = json::parse(Read(d.settings));
  EXPECT_EQ(j, json({{"steamvr", {{"showAdvancedSettings", true}, {"supersampleScale", 1.5}}}}));
  // Settings that aren't SteamVR's (cut short, say) are left as they are, and it's said.
  Write(d.settings, "{\"steamvr\" : {");
  EXPECT_THROW(SwitchDrivers(d, true, s.logger), std::runtime_error);
  EXPECT_EQ(Read(d.settings), "{\"steamvr\" : {");
  EXPECT_FALSE(ReadRegisteredState(d).InUse());
}

// ---- which way the driver goes in ----

// A computer's PATH, settings and data folders, empty to begin with.
struct Computer {
  fs::path root = fs::temp_directory_path() / ("lh installer test xr " + std::to_string(lh::platform::ProcessId()));
  XrSearch where;
  Computer() {
    fs::remove_all(root);
    where.programs = {root / "usr" / "local" / "bin", root / "usr" / "bin"};
    where.config = root / "home" / ".config";
    where.data = root / "home" / ".local" / "share";
    where.flatpak = {where.data / "flatpak" / "app", root / "var" / "lib" / "flatpak" / "app", root / "home" / ".var" / "app"};
    for (const auto& dir : where.programs) fs::create_directories(dir);
    for (const auto& dir : where.flatpak) fs::create_directories(dir);
    fs::create_directories(where.config);
    fs::create_directories(where.data);
  }
  ~Computer() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

TEST(InstallMode, FindsMonadoAndWivrn) {
  {
    // SteamVR alone: Steam, its OpenVR paths and its own OpenXR runtime say nothing of them.
    Computer c;
    Write(c.where.programs[1] / "steam", "#!/bin/sh");
    Write(c.where.config / "openvr" / "openvrpaths.vrpath", "{}");
    Write(c.where.config / "openxr" / "1" / "active_runtime.json",
          "{\"file_format_version\" : \"1.0.0\", \"runtime\" : {\"name\" : \"SteamVR\", \"library_path\" : \"/home/u/.local/share/Steam/steamapps/common/SteamVR/bin/linux64/vrclient.so\"}}");
    fs::create_directories(c.where.data / "Steam");
    fs::create_directories(c.where.data / "openhouse");
    for (const auto& apps : c.where.flatpak) fs::create_directories(apps / "com.valvesoftware.Steam");   // another Flatpak
    EXPECT_EQ(FindMonadoOrWivrn(c.where), "");
    EXPECT_EQ(FindMonadoOrWivrn(XrSearch{}), "");   // nowhere to look
  }
  // Their programs, anywhere on PATH.
  for (const char* program : {"monado-service", "wivrn-server", "wivrn-dashboard", "envision"}) {
    Computer c;
    Write(c.where.programs[1] / program, "#!/bin/sh");
    EXPECT_EQ(FindMonadoOrWivrn(c.where), Utf8(c.where.programs[1] / program));
    fs::remove(c.where.programs[1] / program);
    fs::create_directories(c.where.programs[0] / program);   // a folder of that name is no program
    EXPECT_EQ(FindMonadoOrWivrn(c.where), "");
  }
  // Their settings and data folders: Envision keeps the Monado and WiVRn it builds off PATH.
  for (const char* folder : {"envision", "wivrn", "monado"}) {
    Computer c;
    fs::create_directories(c.where.config / folder);
    EXPECT_EQ(FindMonadoOrWivrn(c.where), Utf8(c.where.config / folder));
    fs::remove_all(c.where.config / folder);
    fs::create_directories(c.where.data / folder);
    EXPECT_EQ(FindMonadoOrWivrn(c.where), Utf8(c.where.data / folder));
  }
  // WiVRn from Flathub: installed for this user or for the computer, or only run once.
  for (size_t i = 0; i < Computer().where.flatpak.size(); ++i) {
    Computer c;
    const fs::path wivrn = c.where.flatpak[i] / "io.github.wivrn.wivrn";
    Write(wivrn, "a file of that name is no app");
    EXPECT_EQ(FindMonadoOrWivrn(c.where), "");
    fs::remove(wivrn);
    fs::create_directories(wivrn);
    EXPECT_EQ(FindMonadoOrWivrn(c.where), Utf8(wivrn)) << i;
  }
  // The runtime OpenXR apps are given.
  for (const char* library : {"/usr/lib/libopenxr_monado.so", "/usr/lib/wivrn/libopenxr_wivrn.so", "../../../lib/libopenxr_Monado.so"}) {
    Computer c;
    const fs::path active = c.where.config / "openxr" / "1" / "active_runtime.json";
    Write(active, std::string("{\"file_format_version\" : \"1.0.0\", \"runtime\" : {\"library_path\" : \"") + library + "\"}}");
    EXPECT_EQ(FindMonadoOrWivrn(c.where), Utf8(active)) << library;
  }
}

TEST(InstallMode, IsADriverOfItsOwnUnlessMonadoOrWivrnIsThere) {
  const std::string none, monado = "/usr/bin/monado-service";
  // SteamVR alone (and Windows, where nothing is looked for): nothing of SteamVR's is replaced.
  EXPECT_EQ(ChooseInstallMode(none, none, none), InstallMode::Registered);
  // Monado and WiVRn load the driver out of SteamVR's folder: there it goes in that file's place, as before.
  EXPECT_EQ(ChooseInstallMode(none, none, monado), InstallMode::DropIn);
  // A pick made on the install page is kept, whatever is found later.
  EXPECT_EQ(ChooseInstallMode(none, "registered", monado), InstallMode::Registered);
  EXPECT_EQ(ChooseInstallMode(none, "dropin", none), InstallMode::DropIn);
  // OPENHOUSE_INSTALL_MODE goes before both.
  EXPECT_EQ(ChooseInstallMode("dropin", "registered", none), InstallMode::DropIn);
  EXPECT_EQ(ChooseInstallMode("Registered", "dropin", monado), InstallMode::Registered);
  EXPECT_EQ(ChooseInstallMode("drop-in", none, none), InstallMode::DropIn);
  // Something else written there says nothing: it isn't a pick to be remembered either.
  EXPECT_EQ(ChooseInstallMode("yes", "", monado), InstallMode::DropIn);
  EXPECT_EQ(ChooseInstallMode("yes", "no", none), InstallMode::Registered);
  EXPECT_EQ(NamedInstallMode("REGISTERED"), InstallMode::Registered);
  EXPECT_EQ(NamedInstallMode("DropIn"), InstallMode::DropIn);
  for (const char* other : {"", "yes", "register", "drop in", "registered "}) EXPECT_FALSE(NamedInstallMode(other)) << other;
}

// Flatpak Steam's sandbox sees neither openhouse's folder nor this user's list of driver folders, so its
// SteamVR gets openhouse in its driver's place (CanRegister), wherever that SteamVR is.
TEST(InstallMode, TellsFlatpakSteamsSteamVR) {
  Sandbox s;
  const fs::path home = s.root / "home", flatpak = home / ".var" / "app" / "com.valvesoftware.Steam";
  const fs::path library = s.root / "mnt" / "games" / "SteamLibrary" / "steamapps" / "common" / "SteamVR";
  fs::create_directories(library);
  const auto runs = [](const fs::path& list, const fs::path& steamvr) {
    Write(list, "{\"runtime\" : [\"" + Sandbox::Escaped(steamvr) + "\"], \"version\" : 1}");
  };
  // In its own folder, however the way there is written.
  EXPECT_TRUE(FlatpakSteamVR(flatpak / ".local" / "share" / "Steam" / "steamapps" / "common" / "SteamVR", home, s.vrpaths));
  EXPECT_TRUE(FlatpakSteamVR(s.root / "var" / "home" / ".var" / "app" / "com.valvesoftware.Steam" / "SteamVR", home, s.vrpaths));
  // No Flatpak Steam here: neither the SteamVR this user's list names nor one nothing is known of.
  EXPECT_FALSE(FlatpakSteamVR(s.steamvr, home, s.vrpaths));
  EXPECT_FALSE(FlatpakSteamVR(library, home, s.vrpaths));
  // In a Steam library on another disk: Flatpak Steam's own list names it.
  runs(flatpak / ".config" / "openvr" / "openvrpaths.vrpath", library);
  EXPECT_TRUE(FlatpakSteamVR(library, home, s.vrpaths));
  EXPECT_TRUE(FlatpakSteamVR(library / "", home, s.vrpaths));
  EXPECT_FALSE(FlatpakSteamVR(s.steamvr, home, s.vrpaths));
  // This user's Steam runs that same SteamVR too: its list is the one openhouse is registered in.
  runs(s.vrpaths, library);
  EXPECT_FALSE(FlatpakSteamVR(library, home, s.vrpaths));
}

// ---- what an install and an uninstall do with the driver's files ----

// The user's settings, as SteamVR writes them.
const char* const kUserSettings = "{\r\n   \"steamvr\" : {\r\n      \"showAdvancedSettings\" : true,\r\n      \"supersampleScale\" : 1.5\r\n   }\r\n}\r\n";
// Settings that aren't what SteamVR writes (cut short): nothing can be switched in them.
const char* const kBrokenSettings = "{\"steamvr\" : {";

TEST(DriverFiles, InstallsBesideSteamVRsDriverAndUninstallsWithoutATrace) {
  Sandbox s;
  const DriverFiles f = s.Files();
  Write(f.registered.settings, kUserSettings);
  const json paths = json::parse(Read(s.vrpaths));
  InstallRegisteredDriver(f, s.library, s.libraries, s.logger);
  // SteamVR's folder is as it was: its own driver, and nothing beside it.
  EXPECT_EQ(Read(f.target), StockDriver('1'));
  EXPECT_FALSE(fs::exists(f.backup));
  EXPECT_EQ(FilesIn(f.directory), 1u);
  // SteamVR runs openhouse's driver from openhouse's folder, and the user's settings are all there.
  EXPECT_EQ(Read(f.registered.file), Read(s.library));
  EXPECT_TRUE(ReadRegisteredState(f.registered).InUse());
  EXPECT_EQ(json::parse(Read(f.registered.settings))["steamvr"], json::parse(kUserSettings)["steamvr"]);
  // Again (a repair, an update to a newer driver): the same, with the new driver.
  Write(s.library, "a newer driver: liblh session started openhouse-version:9.9.10;");
  InstallRegisteredDriver(f, s.library, s.libraries, s.logger);
  EXPECT_EQ(Read(f.registered.file), Read(s.library));
  EXPECT_TRUE(ReadRegisteredState(f.registered).InUse());
  EXPECT_EQ(s.Listed().size(), 2u);
  EXPECT_EQ(Read(f.target), StockDriver('1'));
  // Uninstall: SteamVR's two files say what they said before, and openhouse's folder is gone.
  UninstallDriverFiles(f, s.logger);
  EXPECT_EQ(json::parse(Read(f.registered.settings)), json::parse(kUserSettings));
  EXPECT_EQ(json::parse(Read(s.vrpaths)), paths);
  EXPECT_FALSE(fs::exists(f.registered.folder));
  EXPECT_EQ(Read(f.target), StockDriver('1'));
  EXPECT_EQ(FilesIn(f.directory), 1u);
  // With nothing of openhouse left there's nothing to do, and nothing is touched.
  const std::string settings = Read(f.registered.settings), list = Read(s.vrpaths);
  UninstallDriverFiles(f, s.logger);
  EXPECT_EQ(Read(f.registered.settings), settings);
  EXPECT_EQ(Read(s.vrpaths), list);
  EXPECT_EQ(Read(f.target), StockDriver('1'));
}

// An older openhouse took the place of SteamVR's driver file. Installing over it moves it out of
// there, and the other kind of install moves it back in.
TEST(DriverFiles, MovesAnInstallOutOfSteamVRsDriversPlaceAndBack) {
  Sandbox s;
  const DriverFiles f = s.Files();
  InstallDropInDriver(f, s.library, s.libraries, s.logger);
  ASSERT_EQ(Read(f.target), Read(s.library));
  ASSERT_EQ(Read(f.backup), StockDriver('1'));
  EXPECT_FALSE(fs::exists(f.registered.settings));   // SteamVR's settings said nothing of the drivers: left alone
  EXPECT_FALSE(fs::exists(f.registered.folder));
  EXPECT_EQ(s.Listed().size(), 1u);
#ifndef _WIN32
  EXPECT_EQ(Read(f.directory / "lh-libs" / "libusb.so"), "a library the driver needs");
#endif

  InstallRegisteredDriver(f, s.library, s.libraries, s.logger);
  EXPECT_EQ(Read(f.target), StockDriver('1'));   // SteamVR's own driver is back in its place
  EXPECT_FALSE(fs::exists(f.backup));
  EXPECT_FALSE(fs::exists(f.directory / "lh-libs"));
  EXPECT_TRUE(ReadRegisteredState(f.registered).InUse());
  EXPECT_TRUE(s.Logged("Put SteamVR's own driver back"));

  InstallDropInDriver(f, s.library, s.libraries, s.logger);
  EXPECT_EQ(Read(f.target), Read(s.library));
  EXPECT_EQ(Read(f.backup), StockDriver('1'));
  const RegisteredState state = ReadRegisteredState(f.registered);
  EXPECT_TRUE(state.stockOn);   // SteamVR's lighthouse driver, which openhouse now is, is on again
  EXPECT_FALSE(state.listed);
  EXPECT_FALSE(fs::exists(f.registered.folder));

  UninstallDriverFiles(f, s.logger);
  EXPECT_EQ(Read(f.target), StockDriver('1'));
  EXPECT_FALSE(fs::exists(f.backup));
  EXPECT_FALSE(fs::exists(f.directory / "lh-libs"));
}

// The copy kept beside openhouse's is the only one of SteamVR's driver, unless a SteamVR update
// has put a newer one in place: then that one stays and the older copy goes.
TEST(DriverFiles, KeepsAGoodCopyOfSteamVRsDriver) {
  {
    Sandbox s;
    const DriverFiles f = s.Files();
    InstallDropInDriver(f, s.library, s.libraries, s.logger);
    Write(f.target, StockDriver('2'));   // a SteamVR update
    InstallRegisteredDriver(f, s.library, s.libraries, s.logger);
    EXPECT_EQ(Read(f.target), StockDriver('2'));
    EXPECT_FALSE(fs::exists(f.backup));
    EXPECT_TRUE(ReadRegisteredState(f.registered).InUse());
  }
  // A file in SteamVR's driver's place that is no driver (an install cut off while it wrote it:
  // empty, zeroed, short) has no openhouse marker either. It isn't taken for SteamVR's: the kept
  // copy goes back over it.
  for (const std::string& damaged : {std::string(), std::string(9000, '\0'), StockDriver('2').substr(0, 3000)}) {
    {
      Sandbox s;
      const DriverFiles f = s.Files();
      InstallDropInDriver(f, s.library, s.libraries, s.logger);
      Write(f.target, damaged);
      InstallRegisteredDriver(f, s.library, s.libraries, s.logger);
      EXPECT_EQ(Read(f.target), StockDriver('1')) << damaged.size();
      EXPECT_FALSE(fs::exists(f.backup));
    }
    {
      Sandbox s;
      const DriverFiles f = s.Files();
      InstallDropInDriver(f, s.library, s.libraries, s.logger);
      Write(f.target, damaged);
      UninstallDriverFiles(f, s.logger);
      EXPECT_EQ(Read(f.target), StockDriver('1')) << damaged.size();
      EXPECT_FALSE(fs::exists(f.backup));
    }
    {
      // openhouse in SteamVR's driver's place once more: the kept copy stays the one that is kept.
      Sandbox s;
      const DriverFiles f = s.Files();
      InstallDropInDriver(f, s.library, s.libraries, s.logger);
      Write(f.target, damaged);
      InstallDropInDriver(f, s.library, s.libraries, s.logger);
      EXPECT_EQ(Read(f.target), Read(s.library)) << damaged.size();
      EXPECT_EQ(Read(f.backup), StockDriver('1')) << damaged.size();
    }
  }
  // openhouse in SteamVR's driver's place with no copy of SteamVR's kept: said, and nothing done.
  {
    Sandbox s;
    const DriverFiles f = s.Files();
    Write(f.target, Read(s.library));
    EXPECT_THROW(InstallRegisteredDriver(f, s.library, s.libraries, s.logger), std::runtime_error);
    EXPECT_FALSE(fs::exists(f.registered.folder));
    EXPECT_FALSE(fs::exists(f.registered.settings));
    EXPECT_EQ(s.Listed().size(), 1u);
    EXPECT_THROW(UninstallDriverFiles(f, s.logger), std::runtime_error);
    EXPECT_EQ(Read(f.target), Read(s.library));
  }
}

// SteamVR's vrpathreg opens SteamVR when it adds a driver, and a SteamVR that starts reads its
// settings once and writes them back from what it read. So registering is the last thing an install
// does: at that moment SteamVR's own lighthouse driver is off already, and its file is back in its place.
TEST(DriverFiles, RegistersTheDriverLast) {
  for (const bool overTheOtherKind : {false, true}) {
    Sandbox s;
    s.AddVrpathreg();
    const DriverFiles f = s.Files();
    Write(f.registered.settings, kUserSettings);
    if (overTheOtherKind) InstallDropInDriver(f, s.library, s.libraries, s.logger);
    ScopedEnv sees("FAKE_VRPATHREG_SEES", Utf8(f.registered.settings) + "|" + Utf8(f.target) + "|" + Utf8(f.registered.file) + "|" + Utf8(f.backup));
    InstallRegisteredDriver(f, s.library, s.libraries, s.logger);
    ASSERT_FALSE(s.Calls().empty());
    EXPECT_EQ(s.Calls().back(), "adddriver|" + Utf8(f.registered.folder));
    const auto seen = [&](int n) { return Path(Utf8(s.vrpaths) + ".seen." + std::to_string(n)); };
    const auto switches = sv::ReadDriverSwitches(Read(seen(0)));
    ASSERT_TRUE(switches) << overTheOtherKind;
    EXPECT_FALSE(switches->stock) << overTheOtherKind;
    EXPECT_EQ(json::parse(Read(seen(0)))["steamvr"], json::parse(kUserSettings)["steamvr"]);
    EXPECT_EQ(Read(seen(1)), StockDriver('1')) << overTheOtherKind;
    EXPECT_EQ(Read(seen(2)), Read(s.library));
    EXPECT_FALSE(fs::exists(seen(3)));   // no copy of SteamVR's driver left beside it by then
    EXPECT_TRUE(ReadRegisteredState(f.registered).InUse());
    // A repair or an update finds the driver registered: vrpathreg isn't asked again, and SteamVR isn't opened.
    const size_t calls = s.Calls().size();
    InstallRegisteredDriver(f, s.library, s.libraries, s.logger);
    EXPECT_EQ(s.Calls().size(), calls);
  }
}

// Whatever step fails, SteamVR is left with one lighthouse driver that is both in its place and on.
TEST(DriverFiles, AStepThatFailsLeavesALighthouseDriverThatWorks) {
  {
    // SteamVR's settings can't be edited: its own driver stays on, openhouse's stays out of its way.
    Sandbox s;
    const DriverFiles f = s.Files();
    Write(f.registered.settings, kBrokenSettings);
    EXPECT_THROW(InstallRegisteredDriver(f, s.library, s.libraries, s.logger), std::runtime_error);
    EXPECT_EQ(Read(f.target), StockDriver('1'));
    EXPECT_EQ(Read(f.registered.settings), kBrokenSettings);
    EXPECT_FALSE(ReadRegisteredState(f.registered).InUse());
  }
  {
    // The same with openhouse in SteamVR's driver's place: it stays there, SteamVR's own beside it.
    Sandbox s;
    const DriverFiles f = s.Files();
    InstallDropInDriver(f, s.library, s.libraries, s.logger);
    Write(f.registered.settings, kBrokenSettings);
    EXPECT_THROW(InstallRegisteredDriver(f, s.library, s.libraries, s.logger), std::runtime_error);
    EXPECT_EQ(Read(f.target), Read(s.library));
    EXPECT_EQ(Read(f.backup), StockDriver('1'));
    EXPECT_TRUE(ReadRegisteredState(f.registered).stockOn);
  }
  {
    // No list of driver folders to register in (SteamVR never ran): nothing is switched.
    Sandbox s;
    const DriverFiles f = s.Files();
    Write(f.registered.settings, kUserSettings);
    fs::remove(s.vrpaths);
    EXPECT_THROW(InstallRegisteredDriver(f, s.library, s.libraries, s.logger), std::runtime_error);
    EXPECT_EQ(Read(f.registered.settings), kUserSettings);
    EXPECT_EQ(Read(f.target), StockDriver('1'));
  }
  for (const bool overTheOtherKind : {false, true}) {
    // The driver doesn't get into SteamVR's list after SteamVR's own was turned off for it (vrpathreg
    // left the list alone, and it isn't a list that can be written here): SteamVR's own goes back on,
    // and is the one in its place.
    Sandbox s;
    s.AddVrpathreg();
    ScopedEnv idle("FAKE_VRPATHREG", "idle");
    const DriverFiles f = s.Files();
    Write(f.registered.settings, kUserSettings);
    if (overTheOtherKind) InstallDropInDriver(f, s.library, s.libraries, s.logger);
    const std::string cut = "{\"external_drivers\" : ";
    Write(s.vrpaths, cut);
    EXPECT_THROW(InstallRegisteredDriver(f, s.library, s.libraries, s.logger), std::runtime_error);
    EXPECT_EQ(Read(s.vrpaths), cut);
    EXPECT_TRUE(ReadRegisteredState(f.registered).stockOn) << overTheOtherKind;
    EXPECT_EQ(json::parse(Read(f.registered.settings)), json::parse(kUserSettings));
    EXPECT_EQ(Read(f.target), StockDriver('1')) << overTheOtherKind;
    EXPECT_TRUE(s.Logged("Turned SteamVR's own lighthouse driver back on"));
  }
  {
    // Out of the registered kind with settings that can't be edited: stopped before anything
    // changes, so openhouse's own driver goes on running. An uninstall likewise.
    Sandbox s;
    const DriverFiles f = s.Files();
    InstallRegisteredDriver(f, s.library, s.libraries, s.logger);
    const std::string cut = Read(f.registered.settings).substr(0, 30);
    Write(f.registered.settings, cut);
    EXPECT_THROW(InstallDropInDriver(f, s.library, s.libraries, s.logger), std::runtime_error);
    EXPECT_THROW(UninstallDriverFiles(f, s.logger), std::runtime_error);
    EXPECT_EQ(Read(f.target), StockDriver('1'));
    EXPECT_FALSE(fs::exists(f.backup));
    EXPECT_EQ(Read(f.registered.file), Read(s.library));
    EXPECT_TRUE(ReadRegisteredState(f.registered).listed);
    EXPECT_EQ(Read(f.registered.settings), cut);
  }
}

#ifndef _WIN32
// While it lives no file grows past 100 kB: to a copy, a disk that fills up.
struct FullDisk {
  rlimit was{};
  FullDisk() {
    std::signal(SIGXFSZ, SIG_IGN);   // the write fails, rather than ending the tests
    getrlimit(RLIMIT_FSIZE, &was);
    const rlimit now{100000, was.rlim_max};
    setrlimit(RLIMIT_FSIZE, &now);
  }
  ~FullDisk() {
    setrlimit(RLIMIT_FSIZE, &was);
    std::signal(SIGXFSZ, SIG_DFL);
  }
};

// An update goes in whole or not at all: where the disk fills up while the driver or one of its
// libraries is copied, the driver that is there stays, with the libraries it came with.
TEST(DriverFiles, AnUpdateThatCantBeCopiedLeavesTheDriverThatIsThere) {
  for (const bool inPlace : {false, true})
    for (const std::string tooBig : {"driver", "library"}) {
      SCOPED_TRACE(tooBig + (inPlace ? ", in SteamVR's driver's place" : ", registered"));
      Sandbox s;
      const DriverFiles f = s.Files();
      const auto install = inPlace ? InstallDropInDriver : InstallRegisteredDriver;
      const fs::path driver = inPlace ? f.target : f.registered.file;
      install(f, s.library, s.libraries, s.logger);
      const std::string before = Read(driver);
      const size_t files = FilesIn(driver.parent_path());
      const auto newer = [&](const std::string& what) { return "a newer " + what + std::string(what == tooBig ? 200000 : 0, ' '); };
      Write(s.library, "liblh session started openhouse-version:9.9.10;" + newer("driver"));
      Write(s.libraries / "libusb.so", newer("library"));
      {
        const FullDisk full;
        EXPECT_THROW(install(f, s.library, s.libraries, s.logger), std::runtime_error);
      }
      EXPECT_EQ(Read(driver), before);
      EXPECT_EQ(Read(driver.parent_path() / "lh-libs" / "libusb.so"), "a library the driver needs");
      EXPECT_EQ(FilesIn(driver.parent_path() / "lh-libs"), 1u);
      EXPECT_EQ(FilesIn(driver.parent_path()), files);   // nothing left of the copying
      EXPECT_FALSE(fs::exists(driver.parent_path() / "lh-libs.new"));
      install(f, s.library, s.libraries, s.logger);      // and with room for it the same update goes in
      EXPECT_EQ(Read(driver), Read(s.library));
      EXPECT_EQ(Read(driver.parent_path() / "lh-libs" / "libusb.so"), newer("library"));
    }
}
#endif

// SteamVR's lighthouse driver turned off is openhouse's doing. Neither an uninstall nor an install
// into that driver's place leaves it off, also when the rest of that install is gone already.
TEST(DriverFiles, NeverLeavesSteamVRsDriverTurnedOff) {
  {
    Sandbox s;
    const DriverFiles f = s.Files();
    InstallRegisteredDriver(f, s.library, s.libraries, s.logger);
    fs::remove_all(f.registered.folder);        // removed by hand: the folder,
    UnregisterDriver(f.registered, s.logger);   // and its entry in SteamVR's list
    ASSERT_FALSE(ReadRegisteredState(f.registered).stockOn);
    UninstallDriverFiles(f, s.logger);
    EXPECT_TRUE(ReadRegisteredState(f.registered).stockOn);
    EXPECT_EQ(Read(f.target), StockDriver('1'));
  }
  {
    Sandbox s;
    const DriverFiles f = s.Files();
    Write(f.registered.settings, "{\"driver_lighthouse\" : {\"enable\" : false}, \"steamvr\" : {\"supersampleScale\" : 1.5}}");
    InstallDropInDriver(f, s.library, s.libraries, s.logger);
    EXPECT_TRUE(ReadRegisteredState(f.registered).stockOn);
    EXPECT_EQ(json::parse(Read(f.registered.settings)), json({{"steamvr", {{"supersampleScale", 1.5}}}}));
    EXPECT_EQ(Read(f.target), Read(s.library));
  }
}
}  // namespace
