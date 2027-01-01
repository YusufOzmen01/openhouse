// How this driver is installed, told from its own file's name: the same library serves both.
//
//   driver_lighthouse   In SteamVR's drivers/lighthouse, in place of SteamVR's own driver (the
//                       drop-in; what Monado and WiVRn load). The installer keeps SteamVR's file
//                       beside it as driver_lighthouse.*.stock.
//   driver_openhouse    In a folder of its own that SteamVR is told about (vrpathreg adddriver),
//                       as the driver "openhouse". Nothing of SteamVR's is replaced: its own
//                       lighthouse driver stays where it is, turned off in SteamVR's settings
//                       (driver_lighthouse.enable), and is loaded from there for a headset's
//                       display (stock_hmd.hpp). While that driver is on, this one stays out of
//                       its way (StockDriverOn).
#pragma once

#include <filesystem>

#include <openvr_driver.h>

namespace lh::openvr {

// This driver's own library file; empty if it can't be told.
std::filesystem::path DriverFile();

// Installed as the driver "openhouse", registered with SteamVR.
bool RegisteredDriver();

// That driver's folder (driver.vrdrivermanifest, resources, bin/<platform>/driver_openhouse): what
// "{openhouse}/..." in a resource path stands for.
std::filesystem::path RegisteredDriverFolder();

// The driver whose resources hold the icons openhouse adds: its own when registered, SteamVR's
// lighthouse driver's when in its place ("{openhouse}", "{lighthouse}").
const char* OwnIconRoot();

// Whether SteamVR runs its own lighthouse driver this session (driver_lighthouse / enable, read
// when vrserver starts): the two would claim the same dongles and devices. Off only when SteamVR
// says so and its settings file, where it can be read, doesn't say otherwise; a setting SteamVR has
// no answer for counts as on, which is what SteamVR makes of a missing one.
bool StockDriverOn(vr::IVRSettings* settings);

}  // namespace lh::openvr
