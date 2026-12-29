// Platform services shared by transport, runtime and the OpenVR wrapper.
#pragma once
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <vector>
#include <iterator>
#include <fstream>
#include <string>
#include <system_error>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#endif

namespace lh::platform {
#ifdef _WIN32
// UTF-16 <-> UTF-8: every path openhouse keeps as a std::string is UTF-8.
inline std::string ToUtf8(const std::wstring& wide) {
  if (wide.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), nullptr, 0, nullptr, nullptr);
  std::string out(n > 0 ? n : 0, '\0');
  if (n > 0) WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), out.data(), n, nullptr, nullptr);
  return out;
}
inline std::wstring ToWide(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
  return w;
}
#endif
// A UTF-8 path string as a filesystem path. Open files through this, not a std::string:
// on Windows a std::string open goes through the ANSI code page, which can't name a folder
// like C:\Users\Mattéo.
inline std::filesystem::path FsPath(const std::string& utf8) {
  return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()),
                                             reinterpret_cast<const char8_t*>(utf8.data()) + utf8.size()));
}
// A filesystem path as UTF-8. Never path.string(): with MinGW's libstdc++ that converts through
// the C locale and throws on any non-ASCII character (a user folder like C:\Users\かもりー).
inline std::string PathUtf8(const std::filesystem::path& path) {
  const std::u8string u = path.u8string();
  return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}
// An environment variable, UTF-8. On Windows getenv gives the ANSI code page: a user name
// like "Mattéo" came out as bytes no std::filesystem::path could convert, and the throw
// took vrserver down at start.
inline std::string Env(const char* key) {
#ifdef _WIN32
  std::wstring wideKey(key, key + std::char_traits<char>::length(key));
  if (const wchar_t* value = _wgetenv(wideKey.c_str())) return ToUtf8(value);
  return "";
#else
  const char* value = std::getenv(key);
  return value ? value : "";
#endif
}
inline unsigned long ProcessId() {
#ifdef _WIN32
  return GetCurrentProcessId();
#else
  return static_cast<unsigned long>(getpid());
#endif
}
inline std::string Home() {
#ifdef _WIN32
  if (auto home = Env("USERPROFILE"); !home.empty()) return home;
#endif
  if (auto home = Env("HOME"); !home.empty()) return home;
  return ".";
}
inline std::string ConfigDirectory() {
#ifdef _WIN32
  if (auto dir = Env("APPDATA"); !dir.empty()) return dir + "/lh";
  return Home() + "/AppData/Roaming/lh";
#else
  auto dir = Env("XDG_CONFIG_HOME");
  return (dir.empty() ? Home() + "/.config" : dir) + "/lh";
#endif
}
inline std::string SteamRoot() {
  if (auto root = Env("LH_STEAM_ROOT"); !root.empty()) return root;
#ifdef _WIN32
  // Steam's per-user key knows nonstandard install locations too.
  wchar_t value[32768]{};
  DWORD bytes = sizeof(value);
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath",
                   RRF_RT_REG_SZ, nullptr, value, &bytes) == ERROR_SUCCESS && *value)
    return ToUtf8(value);
  auto dir = Env("ProgramFiles(x86)");
  return (dir.empty() ? "C:/Program Files (x86)" : dir) + "/Steam";
#else
  const auto modern = Home() + "/.local/share/Steam";
  if (std::filesystem::exists(FsPath(modern))) return modern;
  return Home() + "/.steam/steam";
