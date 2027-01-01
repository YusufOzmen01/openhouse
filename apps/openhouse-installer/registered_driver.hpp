// openhouse as SteamVR's driver "openhouse" (src/platform/platform.hpp): its folder, its place among
// the driver folders SteamVR loads (openvrpaths.vrpath, through SteamVR's vrpathreg), and SteamVR's
// switches for the two lighthouse drivers (steamvr.vrsettings). The steps of an install and an
// uninstall (driver_install.hpp) that put nothing into SteamVR's own folder, and, built on them,
// what an install of either kind and an uninstall do with the driver's files (the rest of them,
// the apps and shortcuts, is driver_install.cpp's).
#pragma once
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "system.hpp"

namespace openhouse::installer {

using LogLine = std::function<void(const std::string&)>;

// The two ways the driver goes in (driver_install.hpp).
enum class InstallMode { Registered, DropIn };

// Monado and WiVRn (Linux) load the lighthouse driver file out of SteamVR's folder and know nothing of
// SteamVR's other drivers: openhouse reaches them only in that file's place (DropIn). SteamVR alone
// gets it as a driver of its own (Registered). Which of the two a computer is can only be guessed
// from what is on it, so the install page asks, and this is what its box starts at.
//
// Where they're looked for: everything the look-up reads, so that a test can give it folders of its own.
struct XrSearch {
  std::vector<fs::path> programs;   // PATH's folders
  fs::path config;                  // $XDG_CONFIG_HOME, else ~/.config
  fs::path data;                    // $XDG_DATA_HOME, else ~/.local/share
  std::vector<fs::path> flatpak;    // where Flatpak has its apps (this user's, the computer's) and what each keeps
};
XrSearch HostXrSearch();   // this computer's
// What of Monado, WiVRn or Envision is there, "" for none: one of their programs on PATH
// (monado-service, wivrn-server, wivrn-dashboard, envision), a settings or data folder of theirs
// (envision, wivrn, monado), WiVRn's Flatpak (io.github.wivrn.wivrn: it sees SteamVR's folder once
// its owner lets it, so it counts like any other), or the active OpenXR runtime being one of them.
// The first found, by its path.
std::string FindMonadoOrWivrn(const XrSearch& where);

// The way OPENHOUSE_INSTALL_MODE and the installer's settings name: "registered" or "dropin" (also
// "drop-in"), in any letter case. Nothing for anything else, which is taken as if nothing were said.
std::optional<InstallMode> NamedInstallMode(const std::string& name);
// Which way the driver goes in while nobody picks on the install page: `asked` (OPENHOUSE_INSTALL_MODE),
// else `saved` (the pick an earlier install was made with), else Registered unless `monadoOrWivrn`
// (FindMonadoOrWivrn) found one of them.
InstallMode ChooseInstallMode(const std::string& asked, const std::string& saved, const std::string& monadoOrWivrn);

// openvrpaths.vrpath: where SteamVR is, and the driver folders it loads besides its own.
fs::path VrPathFile();

// Whether that SteamVR is Flatpak Steam's (Linux): it is in Flatpak Steam's own folder, or in a Steam
// library elsewhere (on another disk) that Flatpak Steam's openvrpaths.vrpath names as its SteamVR and
// this user's own (`vrpaths`, VrPathFile()) doesn't. `home` is the user's home folder.
bool FlatpakSteamVR(const fs::path& steamvr, const fs::path& home, const fs::path& vrpaths);

struct RegisteredDriver {
  fs::path folder;      // what SteamVR is told about: <data>/driver
  fs::path directory;   // folder/bin/<platform>
  fs::path file;        // directory/driver_openhouse.<ext>
  fs::path vrpaths;     // VrPathFile()
  fs::path settings;    // steamvr.vrsettings in SteamVR's config folder
  fs::path vrpathreg;   // SteamVR's own tool for vrpaths
};
RegisteredDriver RegisteredDriverPaths(const fs::path& steamvr, const fs::path& data, const fs::path& config);

// What SteamVR is set to do with it.
struct RegisteredState {
  bool listed = false;      // the folder is among SteamVR's driver folders
  bool stockOn = true;      // SteamVR's own lighthouse driver is on: openhouse's stays out of its way
  bool turnedOff = false;   // openhouse's driver is turned off, or SteamVR's safe mode blocked it
  bool InUse() const { return listed && !stockOn && !turnedOff; }
};
RegisteredState ReadRegisteredState(const RegisteredDriver& d);

// Each throws std::runtime_error with a message for the user.

// The folder SteamVR loads: its manifest and default settings (resources/driver), and `library`
// (the package's driver) under the name SteamVR looks for, with `libraries` beside it (Linux: the
// package's lh-libs).
void WriteDriverFolder(const RegisteredDriver& d, const fs::path& library, const fs::path& libraries);
void RemoveDriverFolder(const RegisteredDriver& d);

// Into SteamVR's driver folders (any other folder with a driver named "openhouse" goes out of them:
// SteamVR loads only the first it finds), and out again.
// Adding one has a side effect: SteamVR's vrpathreg then tells SteamVR of the new driver (it opens
// vrmonitor://driverinstalled), and that opens SteamVR when it isn't running and no headset is plugged
// in. So whatever SteamVR reads when it starts has to be in place before a driver is registered.
void RegisterDriver(const RegisteredDriver& d, const LogLine& log);
void UnregisterDriver(const RegisteredDriver& d, const LogLine& log);

// SteamVR's own lighthouse driver off and openhouse's on (`openhouse`), or both back as SteamVR
// has them by default. SteamVR reads this when it starts, and writes the file itself while it runs.
void SwitchDrivers(const RegisteredDriver& d, bool openhouse, const LogLine& log);

// The driver's files of an install, of either kind.
struct DriverFiles {
  fs::path steamvr;     // SteamVR's folder
  fs::path directory;   // its lighthouse driver's: drivers/lighthouse/bin/<platform>
  fs::path target;      // SteamVR's lighthouse driver file there, or openhouse's in its place
  fs::path backup;      // SteamVR's own, kept beside openhouse's in its place (<target>.stock)
  RegisteredDriver registered;   // openhouse as a driver of its own, in its own folder
};

// The three below move between "SteamVR's own driver", "openhouse in its place" and "openhouse
// beside it" from whichever of them they find. `library` is the package's driver, `libraries` its
// lh-libs folder (Linux). Each is ordered so that a step that fails (it throws, with a message for
// the user) leaves SteamVR with one lighthouse driver that works, and never without a good copy of
// its own.

// openhouse as SteamVR's driver "openhouse" in its own folder, SteamVR's own lighthouse driver
// turned off in SteamVR's settings. Nothing of SteamVR's is replaced, and an install of the other
// kind is undone: SteamVR's driver file goes back in its place.
// In two steps, as registering the driver can open SteamVR (RegisterDriver). Prepare writes the
// driver's folder, which nothing loads until it is registered (an update's new driver is in use from
// here on). Activate does the rest, and comes last of all an install writes for SteamVR: its own
// driver file back, its switches, then its list of driver folders. InstallRegisteredDriver is one
// after the other.
void PrepareRegisteredDriver(const DriverFiles& f, const fs::path& library, const fs::path& libraries, const LogLine& log);
void ActivateRegisteredDriver(const DriverFiles& f, const LogLine& log);
void InstallRegisteredDriver(const DriverFiles& f, const fs::path& library, const fs::path& libraries, const LogLine& log);
// openhouse in the place of SteamVR's lighthouse driver file, SteamVR's own kept beside it as
// .stock. An install of the other kind is undone: SteamVR's switches back, openhouse's own folder
// unregistered and removed.
void InstallDropInDriver(const DriverFiles& f, const fs::path& library, const fs::path& libraries, const LogLine& log);
// SteamVR as it was before either: its own driver in its place and turned on, openhouse's
// unregistered and gone.
void UninstallDriverFiles(const DriverFiles& f, const LogLine& log);

}  // namespace openhouse::installer
