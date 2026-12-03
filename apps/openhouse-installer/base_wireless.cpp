#include "base_wireless.hpp"

#include "common/i18n.hpp"
#include "drives.hpp"

#include <algorithm>

#ifdef _WIN32
#include <windows.h>

#include <memory>
#endif

namespace openhouse::installer {

std::string BaseWirelessSerial(const std::string& input) {
  std::string serial = input;
  for (char& ch : serial) if (ch >= 'a' && ch <= 'z') ch -= 'a' - 'A';
  if (serial.starts_with("LHB-")) serial.erase(0, 4);
  const auto hex = [](char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F'); };
  return serial.size() == 8 && std::all_of(serial.begin(), serial.end(), hex) ? serial : std::string();
}

fs::path BaseWirelessService(const fs::path& steamvr) {
  if (steamvr.empty()) return {};
  const auto exe = steamvr / "tools" / "lighthouse" / "bin" / "win64" / "vivelink.exe";
  std::error_code ec;
  return fs::is_regular_file(exe, ec) ? exe : fs::path();
}

#ifdef _WIN32
namespace {
constexpr auto kCommandPipe = LR"(\\.\pipe\BaseStationFirmwareUpgrade)";
constexpr auto kStatusPipe = LR"(\\.\pipe\BaseStationFirmwareUpgradeStatus)";

struct CloseWinHandle { void operator()(HANDLE h) const { CloseHandle(h); } };
using Handle = std::unique_ptr<void, CloseWinHandle>;

Handle OpenPipe(const wchar_t* name, int waitMs) {
  const auto deadline = GetTickCount64() + waitMs;
  do {
    HANDLE pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (pipe != INVALID_HANDLE_VALUE) {
      Handle result(pipe);
      DWORD mode = PIPE_READMODE_MESSAGE;
      if (SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) return result;
      return {};
    }
    const DWORD error = GetLastError();
    if (!waitMs || (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY)) return {};
    Sleep(100);
  } while (GetTickCount64() < deadline);
  return {};
}

class UpdateLock {
 public:
  UpdateLock() : mutex_(CreateMutexW(nullptr, FALSE, L"Local\\OpenHouseBaseStationUpdate")) {
    if (mutex_) {
      const DWORD status = WaitForSingleObject(mutex_.get(), 0);
      locked_ = status == WAIT_OBJECT_0 || status == WAIT_ABANDONED;
    }
  }
  ~UpdateLock() { if (locked_) ReleaseMutex(mutex_.get()); }
  explicit operator bool() const { return locked_; }

 private:
  Handle mutex_;
  bool locked_ = false;
};

bool StartService(const fs::path& exe) {
  std::wstring cmd = L"\"" + exe.wstring() + L"\" -start";
  STARTUPINFOW startup{sizeof startup};
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                      nullptr, exe.parent_path().c_str(), &startup, &process)) return false;
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return true;
}

bool PipeIo(HANDLE pipe, void* buffer, DWORD size, DWORD& count, bool write, DWORD timeout,
            const std::function<void()>& poll = {}) {
  Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!event) return false;
  OVERLAPPED operation{};
  operation.hEvent = event.get();
  const BOOL done = write ? WriteFile(pipe, buffer, size, &count, &operation)
                          : ReadFile(pipe, buffer, size, &count, &operation);
  if (done) return true;
  if (GetLastError() != ERROR_IO_PENDING) return false;
  const auto finish = [&] {
    CancelIoEx(pipe, &operation);
    // The pipe must finish with this OVERLAPPED and buffer before either goes out of scope.
    return GetOverlappedResult(pipe, &operation, &count, TRUE);
  };
  const auto deadline = GetTickCount64() + timeout;
  try {
    while (GetTickCount64() < deadline) {
      const DWORD result = WaitForSingleObject(event.get(), poll ? 1000 : timeout);
      if (result == WAIT_OBJECT_0) return GetOverlappedResult(pipe, &operation, &count, FALSE);
      if (!poll || result != WAIT_TIMEOUT) break;
      poll();
    }
  } catch (...) {
    finish();
    throw;
  }
  return finish();
}

bool Send(HANDLE pipe, std::string request, DWORD timeout = 3000) {
  DWORD count = 0;
  return PipeIo(pipe, request.data(), DWORD(request.size()), count, true, timeout) && count == request.size();
}

std::string Reply(HANDLE pipe, DWORD timeout, const std::function<void()>& poll = {}) {
  char reply[1024];
  DWORD count = 0;
  if (!PipeIo(pipe, reply, sizeof reply, count, false, timeout, poll)) return {};
  std::string text(reply, count);
  while (!text.empty() && (text.back() == '\0' || text.back() == '\r' || text.back() == '\n')) text.pop_back();
  return text;
}