#endif
}
inline std::string SteamConfigDirectory() {
  if (auto dir = Env("LH_STEAM_CONFIG_DIR"); !dir.empty()) return dir;
  return SteamRoot() + "/config/lighthouse";
}
// openhouse's own data (recordings, the installer's files): %LOCALAPPDATA%\openhouse,
// ~/.local/share/openhouse.
inline std::string DataDirectory() {
#ifdef _WIN32
  auto dir = Env("LOCALAPPDATA");
  return (dir.empty() ? Home() + "/AppData/Local" : dir) + "/openhouse";
#else
  auto dir = Env("XDG_DATA_HOME");
  return (dir.empty() ? Home() + "/.local/share" : dir) + "/openhouse";
#endif
}
// SteamVR's own record of where it is installed: openvrpaths.vrpath, "runtime" (a list,
// SteamVR first; other OpenVR runtimes such as xrizer may follow). Works for any Steam
// library and for a driver installed outside SteamVR's folder.
inline std::string OpenVRPathsFile() {
#ifdef _WIN32
  auto dir = Env("LOCALAPPDATA");
  return (dir.empty() ? Home() + "/AppData/Local" : dir) + "/openvr/openvrpaths.vrpath";
#else
  auto dir = Env("XDG_CONFIG_HOME");
  return (dir.empty() ? Home() + "/.config" : dir) + "/openvr/openvrpaths.vrpath";
#endif
}
// The quoted strings of a top-level JSON array `key` (JSON escapes undone). Enough for
// openvrpaths.vrpath, which SteamVR writes; not a general JSON parser.
inline std::vector<std::string> JsonStringList(const std::string& text, const std::string& key) {
  std::vector<std::string> out;
  auto at = text.find("\"" + key + "\"");
  if (at == std::string::npos) return out;
  at = text.find_first_of("[n", at + key.size() + 2);  // the list, or null
  if (at == std::string::npos || text[at] != '[') return out;
  for (size_t i = at + 1; i < text.size() && text[i] != ']'; ++i) {
    if (text[i] != '"') continue;
    std::string value;
    for (++i; i < text.size() && text[i] != '"'; ++i) {
      if (text[i] == '\\' && i + 1 < text.size()) ++i;
      value += text[i];
    }
    out.push_back(value);
  }
  return out;
}
inline std::string SteamVRFromOpenVRPaths() {
  std::ifstream in(FsPath(OpenVRPathsFile()), std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::error_code ec;
  for (const auto& dir : JsonStringList(text, "runtime"))
    if (std::filesystem::exists(FsPath(dir) / "drivers/lighthouse", ec)) return dir;
  return {};
}
// The values of every "key" "value" pair named `key` in Valve's KeyValues text (Steam's
// libraryfolders.vdf): quoted strings, "key" { ... } blocks, // comments, \\ and \" escapes.
// Not a general parser; malformed text just yields what came before it.
inline std::vector<std::string> VdfValuesOfKey(const std::string& text, const std::string& key) {
  std::vector<std::string> out;
  std::string lastKey;
  bool wantValue = false;  // the last string was a key: the next one is its value
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
      while (i < text.size() && text[i] != '\n') ++i;
    } else if (c == '{' || c == '}') {
      wantValue = false;  // that key opened a block: it has no value
    } else if (c == '"') {
      std::string s;
      for (++i; i < text.size() && text[i] != '"'; ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
          ++i;
          s += text[i] == 'n' ? '\n' : text[i] == 't' ? '\t' : text[i];
        } else {
          s += text[i];
        }
      }
      if (wantValue) {
        if (lastKey == key) out.push_back(s);
        wantValue = false;
      } else {
        lastKey = std::move(s);
        wantValue = true;
      }
    }
  }
  return out;
}
// SteamVR in any Steam library of a libraryfolders.vdf: each library's "path" is asked directly
// whether it holds SteamVR, rather than trusting the file's "apps" list (stale after moves).
inline std::string SteamVRFromLibraryFoldersText(const std::string& text) {
  std::error_code ec;
  for (const auto& library : VdfValuesOfKey(text, "path")) {
    const auto dir = FsPath(library) / "steamapps/common/SteamVR";
    if (std::filesystem::exists(dir / "drivers/lighthouse", ec)) return PathUtf8(dir);
  }
  return {};
}
inline std::string SteamVRFromLibraryFolders() {
  std::ifstream in(SteamRoot() + "/steamapps/libraryfolders.vdf", std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return SteamVRFromLibraryFoldersText(text);
}
inline std::string SteamVRDirectory() {
  if (auto dir = Env("STEAMVR_PATH"); !dir.empty()) return dir;
  if (auto dir = SteamVRFromOpenVRPaths(); !dir.empty()) return dir;
#ifdef _WIN32
  // Installed module path also handles SteamVR in another Steam library.
  HMODULE module = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                        reinterpret_cast<LPCWSTR>(&SteamVRDirectory), &module)) {
    wchar_t buffer[32768];
    const DWORD n = GetModuleFileNameW(module, buffer, DWORD(std::size(buffer)));
    if (n && n < std::size(buffer)) {
      auto dir = std::filesystem::path(buffer).parent_path();
      for (int i = 0; i < 4; ++i) dir = dir.parent_path();
      if (std::filesystem::exists(dir / "drivers/indexcontroller/resources")) return PathUtf8(dir);
    }
  }
