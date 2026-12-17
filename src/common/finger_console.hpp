// Parsers for the Index controller's feature 0x21 diagnostic console output
// (`fingers debug_raw / debug_cal / debug_norm` and `controller` status).
#pragma once

#include <array>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#include "lh/session.hpp"

namespace lh::finger_console {

// Parses completed "Fingers Raw:\r\n <42 ints>" blocks from an accumulating console log buffer,
// trimming consumed bytes so the buffer stays small. Returns the number of blocks parsed.
inline int ConsumePadBlocks(std::string& buffer, std::array<int, 42>* latest) {
  constexpr std::string_view markers[] = {"Fingers Raw:", "Fingers Cal:", "Fingers Norm:",
                                          "Fingers Calibrated:", "Fingers Normalized:"};
  int parsed = 0;
  size_t keepFrom = 0;
  for (;;) {
    size_t pos = std::string::npos;
    size_t headerLength = 0;
    for (const auto marker : markers) {
      const auto at = buffer.find(marker, keepFrom);
      if (at < pos) { pos = at; headerLength = marker.size(); }
    }
    if (pos == std::string::npos) {
      if (buffer.size() > keepFrom + 512) keepFrom = buffer.size() - 512;
      break;
    }
    const char* p = buffer.c_str() + pos + headerLength;
    const char* const end = buffer.c_str() + buffer.size();
    std::array<int, 42> vals{};
    int count = 0;
    bool aborted = false;
    while (count < 42 && p < end) {
      while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
      if (p >= end) break;
      if ((*p < '0' || *p > '9') && *p != '-' && *p != '+') {
        aborted = true;
        break;
      }
      if ((*p == '-' || *p == '+') && (p + 1 >= end)) break;  // sign at chunk boundary: wait for digits
      char* next = nullptr;
      const long v = std::strtol(p, &next, 10);
      if (next == p) { aborted = true; break; }
      if (next == end) break;  // trailing digits may still be arriving in the next chunk
      vals[size_t(count++)] = int(v);
      p = next;
    }
    if (count == 42) {
      if (latest) *latest = vals;
      ++parsed;
      keepFrom = size_t(p - buffer.c_str());
    } else if (aborted) {
      keepFrom = pos + headerLength;
    } else {
      keepFrom = pos;
      break;
    }
  }
  if (keepFrom > 0) buffer.erase(0, keepFrom);
  if (buffer.size() > 8192) buffer.erase(0, buffer.size() - 2048);
  return parsed;
}

// Parses raw ADC lines from the `controller` console command output, if present in `text`.
inline bool ParseControllerAdc(std::string_view text, FingerDiagState* state) {
  if (!state) return false;
  bool any = false;
  auto findInt = [&](std::string_view key, int* out) {
    const size_t pos = text.find(key);
    if (pos == std::string_view::npos) return false;
    const char* p = text.data() + pos + key.size();
    const char* end = text.data() + text.size();
    while (p < end && (*p == ' ' || *p == '=')) ++p;
    if (p >= end) return false;
    char* next = nullptr;
    const long v = std::strtol(p, &next, 10);
    if (next == p) return false;
    *out = int(v);
    return true;
  };
  any |= findInt("trigger analog", &state->triggerAdc);
  any |= findInt("fsr top analog", &state->fsrTopAdc);
  any |= findInt("fsr grip analog", &state->fsrGripAdc);
  if (const size_t pos = text.find("thumbstick:"); pos != std::string_view::npos) {
    const char* p = text.data() + pos + std::strlen("thumbstick:");
    const char* end = text.data() + text.size();
    char* n1 = nullptr;
    const long x = std::strtol(p, &n1, 10);
    if (n1 != p && n1 < end) {
      p = n1;
      while (p < end && (*p == ',' || *p == ' ')) ++p;
      char* n2 = nullptr;
      const long y = std::strtol(p, &n2, 10);
      if (n2 != p) {
        state->stickRawX = int(x);
        state->stickRawY = int(y);
        any = true;
      }
    }
  }
  if (any) state->haveControllerAdc = true;
  for (std::string_view msg : {"Calibration saved", "calibrations erased", "Scheduling calibration update",
                               "Stored calibration erased"}) {
    if (text.find(msg) != std::string_view::npos) state->lastAction = std::string(msg);
  }
  return any;
}

}  // namespace lh::finger_console
