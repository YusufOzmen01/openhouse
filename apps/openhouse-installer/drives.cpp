#include "drives.hpp"
#include "common/i18n.hpp"
#include "common/nordic_dfu.hpp"
#include "common/slimevr_flash.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdlib>
#endif

namespace openhouse::installer {
namespace {

constexpr const char* kBaseLabel = "CRP DISABLD";
constexpr size_t kBaseFlash = 131072;

#ifdef _WIN32
std::vector<Drive> AllDrives() {
  std::vector<Drive> out;
  const DWORD mask = GetLogicalDrives();
  for (int i = 2; i < 26; ++i) {  // from C:, skipping floppies
    if (!(mask & (1u << i))) continue;
    wchar_t root[] = {wchar_t(L'A' + i), L':', L'\\', 0};
    const UINT type = GetDriveTypeW(root);
    if (type != DRIVE_REMOVABLE && type != DRIVE_FIXED) continue;
    Drive d;
    d.mount = root;
    d.name = std::string(1, char('A' + i)) + ":";
    out.push_back(d);
  }
  return out;
}
std::string Label(const Drive& d) {
  wchar_t label[MAX_PATH + 1]{};
  if (!GetVolumeInformationW(d.mount.c_str(), label, MAX_PATH, nullptr, nullptr, nullptr, nullptr, 0)) return {};
  return Utf8(fs::path(label));
}
#else
// /proc/mounts escapes spaces as \040.
std::string Unescape(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\\' && i + 3 < s.size()) {
      out += char(std::strtol(s.substr(i + 1, 3).c_str(), nullptr, 8));
      i += 3;
    } else {
      out += s[i];
    }
  }
  return out;
}
std::vector<Drive> MountedDrives() {
  std::vector<Drive> out;
  std::string text;
  if (!ReadFile("/proc/mounts", &text)) return out;
  std::istringstream in(text);
  std::string device, mount, rest;
  while (in >> device >> mount && std::getline(in, rest)) {
    if (device.rfind("/dev/", 0) != 0) continue;
    Drive d;
    d.device = device;
    d.mount = Unescape(mount);
    d.name = device.substr(5);
    out.push_back(d);
  }
  return out;
}
std::string Mount(const std::string& device) {
  std::string where;
  RunProcess({"udisksctl", "mount", "--no-user-interaction", "-b", device}, [&](const std::string& l) {
    // "Mounted /dev/sdb at /run/media/user/LABEL"
    const size_t at = l.find(" at ");
    if (at != std::string::npos) {
      where = l.substr(at + 4);
      while (!where.empty() && (where.back() == '.' || where.back() == ' ')) where.pop_back();
    }
  });
  return where;
}
// Small removable USB disks not mounted yet: a base station or a dongle in its bootloader.
// Only those are mounted, never a user's other disks.
void MountSmallRemovables() {
  if (!HaveProgram("udisksctl")) return;
  std::vector<std::string> mounted;
  for (const auto& d : MountedDrives()) mounted.push_back(d.device);
  std::error_code ec;
  for (const auto& e : fs::directory_iterator("/sys/block", ec)) {
    const std::string name = e.path().filename().string();
    if (name.rfind("sd", 0) != 0) continue;
    std::string removable, size;
    ReadFile(e.path() / "removable", &removable);
    ReadFile(e.path() / "size", &size);
    const long long sectors = std::atoll(size.c_str());
    if (removable.rfind("1", 0) != 0 || sectors <= 0 || sectors > 2 * 1024 * 64) continue;  // up to 64 MiB
    // The disk itself, or its one partition.
    std::string device = "/dev/" + name;
    for (const auto& part : fs::directory_iterator(e.path(), ec))
      if (part.path().filename().string().rfind(name, 0) == 0 && part.path().filename() != name) device = "/dev/" + part.path().filename().string();
    if (std::find(mounted.begin(), mounted.end(), device) != mounted.end()) continue;
    Mount(device);
  }
}
std::string Label(const Drive& d) {
  std::error_code ec;
  for (const auto& e : fs::directory_iterator("/dev/disk/by-label", ec)) {
    const fs::path target = fs::canonical(e.path(), ec);
    if (!ec && target == d.device) {
      // by-label escapes spaces as \x20
      std::string label = e.path().filename().string(), out;
      for (size_t i = 0; i < label.size(); ++i) {
        if (label.compare(i, 2, "\\x") == 0 && i + 3 < label.size()) {
          out += char(std::strtol(label.substr(i + 2, 2).c_str(), nullptr, 16));
          i += 3;
        } else {
          out += label[i];
        }
      }
      return out;
    }
  }
  return {};
}
std::vector<Drive> AllDrives() {
  MountSmallRemovables();
  return MountedDrives();
}
#endif