#endif
  if (auto dir = SteamVRFromLibraryFolders(); !dir.empty()) return dir;
  return SteamRoot() + "/steamapps/common/SteamVR";  // last-resort guess: the default library
}
// Whether a file is openhouse's own driver: it carries the line it logs on start (the installers
// and openhouse-check test the same string).
inline bool IsOpenhouseDriver(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return bytes.find("liblh session started") != std::string::npos;
}
// SteamVR's own lighthouse driver, for the headset's display, when it isn't beside openhouse:
// the installer's ".stock" copy if there is one, else the installed driver unless it is ours
// (an openhouse installed into SteamVR without a backup must not load itself). Empty if none.
// steamvr and the result are UTF-8 (FsPath in, PathUtf8 out).
inline std::string FindStockDriver(const std::string& steamvr) {
#ifdef _WIN32
  const auto dir = FsPath(steamvr) / "drivers/lighthouse/bin/win64";
  const char *stock = "driver_lighthouse.dll.stock", *original = "driver_lighthouse.dll";
#else
  const auto dir = FsPath(steamvr) / "drivers/lighthouse/bin/linux64";
  const char *stock = "driver_lighthouse.so.stock", *original = "driver_lighthouse.so";
#endif
  std::error_code ec;
  if (std::filesystem::exists(dir / stock, ec)) return PathUtf8(dir / stock);
  if (!std::filesystem::exists(dir / original, ec) || IsOpenhouseDriver(dir / original)) return {};
  return PathUtf8(dir / original);
}
// std::filesystem::rename doesn't replace an existing destination on Windows.
// Never delete the old valid file before installing the new one.
inline void ReplaceFile(const std::filesystem::path& source, const std::filesystem::path& destination) {
#ifdef _WIN32
  if (!MoveFileExW(source.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    throw std::system_error(int(GetLastError()), std::system_category(), "replacing " + PathUtf8(destination));
#else
  std::filesystem::rename(source, destination);
#endif
}

// ReplaceFile, only while `destination` is still there: false (and `source` left) when it's gone. A deletion can't slip
// in between. Linux swaps the two files in one step, where the file system can. Windows has no such call (ReplaceFileW
// brings back a file deleted while it runs), so there `destination` is held open, which refuses a deletion, and written
// over where it is. Its first byte is zero until the rest is on the disk: after a crash halfway it's no valid text, and
// `source` is still there, whole.
inline bool ReplaceExistingFile(const std::filesystem::path& source, const std::filesystem::path& destination) {
#ifdef _WIN32
  struct File {
    HANDLE handle;
    ~File() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
  };
  const auto check = [&](bool ok) {
    if (!ok) throw std::system_error(int(GetLastError()), std::system_category(), "replacing " + PathUtf8(destination));
  };
  std::vector<char> text;
  {
    const File in{CreateFileW(source.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)};
    check(in.handle != INVALID_HANDLE_VALUE);
    LARGE_INTEGER size;
    check(GetFileSizeEx(in.handle, &size));
    text.resize(size_t(size.QuadPart));
    DWORD n = 0;
    check(ReadFile(in.handle, text.data(), DWORD(text.size()), &n, nullptr) && FlushFileBuffers(in.handle));
    if (n != text.size()) throw std::runtime_error("reading " + PathUtf8(source) + ": cut short");
  }
  {
    const File out{CreateFileW(destination.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (out.handle == INVALID_HANDLE_VALUE && (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND)) return false;
    check(out.handle != INVALID_HANDLE_VALUE);
    const auto resize = [&](LONGLONG to) {
      LARGE_INTEGER at;
      at.QuadPart = to;
      return SetFilePointerEx(out.handle, at, nullptr, FILE_BEGIN) && SetEndOfFile(out.handle);
    };
    const auto write = [&](size_t at, const char* data, size_t size) {
      LARGE_INTEGER to;
      to.QuadPart = LONGLONG(at);
      DWORD n = 0;
      check(SetFilePointerEx(out.handle, to, nullptr, FILE_BEGIN) && WriteFile(out.handle, data, DWORD(size), &n, nullptr) &&
            FlushFileBuffers(out.handle));
    };
    LARGE_INTEGER before;
    check(GetFileSizeEx(out.handle, &before));
    // The room it needs first: with the disk full, what's there stays as it was.
    if (LONGLONG(text.size()) > before.QuadPart) check(resize(LONGLONG(text.size())));
    if (!text.empty()) {
      write(0, "", 1);
      write(1, text.data() + 1, text.size() - 1);
    }
    check(resize(LONGLONG(text.size())));
    if (!text.empty()) write(0, text.data(), 1);
  }
  DeleteFileW(source.c_str());
  return true;
#else
#if defined(__linux__) && defined(SYS_renameat2)
  constexpr unsigned kExchange = 2;   // RENAME_EXCHANGE: both have to be there
  if (syscall(SYS_renameat2, AT_FDCWD, source.c_str(), AT_FDCWD, destination.c_str(), kExchange) == 0) {
    std::error_code ec;
    std::filesystem::remove(source, ec);   // the old one now
    return true;
  }
  // ENOENT, or a kernel or file system without it: as below.
#endif
  if (std::error_code ec; !std::filesystem::exists(destination, ec) && !ec) return false;
  std::filesystem::rename(source, destination);
  return true;
#endif
}
// A short sleep that lasts about as long as asked. Windows rounds sleep_for up to its
// timer tick (15.6 ms unless some process raised the resolution), which held the driver
// loop and USB reads to ~64 passes per second; a high-resolution waitable timer doesn't.
inline void SleepFor(std::chrono::microseconds duration) {
#ifdef _WIN32
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
  thread_local HANDLE timer =
      CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  if (timer) {
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(duration.count()) * 10;  // relative, 100 ns units
    if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
      WaitForSingleObject(timer, INFINITE);
      return;
    }
  }
#endif
  std::this_thread::sleep_for(duration);
}
inline bool VrserverRunning() {
#ifdef _WIN32
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return false;
  PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry);
  bool found = false;
  if (Process32FirstW(snapshot, &entry)) do {
    if (_wcsicmp(entry.szExeFile, L"vrserver.exe") == 0) { found = true; break; }
  } while (Process32NextW(snapshot, &entry));
  CloseHandle(snapshot);
  return found;
#else
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator("/proc", error)) {
    if (!entry.is_directory(error)) continue;
    // Name from the executable symlink avoids parsing /proc text with extra includes.
    const auto exe = std::filesystem::read_symlink(entry.path() / "exe", error);
    if (!error && exe.filename() == "vrserver") return true;
    error.clear();
  }
  return false;
#endif
}
// The Watchman dongles' device-info requests (ff 83: a set, then gets) from two processes at
// once wedge the dongles: SteamVR's watchdog (in Steam) and the driver starting in vrserver each
// take this lock around them. Per user session. Held by this object until destroyed or Release().
class DongleQueryLock {
 public:
  DongleQueryLock() = default;
  DongleQueryLock(const DongleQueryLock&) = delete;
  DongleQueryLock& operator=(const DongleQueryLock&) = delete;
  ~DongleQueryLock() { Release(); }
  // Waits up to `timeout`; false when the other side still holds it (it's then not taken).
  bool Acquire(std::chrono::milliseconds timeout) {
    Release();
#ifdef _WIN32
    handle_ = CreateMutexW(nullptr, FALSE, L"Local\\openhouse-dongle-query");
    if (!handle_) return false;
    const DWORD r = WaitForSingleObject(handle_, static_cast<DWORD>(timeout.count()));
    if (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED) { held_ = true; return true; }
    CloseHandle(handle_);
    handle_ = nullptr;
    return false;
#else
    std::string dir = Env("XDG_RUNTIME_DIR");
    if (dir.empty()) dir = "/tmp";
    fd_ = ::open((dir + "/openhouse-dongle-query.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd_ < 0) return false;
    const auto until = std::chrono::steady_clock::now() + timeout;
    for (;;) {
      if (flock(fd_, LOCK_EX | LOCK_NB) == 0) { held_ = true; return true; }
      if (std::chrono::steady_clock::now() >= until) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ::close(fd_);
    fd_ = -1;
    return false;
#endif
  }
  void Release() {
#ifdef _WIN32
    if (handle_) {
      if (held_) ReleaseMutex(handle_);
      CloseHandle(handle_);
      handle_ = nullptr;
    }
#else
    if (fd_ >= 0) {
      ::close(fd_);   // drops the flock
      fd_ = -1;
    }
#endif
    held_ = false;
  }

 private:
  bool held_ = false;
#ifdef _WIN32
  HANDLE handle_ = nullptr;
#else
  int fd_ = -1;
#endif
};
}
