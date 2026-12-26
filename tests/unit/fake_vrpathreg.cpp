// Stands in for SteamVR's vrpathreg in test_registered_driver.cpp: `adddriver DIR` and
// `removedriver DIR` on the file VR_PATHREG_OVERRIDE names, as the real one does with a plain
// path. Each call is noted in <that file>.calls ("adddriver|DIR"). With FAKE_VRPATHREG=idle it
// notes the call and leaves the file as it is, reporting nothing, like the real one.
// The real one also opens SteamVR when it adds a driver. What a SteamVR starting at that moment
// would find is kept for the test: the files FAKE_VRPATHREG_SEES names ("A|B"), as they are then,
// copied to <that file>.seen.0, .seen.1 (none for a file that isn't there). And with
// FAKE_VRPATHREG_STAYS=N it leaves a program running for N seconds that has everything this one
// has open, its output included, as a SteamVR started that way would.
#include "platform/steamvr_config.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {
void LeaveRunning(int seconds) {
#ifdef _WIN32
  // Not a copy of this program, and not started in its folder: the test removes that folder.
  std::wstring command = L"cmd.exe /c ping -n " + std::to_wstring(seconds + 1) + L" 127.0.0.1 >NUL";
  wchar_t elsewhere[MAX_PATH] = L"";
  GetSystemDirectoryW(elsewhere, MAX_PATH);
  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, elsewhere[0] ? elsewhere : nullptr, &si, &pi)) {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
#else
  if (fork() == 0) {
    sleep(static_cast<unsigned>(seconds));
    _exit(0);
  }
#endif
}
}  // namespace

int main(int argc, char** argv) {
  const std::string file = lh::platform::OpenVRPathsFile();
  std::ofstream(lh::platform::FsPath(file + ".calls"), std::ios::app | std::ios::binary)
      << (argc > 1 ? argv[1] : "") << '|' << (argc > 2 ? argv[2] : "") << '\n';
  if (argc > 1 && std::string(argv[1]) == "adddriver") {
    const std::string sees = lh::platform::Env("FAKE_VRPATHREG_SEES");
    for (size_t at = 0, n = 0; at < sees.size(); ++n) {
      const size_t end = std::min(sees.find('|', at), sees.size());
      std::string bytes;
      if (lh::steamvr::ReadText(sees.substr(at, end - at), &bytes))
        std::ofstream(lh::platform::FsPath(file + ".seen." + std::to_string(n)), std::ios::binary | std::ios::trunc) << bytes;
      at = end + 1;
    }
    if (const int stays = std::atoi(lh::platform::Env("FAKE_VRPATHREG_STAYS").c_str()); stays > 0) LeaveRunning(stays);
  }
  if (argc < 3 || lh::platform::Env("FAKE_VRPATHREG") == "idle") return 0;
  const std::string command = argv[1];
  if (command != "adddriver" && command != "removedriver") return 1;
  std::string text;
  if (!lh::steamvr::ReadText(file, &text)) text = "{}";
  const auto changed = lh::steamvr::WithExternalDriver(text, argv[2], command == "adddriver");
  if (!changed) return 1;
  std::ofstream(lh::platform::FsPath(file), std::ios::binary | std::ios::trunc) << *changed;
  return 0;
}
