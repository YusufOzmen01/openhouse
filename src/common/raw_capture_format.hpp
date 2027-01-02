// Shared by replay and report export. The caller supplies exact reads of uncompressed bytes
// and checks the underlying stream's completion policy after the last record.
#pragma once

#include "transport/usb/raw_capture.hpp"

#include <cmath>
#include <cstring>

namespace lh::usb::raw {

inline constexpr char kMagic[8] = {'L', 'H', 'R', 'A', 'W', '0', '0', '1'};

inline bool ReadHeader(const auto& read) {
  char magic[sizeof kMagic];
  return read(magic, sizeof magic) && std::memcmp(magic, kMagic, sizeof magic) == 0;
}

inline bool ReadRecords(const auto& read, const auto& onEndpoint, const auto& onReport) {
  const auto field = [&](auto& v) { return read(&v, sizeof v); };
  const auto text = [&](std::string& s) {
    uint32_t n;
    if (!field(n) || n > (64u << 20)) return false;
    s.resize(n);
    return n == 0 || read(s.data(), n);
  };
  RawReport r;
  uint8_t type;
  while (field(type)) {
    if (type == uint8_t(kMagic[0])) {  // the next joined file's header
      char rest[sizeof kMagic - 1];
      if (!read(rest, sizeof rest) || std::memcmp(rest, kMagic + 1, sizeof rest) != 0) return false;
    } else if (type == 1) {
      EndpointInfo e;
      uint8_t kind;
      if (!(field(e.ep) && field(e.vid) && field(e.pid) && field(e.iface) && field(kind) && text(e.serial) &&
            field(e.gyroRange) && field(e.accelRange) && text(e.configJson)))
        return false;
      if (kind > uint8_t(EndpointKind::Buttons) || e.gyroRange < -1 || e.gyroRange > 3 ||
          e.accelRange < -1 || e.accelRange > 3) return false;
      e.kind = EndpointKind(kind);
      onEndpoint(e);
    } else if (type == 2) {
      uint8_t last;
      uint16_t len;
      if (!(field(r.hostTime) && field(r.ep) && field(last) && field(len))) return false;
      if (!std::isfinite(r.hostTime) || last > 1) return false;
      r.lastInBatch = last != 0;
      r.data.resize(len);
      if (len && !read(r.data.data(), len)) return false;
      onReport(r);
    } else {
      return false;
    }
  }
  return true;
}

}  // namespace lh::usb::raw