std::string Field(const std::string& info, const char* key) {
  const size_t at = info.find(key);
  if (at == std::string::npos) return {};
  size_t start = at + std::strlen(key);
  while (start < info.size() && (info[start] == ':' || info[start] == ' ')) ++start;
  const size_t end = info.find_first_of("\r\n", start);
  return info.substr(start, end == std::string::npos ? std::string::npos : end - start);
}
}  // namespace

std::vector<Drive> FindBaseStations() {
  std::vector<Drive> out;
  std::error_code ec;
  for (const auto& d : AllDrives()) {
    if (Label(d) != kBaseLabel) continue;
    const fs::path image = d.mount / "firmware.bin";
    if (fs::exists(image, ec) && fs::file_size(image, ec) == kBaseFlash) out.push_back(d);
  }
  return out;
}

bool ReadBaseStation(const Drive& d, std::string* image) {
  // Straight from the device, not a cached copy.
#ifdef _WIN32
  HANDLE h = CreateFileW((d.mount / "firmware.bin").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  void* buffer = VirtualAlloc(nullptr, kBaseFlash, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  DWORD got = 0;
  const bool ok = buffer && ::ReadFile(h, buffer, DWORD(kBaseFlash), &got, nullptr) && got == kBaseFlash;
  if (ok) image->assign(static_cast<const char*>(buffer), kBaseFlash);
  if (buffer) VirtualFree(buffer, 0, MEM_RELEASE);
  CloseHandle(h);
  return ok;
#else
  const int fd = open((d.mount / "firmware.bin").c_str(), O_RDONLY | O_DIRECT);
  if (fd < 0) return ReadFile(d.mount / "firmware.bin", image) && image->size() == kBaseFlash;
  void* buffer = nullptr;
  if (posix_memalign(&buffer, 4096, kBaseFlash) != 0) { close(fd); return false; }
  size_t total = 0;
  while (total < kBaseFlash) {
    const ssize_t n = pread(fd, static_cast<char*>(buffer) + total, kBaseFlash - total, off_t(total));
    if (n <= 0) break;
    total += size_t(n);
  }
  close(fd);
  const bool ok = total == kBaseFlash;
  if (ok) image->assign(static_cast<const char*>(buffer), kBaseFlash);
  free(buffer);
  return ok;
#endif
}

std::string CheckBaseStationImage(const std::string& image) {
  if (image.size() < 1024) return TR("it's too small to be base station firmware");
  if (image.size() > kBaseFlash) return TR("it's larger than the base station's 128 KiB flash");
  // The LPC11U37 refuses to boot an image whose first 8 words don't add up to zero.
  uint32_t sum = 0;
  for (int i = 0; i < 8; ++i) {
    uint32_t w;
    std::memcpy(&w, image.data() + 4 * i, 4);
    sum += w;
  }
  if (sum != 0) return TR("its vector checksum is wrong (it isn't base station firmware)");
  // A code read protection word at 0x2FC would lock out the USB bootloader for good.
  uint32_t crp;
  std::memcpy(&crp, image.data() + 0x2FC, 4);
  if (crp == 0x4E697370 || crp == 0x12345678 || crp == 0x87654321 || crp == 0x43218765)
    return TR("it would lock the base station's bootloader");
  return {};
}

bool WriteBaseStation(const Drive& d, const std::string& image, std::string* error, const std::function<void(float)>& progress) {
  const size_t padded = (image.size() + 511) / 512 * 512;
  constexpr size_t kChunk = 4096;
#ifdef _WIN32
  HANDLE h = CreateFileW((d.mount / "firmware.bin").c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                         FILE_FLAG_WRITE_THROUGH | FILE_FLAG_NO_BUFFERING, nullptr);
  if (h == INVALID_HANDLE_VALUE) { *error = TR("couldn't open the base station's firmware.bin for writing"); return false; }
  char* buffer = static_cast<char*>(VirtualAlloc(nullptr, padded, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  std::memset(buffer, 0xFF, padded);
  std::memcpy(buffer, image.data(), image.size());
  bool ok = true;
  for (size_t off = 0; off < padded && ok; off += kChunk) {
    const DWORD n = DWORD(std::min(kChunk, padded - off));
    DWORD wrote = 0;
    ok = WriteFile(h, buffer + off, n, &wrote, nullptr) && wrote == n;
    if (progress) progress(float(off + n) / float(padded));
  }
  ok = ok && FlushFileBuffers(h);
  VirtualFree(buffer, 0, MEM_RELEASE);
  CloseHandle(h);
#else
  int fd = open((d.mount / "firmware.bin").c_str(), O_WRONLY | O_DIRECT);
  if (fd < 0) fd = open((d.mount / "firmware.bin").c_str(), O_WRONLY);  // never O_TRUNC: written in place
  if (fd < 0) { *error = TR("couldn't open the base station's firmware.bin for writing"); return false; }
  void* raw = nullptr;
  if (posix_memalign(&raw, 4096, padded) != 0) { close(fd); *error = "out of memory"; return false; }
  char* buffer = static_cast<char*>(raw);
  std::memset(buffer, 0xFF, padded);
  std::memcpy(buffer, image.data(), image.size());
  bool ok = true;
  for (size_t off = 0; off < padded && ok; off += kChunk) {
    const size_t n = std::min(kChunk, padded - off);
    ok = pwrite(fd, buffer + off, n, off_t(off)) == ssize_t(n);
    if (progress) progress(float(off + n) / float(padded));
  }
  ok = ok && fsync(fd) == 0;
  free(raw);
  close(fd);
  sync();
#endif
  if (!ok) *error = TR("writing to the base station failed");
  return ok;
}

std::string UsbSerialForDrive(const Drive& d) {
  std::string out;
#ifdef _WIN32
  if (d.name.size() >= 2 && d.name[1] == ':') {
    const std::string vol = "\\\\.\\" + d.name.substr(0, 2);
    HANDLE h = CreateFileA(vol.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      STORAGE_PROPERTY_QUERY q{};
      q.PropertyId = StorageDeviceProperty;
      q.QueryType = PropertyStandardQuery;
      char buf[1024] = {};
      DWORD got = 0;
      if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, buf, sizeof buf, &got, nullptr) &&
          got >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
        const auto* desc = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(buf);
        if (desc->SerialNumberOffset && desc->SerialNumberOffset < got) {
          out = std::string(buf + desc->SerialNumberOffset, strnlen(buf + desc->SerialNumberOffset, got - desc->SerialNumberOffset));
        }
      }
      CloseHandle(h);
    }
  }
#else
  if (d.device.rfind("/dev/", 0) == 0) {
    std::string blk = d.device.substr(5);
    while (!blk.empty() && std::isdigit(static_cast<unsigned char>(blk.back()))) blk.pop_back();
    std::error_code ec;
    fs::path cur = fs::canonical(fs::path("/sys/block") / blk / "device", ec);
    for (int depth = 0; !ec && depth < 6 && !cur.empty(); ++depth) {
      if (fs::exists(cur / "serial", ec) && fs::exists(cur / "idVendor", ec)) {
        ReadFile(cur / "serial", &out);
        break;
      }
      cur = cur.parent_path();
    }
  }
#endif
  size_t a = 0;
  while (a < out.size() && std::isspace(static_cast<unsigned char>(out[a]))) ++a;
  size_t z = out.size();
  while (z > a && std::isspace(static_cast<unsigned char>(out[z - 1]))) --z;
  out = out.substr(a, z - a);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return char(std::toupper(c)); });
  return out;
}

