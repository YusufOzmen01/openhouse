#pragma once

#include "system.hpp"

namespace openhouse::installer {

// The number printed on a Lighthouse 1.0 base station, with or without the LHB- prefix.
std::string BaseWirelessSerial(const std::string& input);
fs::path BaseWirelessService(const fs::path& steamvr);

// Returns an error to show in the installer, or an empty string on acknowledged success.
std::string UpdateBaseWireless(const fs::path& steamvr, const std::string& serial, const std::string& image,
                               const std::function<void(float)>& progress);

}  // namespace openhouse::installer
