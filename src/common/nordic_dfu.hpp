// Flashes an application through Nordic's open USB DFU bootloader (nRF52840 Dongle style, as on
// Holyiot dongles): the serial DFU protocol nrfutil and nRF Connect Programmer speak, over the
// bootloader's USB serial port (VID 1915, PID 521F). Unsigned images, no SoftDevice.
#pragma once
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace lh::dfu {

struct Image {
  uint32_t base = 0;           // flash address of data[0]
  std::vector<uint8_t> data;   // gaps filled with 0xFF, padded to whole words
};

// An Intel HEX file. Fails on anything outside [minAddress, maxAddress).
bool LoadHex(const std::string& path, uint32_t minAddress, uint32_t maxAddress, Image* image, std::string* error);

// Serial ports of plugged-in Nordic bootloaders: "COM7" on Windows, "/dev/ttyACM0" on Linux.
std::vector<std::string> FindBootloaderPorts();
struct BootloaderPort {
  std::string port;
  std::string serial;  // USB serial number (uppercase), empty if unavailable
  std::string location;  // Physical USB port path, shared across firmware modes.
};
std::vector<BootloaderPort> FindBootloaderPortsWithIdentity();
std::string DoormanUsbLocation(const std::string& serial);

// The NekoVR receiver hub (WCH 1A86:8091, 4 radios; 1A86:809E or Terminus 1A40:0201, 7) a USB device sits on, by its VID, PID and
// serial: the hub port (the radio's number), 0 when it isn't behind one. hub: the hub's id, one per receiver.
int NekoVrHubPort(uint16_t vid, uint16_t pid, const std::string& serial, std::string* hub);
// The parsing behind it. parent: the parent device's id (Windows: its instance id "USB\VID_1A86&PID_8091\...",
// Linux: "1a86:8091"). location: the device's location path ("...#USB(2)#USB(3)") or sysfs dir (".../1-2.3").
inline int ParseNekoVrHubPort(std::string parent, const std::string& location) {
  for (auto& c : parent) c = char(std::toupper(static_cast<unsigned char>(c)));
  const bool hub = parent == "1A86:8091" || parent == "1A86:809E" || parent == "1A40:0201" || parent == "1A40:0101" ||
                   parent.rfind("USB\\VID_1A86&PID_8091", 0) == 0 || parent.rfind("USB\\VID_1A86&PID_809E", 0) == 0 ||
                   parent.rfind("USB\\VID_1A40&PID_0201", 0) == 0 ||
                   parent.rfind("USB\\VID_1A40&PID_0101", 0) == 0;   // Tundra Labs SW dongles (Terminus FE1.1s)
  if (!hub) return 0;
  size_t at = location.rfind("USB(");   // Windows: the last USB(n)
  if (at != std::string::npos) at += 4;
  else if ((at = location.rfind('.')) != std::string::npos &&
           (location.rfind('/') == std::string::npos || at > location.rfind('/')))   // Linux: the dir name's last .n
    ++at;
  else return 0;
  const int port = std::atoi(location.c_str() + at);
  return port > 0 ? port : 0;
}

// NekoVR's radio app names itself "<chip>-<digit>YX" (the digit: its strapped port; a lone dongle reads "-1YX").
inline bool IsNekoVrAppSerial(const std::string& s) {
  return s.size() >= 5 && s[s.size() - 4] == '-' && std::isdigit(static_cast<unsigned char>(s[s.size() - 3])) &&
         s.compare(s.size() - 2, 2, "YX") == 0;
}

// Sends the image; the bootloader checks it and starts it. progress: 0..1. initPacket: a signed one
// (Valve's bootloader); none: the unsigned packet Nordic's open bootloader takes.
bool Flash(const std::string& port, const Image& image, const std::function<void(float)>& progress, std::string* error,
           const std::vector<uint8_t>* initPacket = nullptr);

// ---- Valve's radio bootloader (Index HMD radio, 28DE:2104): nRF5 SDK 15.2 secure serial DFU ----
struct ValvePort {
  std::string port, serial;   // serial: the radio's USB serial, the same in its application (28DE:2102)
};
std::vector<ValvePort> FindValveBootloaders();
// What the bootloader holds: the application's version and where the application starts.
bool ValveBootloaderInfo(const std::string& port, uint32_t* version, uint32_t* appAddress, std::string* error);
// Leaves the bootloader for the application.
void ValveBootloaderExit(const std::string& port);
// An init packet for `app` from a signed reference (the .dat of a Valve radio package): its hardware
// version, type and SoftDevice requirement with this image's size and hash, and `version`.
// hwVersion: the reference's hardware version.
bool ValveInitPacket(const std::vector<uint8_t>& referenceDat, uint32_t version, const std::vector<uint8_t>& app,
                     std::vector<uint8_t>* packet, uint32_t* hwVersion, std::string* error);
// One file out of a zip (stored or deflated).
bool ReadZipEntry(const std::string& zip, const std::string& name, std::vector<uint8_t>* out);

// ---- SlimeVR nRF Receiver (1209:7690) CDC ACM console ----
struct SlimeVrPort {
  std::string port;
  std::string serial;  // USB serial number (uppercase), empty if unavailable
  std::string board;   // "Board: ..." from `info`
  std::string target;  // "Target: ..." from `info`
  std::string location;  // Physical USB port path before entering DFU.
};
std::vector<SlimeVrPort> FindSlimeVrReceivers();
bool SendSlimeVrDfu(const SlimeVrPort& expected, std::string* error);

}  // namespace lh::dfu
