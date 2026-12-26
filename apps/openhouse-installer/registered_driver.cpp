#include "registered_driver.hpp"

#include "driver_folder.hpp"   // generated from resources/driver: what SteamVR reads in the driver's folder
#include "platform/platform.hpp"
#include "platform/steamvr_config.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <stdexcept>

namespace openhouse::installer {
namespace {
namespace sv = lh::steamvr;

std::string Lower(std::string text) {
  for (char& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

// A file's text, "" when it isn't there or can't be read.
std::string FileText(const fs::path& p) {
  std::string text;
  if (!ReadFile(p, &text)) text.clear();
  return text;
}

// Whether SteamVR's vrpathreg can be given that folder. On Windows it takes its arguments in the
// system's code page and stores them as they came: "C:\Users\Иван" ends up in openvrpaths.vrpath as
// bytes that aren't UTF-8 (which SteamVR then can't find), and a letter the code page lacks turns
// into another one. Only a plain ASCII path comes through as it is.
bool VrpathregTakes(const std::string& folder) {
#ifdef _WIN32
  for (const char c : folder)
    if (static_cast<unsigned char>(c) >= 0x80 || c == '"') return false;
  return !folder.empty() && folder.back() != '\\';   // the closing quote would be read as part of it
#else
  (void)folder;
  return true;
#endif
}

// `folder` into SteamVR's driver folders or out of them: with SteamVR's own vrpathreg where it can
// do it (checked, as it reports nothing), else by writing openvrpaths.vrpath the way it does.
// True when vrpathreg did it.
bool SetListed(const RegisteredDriver& d, const std::string& folder, bool listed) {
  std::error_code ec;
  if (fs::exists(d.vrpathreg, ec) && VrpathregTakes(folder)) {
    // Not listened to, and not waited for long: adding a driver can leave SteamVR running
    // (RegisterDriver), and RunProcess would wait until that SteamVR is closed. What vrpathreg
    // did is read back.
    RunUnheard({Utf8(d.vrpathreg), listed ? "adddriver" : "removedriver", folder}, 30);
    if (sv::HasExternalDriver(FileText(d.vrpaths), folder) == listed) return true;
  }
  std::string text;
  if (!ReadFile(d.vrpaths, &text)) {
    if (!listed) return false;   // no list to take it out of
    throw std::runtime_error("SteamVR's list of driver folders isn't at " + Utf8(d.vrpaths) + ". Start SteamVR once, close it, then install again.");
  }
  const auto changed = sv::WithExternalDriver(text, folder, listed);
  if (!changed)
    throw std::runtime_error(Utf8(d.vrpaths) + " isn't what SteamVR writes, so it was left as it is. Start SteamVR once, close it, then try again.");
  if (!WriteFileAtomic(d.vrpaths, *changed) || sv::HasExternalDriver(FileText(d.vrpaths), folder) != listed)
    throw std::runtime_error("Couldn't write " + Utf8(d.vrpaths) + ". Close Steam and SteamVR completely, then try again.");
  return false;
}

// What openhouse's driver carries and SteamVR's doesn't: the line it logs when it starts (the same
// string as driver_install.cpp's kMarker and lh::platform::IsOpenhouseDriver).
constexpr const char* kOpenhouseMarker = "liblh session started";

std::string Contents(const fs::path& p) {
  std::string s;
  // An unreadable driver read as "" would look like SteamVR's own, and uninstall would delete
  // the stock backup: stop instead.
  if (!ReadFile(p, &s)) throw std::runtime_error("Couldn't read " + Utf8(p) + ". Is SteamVR still running?");
  return s;
}

// A step after the driver itself: its failure is logged, it doesn't undo or stop the rest.
void Try(const LogLine& log, const char* what, const std::function<void()>& step) {
  try {
    step();
  } catch (const std::exception& e) {
    log(std::string(what) + ": " + e.what());
  }
}

// Whether a file in SteamVR's driver's place that has no openhouse marker is damaged rather than
// SteamVR's own, newer driver, going by the copy kept of the older one (`kept`): not a library at
// all, or a fraction of that one's size. An install cut off while it wrote the file (the power
// went) leaves it empty, zeroed or short, with no marker either; taking that for SteamVR's driver
// would throw away the only good copy.
bool DamagedDriver(const std::string& current, const std::string& kept) {
  const auto library = [](const std::string& bytes) {
#ifdef _WIN32
    return bytes.size() > 4096 && bytes.compare(0, 2, "MZ") == 0;
#else
    return bytes.size() > 4096 && bytes.compare(0, 4, "\x7f" "ELF") == 0;
#endif
  };
  if (!library(kept)) return false;   // nothing to judge it by, or to put back
  return !library(current) || current.size() < kept.size() / 2;
}

// SteamVR's own driver back in its place, from the copy kept beside openhouse's.
void RestoreStockDriver(const DriverFiles& p, const LogLine& log) {
  std::error_code ec;
  if (!fs::exists(p.backup, ec))
    throw std::runtime_error("SteamVR's own driver isn't kept next to openhouse's (" + Utf8(p.backup.filename()) +
                             "). Verify SteamVR's files in Steam (Properties > Installed Files) to get it back.");
  const std::string stock = Contents(p.backup);
  CopyOver(p.backup, p.target);
  // Checked before the backup goes: it's the only copy of SteamVR's driver.
  if (Contents(p.target) != stock)
    throw std::runtime_error("SteamVR's driver couldn't be put back over openhouse's. Close Steam and SteamVR completely, then try again.");
  RemoveFile(p.backup);
  log("Put SteamVR's own driver back");
}

// What an install, of either kind, finds in SteamVR's driver's place.
struct InPlace {
  bool openhouse = false;   // openhouse's, SteamVR's own kept beside it
  bool damaged = false;     // no driver at all, with a copy of SteamVR's kept (DamagedDriver)
};
InPlace ReadInPlace(const DriverFiles& p) {
  std::error_code ec;
  InPlace found;
  const std::string current = Contents(p.target);
  found.openhouse = current.find(kOpenhouseMarker) != std::string::npos;
  const bool kept = fs::exists(p.backup, ec);
  // Without the copy kept beside ours there's none to put back, nor one to load for a headset's display.
  if (found.openhouse && !kept)
    throw std::runtime_error("openhouse is installed but SteamVR's own driver isn't kept next to it. Verify SteamVR's files in Steam (Properties > Installed Files), then install again.");
  // Not openhouse's, with a copy kept: SteamVR's newer driver after an update, and the older copy goes.
  // Unless what's there is no driver at all: then the copy is the one to put back.
  found.damaged = !found.openhouse && kept && DamagedDriver(current, Contents(p.backup));
  return found;
}

// SteamVR's settings as SwitchDrivers would leave them, with what is there now in `*now`.
std::string SwitchedSettings(const RegisteredDriver& d, bool openhouse, std::string* now) {
  std::error_code ec;
  now->clear();
  if (fs::exists(d.settings, ec) && !ReadFile(d.settings, now))
    throw std::runtime_error("Couldn't read " + Utf8(d.settings) + ". Is SteamVR still running?");
  const auto changed = sv::WithDriverSwitches(*now, openhouse);
  if (!changed)
    throw std::runtime_error(Utf8(d.settings) + " isn't what SteamVR writes, so it was left as it is. Start SteamVR once, close it, then try again.");
  return *changed;
}

// The package's driver, read whole.
std::string PackagedDriver(const fs::path& library) {
  std::string bytes;
  if (!ReadFile(library, &bytes)) throw std::runtime_error("Couldn't read " + Utf8(library) + ". Extract the whole package and run the installer from there.");
  return bytes;
}

// Where a file or folder is written before it goes in `of`'s place: beside it, on the same disk.
// Whatever is still there at the end goes.
struct Spare {
  fs::path path;
  explicit Spare(const fs::path& of) : path(of) { path += ".new"; Clear(); }
  ~Spare() { Clear(); }
  Spare(const Spare&) = delete;
  Spare& operator=(const Spare&) = delete;
  void Clear() const {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

// The package's driver as `file`, with its private libraries (Linux: `libraries`, the package's
// lh-libs) beside it. An update writes over the only lighthouse driver SteamVR has turned on, so all
// of it is copied beside what is there first: a copy that fails half way (a full disk) fails on the
// spare one, with the installed driver still whole. Then the spares go in its place.
void PutDriver(const fs::path& library, const fs::path& libraries, const fs::path& file) {
  const std::string packaged = PackagedDriver(library);
  const Spare spare(file);
#ifndef _WIN32
  std::error_code ec;
  const fs::path own = file.parent_path() / "lh-libs";
  const Spare spareLibraries(own);
  const bool withLibraries = fs::is_directory(libraries, ec);
  if (withLibraries) {
    fs::create_directories(spareLibraries.path, ec);
    for (const auto& e : fs::directory_iterator(libraries))
      if (e.is_regular_file(ec)) CopyOver(e.path(), spareLibraries.path / e.path().filename());
  }
#else
  (void)libraries;
#endif
  CopyOver(library, spare.path);
  if (FileText(spare.path) != packaged)
    throw std::runtime_error("Couldn't copy the driver to " + Utf8(file.parent_path()) + ". Check the free space on that disk, then try again.");
#ifndef _WIN32
  if (withLibraries) {
    // Replaced as a whole: a library an older version had and this one doesn't must not linger.
    fs::remove_all(own, ec);
    fs::rename(spareLibraries.path, own, ec);
    if (ec) throw std::runtime_error("Couldn't write " + Utf8(own) + ": " + ec.message());
  }
#endif
  try {
    lh::platform::ReplaceFile(spare.path, file);
  } catch (const std::exception&) {
    CopyOver(spare.path, file);   // a program has the old one loaded (Windows): its way around that
  }
  if (FileText(file) != packaged)
    throw std::runtime_error("The installed driver doesn't match the package's. Close Steam and SteamVR, then try again.");
}

// Stops an install where SteamVR's list of driver folders couldn't take the driver's, as far as can
// be told without writing it. vrpathreg writes the list itself, and makes one where there is none.
void CheckCanRegister(const RegisteredDriver& d) {
  const std::string folder = Utf8(d.folder);
  std::error_code ec;
  if (fs::exists(d.vrpathreg, ec) && VrpathregTakes(folder)) return;
  std::string text;
  if (!ReadFile(d.vrpaths, &text))
    throw std::runtime_error("SteamVR's list of driver folders isn't at " + Utf8(d.vrpaths) + ". Start SteamVR once, close it, then install again.");
  if (!sv::WithExternalDriver(text, folder, true))
    throw std::runtime_error(Utf8(d.vrpaths) + " isn't what SteamVR writes, so it was left as it is. Start SteamVR once, close it, then try again.");
}
}  // namespace

XrSearch HostXrSearch() {
  XrSearch s;
#ifdef _WIN32
  const char separator = ';';
#else
  const char separator = ':';
#endif
  const std::string path = lh::platform::Env("PATH");
  for (size_t start = 0; start <= path.size();) {
    const size_t end = std::min(path.find(separator, start), path.size());
    if (end > start) s.programs.push_back(Path(path.substr(start, end - start)));
    start = end + 1;
  }
  const fs::path home = HomeDirectory();
  const std::string config = lh::platform::Env("XDG_CONFIG_HOME"), data = lh::platform::Env("XDG_DATA_HOME");
  s.config = config.empty() ? home / ".config" : Path(config);
  s.data = data.empty() ? home / ".local" / "share" : Path(data);
  s.flatpak = {s.data / "flatpak" / "app", fs::path("/var/lib/flatpak/app"), home / ".var" / "app"};
  return s;
}

std::string FindMonadoOrWivrn(const XrSearch& where) {
  std::error_code ec;
  for (const char* program : {"monado-service", "wivrn-server", "wivrn-dashboard", "envision"})
    for (const fs::path& dir : where.programs)
      if (fs::is_regular_file(dir / program, ec)) return Utf8(dir / program);
  // Envision builds its own Monado and WiVRn under its data folder, on no PATH.
  for (const fs::path& base : {where.config, where.data})
    for (const char* folder : {"envision", "wivrn", "monado"})
      if (!base.empty() && fs::is_directory(base / folder, ec)) return Utf8(base / folder);
  // WiVRn from Flathub: installed, or run once (what it keeps for itself).
  for (const fs::path& apps : where.flatpak)
    if (fs::is_directory(apps / "io.github.wivrn.wivrn", ec)) return Utf8(apps / "io.github.wivrn.wivrn");
  // The runtime OpenXR apps are given (a link to that runtime's own manifest, or a copy of it):
  // Monado's and WiVRn's name their libraries (libopenxr_monado.so, libopenxr_wivrn.so), SteamVR's
  // names its vrclient.
  if (!where.config.empty()) {
    const fs::path active = where.config / "openxr" / "1" / "active_runtime.json";
    std::string text;
    if (fs::is_regular_file(active, ec) && fs::file_size(active, ec) < 65536 && ReadFile(active, &text)) {
      text = Lower(text);
      if (text.find("monado") != std::string::npos || text.find("wivrn") != std::string::npos) return Utf8(active);
    }
  }
  return {};
}

std::optional<InstallMode> NamedInstallMode(const std::string& name) {
  const std::string lower = Lower(name);
  if (lower == "registered") return InstallMode::Registered;
  if (lower == "dropin" || lower == "drop-in") return InstallMode::DropIn;
  return std::nullopt;
}

InstallMode ChooseInstallMode(const std::string& asked, const std::string& saved, const std::string& monadoOrWivrn) {
  if (const auto mode = NamedInstallMode(asked)) return *mode;
  if (const auto mode = NamedInstallMode(saved)) return *mode;
  return monadoOrWivrn.empty() ? InstallMode::Registered : InstallMode::DropIn;
}

fs::path VrPathFile() { return Path(lh::platform::OpenVRPathsFile()); }

bool FlatpakSteamVR(const fs::path& steamvr, const fs::path& home, const fs::path& vrpaths) {
  // Its own folder, by whatever way it is reached (/home is a link on some systems).
  if (steamvr.generic_u8string().find(u8"/.var/app/com.valvesoftware.Steam/") != std::u8string::npos) return true;
  // SteamVR writes the folder it runs from ("runtime") into the file it reads its driver folders from.
  const auto names = [&steamvr](const fs::path& list) {
    std::error_code ec;
    for (const std::string& runtime : lh::platform::JsonStringList(FileText(list), "runtime"))
      if (sv::FolderKey(runtime) == sv::FolderKey(Utf8(steamvr)) || fs::equivalent(Path(runtime), steamvr, ec)) return true;
    return false;
  };
  return names(home / ".var" / "app" / "com.valvesoftware.Steam" / ".config" / "openvr" / "openvrpaths.vrpath") && !names(vrpaths);
}

RegisteredDriver RegisteredDriverPaths(const fs::path& steamvr, const fs::path& data, const fs::path& config) {
  RegisteredDriver d;
  d.folder = (data / "driver").make_preferred();   // as SteamVR writes its own folders there
  d.directory = d.folder / "bin" / lh::platform::kDriverPlatform;
  d.file = d.directory / lh::platform::kRegisteredDriverFile;
  d.vrpaths = VrPathFile();
  d.settings = config / "steamvr.vrsettings";
#ifdef _WIN32
  d.vrpathreg = steamvr / "bin" / "win64" / "vrpathreg.exe";
#else
  d.vrpathreg = steamvr / "bin" / "vrpathreg.sh";
#endif
  return d;
}

RegisteredState ReadRegisteredState(const RegisteredDriver& d) {
  RegisteredState s;
  s.listed = sv::HasExternalDriver(FileText(d.vrpaths), Utf8(d.folder));
  // Settings that can't be read count as SteamVR's defaults: its own driver on.
  if (const auto switches = sv::ReadDriverSwitches(FileText(d.settings))) {
    s.stockOn = switches->stock;
    s.turnedOff = !switches->openhouse || switches->blocked;
  }
  return s;
}

void WriteDriverFolder(const RegisteredDriver& d, const fs::path& library, const fs::path& libraries) {
  std::error_code ec;
  PackagedDriver(library);   // before anything is written: a package without its driver changes nothing
  // SteamVR's files first: a folder with the library and no manifest isn't a driver to it.
  for (const auto& f : lh::embedded::kDriverFolder) {
    const fs::path to = d.folder / Path(f.name);
    if (!WriteFileAtomic(to, std::string(reinterpret_cast<const char*>(f.data), f.size))) throw std::runtime_error("Couldn't write " + Utf8(to));
  }
  fs::create_directories(d.directory, ec);
  // Old copies CopyOver moved aside because a program still had them loaded (Windows).
  for (const auto& e : fs::directory_iterator(d.directory, ec))
    if (Utf8(e.path().filename()).find(".old-") != std::string::npos) RemoveFile(e.path());
  PutDriver(library, libraries, d.file);
}

void RemoveDriverFolder(const RegisteredDriver& d) {
  std::error_code ec;
  fs::remove_all(d.folder, ec);
  if (fs::exists(d.folder, ec)) throw std::runtime_error("Couldn't remove " + Utf8(d.folder) + ". Close Steam and SteamVR completely, then try again.");
}

void RegisterDriver(const RegisteredDriver& d, const LogLine& log) {
  const std::string folder = Utf8(d.folder);
  // An older install's folder (another user name, a moved data folder) or a build registered by
  // hand: SteamVR loads the first driver of a name and skips the others, so only this one stays.
  for (const auto& other : sv::ExternalDrivers(FileText(d.vrpaths))) {
    if (sv::FolderKey(other) == sv::FolderKey(folder) || sv::DriverNameIn(other) != lh::platform::kRegisteredDriverName) continue;
    SetListed(d, other, false);
    log("Took another copy of openhouse's driver out of SteamVR's driver folders: " + other);
  }
  if (sv::HasExternalDriver(FileText(d.vrpaths), folder)) return;   // a repair or an update: already there
  // vrpathreg then opens vrmonitor://driverinstalled, unless it finds a headset plugged in and no
  // SteamVR running: SteamVR shows that a driver was added, and starts for it when it wasn't running.
  if (SetListed(d, folder, true)) log("Registered openhouse's driver with SteamVR (vrpathreg adddriver). SteamVR may open by itself to show the new driver");
  else log("Registered openhouse's driver with SteamVR (in " + Utf8(d.vrpaths.filename()) + ")");
}

void UnregisterDriver(const RegisteredDriver& d, const LogLine& log) {
  const std::string folder = Utf8(d.folder);
  if (!sv::HasExternalDriver(FileText(d.vrpaths), folder)) return;
  SetListed(d, folder, false);
  log("Unregistered openhouse's driver from SteamVR");
}

void SwitchDrivers(const RegisteredDriver& d, bool openhouse, const LogLine& log) {
  std::string text;
  const std::string changed = SwitchedSettings(d, openhouse, &text);
  if (changed == text) return;   // already so
  if (!WriteFileAtomic(d.settings, changed)) throw std::runtime_error("Couldn't write " + Utf8(d.settings) + ". Close Steam and SteamVR completely, then try again.");
  log(openhouse ? "Turned SteamVR's own lighthouse driver off in SteamVR's settings (it stays in SteamVR's folder)"
                : "Turned SteamVR's own lighthouse driver back on in SteamVR's settings");
}

void InstallDropInDriver(const DriverFiles& p, const fs::path& library, const fs::path& libraries, const LogLine& log) {
  std::error_code ec;
  const InPlace found = ReadInPlace(p);   // an install that can't be finished stops here, with nothing written
  // SteamVR's lighthouse driver is about to be openhouse, so SteamVR has to have it on, and an install
  // of the other kind turned it off. Back on first, while nothing else has changed: should SteamVR's
  // settings not take it, the install stops with SteamVR as it was, rather than with openhouse in a
  // place SteamVR doesn't load from. Settings that say nothing of it are left alone.
  const RegisteredState state = ReadRegisteredState(p.registered);
  if (state.listed || !state.stockOn || fs::exists(p.registered.folder, ec)) SwitchDrivers(p.registered, false, log);
  // SteamVR's own driver is kept beside openhouse's. What is no driver at all (DamagedDriver) doesn't
  // go over the copy kept already: that one is SteamVR's driver, and there's no other.
  if (!found.openhouse && !found.damaged) {
    CopyOver(p.target, p.backup);
    log("Saved SteamVR's own driver as " + Utf8(p.backup.filename()));
  }
  PutDriver(library, libraries, p.target);
  log("Installed the openhouse driver");
  // An install of the other kind must not leave a second openhouse beside this one. Neither step
  // stops this install: the driver is in, and beside a lighthouse driver that is on (openhouse, now)
  // that other one stays out of the way.
  Try(log, "openhouse's own driver folder not unregistered", [&] { UnregisterDriver(p.registered, log); });
  if (fs::exists(p.registered.folder, ec)) Try(log, "openhouse's own driver folder not removed", [&] { RemoveDriverFolder(p.registered); });
}

void PrepareRegisteredDriver(const DriverFiles& p, const fs::path& library, const fs::path& libraries, const LogLine& log) {
  ReadInPlace(p);   // an install that can't be finished (ActivateRegisteredDriver) stops here, with nothing written
  WriteDriverFolder(p.registered, library, libraries);
  log("Installed the openhouse driver in " + Utf8(p.registered.folder));
}

// A step that fails leaves SteamVR with a lighthouse driver that works: the one it had until
// SteamVR's switches are set, openhouse's once it is registered, and SteamVR's own again should it
// not get that far.
void ActivateRegisteredDriver(const DriverFiles& p, const LogLine& log) {
  std::error_code ec;
  const RegisteredDriver& d = p.registered;
  // What can't be done is found out first, while everything is still as it was: SteamVR's settings
  // that can't be edited, a list of driver folders that can't take ours.
  const InPlace found = ReadInPlace(p);
  std::string settings;
  SwitchedSettings(d, true, &settings);
  if (!ReadRegisteredState(d).listed) CheckCanRegister(d);
  // An install of the other kind has openhouse in SteamVR's driver's place: SteamVR's own driver
  // comes back there, while it is still the one SteamVR has turned on.
  if (found.openhouse || found.damaged) RestoreStockDriver(p, log);
  else RemoveFile(p.backup);
#ifndef _WIN32
  fs::remove_all(p.directory / "lh-libs", ec);   // the libraries of openhouse in SteamVR's driver's place
#endif
  // SteamVR's switches, then its list of driver folders: in that order, and last. Registering can
  // open SteamVR (RegisterDriver), which reads its switches once, as it starts, and writes its
  // settings back from what it read then: it has to find its own lighthouse driver off already.
  SwitchDrivers(d, true, log);
  try {
    RegisterDriver(d, log);
  } catch (const std::exception&) {
    // Not among SteamVR's drivers after all: its own goes back on, as with neither no lighthouse device would work.
    if (!ReadRegisteredState(d).listed) Try(log, "SteamVR's own lighthouse driver not turned back on", [&] { SwitchDrivers(d, false, log); });
    throw;
  }
}

void InstallRegisteredDriver(const DriverFiles& p, const fs::path& library, const fs::path& libraries, const LogLine& log) {
  PrepareRegisteredDriver(p, library, libraries, log);
  ActivateRegisteredDriver(p, log);
}

void UninstallDriverFiles(const DriverFiles& p, const LogLine& log) {
  std::error_code ec;
  // As a driver of its own: SteamVR's driver goes back on in SteamVR's settings before openhouse's
  // leaves SteamVR's driver folders, as with neither no lighthouse device would work. Also when
  // the folder and its entry are gone already (removed by hand) and only the switch is left:
  // SteamVR's driver turned off is openhouse's doing, and an uninstall must not leave it so.
  const RegisteredState state = ReadRegisteredState(p.registered);
  const bool registered = fs::exists(p.registered.folder, ec) || state.listed || !state.stockOn;
  if (registered) {
    SwitchDrivers(p.registered, false, log);
    UnregisterDriver(p.registered, log);
    Try(log, "openhouse's driver folder not removed", [&] { RemoveDriverFolder(p.registered); });
  }
  // In SteamVR's driver's place: SteamVR's own file goes back there.
  if (!fs::exists(p.target, ec)) {
    if (!registered) throw std::runtime_error("SteamVR's lighthouse driver isn't at " + Utf8(p.target) + ".");
  } else if (const std::string current = Contents(p.target); current.find(kOpenhouseMarker) == std::string::npos) {
    // A SteamVR update put its own, newer driver in place of ours: the backup is older, and
    // moving it back would undo the update, so it goes instead. Unless what's there is no driver
    // at all (DamagedDriver): then the backup is SteamVR's driver, and goes back.
    const bool kept = fs::exists(p.backup, ec);
    if (kept && DamagedDriver(current, Contents(p.backup))) {
      RestoreStockDriver(p, log);
    } else {
      RemoveFile(p.backup);
      if (kept || !registered) log("SteamVR's own driver was already in place (a SteamVR update put it back)");
    }
  } else {
    RestoreStockDriver(p, log);
  }
#ifndef _WIN32
  fs::remove_all(p.directory / "lh-libs", ec);
#endif
}

}  // namespace openhouse::installer