std::vector<Uf2Drive> FindUf2Drives() {
  std::vector<Uf2Drive> out;
  for (const auto& d : AllDrives()) {
    std::string info;
    if (!ReadFile(d.mount / "INFO_UF2.TXT", &info)) continue;
    Uf2Drive u;
    static_cast<Drive&>(u) = d;
    u.board = Field(info, "Board-ID");
    u.model = Field(info, "Model");
    u.usbSerial = UsbSerialForDrive(d);
    u.softDevice = Field(info, "SoftDevice");
    std::string idAll = u.board + " " + u.model;
    std::transform(idAll.begin(), idAll.end(), idAll.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    u.is52833 = idAll.find("52833") != std::string::npos || idAll.find("pca10100") != std::string::npos ||
                idAll.find("cheesecake") != std::string::npos || idAll.find("recv33") != std::string::npos;
    u.is52840 = idAll.find("52840") != std::string::npos || idAll.find("promicro") != std::string::npos ||
                idAll.find("nice!nano") != std::string::npos || idAll.find("xiao") != std::string::npos;
    out.push_back(u);
  }
  return out;
}

// What was written to `file` so far is on its device once this returns.
static bool FlushToDevice(const fs::path& file) {
#ifdef _WIN32
  const HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  const bool ok = FlushFileBuffers(h);
  CloseHandle(h);
#else
  const int fd = open(file.c_str(), O_WRONLY | O_CLOEXEC);
  if (fd < 0) return false;
  const bool ok = fsync(fd) == 0;
  close(fd);
#endif
  return ok;
}

bool CopyUf2(const Uf2Drive& d, const lh::doorman_boards::Board& board, const fs::path& boardZip, std::string* error,
             const std::function<void(float)>& progress) {
  std::vector<uint8_t> data;
  const std::string package = Utf8(boardZip);
  if (!lh::dfu::ReadZipEntry(package, "install.uf2", &data)) {
    *error = lh::i18n::Fmt(TR("couldn't read install.uf2 from %s"), package.c_str());
    return false;
  }
  if (data.empty() || data.size() % 512) {
    *error = lh::i18n::Fmt(TR("invalid UF2 image in %s"), package.c_str());
    return false;
  }
  // With a SoftDevice: the jump from its end to the stub (any SoftDevice version; its end read from the flash), or
  // the build that has no place for one put over it.
  size_t first = 0;   // blocks that have to be on the dongle before the rest
  if (lh::slimevr_flash::ReportsSoftDevice(d.softDevice)) {
    std::vector<uint8_t> current(64 * 512);
    std::ifstream in(d.mount / "CURRENT.UF2", std::ios::binary);
    in.read(reinterpret_cast<char*>(current.data()), std::streamsize(current.size()));
    current.resize(in ? current.size() : size_t(std::max<std::streamsize>(0, in.gcount())) / 512 * 512);
    if (!lh::slimevr_flash::FitToSoftDevice(&data, current, board, &first, error)) {
      if (error->empty()) *error = TR("couldn't read where the SoftDevice ends (CURRENT.UF2); refusing to flash");
      return false;
    }
  }
  const fs::path target = d.mount / "FIRMWARE.UF2";
  std::ofstream out(target, std::ios::binary | std::ios::trunc);
  if (!out) { *error = TR("couldn't write to the dongle's drive"); return false; }
  // In 512-byte blocks, as UF2 is: the bootloader writes each block as it arrives and resets
  // once the last one is in, so the end of the copy may report an error that isn't one.
  for (size_t off = 0, n = 0; off < data.size(); off += n) {
    n = std::min<size_t>(512 * 16, (off < first * 512 ? first * 512 : data.size()) - off);
    out.write(reinterpret_cast<const char*>(data.data() + off), std::streamsize(n));
    out.flush();
    if ((!out && off + n < data.size()) || (off + n == first * 512 && !FlushToDevice(target))) {
      *error = TR("the UF2 drive stopped accepting firmware blocks");
      return false;
    }
    if (progress) progress(float(off + n) / float(data.size()));
  }
  out.close();
#ifndef _WIN32
  sync();
#endif
  return true;
}

void Eject(const Drive& d) {
#ifndef _WIN32
  if (!d.device.empty()) RunProcess({"udisksctl", "unmount", "--no-user-interaction", "-b", d.device}, nullptr);
#else
  (void)d;
#endif
}

}  // namespace openhouse::installer
