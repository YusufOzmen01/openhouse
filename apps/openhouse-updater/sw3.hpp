#pragma once

#include "../doorman-dongle-manager/dongle.hpp"

namespace openhouse::updater {

// A candidate for a manual install, never automatic hardware identification.
// Allow a retry after a partial migration. Leave already converted radios alone.
inline bool CanInstallSw3(const std::vector<const dongle::DongleState*>& radios) {
  if (radios.size() != 3 || radios.front()->hub.empty()) return false;
  unsigned ports = 0;
  bool legacy = false;
  for (const auto* r : radios) {
    if (!r->open || !r->tundraHub || r->hub != radios.front()->hub || r->serial.empty() || !r->softdeviceVariant ||
        (r->bank != 1 && r->bank != 2) || !r->firmware || r->pairing || r->role != 0) return false;
    if (r->NekoSync()) legacy = true;
    else if (!r->Sw3Radio()) return false;
    if (r->hubPort != 1 && r->hubPort != 2 && r->hubPort != 4) return false;
    ports |= 1u << r->hubPort;
    for (const auto* other : radios)
      if (r != other && r->serial == other->serial) return false;
  }
  return legacy && ports == ((1u << 1) | (1u << 2) | (1u << 4));
}

}  // namespace openhouse::updater
