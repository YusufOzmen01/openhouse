// Installing openhouse into SteamVR and taking it out again (Windows and Linux).
//
// The driver goes in one of two ways (InstallMode):
//   Registered  As SteamVR's driver "openhouse" in openhouse's own folder (<data>/driver), which
//               SteamVR is told about with its vrpathreg. Nothing in SteamVR's folder is replaced:
//               its own lighthouse driver stays where it is and is turned off in SteamVR's
//               settings (driver_lighthouse / enable), so a SteamVR update changes nothing.
//   DropIn      In place of SteamVR's lighthouse driver file, which is kept beside it as
//               driver_lighthouse.<ext>.stock whenever the one in place isn't openhouse's (a SteamVR
//               update's newer one replaces an older backup). What Monado and WiVRn load.
// Windows installs Registered. So does Linux for SteamVR alone; where Monado or WiVRn is found (or
// the install page's box for them is ticked) it installs DropIn, the one way openhouse reaches
// them, and for Flatpak Steam too (CanRegister).
// An install of one kind takes the other kind out first. Either way openhouse-overlay (which also
// runs the update check) is registered as an app SteamVR starts with each session (Steam's
// appconfig.json + vrappconfig). Uninstall gives SteamVR its own driver back: switched on again,
// or its file put back unless a SteamVR update already did. Your room and settings are kept.
#pragma once
#include <functional>
#include <string>

#include "registered_driver.hpp"   // InstallMode
#include "system.hpp"

namespace openhouse::installer {

struct SteamVR {
  fs::path root;          // .../steamapps/common/SteamVR ("" when not found)
  bool saved = false;     // the folder the user picked (installer.json), not a default one
};
SteamVR FindSteamVR();
bool IsSteamVRFolder(const fs::path& root);
bool FlatpakSteam(const fs::path& root);  // Linux: Flatpak Steam's SteamVR (FlatpakSteamVR; not fully tested)
void RememberSteamVR(const fs::path& root);  // installer.json, so the next start finds it

struct DriverStatus {
  bool driverFound = false;    // SteamVR's lighthouse driver file is there
  bool openhouse = false;      // SteamVR runs lighthouse devices with openhouse: that file is openhouse's,
                               // or openhouse's own driver is registered and SteamVR's is turned off
  bool registered = false;     // openhouse's driver is in its own folder (in use or not)
  std::string version;         // openhouse's version ("" for one older than the marker)
  long long buildTime = 0;     // when that driver was built (Unix seconds), 0 for one older than the marker
  bool backup = false;         // SteamVR's own driver is kept next to openhouse's in its place
};
DriverStatus ReadStatus(const fs::path& steamvr);

// Which way the driver goes in while nobody picks on the install page (ChooseInstallMode):
// OPENHOUSE_INSTALL_MODE=registered or dropin, else the pick an earlier install was made with (an
// install with either is remembered, so repairs and updates keep it), else Registered, unless
// Monado or WiVRn is found on this computer (Linux), which load the lighthouse driver out of
// SteamVR's folder.
InstallMode WantedInstallMode();
// Linux: what of Monado or WiVRn was found on this computer (FindMonadoOrWivrn), "" for none.
// Always "" on Windows.
const std::string& MonadoOrWivrnHere();
// Whether openhouse can be a driver of its own for that SteamVR. Not for Flatpak Steam's: its
// sandbox sees neither a driver folder outside it nor the list of driver folders edited here, so
// SteamVR's own driver would be turned off with nothing in its stead. There it goes in DropIn.
bool CanRegister(const fs::path& steamvr);

// Linux: how the update check runs under Monado / WiVRn (they don't start SteamVR's apps).
enum class MonadoCheck {
  None,
  Envision,  // Envision plugins (.desktop X-XR-Plugin): the check, and the openhouse window to opt into
  Systemd,   // a systemd user service watching for monado-service / wivrn-server
};
struct InstallOptions {
  InstallMode mode = WantedInstallMode();        // DropIn wherever CanRegister says no
  bool rememberMode = false;                     // `mode` was picked on the install page: repairs and updates keep it
  MonadoCheck monadoCheck = MonadoCheck::None;   // DropIn only
  bool shortcuts = true;   // the apps in the menu; the hidden update check is kept either way
  bool desktop = true;     // Windows: the apps on the desktop too
};
// Both throw std::runtime_error with a message for the user; `log` gets each step.
void InstallDriver(const fs::path& steamvr, const InstallOptions& options, const std::function<void(const std::string&)>& log);
void UninstallDriver(const fs::path& steamvr, const std::function<void(const std::string&)>& log);
// What the last install set up (the default for the next one, so a repair keeps it); with
// none, Envision when it's installed (its config folder), otherwise systemd.
MonadoCheck InstalledMonadoCheck();

// Linux: the udev rule that lets the logged-in user open Valve/HTC lighthouse devices and the
// Doorman Dongle (/etc/udev/rules.d/60-openhouse.rules). Installing or removing it asks for the
// password through pkexec. Always true on Windows.
bool DeviceAccessInstalled();
bool InstallDeviceAccess(std::string* error);
bool RemoveDeviceAccess(std::string* error);

// The package's driver (next to the installer) and its version.
bool PackageHasDriver();

}  // namespace openhouse::installer
