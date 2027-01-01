#include "install_mode.hpp"

#include "platform/platform.hpp"
#include "platform/steamvr_config.hpp"

#include <iterator>
#include <string>

#ifndef _WIN32
#include <dlfcn.h>
#endif

namespace lh::openvr {

std::filesystem::path DriverFile() {
#ifdef _WIN32
  HMODULE self = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(&DriverFile), &self))
    return {};
  wchar_t name[32768];
  const DWORD n = GetModuleFileNameW(self, name, DWORD(std::size(name)));
  if (n == 0 || n >= std::size(name)) return {};
  return std::filesystem::path(std::wstring(name, n));
#else
  Dl_info info{};
  if (!dladdr(reinterpret_cast<void*>(&DriverFile), &info) || !info.dli_fname) return {};
  return std::filesystem::path(info.dli_fname);
#endif
}

bool RegisteredDriver() {
  static const bool registered = lh::platform::IsRegisteredDriverFile(DriverFile());
  return registered;
}

std::filesystem::path RegisteredDriverFolder() {
  return DriverFile().parent_path().parent_path().parent_path();  // <folder>/bin/<platform>/<file>
}

const char* OwnIconRoot() { return RegisteredDriver() ? "{openhouse}" : "{lighthouse}"; }

bool StockDriverOn(vr::IVRSettings* settings) {
  if (!settings) return true;
  vr::EVRSettingsError error = vr::VRSettingsError_None;
  const bool on = settings->GetBool(lh::steamvr::kStockSection, vr::k_pch_Driver_Enable_Bool, &error);
  if (error != vr::VRSettingsError_None || on) return true;
  // Off, SteamVR says. Its GetBool also answers false, with no error, for a key it has no default
  // for, so the file it read the setting from is asked as well, and both must say off: running
  // beside SteamVR's own driver is the one thing that must not happen. A file that can't be read,
  // or has nothing in it (SteamVR is writing it), has nothing to add.
  std::string text;
  if (!lh::steamvr::ReadText(lh::steamvr::SettingsFile(), &text) || lh::steamvr::Blank(text)) return false;
  const auto switches = lh::steamvr::ReadDriverSwitches(text);
  return switches && switches->stock;
}

}  // namespace lh::openvr
