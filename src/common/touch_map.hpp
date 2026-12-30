#pragma once
// Normalized electrode parser and layout adapted from Godzilla's PR #297.
#include <algorithm>
#include <array>
#include <cstdlib>
#include <string>
#include <string_view>
namespace lh::touch_map {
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

struct CapsensePadLayout {
  static constexpr int kTotalChannels = 42;
  static constexpr int kActiveChannels = 38;
  static constexpr int kGripRows = 8;
  static constexpr int kGripCols = 4;
  static constexpr int kTriggerZones = 6;  // channels 32..37

  // Approximate routing. The two halves run in opposite directions and the
  // right grip is rotated 180 degrees relative to the left. Display rows
  // run from middle to pinky; the controller numbering runs the other way.
  static int GripChannel(bool rightHand, int row, int col) {
    row = kGripRows - 1 - std::clamp(row, 0, kGripRows - 1);
    col = std::clamp(col, 0, kGripCols - 1);
    if (rightHand) {
      row = kGripRows - 1 - row;
      col = kGripCols - 1 - col;
    }
    const int pair = 2 * (row % 4) + col / 2;
    if (row < 4)
      return col % 2 ? 16 + (9 + pair) % 16 : 24 - pair;
    return col % 2 ? 14 - pair : (15 + pair) % 16;
  }
};
} // namespace lh::touch_map