std::string AnsiPath(const fs::path& path) {
  const std::wstring wide = path.wstring();
  BOOL substituted = FALSE;
  const bool utf8 = GetACP() == CP_UTF8;
  const DWORD flags = utf8 ? WC_ERR_INVALID_CHARS : WC_NO_BEST_FIT_CHARS;
  BOOL* usedDefaultChar = utf8 ? nullptr : &substituted;
  const int length = WideCharToMultiByte(CP_ACP, flags, wide.c_str(), -1, nullptr, 0, nullptr, usedDefaultChar);
  if (length <= 1 || substituted) return {};
  std::string out(size_t(length), '\0');
  if (!WideCharToMultiByte(CP_ACP, flags, wide.c_str(), -1, out.data(), length, nullptr, usedDefaultChar) || substituted) return {};
  out.pop_back();
  return out;
}

struct TempImage {
  fs::path directory, path;
  bool keep = false;
  ~TempImage() {
    if (keep) return;
    std::error_code ec;
    if (!path.empty()) fs::remove(path, ec);
    if (!directory.empty()) fs::remove(directory, ec);
  }
};
}  // namespace
#endif

std::string UpdateBaseWireless(const fs::path& steamvr, const std::string& serial, const std::string& image,
                               const std::function<void(float)>& progress) {
#ifdef _WIN32
  const std::string id = BaseWirelessSerial(serial);
  if (id.empty()) return TR("Enter the eight-digit serial number from the base station label.");
  if (const std::string error = CheckBaseStationImage(image); !error.empty()) return error;
  const fs::path exe = BaseWirelessService(steamvr);
  if (exe.empty()) return TR("SteamVR's HTC Bluetooth service was not found.");
  const UpdateLock lock;
  if (!lock) return TR("A wireless base station update is already running.");

  // HTC's firmware service handles one command per connection. If it is busy, leave that update alone.
  Handle probe = OpenPipe(kCommandPipe, 0);
  if (!probe) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND && StartService(exe)) probe = OpenPipe(kCommandPipe, 15000);
  }
  if (!probe) return TR("Can't connect to the HTC Bluetooth service. Check that the VIVE Link Box is powered and connected by USB.");
  const std::string version = Send(probe.get(), "CMD=BASE_STATION_BS_BLE_VERSION " + id) ? Reply(probe.get(), 18000) : std::string();
  probe.reset();
  if (version != "211") return TR("Base station unavailable or not running HTC Bluetooth firmware 2.11. Check the serial number and power.");

  std::error_code ec;
  const auto temp = fs::temp_directory_path(ec);
  if (ec) return TR("Couldn't prepare the firmware file.");
  const auto directory = temp / ("openhouse-bs-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
  if (!fs::create_directory(directory, ec)) return TR("Couldn't prepare the firmware file.");
  // The HTC service takes the MCU version from the first dash in the filename. lhbs reports 436.
  TempImage staged{directory, directory / "lhbs-436.bin"};
  const std::string path = AnsiPath(staged.path);
  if (path.empty() || path.find_first_of("\r\n") != std::string::npos || path.size() > 900 || !WriteFileAtomic(staged.path, image))
    return TR("Couldn't prepare the firmware file.");

  Handle command = OpenPipe(kCommandPipe, 3000);
  if (!command) return TR("The HTC Bluetooth service is busy or disconnected.");
  const auto uncertain = [] {
    return TR("The update result is unknown. Keep the base station powered, wait for it to restart, and check tracking before retrying.");
  };
  staged.keep = true;
  if (!Send(command.get(), "CMD=BASE_STATION_BS_MCU_FOTA " + id + " " + path)) return uncertain();
  progress(0.f);
  const std::string result = Reply(command.get(), 300000, [&] {
    Handle status = OpenPipe(kStatusPipe, 0);
    if (!status || !Send(status.get(), "VRBS", 250)) return;
    char response[4];
    DWORD size = 0;
    if (PipeIo(status.get(), response, sizeof response, size, false, 250) && size == sizeof response &&
        response[0] == 'V' && response[1] == 'R' && uint8_t(response[3]) <= 100)
      progress(uint8_t(response[3]) / 100.f);
  });
  if (result == "1") { staged.keep = false; progress(1.f); return {}; }
  if (result == "0") {
    staged.keep = false;
    return TR("The HTC service reported a failed update. Check the base station. Use USB recovery if it no longer starts.");
  }
  return uncertain();
#else
  (void)steamvr; (void)serial; (void)image; (void)progress;
  return TR("Wireless base station updates are available on Windows.");
#endif
}

}  // namespace openhouse::installer
