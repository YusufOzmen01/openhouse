// What isn't on the firmware this openhouse came with, from the driver's state: the sidebar's line and its list.
#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "telemetry_client.hpp"

namespace openhouse::overlay {

struct OldFirmware {
  std::string dongle;    // the dongle's serial
  int slot = -1;         // the device's slot on it, -1: the dongle itself
  std::string device;    // the device's serial, "" while the driver doesn't know it (it's off)
  uint32_t version = 0;  // the dongle's firmware or the device's radio
};
struct FirmwareList {
  std::vector<OldFirmware> on;   // the dongles plugged in, then the devices that are on
  std::vector<OldFirmware> off;  // paired, but off
};

inline FirmwareList OldFirmwareIn(const std::vector<viewer::Receiver>& receivers) {
  FirmwareList list;
  std::vector<OldFirmware> devices;
  for (const auto& r : receivers) {
    if (r.slot < 0) continue;  // a Valve or HTC dongle
    const std::string dongle = r.serial.substr(0, r.serial.rfind('/'));
    // Every slot of a dongle carries the dongle's firmware.
    if (r.firmware && r.firmwareOld && std::none_of(list.on.begin(), list.on.end(), [&](const auto& o) { return o.dongle == dongle; }))
      list.on.push_back({dongle, -1, {}, uint32_t(r.firmware)});
    if (r.paired && r.radio && r.radioOld) (r.linked ? devices : list.off).push_back({dongle, r.slot, r.connected, r.radio});
  }
  list.on.insert(list.on.end(), devices.begin(), devices.end());
  return list;
}

}  // namespace openhouse::overlay
