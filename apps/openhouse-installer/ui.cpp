#include "ui.hpp"
#include "common/i18n.hpp"
#include "common/ui_language.hpp"
#include "common/ui_fonts.hpp"
#include "self_update.hpp"
#include "lh/build_time.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <map>
#include <optional>
#include <set>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <ctime>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <cstdlib>

#include "common/dongle_bank.hpp"
#include "common/dongle_firmware.hpp"
#include "common/nordic_dfu.hpp"
#include "common/slimevr_flash.hpp"
#include "common/ui_scale.hpp"
#include "common/ui_theme.hpp"
#include "lh/github.hpp"
#include "lh/version.hpp"

namespace openhouse::installer {
namespace {

const ImVec4 kGood{0.36f, 0.80f, 0.45f, 1}, kWarn{1.00f, 0.78f, 0.30f, 1}, kBad{1.00f, 0.42f, 0.40f, 1},
    kMuted{0.62f, 0.64f, 0.68f, 1};

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

bool BigButton(const char* label, float width = 0, float height = 0) {
  return ImGui::Button(label, ImVec2(width, height > 0 ? height : ImGui::GetFrameHeight() * 1.6f));
}

void Title(const char* text) {
  ImGui::PushFont(nullptr, lh::ui::kTitleSize);
  ImGui::TextUnformatted(text);
  ImGui::PopFont();
  ImGui::Spacing();
}

void Wrapped(const char* text) {
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(text);
  ImGui::PopTextWrapPos();
}

void Step(int n, const char* text) {
  ImGui::TextColored(kWarn, "%d", n);
  ImGui::SameLine();
  Wrapped(text);
}

// The ProMicro nRF52840 from above, USB port at the top: the board's own antenna runs along the
// bottom edge, and a 31.2 mm wire (a quarter wave at 2.4 GHz) soldered to its end reaches much
// further. Laid out as SlimeVR's build guide shows it.
void ProMicroAntenna() {
  const float fs = ImGui::GetFontSize(), u = fs * 1.7f;    // drawing unit: 3 mm
  const float bw = u * 6, bh = u * 11;                      // the board: 18 x 33 mm
  const float wire = bw * 31.2f / 18.0f;                    // to scale
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImFont* font = ImGui::GetFont();
  const ImU32 pcb = IM_COL32(24, 26, 32, 255), edge = IM_COL32(90, 96, 110, 255), silk = IM_COL32(150, 155, 165, 255);
  const ImU32 gold = IM_COL32(214, 176, 86, 255), steel = IM_COL32(178, 183, 192, 255), steelDark = IM_COL32(120, 125, 135, 255);
  const ImU32 ceramic = IM_COL32(226, 150, 140, 255), copper = IM_COL32(205, 120, 70, 255);
  const ImU32 hot = ImGui::GetColorU32(kWarn), text = ImGui::GetColorU32(ImGuiCol_Text), muted = ImGui::GetColorU32(kMuted);
  const ImVec2 o = ImGui::GetCursorScreenPos();
  // The antenna's end sits at 0.8 of the board's width: the wire runs left from below it, past the
  // board's left edge, so the board moves right by what sticks out.
  const float endX = 0.8f, left = std::max(0.f, wire - bw * endX) + u * 0.3f;
  const ImVec2 b0(o.x + left, o.y + u * 0.7f), b1(b0.x + bw, b0.y + bh);
  const auto X = [&](float f) { return b0.x + bw * f; };
  const auto Y = [&](float f) { return b0.y + bh * f; };
  const auto label = [&](float size, ImVec2 at, ImU32 col, const char* str, float alignX = 0) {
    const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0, str);
    dl->AddText(font, size, ImVec2(at.x - ts.x * alignX, at.y - ts.y / 2), col, str);
  };

  // the board
  dl->AddRectFilled(b0, b1, pcb, u * 0.25f);
  dl->AddRect(b0, b1, edge, u * 0.25f, 0, 1.5f);
  // USB-C at the top, over the edge
  const ImVec2 c0(X(0.29f), b0.y - u * 0.45f), c1(X(0.71f), Y(0.13f));
  dl->AddRectFilled(c0, c1, steel, u * 0.28f);
  dl->AddRectFilled(ImVec2(c0.x + u * 0.3f, c0.y + u * 0.3f), ImVec2(c1.x - u * 0.3f, c0.y + u * 0.75f), steelDark, u * 0.2f);
  label(fs * 0.8f, ImVec2(X(0.5f), (c0.y + c1.y) / 2 + u * 0.35f), pcb, TR("USB"), 0.5f);
  // castellated pins: 12 down each side, 3 along the bottom
  const auto pin = [&](ImVec2 c) {
    dl->AddCircleFilled(c, u * 0.26f, gold, 20);
    dl->AddCircleFilled(c, u * 0.11f, pcb, 16);
  };
  for (int i = 0; i < 12; ++i)
    for (const float x : {X(0.075f), X(0.925f)}) pin(ImVec2(x, Y(0.075f + 0.066f * float(i))));
  for (int i = 0; i < 3; ++i) pin(ImVec2(X(0.3f + 0.2f * float(i)), Y(0.83f)));
  // GND and RST, third and fourth down on the right: shorted twice for DFU mode
  {
    const ImVec2 gnd(X(0.925f), Y(0.075f + 0.066f * 2)), rst(X(0.925f), Y(0.075f + 0.066f * 3));
    for (const ImVec2& c : {gnd, rst}) dl->AddCircle(c, u * 0.36f, hot, 20, 2.0f);
    label(fs * 0.85f, ImVec2(gnd.x - u * 0.45f, gnd.y), silk, TR("GND"), 1.0f);
    label(fs * 0.85f, ImVec2(rst.x - u * 0.45f, rst.y), silk, TR("RST"), 1.0f);
    // an arrow from the note to the pair
    const ImVec2 tipAt(gnd.x + u * 0.45f, (gnd.y + rst.y) / 2), from(b1.x + u * 1.8f, tipAt.y);
    dl->AddLine(from, ImVec2(tipAt.x + u * 0.3f, tipAt.y), hot, 2.0f);
    dl->AddTriangleFilled(ImVec2(tipAt.x + u * 0.35f, tipAt.y - u * 0.22f), ImVec2(tipAt.x + u * 0.35f, tipAt.y + u * 0.22f), tipAt, hot);
    label(fs, ImVec2(from.x + u * 0.25f, tipAt.y - fs * 0.6f), hot, TR("Double tap these pins"));
    label(fs, ImVec2(from.x + u * 0.25f, tipAt.y + fs * 0.6f), hot, TR("together for DFU mode"));
  }
  // the nRF52840: a square chip turned 45 degrees, its pins along each side
  {
    const ImVec2 c(X(0.5f), Y(0.45f));
    const float r = bw * 0.27f;   // centre to corner
    const ImVec2 q[] = {ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y)};
    for (int side = 0; side < 4; ++side) {   // pins: short lines out from each side
      const ImVec2 a0 = q[side], a1 = q[(side + 1) % 4];
      const ImVec2 n((a1.y - a0.y) / r * 0.7071f, -(a1.x - a0.x) / r * 0.7071f);   // outward normal
      for (int i = 1; i < 8; ++i) {
        const float t = float(i) / 8;
        const ImVec2 p(a0.x + (a1.x - a0.x) * t, a0.y + (a1.y - a0.y) * t);
        dl->AddLine(p, ImVec2(p.x + n.x * u * 0.16f, p.y + n.y * u * 0.16f), steel, 1.5f);
      }
    }
    dl->AddConvexPolyFilled(q, 4, IM_COL32(18, 19, 23, 255));
    dl->AddPolyline(q, 4, steelDark, ImDrawFlags_Closed, 1.2f);
    dl->AddCircleFilled(ImVec2(c.x, c.y - r * 0.62f), u * 0.07f, steelDark);   // pin 1
    label(fs * 0.7f, c, silk, "nRF52840", 0.5f);
  }
  // the ceramic chip antenna along the bottom edge; its right end is where the wire goes
  const ImVec2 a0(X(0.22f), Y(0.915f)), a1(X(endX), Y(0.97f));
  dl->AddRectFilled(a0, a1, ceramic, u * 0.06f);
  dl->AddRect(a0, a1, IM_COL32(170, 100, 95, 255), u * 0.06f);
  const ImVec2 end(a1.x, (a0.y + a1.y) / 2);
  // the wire: down from the end, then left, to scale
  const float wy = b1.y + u * 1.2f, th = u * 0.16f;
  dl->AddLine(end, ImVec2(end.x, wy), copper, th);
  dl->AddLine(ImVec2(end.x + th / 2, wy), ImVec2(end.x - wire, wy), copper, th);
  dl->AddCircleFilled(end, u * 0.24f, hot, 20);
  // labels: the solder point, the ceramic antenna, the wire's length with a dimension line
  label(fs, ImVec2(b1.x + u * 0.4f, end.y), hot, TR("Solder here"));
  dl->AddLine(ImVec2(b1.x + u * 0.3f, end.y), ImVec2(end.x + u * 0.35f, end.y), hot, 1.5f);
  label(fs * 0.85f, ImVec2(b1.x + u * 0.4f, Y(0.83f)), muted, TR("Ceramic antenna"));
  dl->AddLine(ImVec2(b1.x + u * 0.3f, Y(0.83f)), ImVec2(X(0.66f), a0.y), muted, 1.0f);
  const float dy = wy + u * 0.7f;
  dl->AddLine(ImVec2(end.x - wire, dy), ImVec2(end.x, dy), silk, 1.0f);
  for (const float x : {end.x - wire, end.x}) dl->AddLine(ImVec2(x, dy - u * 0.2f), ImVec2(x, dy + u * 0.2f), silk, 1.0f);
  label(fs, ImVec2(end.x - wire / 2, dy + u * 0.55f), text, TR("31.2 mm"), 0.5f);
  ImGui::Dummy(ImVec2(left + bw + fs * 15, dy + u * 1.0f - o.y));
}

// The Holyiot 21017 standing up: the USB plug at the top, the antenna out to the left from the round
// hinge at the bottom. The thin clear strip near the plug is the LED window: a magnet brought close
// there starts the bootloader (a reed switch inside). Drawn lying down (plug to the right, antenna
// up, proportions from a photo) and turned a quarter left.
void HolyiotMagnet() {
  const float fs = ImGui::GetFontSize(), H = fs * 3.8f;   // H: the case's width
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImFont* font = ImGui::GetFont();
  const ImU32 black = IM_COL32(34, 36, 41, 255), shade = IM_COL32(24, 25, 29, 255), hi = IM_COL32(78, 83, 93, 255);
  const ImU32 edge = IM_COL32(88, 93, 104, 255), steel = IM_COL32(198, 202, 209, 255), steelHi = IM_COL32(225, 228, 233, 255);
  const ImU32 steelDark = IM_COL32(112, 117, 127, 255), red = IM_COL32(210, 70, 60, 255), grey = IM_COL32(170, 175, 185, 255);
  const ImU32 window = IM_COL32(170, 215, 245, 235), glow = IM_COL32(120, 190, 255, 60);
  const ImU32 hot = ImGui::GetColorU32(kWarn), text = ImGui::GetColorU32(ImGuiCol_Text);
  const ImVec2 o = ImGui::GetCursorScreenPos();
  const auto label = [&](float size, ImVec2 at, ImU32 col, const char* str, float alignX = 0) {
    const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0, str);
    dl->AddText(font, size, ImVec2(at.x - ts.x * alignX, at.y - ts.y / 2), col, str);
  };
  // Lying-down coordinates (x toward the plug, y down, 0 at the case's lower left) to the screen,
  // turned a quarter left: x goes up, y goes right.
  const float antennaLen = H * 4.4f;
  const ImVec2 P(o.x + antennaLen + H * 0.6f, o.y + H * 3.3f);
  const auto S = [&](float x, float y) { return ImVec2(P.x + y, P.y - x); };
  const auto rect = [&](float x0, float y0, float x1, float y1, ImU32 col, float round, bool outline = false) {
    const ImVec2 a = S(x0, y0), b = S(x1, y1);
    const ImVec2 lo(std::min(a.x, b.x), std::min(a.y, b.y)), hi2(std::max(a.x, b.x), std::max(a.y, b.y));
    if (outline) dl->AddRect(lo, hi2, col, round, 0, 1.2f);
    else dl->AddRectFilled(lo, hi2, col, round);
  };
  // the antenna, up from the hinge (left on screen), tapering to a rounded tip
  const ImVec2 hinge(H * 0.2f, -H * 0.5f);
  {
    const float wb = H * 0.27f, wt = H * 0.21f, from = hinge.y - H * 0.45f, to = hinge.y - antennaLen;
    ImVec2 q[] = {S(hinge.x - wt, to), S(hinge.x + wt, to), S(hinge.x + wb, from), S(hinge.x - wb, from)};
    dl->AddConvexPolyFilled(q, 4, black);
    dl->AddCircleFilled(S(hinge.x, to), wt, black, 24);
    dl->AddLine(S(hinge.x + wt * 0.45f, to + H * 0.2f), S(hinge.x + wb * 0.45f, from - H * 0.1f), hi, 2.0f);
  }
  // the case
  rect(0, -H, H * 2.4f, 0, black, H * 0.14f);
  dl->AddLine(S(H * 0.6f, -H * 0.9f), S(H * 2.3f, -H * 0.9f), hi, 2.0f);
  rect(0, -H, H * 2.4f, 0, edge, H * 0.14f, true);
  // the hinge: round, a little wider than the case
  dl->AddCircleFilled(S(hinge.x, hinge.y), H * 0.42f, black, 32);
  dl->AddCircle(S(hinge.x, hinge.y), H * 0.42f, edge, 32, 1.2f);
  dl->AddCircleFilled(S(hinge.x, hinge.y), H * 0.16f, shade, 24);
  // the LED window near the plug: short, across the middle
  const float wx = H * 2.0f;
  rect(wx - H * 0.12f, -H * 0.68f, wx + H * 0.12f, -H * 0.32f, glow, H * 0.06f);
  rect(wx - H * 0.035f, -H * 0.66f, wx + H * 0.035f, -H * 0.34f, window, H * 0.03f);
  // the USB-A plug, short, with its two holes
  rect(H * 2.4f, -H * 0.86f, H * 3.15f, -H * 0.14f, steel, H * 0.04f);
  rect(H * 2.4f, -H * 0.86f, H * 3.15f, -H * 0.14f, steelDark, H * 0.04f, true);
  dl->AddLine(S(H * 2.45f, -H * 0.8f), S(H * 3.1f, -H * 0.8f), steelHi, 2.0f);
  for (const float sy : {-0.67f, -0.33f}) rect(H * 2.7f, H * sy - H * 0.08f, H * 2.95f, H * sy + H * 0.08f, steelDark, H * 0.02f);
  // the magnet to the right, an arrow left to the window
  const ImVec2 w = S(wx, 0);   // the window at the case's right edge
  const ImVec2 m0(w.x + H * 1.3f, w.y - H * 0.28f), m1(m0.x + H * 1.2f, w.y + H * 0.28f);
  dl->AddRectFilled(m0, ImVec2((m0.x + m1.x) / 2, m1.y), red, H * 0.06f, ImDrawFlags_RoundCornersLeft);
  dl->AddRectFilled(ImVec2((m0.x + m1.x) / 2, m0.y), m1, grey, H * 0.06f, ImDrawFlags_RoundCornersRight);
  label(fs * 0.85f, ImVec2(m0.x + H * 0.3f, w.y), IM_COL32(255, 255, 255, 255), "N", 0.5f);
  label(fs * 0.85f, ImVec2(m1.x - H * 0.3f, w.y), black, "S", 0.5f);
  label(fs, ImVec2(m1.x + H * 0.25f, w.y), text, TR("Bring a magnet close"));
  const float ax0 = m0.x - H * 0.15f, ax1 = w.x + H * 0.15f;
  dl->AddLine(ImVec2(ax0, w.y), ImVec2(ax1 + H * 0.12f, w.y), hot, 2.0f);
  dl->AddTriangleFilled(ImVec2(ax1 + H * 0.16f, w.y - H * 0.13f), ImVec2(ax1 + H * 0.16f, w.y + H * 0.13f), ImVec2(ax1, w.y), hot);
  ImGui::Dummy(ImVec2(m1.x + fs * 12 - o.x, S(-H * 0.42f, 0).y + H * 0.2f - o.y));
}

// Nordic's PCA10059 from above, USB contacts to the left: the RESET button is the square one at the
// right end, next to the round white one (SW1).
void NordicReset() {
  const float fs = ImGui::GetFontSize(), u = fs * 1.6f;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImFont* font = ImGui::GetFont();
  const ImU32 pcb = IM_COL32(30, 105, 175, 255), pcbEdge = IM_COL32(90, 150, 210, 255), gold = IM_COL32(214, 176, 86, 255);
  const ImU32 chip = IM_COL32(28, 30, 36, 255), white = IM_COL32(235, 235, 235, 255), steel = IM_COL32(170, 175, 185, 255);
  const ImU32 hot = ImGui::GetColorU32(kWarn), silk = IM_COL32(225, 235, 245, 255);
  const ImVec2 o = ImGui::GetCursorScreenPos();
  const auto label = [&](float size, ImVec2 at, ImU32 col, const char* str, float alignX = 0) {
    const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0, str);
    dl->AddText(font, size, ImVec2(at.x - ts.x * alignX, at.y - ts.y / 2), col, str);
  };
  const float bw = u * 12, bh = u * 4.4f, plug = u * 3.2f;
  const ImVec2 b0(o.x, o.y + u * 1.6f), b1(b0.x + bw, b0.y + bh);
  // the narrower USB tongue, then the board
  const ImVec2 t0(b0.x, b0.y + bh * 0.12f), t1(b0.x + plug, b1.y - bh * 0.12f);
  dl->AddRectFilled(t0, t1, pcb, u * 0.15f);
  dl->AddRectFilled(ImVec2(b0.x + plug - u * 0.2f, b0.y), b1, pcb, u * 0.2f);
  dl->AddRect(ImVec2(b0.x + plug - u * 0.2f, b0.y), b1, pcbEdge, u * 0.2f, 0, 1.5f);
  for (int i = 0; i < 4; ++i) {   // USB contacts
    const float y = t0.y + (t1.y - t0.y) * (0.2f + 0.2f * float(i));
    dl->AddRectFilled(ImVec2(t0.x + u * 0.3f, y - u * 0.17f), ImVec2(t0.x + (i == 0 || i == 3 ? u * 2.5f : u * 2.1f), y + u * 0.17f), gold, u * 0.05f);
  }
  // castellations along both long edges
  for (int i = 0; i < 9; ++i) {
    const float x = b0.x + plug + u * 0.6f + float(i) * u * 0.95f;
    dl->AddRectFilled(ImVec2(x - u * 0.25f, b0.y), ImVec2(x + u * 0.25f, b0.y + u * 0.45f), gold, u * 0.05f);
    dl->AddRectFilled(ImVec2(x - u * 0.25f, b1.y - u * 0.45f), ImVec2(x + u * 0.25f, b1.y), gold, u * 0.05f);
  }
  // the chip
  const ImVec2 cc(b0.x + plug + u * 4.0f, (b0.y + b1.y) / 2);
  dl->AddRectFilled(ImVec2(cc.x - u * 1.3f, cc.y - u * 1.3f), ImVec2(cc.x + u * 1.3f, cc.y + u * 1.3f), chip, u * 0.08f);
  label(fs * 0.75f, cc, IM_COL32(150, 155, 165, 255), "nRF52840", 0.5f);
  // SW1 (round, white) and RESET (square)
  const ImVec2 sw1(b1.x - u * 2.6f, cc.y + u * 0.6f), rst(b1.x - u * 1.1f, cc.y + u * 0.4f);
  dl->AddRectFilled(ImVec2(sw1.x - u * 0.5f, sw1.y - u * 0.5f), ImVec2(sw1.x + u * 0.5f, sw1.y + u * 0.5f), steel, u * 0.08f);
  dl->AddCircleFilled(sw1, u * 0.33f, white, 20);
  dl->AddRectFilled(ImVec2(rst.x - u * 0.5f, rst.y - u * 0.6f), ImVec2(rst.x + u * 0.5f, rst.y + u * 0.6f), steel, u * 0.08f);
  dl->AddRectFilled(ImVec2(rst.x - u * 0.25f, rst.y - u * 0.35f), ImVec2(rst.x + u * 0.25f, rst.y + u * 0.35f), IM_COL32(110, 115, 125, 255), u * 0.05f);
  label(fs * 0.75f, ImVec2(rst.x, rst.y - u * 1.0f), silk, TR("RESET"), 0.5f);
  dl->AddCircle(rst, u * 0.95f, hot, 28, 2.0f);
  // a callout below the board
  dl->AddLine(ImVec2(rst.x, rst.y + u * 0.95f), ImVec2(rst.x, b1.y + u * 0.9f), hot, 1.5f);
  label(fs, ImVec2(rst.x, b1.y + u * 1.3f), hot, TR("Press RESET"), 0.5f);
  ImGui::Dummy(ImVec2(bw + u * 0.5f, b1.y - o.y + u * 1.9f));
}

// The Kuroshin dongle's board as it looks with the case open, chip side up and the USB plug at the bottom:
// the row of five pads at the top right, above the chip; the first and the last (RESET and GND) are
// shorted for DFU mode. Proportions measured from a photo of the board.
void KuroshinPads() {
  const float fs = ImGui::GetFontSize(), u = fs * 1.6f;   // drawing unit
  const float bw = u * 6, bh = u * 12.4f;                  // the board (photo: 2.07 tall per wide)
  const float top = fs * 1.6f;                             // room for "Short"
  const float w = bw + u * 0.4f, h = top + bh + u * 2.4f;
  const ImVec2 o = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImFont* font = ImGui::GetFont();
  const ImU32 board = IM_COL32(52, 58, 72, 255), edge = IM_COL32(120, 128, 145, 255), metal = IM_COL32(170, 175, 185, 255);
  const ImU32 pad = IM_COL32(150, 155, 165, 255), chip = IM_COL32(22, 24, 30, 255), part = IM_COL32(95, 100, 112, 255);
  const ImU32 hot = ImGui::GetColorU32(kWarn), text = ImGui::GetColorU32(ImGuiCol_Text), muted = ImGui::GetColorU32(kMuted);
  const auto centred = [&](float size, float x, float y, ImU32 col, const char* str) {
    const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0, str);
    dl->AddText(font, size, ImVec2(x - ts.x / 2, y), col, str);
  };
  const ImVec2 b0(o.x + u * 0.2f, o.y + top), b1(b0.x + bw, b0.y + bh);
  const auto X = [&](float f) { return b0.x + bw * f; };   // fractions of the board, as in the photo
  const auto Y = [&](float f) { return b0.y + bh * f; };

  // USB plug, then the board (rounded top like the case)
  const float cx = X(0.5f);
  dl->AddRectFilled(ImVec2(cx - u * 1.7f, b1.y - u * 0.3f), ImVec2(cx + u * 1.7f, o.y + h), metal, u * 0.12f);
  dl->AddRect(ImVec2(cx - u * 1.7f, b1.y - u * 0.3f), ImVec2(cx + u * 1.7f, o.y + h), edge, u * 0.12f);
  dl->AddRectFilled(b0, b1, board, u * 0.9f, ImDrawFlags_RoundCornersTop);
  dl->AddRect(b0, b1, edge, u * 0.9f, ImDrawFlags_RoundCornersTop, 1.5f);

  // the four larger holes below the chip, on the left, and a few parts around the chip
  for (int i = 0; i < 4; ++i) {
    dl->AddCircleFilled(ImVec2(X(0.17f + 0.15f * float(i)), Y(0.74f)), u * 0.32f, metal);
    dl->AddCircleFilled(ImVec2(X(0.17f + 0.15f * float(i)), Y(0.74f)), u * 0.14f, board);
  }
  for (const auto& p : {ImVec2(0.12f, 0.36f), ImVec2(0.12f, 0.45f), ImVec2(0.12f, 0.55f), ImVec2(0.88f, 0.42f),
                        ImVec2(0.88f, 0.55f), ImVec2(0.35f, 0.66f), ImVec2(0.5f, 0.66f), ImVec2(0.8f, 0.66f)})
    dl->AddRectFilled(ImVec2(X(p.x) - u * 0.22f, Y(p.y) - u * 0.12f), ImVec2(X(p.x) + u * 0.22f, Y(p.y) + u * 0.12f), part, u * 0.04f);

  // the chip
  const float cs = bw * 0.56f, cy = Y(0.51f);
  dl->AddRectFilled(ImVec2(cx - cs / 2, cy - cs / 2), ImVec2(cx + cs / 2, cy + cs / 2), chip, u * 0.12f);
  for (int i = 0; i < 7; ++i) {   // pins on each side
    const float t = -cs / 2 + cs * (float(i) + 0.5f) / 7, pw = u * 0.05f, pl = u * 0.16f;
    dl->AddRectFilled(ImVec2(cx - cs / 2 - pl, cy + t - pw), ImVec2(cx - cs / 2, cy + t + pw), metal);
    dl->AddRectFilled(ImVec2(cx + cs / 2, cy + t - pw), ImVec2(cx + cs / 2 + pl, cy + t + pw), metal);
    dl->AddRectFilled(ImVec2(cx + t - pw, cy - cs / 2 - pl), ImVec2(cx + t + pw, cy - cs / 2), metal);
    dl->AddRectFilled(ImVec2(cx + t - pw, cy + cs / 2), ImVec2(cx + t + pw, cy + cs / 2 + pl), metal);
  }
  centred(fs * 0.85f, cx, cy - fs * 0.45f, muted, "nRF52840");

  // the pad row at the top right, numbers under it, and the wire bridging 1 and 5
  const float padY = Y(0.29f), step = bw * 0.1f, r = u * 0.2f;
  float padX[5];
  for (int i = 0; i < 5; ++i) padX[i] = X(0.73f) + (float(i) - 2) * step;
  dl->AddBezierCubic(ImVec2(padX[0], padY - r), ImVec2(padX[0], b0.y - fs * 0.2f), ImVec2(padX[4], b0.y - fs * 0.2f),
                     ImVec2(padX[4], padY - r), hot, u * 0.11f);
  for (int i = 0; i < 5; ++i) {
    const bool on = i == 0 || i == 4;
    dl->AddCircleFilled(ImVec2(padX[i], padY), r, on ? hot : pad);
    dl->AddCircleFilled(ImVec2(padX[i], padY), r * 0.4f, board);
    const char n[2] = {char('1' + i), 0};
    centred(fs * 0.95f, padX[i], padY + r + u * 0.08f, on ? hot : muted, n);
  }
  centred(fs * 1.1f, X(0.73f), o.y, text, TR("Short"));
  ImGui::Dummy(ImVec2(w, h));
}

// Two to four big buttons side by side, centred; returns the one pressed (-1: none).
enum class Tint { None, Red, Green, Yellow };

// ---- tiles: big square choices with a drawn icon ----

using lh::ui::DrawIcon;
using lh::ui::Icon;
using lh::ui::kAccent;

ImU32 TintColor(Tint t) {
  switch (t) {
    case Tint::Red: return IM_COL32(240, 104, 100, 255);
    case Tint::Green: return IM_COL32(98, 206, 120, 255);
    case Tint::Yellow: return IM_COL32(242, 196, 82, 255);
    default: return kAccent;
  }
}

// Word-wrapped text in the current font, centred (or left-aligned); returns the number of lines.
// dl == nullptr only measures.
int WrapText(ImDrawList* dl, ImVec2 topLeft, float width, ImU32 col, const char* text, bool centred = true) {
  ImFont* f = ImGui::GetFont();
  const float size = ImGui::GetFontSize();
  const char* end = text + std::strlen(text);
  int lines = 0;
  while (text < end) {
    const char* lineEnd = f->CalcWordWrapPosition(size, text, end, width);
    if (dl && lineEnd > text) {
      const float w = ImGui::CalcTextSize(text, lineEnd).x;
      const float x = centred ? std::max(0.f, (width - w) / 2) : 0;
      dl->AddText(f, size, ImVec2(topLeft.x + x, topLeft.y + lines * size * 1.25f), col, text, lineEnd);
    }
    ++lines;
    text = lineEnd;
    while (text < end && (*text == ' ' || *text == '\t')) ++text;
    if (text < end && *text == '\n') ++text;
  }
  return lines;
}

struct TileSpec {
  Icon icon;
  const char* title;
  const char* subtitle = nullptr;
  Tint tint = Tint::None;
  const char* badge = nullptr;   // small tag in the corner, e.g. "Recommended"
  bool disabled = false;
  bool outlined = false;         // its border in its tint even when not hovered
};

// One tile at the cursor (w x h). wide: icon on the left, text beside it; else icon on top.
bool Tile(const TileSpec& t, float w, float h, bool wide) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + w, a.y + h);
  const bool disabled = ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled;   // inside BeginDisabled
  const bool pressed = ImGui::InvisibleButton(t.title, ImVec2(w, h));
  const bool hover = ImGui::IsItemHovered() && !disabled, held = ImGui::IsItemActive() && !disabled;
  const ImU32 accent = disabled ? IM_COL32(88, 92, 102, 255) : TintColor(t.tint);
  const ImVec4 av = ImGui::ColorConvertU32ToFloat4(accent);
  const float fs = ImGui::GetFontSize(), r = fs * 1.1f;
  dl->AddRectFilled(a, b, disabled ? IM_COL32(22, 24, 30, 200) : held ? IM_COL32(40, 44, 54, 235) : hover ? IM_COL32(44, 50, 64, 235) : IM_COL32(28, 31, 40, 225), r);
  dl->AddRect(a, b, hover || (t.outlined && !disabled) ? accent : disabled ? IM_COL32(44, 47, 56, 255) : IM_COL32(62, 68, 82, 255), r, 0,
              hover || t.outlined ? 2.f : 1.f);
  if (hover) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  const ImU32 disc = ImGui::GetColorU32(ImVec4(av.x, av.y, av.z, hover ? 0.22f : 0.13f));
  const ImU32 titleCol = disabled ? IM_COL32(104, 108, 118, 255) : IM_COL32(236, 238, 242, 255);
  const ImU32 subCol = disabled ? IM_COL32(80, 84, 94, 255) : IM_COL32(158, 163, 174, 255);
  if (wide) {
    const float side = fs * 3.2f, pad = fs * 1.4f;
    const ImVec2 ic(a.x + pad + side * 0.85f, a.y + h / 2);
    dl->AddCircleFilled(ic, side * 0.85f, disc, 48);
    DrawIcon(dl, t.icon, ic, side, accent);
    const float tx = ic.x + side * 0.85f + pad, tw = b.x - tx - pad;
    ImGui::PushFont(nullptr, lh::ui::kTitleSize);
    const int tl = WrapText(nullptr, {}, tw, 0, t.title, false);
    const float th = ImGui::GetFontSize() * 1.25f * float(tl);
    ImGui::PopFont();
    const int sl = t.subtitle ? WrapText(nullptr, {}, tw, 0, t.subtitle, false) : 0;
    const float total = th + (sl ? 4 + fs * 1.25f * float(sl) : 0);
    float y = a.y + (h - total) / 2;
    ImGui::PushFont(nullptr, lh::ui::kTitleSize);
    WrapText(dl, ImVec2(tx, y), tw, titleCol, t.title, false);
    ImGui::PopFont();
    if (t.subtitle) WrapText(dl, ImVec2(tx, y + th + 4), tw, subCol, t.subtitle, false);
  } else {
    const float side = std::min(w * 0.30f, fs * 4.4f);
    const ImVec2 ic(a.x + w / 2, a.y + fs * 1.4f + side * 0.85f);
    dl->AddCircleFilled(ic, side * 0.85f, disc, 48);
    DrawIcon(dl, t.icon, ic, side, accent);
    float y = ic.y + side * 0.85f + fs * 1.0f;
    ImGui::PushFont(nullptr, lh::ui::kTitleSize);
    y += ImGui::GetFontSize() * 1.25f * float(WrapText(dl, ImVec2(a.x + 12, y), w - 24, titleCol, t.title)) + 4;
    ImGui::PopFont();
    if (t.subtitle) WrapText(dl, ImVec2(a.x + 16, y), w - 32, subCol, t.subtitle);
  }
  if (t.badge) {
    const ImVec2 bs = ImGui::CalcTextSize(t.badge);
    const ImVec2 p0(b.x - bs.x - 24, a.y + 10), p1(b.x - 10, a.y + 10 + bs.y + 8);
    dl->AddRectFilled(p0, p1, ImGui::GetColorU32(ImVec4(av.x, av.y, av.z, 0.2f)), bs.y);
    dl->AddText(ImVec2(p0.x + 7, p0.y + 4), accent, t.badge);
  }
  return pressed;
}

// Height a tall tile needs for its text at width w.
float TallTileHeight(const TileSpec& t, float w) {
  const float fs = ImGui::GetFontSize(), side = std::min(w * 0.30f, fs * 4.4f);
  float h = fs * 1.4f + side * 1.7f + fs * 1.0f;
  ImGui::PushFont(nullptr, lh::ui::kTitleSize);
  h += ImGui::GetFontSize() * 1.25f * float(WrapText(nullptr, {}, w - 24, 0, t.title)) + 4;
  ImGui::PopFont();
  if (t.subtitle) h += fs * 1.25f * float(WrapText(nullptr, {}, w - 32, 0, t.subtitle));
  return h + fs * 1.4f;
}

// A centred row of tall tiles, all as high as the tallest; returns the one pressed (-1: none).
int Tiles(const std::vector<TileSpec>& tiles, float maxSide = 0) {
  const float gap = ImGui::GetFontSize() * 1.5f;
  const float avail = ImGui::GetContentRegionAvail().x;
  const float n = float(tiles.size());
  if (maxSide <= 0) maxSide = ImGui::GetFontSize() * 20;
  const float w = std::min(maxSide, (avail - gap * (n - 1)) / n);
  float h = w * 0.8f;
  for (const auto& t : tiles) h = std::max(h, TallTileHeight(t, w));
  const float total = w * n + gap * (n - 1);
  const float x0 = ImGui::GetCursorPosX() + std::max(0.f, (avail - total) / 2);
  int pressed = -1;
  for (size_t i = 0; i < tiles.size(); ++i) {
    if (i) ImGui::SameLine(0, gap);
    else ImGui::SetCursorPosX(x0);
    ImGui::PushID(int(i));
    ImGui::BeginDisabled(tiles[i].disabled);
    if (Tile(tiles[i], w, h, false)) pressed = int(i);
    ImGui::EndDisabled();
    ImGui::PopID();
  }
  return pressed;
}

// A centred grid of wide tiles (icon on the left), cols per row; returns the one pressed (-1: none).
// rowWidth: the whole row's width (0: as wide as two-column tiles allow), so rows of 2 and 3 line up.
int TileGrid(const std::vector<TileSpec>& tiles, int cols, float rowWidth = 0) {
  const float fs = ImGui::GetFontSize(), gap = fs * 1.2f;
  const float avail = ImGui::GetContentRegionAvail().x;
  const float w = rowWidth > 0 ? (std::min(rowWidth, avail) - gap * float(cols - 1)) / float(cols)
                               : std::min(fs * 34, (avail - gap * float(cols - 1)) / float(cols));
  // text column width as Tile lays it out (wide)
  const float side = fs * 3.2f, pad = fs * 1.4f, tw = w - (pad + side * 1.7f + pad) - pad;
  float h = fs * 8;
  for (const auto& t : tiles) {
    ImGui::PushFont(nullptr, lh::ui::kTitleSize);
    float th = ImGui::GetFontSize() * 1.25f * float(WrapText(nullptr, {}, tw, 0, t.title, false));
    ImGui::PopFont();
    if (t.subtitle) th += 4 + fs * 1.25f * float(WrapText(nullptr, {}, tw, 0, t.subtitle, false));
    h = std::max(h, th + fs * 2.4f);
  }
  const int used = std::min<int>(cols, int(tiles.size()));
  const float x0 = ImGui::GetCursorPosX() + std::max(0.f, (avail - (w * float(used) + gap * float(used - 1))) / 2);
  int pressed = -1;
  for (size_t i = 0; i < tiles.size(); ++i) {
    if (i % size_t(cols)) ImGui::SameLine(0, gap);
    else {
      if (i) ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y * 2));
      ImGui::SetCursorPosX(x0);
    }
    ImGui::PushID(int(i));
    ImGui::BeginDisabled(tiles[i].disabled);
    if (Tile(tiles[i], w, h, true)) pressed = int(i);
    ImGui::EndDisabled();
    ImGui::PopID();
  }
  return pressed;
}

// The end of a flash: what to do next (green) beside Flash another device (blue). 0: the first, 1: another.
TileSpec DoneSpec(bool guided) {
  return {Icon::Check, TR("Done"), guided ? TR("Back to the setup") : TR("Back to the main menu"), Tint::Green};
}

// failed: another go at it is the way on, and nothing says Done.
int DoneTiles(TileSpec first, const char* again_label = nullptr, bool failed = false) {
  TileSpec again{Icon::Refresh, again_label ? again_label : TR("Flash another device"), nullptr, Tint::None};
  if (failed) {
    again = {Icon::Refresh, TR("Try again"), nullptr, Tint::Green};
    first = {Icon::Restore, first.subtitle, nullptr, Tint::None};
  }
  first.outlined = again.outlined = true;
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.4f));
  switch (TileGrid({again, first}, 2, ImGui::GetFontSize() * 64)) {   // the way on at the right
    case 0: return 1;
    case 1: return 0;
    default: return -1;
  }
}

// A centred heading over a row of tiles.
void Prompt(const char* text) {
  ImGui::PushFont(nullptr, lh::ui::kTitleSize);
  const float avail = ImGui::GetContentRegionAvail().x;
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (avail - ImGui::CalcTextSize(text).x) / 2));
  ImGui::TextUnformatted(text);
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.6f));
}

// A soft blue box with a hint.
void Note(const char* text) {
  const float avail = ImGui::GetContentRegionAvail().x, w = std::min(avail, ImGui::GetFontSize() * 52);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - w) / 2);
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.16f, 0.24f, 0.38f, 0.75f));
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ImGui::GetFontSize() * 0.6f);
  ImGui::BeginChild(text, ImVec2(w, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
  const float fs = ImGui::GetFontSize();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 c(p.x + fs * 0.7f, p.y + fs * 0.6f);
  dl->AddCircle(c, fs * 0.62f, kAccent, 24, 1.6f);
  dl->AddLine(ImVec2(c.x, c.y - fs * 0.05f), ImVec2(c.x, c.y + fs * 0.32f), kAccent, 2);
  dl->AddCircleFilled(ImVec2(c.x, c.y - fs * 0.3f), 1.4f, kAccent);
  ImGui::Indent(fs * 2);
  Wrapped(text);
  ImGui::Unindent(fs * 2);
  ImGui::EndChild();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
}

// Where a centred column of notices starts (they're at most 52 characters' width wide).
float ColumnX() {
  const float avail = ImGui::GetContentRegionAvail().x;
  return ImGui::GetCursorPosX() + std::max(0.f, (avail - std::min(avail, ImGui::GetFontSize() * 52)) / 2);
}

// A red box: a heading and what to know. centred: in the notices' column, rounded like them.
void Warning(const char* heading, const char* body, bool centred = false) {
  const float avail = ImGui::GetContentRegionAvail().x, w = centred ? std::min(avail, ImGui::GetFontSize() * 52) : 0;
  if (centred) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - w) / 2);
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.45f, 0.10f, 0.10f, 1));
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, centred ? ImGui::GetFontSize() * 0.6f : 0.f);
  ImGui::BeginChild(heading, ImVec2(w, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
  ImGui::PushFont(nullptr, lh::ui::kTitleSize);
  ImGui::TextUnformatted(heading);
  ImGui::PopFont();
  ImGui::PushFont(nullptr, 0.f);
  Wrapped(body);
  ImGui::PopFont();
  ImGui::EndChild();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
}

// A blue box: lines of a notice, each a size up from the page's; warn: that line in the warning colour.
struct NoticeLine { const char* text; bool warn = false; bool big = false; };
void Notice(const char* id, const std::vector<NoticeLine>& lines) {
  const float avail = ImGui::GetContentRegionAvail().x, w = std::min(avail, ImGui::GetFontSize() * 52);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - w) / 2);
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.16f, 0.24f, 0.38f, 0.75f));
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ImGui::GetFontSize() * 0.6f);
  ImGui::BeginChild(id, ImVec2(w, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
  ImGui::PushFont(nullptr, 0.f);
  for (size_t i = 0; i < lines.size(); ++i) {
    if (i) ImGui::Spacing();
    if (lines[i].warn) ImGui::PushStyleColor(ImGuiCol_Text, kWarn);
    if (lines[i].big) ImGui::PushFont(nullptr, lh::ui::kTitleSize);
    Wrapped(lines[i].text);
    if (lines[i].big) ImGui::PopFont();
    if (lines[i].warn) ImGui::PopStyleColor();
  }
  ImGui::PopFont();
  ImGui::EndChild();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
}

// A big button, centred on the page.
bool CentredButton(const char* label, float width) {
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (ImGui::GetContentRegionAvail().x - width) / 2));
  return BigButton(label, width);
}

// A green button: the step to take next.
bool GreenButton(const char* label, float width, float height = 0) {
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.50f, 0.28f, 1));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.27f, 0.60f, 0.34f, 1));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.19f, 0.43f, 0.24f, 1));
  const bool clicked = BigButton(label, width, height);
  ImGui::PopStyleColor(3);
  return clicked;
}

// A quiet grey button, for the way off the usual path.
bool GreyButton(const char* label, float width = 0) {
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.22f, 0.27f, 1));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.28f, 0.34f, 1));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.17f, 0.19f, 0.23f, 1));
  const bool clicked = BigButton(label, width);
  ImGui::PopStyleColor(3);
  return clicked;
}

void JobLog(const Job& job) {
  for (const auto& line : job.LogLines()) ImGui::BulletText("%s", line.c_str());
}

// A flash in progress, with what not to do meanwhile, big: it's the moment people unplug things.
void ProgressBar(const Job& job, const char* keep = nullptr) {
  ImGui::PushFont(nullptr, lh::ui::kTitleSize);
  ImGui::TextColored(kWarn, "%s", keep ? keep : TR("Don't unplug it until it's done"));
  ImGui::PopFont();
  const std::string text = job.StatusText();
  ImGui::TextUnformatted(text.empty() ? TR("Working...") : text.c_str());
  char pct[16];
  std::snprintf(pct, sizeof pct, "%.0f%%", job.Progress() * 100);
  ImGui::ProgressBar(job.Progress(), ImVec2(-1, 0), pct);
}

// A device openhouse doesn't know: never flashed (headsets and other devices show up here too), only
// what's needed to add it (its id, serial, USB id) and a link to report it.
void UnknownDevice(uint32_t hwid, const std::string& serial, const std::string& usb, const std::string& key) {
  ImGui::Indent();
  char line[200];
  std::snprintf(line, sizeof line, "Unknown device: ID %08X, serial %s%s%s", hwid, serial.c_str(), usb.empty() ? "" : ", USB ", usb.c_str());
  ImGui::TextColored(kWarn, "%s", line);
  ImGui::TextColored(kMuted, TR("Not flashable. Report it so it can be added"));
  if (ImGui::SmallButton((TR("Report on GitHub##") + key).c_str())) {
    std::string s;   // URL-safe: letters, digits and '-' as they are, the rest %XX
    for (unsigned char c : serial) {
      char e[4];
      std::snprintf(e, sizeof e, "%%%02X", c);
      s += std::isalnum(c) || c == '-' ? std::string(1, char(c)) : std::string(e);
    }
    char url[512];
    std::snprintf(url, sizeof url,
                  "https://github.com/YusufOzmen01/openhouse/issues/new?title=New%%20device%%20ID%%3A%%20%08X&body=ID%%20%08X%%0ASerial%%20%s%%0AUSB%%20%s%%0ADevice%%3A%%20",
                  hwid, hwid, s.c_str(), usb.empty() ? "-" : usb.c_str());
    OpenInFileManager(Path(url));
  }
  ImGui::Unindent();
}


// SteamVR's own 1.0 base station firmware: the newest numbered lighthouse_tx_htc_2_0 image
// (436), never the rescue ones.
fs::path StockBaseStationImage(const fs::path& steamvr) {
  fs::path best;
  int bestVersion = -1;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(steamvr / "tools" / "lighthouse" / "firmware" / "lighthouse_tx" / "archive" / "htc_2.0", ec)) {
    const std::string name = Utf8(e.path().filename());
    const std::string prefix = "lighthouse_tx_htc_2_0-";
    if (name.rfind(prefix, 0) != 0 || e.path().extension() != ".bin") continue;
    const int version = std::atoi(name.c_str() + prefix.size());
    if (version > bestVersion) { bestVersion = version; best = e.path(); }
  }
  return best;
}

// The lhbs image in the package's firmwares/basestation folder.
fs::path OurBaseStationImage() {
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(FirmwareFolder() / "basestation", ec))
    if (e.path().extension() == ".bin") return e.path();
  return {};
}

// A device row's radio: its colour (stock: none; Doorman: green when current, yellow when older)
// and what to show next to it.
struct RadioState {
  const ImVec4* color = nullptr;
  std::string text;
};
RadioState DescribeRadio(uint32_t version, RadioFamily family) {
  static std::map<RadioFamily, uint32_t> ours;
  if (!ours.count(family)) ours[family] = OurRadioVersion(family);
  char text[64];
  if (!version) return {nullptr, "Radio: unknown"};
  if (!IsDoormanRadio(version)) {
    std::snprintf(text, sizeof text, "Radio: stock %u", version);
    return {nullptr, text};
  }
  const bool current = ours[family] && version == ours[family];
  std::snprintf(text, sizeof text, current ? "Radio: doorman %08X" : "Radio: doorman %08X (update)", version);
  return {current ? &kGood : &kWarn, text};
}

// Device lists fill the page down to what's under them: a warning line, Flash and Back.
float DeviceListReserve() {
  const ImGuiStyle& st = ImGui::GetStyle();
  return ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeight() * 1.6f + st.ItemSpacing.y +
         ImGui::GetFrameHeightWithSpacing() + st.ItemSpacing.y * 2;
}

// The board picked (DoormanDongleInfo::board) is on Nordic's open DFU bootloader.
bool PickedNordicDfu(int board) {
  const auto* b = lh::doorman_boards::Find(board, false);
  return b && std::strcmp(b->bootloader, "nordic_dfu") == 0;
}

// The package's dongle firmware: one zip per board (lh/dongle_firmware.hpp).
fs::path DongleFolder() { return FirmwareFolder() / "dongle"; }

// One file of a board's zip, written to the temp folder for the steps that take a file; empty if it's missing.
fs::path Extracted(const lh::doorman_boards::Board& b, const std::string& entry) {
  std::error_code ec;
  const fs::path to = fs::temp_directory_path(ec) / ("openhouse-" + std::string(b.name) + "-" + entry);
  return lh::dongle_firmware::Extract(DongleFolder(), b, entry, to) ? to : fs::path{};
}

// The image a self-update writes: its board's, for the bank it isn't running.
std::vector<uint8_t> BankImage(const DoormanDongleInfo& d) {
  std::vector<uint8_t> image;
  if (const auto* b = d.Board()) lh::dongle_firmware::Read(DongleFolder(), *b, lh::doorman_boards::BankEntry(d.bank), &image);
  return image;
}

// The dongle firmware this package carries (its boards' zips), 0 if it has none.
uint16_t PackagedDongleVersion() { return lh::dongle_firmware::PackageVersion(DongleFolder()); }

// The Index radio's image (its zip's image.bin).
fs::path IndexImage() {
  for (const auto& b : lh::doorman_boards::kBoards)
    if (b.indexRadio) return Extracted(b, "image.bin");
  return {};
}
// A receiver radio's Doorman image (its own product string, so it reads as its receiver, not Valve Index): a Tundra
// receiver's build, or a NekoVR one's, synced or Index HMD.
fs::path NekoImage(bool sync, bool tundra) {
  for (const auto& b : lh::doorman_boards::kBoards)
    if (b.nekoRadio && b.tundra == tundra && (tundra || b.nekoSync == sync)) return Extracted(b, "image.bin");
  return {};
}
// What a synced NekoVR receiver's radios shipped with (Valve VR Radio, sync build): what Restore puts back on them.
fs::path NekoSyncStockImage() { return FirmwareFolder() / "radio" / "valve-vr-radio-sync.bin"; }
// The image for a receiver's radio (a synced NekoVR receiver, an Index HMD one or a Tundra one): restore: its stock
// firmware (Valve VR Radio, which a Tundra receiver's radios run too; "" SteamVR's Index firmware); else the Doorman
// build for it.
std::string NekoImageFor(bool sync, bool restore, bool tundra) {
  if (restore) return sync || tundra ? Utf8(NekoSyncStockImage()) : std::string();
  return Utf8(NekoImage(sync && !tundra, tundra));
}
// A radio on the hub runs the synced receiver's Doorman build, which goes on any radio of a receiver judged synced.
// A busy one (no board read) says so by its product string.
bool HubRunsSyncBuild(const std::vector<NekoVrRadio>& radios, const std::string& hub) {
  return std::any_of(radios.begin(), radios.end(), [&](const NekoVrRadio& r) {
    return r.hub == hub && ((r.state == NekoVrRadio::State::Doorman && r.dongle.NekoSync()) ||
                            (r.state == NekoVrRadio::State::Busy && r.dongle.product == "Doorman NekoVR Sync Radio"));
  });
}

// A device's radio is ours but not the packaged one.
bool RadioNeedsUpdate(const DongleSlot& s) {
  if (!s.answered || !s.device.model.known || !IsDoormanRadio(s.device.radioVersion)) return false;
  static std::map<RadioFamily, uint32_t> ours;
  if (!ours.count(s.device.model.family)) ours[s.device.model.family] = OurRadioVersion(s.device.model.family);
  const uint32_t v = ours[s.device.model.family];
  return v && s.device.radioVersion != v;
}

// An off device's remembered radio is ours and differs from this package's.
bool StoredRadioNeedsUpdate(const DongleSlot& s) {
  if (!s.paired || s.answered || !IsDoormanRadio(s.storedRadio)) return false;
  const RadioFamily family = s.storedRadio >> 24 == 0x6A ? RadioFamily::Newer : RadioFamily::Tracker10;
  const uint32_t v = OurRadioVersion(family);
  return v && s.storedRadio != v;
}

// The dongles, each with how many of its connected devices' radios have an update (Home, the pick page).
// "OHDG-1041EDCB..." -> "1041EDCB", as the dongle manager shows it.
std::string ShortSerial(const std::string& s) { return s.rfind("OHDG-", 0) == 0 ? s.substr(5, 8) : s.substr(0, 8); }
// "Holyiot 21017 1041EDCB": the board and its serial in short, as the dongle manager names a dongle.
std::string DongleLabel(const DoormanDongleInfo& d) {
  const auto* b = d.Board();
  const std::string name = !b ? TR("Doorman Dongle") : b->indexRadio ? TR("Valve Index Radio") : b->display;
  return name + " " + (d.hubPort ? lh::i18n::Fmt(TR("Radio %d"), d.hubPort) : ShortSerial(d.serial));
}

std::set<std::string> ConnectedDongleSerials() {
  std::set<std::string> serials;
  for (const auto& d : FindDoormanDongles())
    if (!d.serial.empty()) serials.insert(lh::slimevr_flash::NormalizeSerial(d.serial));
  return serials;
}

bool VerifyFlashedDongle(Job& job, const std::string& expectedSerial, const lh::doorman_boards::Board& board,
                         const std::set<std::string>& donglesBefore, const std::string& location = {}) {
  const uint16_t expectedVersion = lh::dongle_firmware::Version(DongleFolder(), board);
  if (!expectedVersion) {
    job.Fail(TR("couldn't read the firmware version from the selected board package"));
    return false;
  }
  if (expectedSerial.empty() && location.empty() && !board.indexRadio) {
    job.Fail(TR("firmware written; no device identity available to verify the receiver after restart"));
    return false;
  }
  const auto start = std::chrono::steady_clock::now();
  const auto limit = std::chrono::seconds(20);
  bool sawTarget = false;
  for (;;) {
    const auto elapsed = std::chrono::steady_clock::now() - start;
    if (elapsed >= limit) break;
    job.Status(0.8f + 0.2f * std::chrono::duration<float>(elapsed) / std::chrono::duration<float>(limit), TR("Verifying"));
    for (const auto& d : FindDoormanDongles()) {
      const std::string gotSer = lh::slimevr_flash::NormalizeSerial(d.serial);
      const bool isTarget = !expectedSerial.empty()
                                ? lh::slimevr_flash::SerialMatches(gotSer, expectedSerial)
                                : (!gotSer.empty() && donglesBefore.count(gotSer) == 0);
      if (!isTarget) continue;
      const std::string actualLocation = location.empty() ? "" : lh::dfu::DoormanUsbLocation(d.serial);
      if (!location.empty() && actualLocation != location) continue;
      sawTarget = true;
      const lh::slimevr_flash::DoormanProbe probe{d.serial, d.board, d.firmware};
      if (lh::slimevr_flash::MatchesExpectedDoorman(probe, expectedSerial, board.id, expectedVersion, donglesBefore,
                                                   location, actualLocation)) {
        char text[256];
        std::snprintf(text, sizeof text, TR("%s is working (firmware %04X)"), DongleLabel(d).c_str(), d.firmware);
        job.Log(text);
        job.Status(1, TR("Done"));
        return true;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  job.Fail(sawTarget ? TR("the dongle showed up with an unexpected state or didn't answer, replug it and try again")
                     : TR("the flashed dongle didn't show up after flashing, replug it and try again"));
  return false;
}

uint16_t IndexRadioVersion() { return lh::dongle_firmware::Version(DongleFolder(), *lh::doorman_boards::Find(4, false)); }
uint16_t NekoVersion() {   // both NekoVR builds come from the same firmware: either one's
  uint16_t v = 0;
  for (const auto& b : lh::doorman_boards::kBoards)
    if (b.nekoRadio) {
      const uint16_t x = lh::dongle_firmware::Version(DongleFolder(), b);
      if (!x) return 0;   // one missing: neither is offered (which one a radio needs is only known in its bootloader)
      v = x;
    }
  return v;
}

// Where a NekoVR receiver's radios are, from the Index page.
const char* NekoVrPageHint(bool restoreOnly) {
  return restoreOnly ? TR("NekoVR and Tundra receivers have their own page in Restore Stock Firmware")
                     : TR("NekoVR and Tundra receivers have their own page in Other Receivers");
}

// A NekoVR radio's state, as its row shows it.
std::string NekoVrState(const NekoVrRadio& r) {
  switch (r.state) {
    case NekoVrRadio::State::NekoVr: return r.tundra ? TR("Tundra's firmware") : TR("NekoVR's firmware");
    case NekoVrRadio::State::Valve: return TR("Valve's Index firmware");
    case NekoVrRadio::State::Bootloader: return TR("In its bootloader");
    case NekoVrRadio::State::Doorman: return r.dongle.firmware ? lh::i18n::Fmt(TR("Doorman (firmware %04X)"), r.dongle.firmware) : TR("Doorman");
    case NekoVrRadio::State::Busy: break;   // no row
  }
  return {};
}

// The stock Valve radios (28DE:2102) not behind a NekoVR receiver, which has its own page.
// dongles: FindDoormanDongles(), shared with the caller's own check.
std::vector<std::string> StockOffNekoVr(const std::vector<DoormanDongleInfo>& dongles) {
  auto stock = FindIndexRadios();
  std::vector<std::string> bootloaders;
  for (const auto& p : lh::dfu::FindValveBootloaders()) bootloaders.push_back(p.serial);
  for (const auto& r : FindNekoVrRadios(stock, bootloaders, dongles)) std::erase(stock, r.serial);
  return stock;
}

// Everything Flash Valve DFU can flash: radios on Valve's firmware (28DE:2102), ones in Valve's bootloader (28DE:2104)
// and Doorman builds for that bootloader, each with the receiver it's in, if any.
std::vector<ValveDfuDevice> FindValveDfuDevices() {
  std::vector<ValveDfuDevice> out;
  const auto dongles = FindDoormanDongles();
  std::vector<lh::dfu::ValvePort> bootloaders = lh::dfu::FindValveBootloaders();
  std::vector<std::string> blSerials;
  for (const auto& p : bootloaders) blSerials.push_back(p.serial);
  const auto stock = FindIndexRadios();
  const auto receivers = FindNekoVrRadios(stock, blSerials, dongles);
  const auto where = [&](const std::string& serial) {
    for (const auto& r : receivers)
      if (r.serial == serial || r.dongle.serial == serial)
        return lh::i18n::Fmt(r.tundra ? TR("Tundra Receiver, radio %d") : TR("NekoVR Receiver, radio %d"), r.port);
    return std::string();
  };
  for (const auto& s : stock) out.push_back({s, TR("Valve's radio firmware"), where(s)});
  for (const auto& s : blSerials) out.push_back({s, TR("In its bootloader"), where(s)});
  for (const auto& d : dongles) {
    const auto* b = d.Board();
    if (!b || std::strcmp(b->bootloader, "valve_serial") != 0) continue;
    ValveDfuDevice v{d.serial, lh::i18n::Fmt(TR("Doorman (firmware %04X)"), d.firmware), where(d.serial), true, d};
    if (v.where.empty() && !d.hub.empty()) v.where = lh::i18n::Fmt(TR("NekoVR Receiver, radio %d"), d.hubPort);
    out.push_back(v);
  }
  return out;
}

// A firmware Flash Valve DFU writes: Doorman for Valve's bootloader (each board's build) or Valve's own.
struct ValveDfuImage {
  const char* title;
  const char* note;
  std::string path;   // "" SteamVR's Index radio firmware, out of its package
  bool sync;          // signed at the Valve VR Radio sync build's version (lh::valve_radio::NekoSignVersion)
  bool found;
};
std::vector<ValveDfuImage> ValveDfuImages(bool doorman, const fs::path& steamvr) {
  std::error_code ec;
  if (!doorman) {
    const std::string package = IndexRadioPackage(Utf8(steamvr));
    return {{TR("Index HMD"), TR("Valve's radio firmware for the Index headset, from your SteamVR. Use it on an Index headset's radio "
                                 "or a radio that came with Index HMD firmware"), "", false, !package.empty()},
            {TR("Valve VR Radio"), TR("Valve's firmware for Watchman dongles. Use it on a Valve VR Radio dongle, a synced NekoVR "
                                      "receiver, a Tundra receiver or a custom Watchman dongle"),
             Utf8(NekoSyncStockImage()), true, fs::exists(NekoSyncStockImage(), ec)}};
  }
  std::vector<ValveDfuImage> out;
  for (const auto& b : lh::doorman_boards::kBoards) {
    if (std::strcmp(b.bootloader, "valve_serial") != 0) continue;
    const char* note = b.indexRadio ? TR("For a Valve Index headset's radios")
                     : b.tundra     ? TR("For a Tundra Labs SW receiver's radios")
                     : b.nekoSync   ? TR("For radios that came with Valve VR Radio firmware, like a synced NekoVR receiver or a custom Watchman dongle")
                                    : TR("For radios that came with Index HMD firmware, like an Index HMD NekoVR receiver");
    const fs::path image = Extracted(b, "image.bin");
    out.push_back({b.display, note, Utf8(image), b.nekoSync, !image.empty()});
  }
  return out;
}

// A Doorman radio into Valve's bootloader. Behind a WCH hub (a NekoVR receiver, counted as one yet or not) serial is set
// to the bootloader that comes up on that hub port, whatever else appears (its serial there isn't its Doorman one);
// elsewhere it stays "", for the bootloader that appears. false with error set (or, elsewhere, left empty).
// hub/port: where the caller already knows it is (a receiver's radio never takes the serial-less path); else looked up.
bool DoormanBootloader(const DoormanDongleInfo& d, std::string& serial, std::string* error, std::string hub = {}, int port = 0) {
  if (!port) port = lh::dfu::NekoVrHubPort(0x6767, 0x0727, d.serial, &hub);
  if (!port) return RebootToBootloader(d);
  if (!RebootToBootloader(d)) { *error = TR("couldn't open the dongle, close SteamVR and doorman-dongle-manager"); return false; }
  // 15 s by the clock; only Valve bootloaders are looked at (a full scan commands every Doorman dongle).
  for (const auto start = std::chrono::steady_clock::now(); std::chrono::steady_clock::now() - start < std::chrono::seconds(15);) {
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    for (const auto& p : lh::dfu::FindValveBootloaders()) {
      std::string at;
      if (lh::dfu::NekoVrHubPort(0x28DE, 0x2104, p.serial, &at) == port && at == hub) {
        serial = p.serial;
        return true;
      }
    }
  }
  *error = TR("the radio didn't come up in its bootloader: unplug the receiver, plug it back in and try again");
  return false;
}

// A NekoVR receiver's Doorman radio into Valve's bootloader on its hub port. Returns that serial, or "" with error set.
std::string NekoVrBootloader(const NekoVrRadio& r, std::string* error) {
  // Its HID path as it is now: on Linux the hidraw node can change while earlier radios are flashed.
  const auto radios = FindNekoVrRadios();
  const auto now = std::find_if(radios.begin(), radios.end(), [&](const NekoVrRadio& n) {
    return n.hub == r.hub && n.port == r.port && (n.state == NekoVrRadio::State::Doorman || n.state == NekoVrRadio::State::Busy);
  });
  if (now == radios.end()) {
    *error = TR("it isn't answering on Doorman: close SteamVR and the dongle manager, or unplug the receiver, plug it back in and try again");
    return "";
  }
  std::string serial;
  DoormanBootloader(now->dongle, serial, error, r.hub, r.port);
  return serial;
}

// A NekoVR radio into Valve's bootloader: a Valve radio by its chip id (FlashIndexRadio finds it); ours on its hub port,
// named by NekoVrBootloader once FlashIndexRadio has loaded everything.
lh::valve_radio::EnterDfu NekoVrEnter(const NekoVrRadio& r) {
  return [r](std::string& serial, std::string* why) {
    if (r.state != NekoVrRadio::State::Doorman) return TriggerIndexRadioDfu(serial);
    serial = NekoVrBootloader(r, why);
    return !serial.empty();
  };
}

// Whether the receiver on hub is a synced one (lh::valve_radio::kNekoSyncVersion): a radio on the synced build says so,
// else what each reachable radio's bootloader holds (one left in its bootloader too), read without writing anything (an
// image of "-" writes nothing). Not synced with error set: a busy radio, a failed read or a picked radio missing from the
// scan (restarting) left it unknown. picked: one receiver's radios, as the page saw them.
bool NekoVrReceiverSynced(Job& j, const std::vector<NekoVrRadio>& picked, const std::string& package, std::string* error) {
  using S = NekoVrRadio::State;
  const std::string& hub = picked.front().hub;
  const auto receiver = FindNekoVrRadios();
  if (HubRunsSyncBuild(receiver, hub)) return true;
  for (const auto& p : picked)
    if (error->empty() && std::none_of(receiver.begin(), receiver.end(), [&](const NekoVrRadio& r) { return r.hub == hub && r.port == p.port; }))
      *error = lh::i18n::Fmt(TR("Radio %d"), p.port) + ": " + TR("it didn't come back as expected: unplug the receiver, plug it back in and flash it again");
  for (const auto& r : receiver) {
    if (r.hub != hub) continue;
    if (r.state == S::Busy) {
      if (error->empty()) *error = lh::i18n::Fmt(TR("Radio %d is on Doorman but isn't answering: close SteamVR and the dongle manager"), r.port);
      continue;
    }
    j.Status(0, lh::i18n::Fmt(TR("Radio %d: reading which firmware it came with"), r.port));
    std::string why;
    bool read = false;
    uint32_t held = 0;
    FlashIndexRadio(r.state == S::Doorman ? "" : r.serial, NekoVrEnter(r), false, "", package, [](float, const std::string&) {},
                    &why, [&](uint32_t& version) { held = version; read = true; return std::string("-"); });
    j.Log("Radio " + std::to_string(r.port) + ": " + (read ? "holds " + std::to_string(held) : "not read (" + why + ")"));
    if (!read && error->empty()) *error = lh::i18n::Fmt(TR("Radio %d"), r.port) + ": " + why;
    // Back out of its bootloader before the next one goes in: one that left an app until it's back in one; one that was
    // already in its bootloader (it may have no app to go to) until its hub port shows again once its reset has taken.
    const bool wasBootloader = r.state == S::Bootloader;
    if (read && wasBootloader) std::this_thread::sleep_for(std::chrono::seconds(2));
    for (const auto start = std::chrono::steady_clock::now(); read && std::chrono::steady_clock::now() - start < std::chrono::seconds(20);) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      const auto now = FindNekoVrRadios();
      if (std::any_of(now.begin(), now.end(), [&](const NekoVrRadio& n) {
            return n.hub == hub && n.port == r.port && (wasBootloader || n.state != S::Bootloader);
          }))
        break;
    }
    if (read && held == lh::valve_radio::kNekoSyncVersion) { error->clear(); return true; }
  }
  return false;
}

// After a flash: talks to every radio on the hub for a while, as the driver would. A receiver whose hub or USB controller
// can't carry all of its radios' interfaces drops radios, lists fewer interfaces or puts one in the USB fail-safe; then
// every radio goes to compatibility mode (4 slots, 2 interfaces each). Only turns it on, never off.
void NekoVrUsbCheck(Job& j, const std::string& hub) {
  using S = NekoVrRadio::State;
  const auto onHub = [&] {
    std::vector<NekoVrRadio> v;
    for (auto& r : FindNekoVrRadios()) if (r.hub == hub && r.state == S::Doorman && r.dongle.firmware >= 0x005A) v.push_back(r);
    return v;
  };
  auto radios = onHub();
  if (radios.empty()) return;
  if (std::all_of(radios.begin(), radios.end(), [](const NekoVrRadio& r) { return ReadDongleUsb(r.dongle).compat; })) return;
  const size_t count = radios.size();
  int drops = 0, short_ = 0, failsafe = 0, quiet = 0;
  constexpr int kSeconds = 20;
  const auto start = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - start < std::chrono::seconds(kSeconds)) {
    const float f = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count() / kSeconds;
    j.Status(f, TR("Checking the USB connection"));
    const auto now = onHub();
    drops += now.size() < count;
    for (const auto& r : now) {
      const DongleUsb u = ReadDongleUsb(r.dongle);
      quiet += !u.answered;
      failsafe += u.mode == 2;
      short_ += u.answered && u.mode == 0 && u.interfaces < 5;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
  }
  j.Log("USB check: " + std::to_string(drops) + " drops, " + std::to_string(short_) + " short, " + std::to_string(failsafe) +
        " fail-safe, " + std::to_string(quiet) + " not answering");
  if (!failsafe && drops < 2 && short_ < 2 && quiet < 3) return;
  j.Status(1, TR("Turning on Compatibility Mode"));
  int set = 0;
  for (const auto& r : onHub()) set += SetDongleCompat(r.dongle, true);
  j.Log("USB unstable, compatibility mode on for " + std::to_string(set) + " radios");
  j.Log(TR("The USB connection wasn't stable. Compatibility Mode is on, 4 slots per radio. Turn it off in Doorman Dongle Manager."));
}

// Flashes Doorman on (restore: their original firmware) one receiver's NekoVR radios one at a time, each checked by its
// hub port. Which build (or stock firmware) they get is the receiver's (NekoVrReceiverSynced): a synced receiver's
// radios hold the Valve VR Radio sync build's version (kNekoSyncVersion), and get it back if one lost it; an Index HMD
// receiver's an Index one, decided once before any is written so a receiver never ends up half one build. With no radio
// saying synced it writes nothing and sets *ask: the user says which it came with (chosen, NekoVR's order lists it), as an
// older restore signed every radio at SteamVR's version. A synced Flash also takes the hub's board-23 Doorman radios. Stops at
// the first that fails.
bool FlashNekoVrRadios(Job& j, const std::vector<NekoVrRadio>& radios, bool restore, const std::string& steamvr,
                       std::optional<bool> chosen, std::atomic<bool>* ask) {
  const std::string package = IndexRadioPackage(steamvr);   // the signed reference; an Index HMD radio's restore image
  const uint16_t version = NekoVersion();
  if (!restore && !version) { j.Fail(TR("couldn't read the firmware version from the selected board package")); return false; }
  if (radios.empty()) return true;
  // A Tundra receiver has one build and Valve VR Radio as its stock firmware: nothing to ask.
  const bool tundra = radios.front().tundra;
  std::error_code ec;
  if (restore && !fs::exists(NekoSyncStockImage(), ec)) { j.Fail(TR("firmware not found in the firmwares folder")); return false; }
  bool sync = chosen.value_or(false) && !tundra;
  if (chosen && !sync && !tundra && HubRunsSyncBuild(FindNekoVrRadios(), radios.front().hub)) {   // a radio already says synced
    j.Log("Index HMD picked, but a radio runs the synced build: synced");
    sync = true;
  }
  if (!chosen && !tundra) {
    std::string unknown;   // decided on less than the whole receiver: nothing is written (it could still turn out synced)
    sync = NekoVrReceiverSynced(j, radios, package, &unknown);   // the callers pass one receiver's radios
    if (!unknown.empty()) { j.Fail(unknown); return false; }
    if (!sync) {
      *ask = true;
      j.Fail(TR("No radio on this receiver shows which firmware it came with. Nothing was written."));
      return false;
    }
  }
  std::vector<NekoVrRadio> list = radios;
  if (!restore && sync) {   // the pick leaves out board-23 radios already on this version: synced, they need board 24 too
    for (const auto& now : FindNekoVrRadios())
      if (now.hub == radios[0].hub && now.state == NekoVrRadio::State::Doorman && now.dongle.NekoRadio() && !now.dongle.NekoSync() &&
          std::none_of(list.begin(), list.end(), [&](const NekoVrRadio& r) { return r.port == now.port; }))
        list.push_back(now);
    std::sort(list.begin(), list.end(), [](const NekoVrRadio& a, const NekoVrRadio& b) { return a.port < b.port; });
  }
  const float n = float(list.size());
  for (size_t i = 0; i < list.size(); ++i) {
    // As it is now: the probe takes every radio it read out of its bootloader, into its app if it has one (a new serial).
    // Not found or busy: as the page saw it.
    NekoVrRadio r = list[i];
    for (const auto& now : FindNekoVrRadios())
      if (now.hub == r.hub && now.port == r.port && now.state != NekoVrRadio::State::Busy) r = now;
    const std::string name = lh::i18n::Fmt(TR("Radio %d"), r.port);
    const auto status = [&](float f, const std::string& what) { j.Status((float(i) + f) / n, name + ": " + what); };
    const bool ours = r.state == NekoVrRadio::State::Doorman;
    std::string error;
    const auto imageFor = [&](uint32_t& version) {
      const uint32_t held = version;
      version = lh::valve_radio::NekoSignVersion(sync, held);
      const std::string image = NekoImageFor(sync, restore, tundra);
      j.Log("Radio " + std::to_string(r.port) + ": " + (tundra ? "Tundra" : sync ? "synced" : "Index HMD") + " receiver (held " + std::to_string(held) +
            ", signed at " + std::to_string(version) + "), " + (image.empty() ? "SteamVR's Index firmware" : Utf8(fs::u8path(image).filename())));
      return image;
    };
    bool ok = FlashIndexRadio(ours ? "" : r.serial, NekoVrEnter(r), restore, "", package,
                              [&](float f, const std::string& what) { status(f * 0.8f, what); }, &error, imageFor);
    if (ok) {
      ok = false;
      bool busy = false;   // on our Doorman build but held (SteamVR or the dongle manager grabs it once it's back)
      const auto start = std::chrono::steady_clock::now();
      const auto limit = std::chrono::seconds(20);   // for that port to come back as asked, by the clock
      while (!ok && std::chrono::steady_clock::now() - start < limit) {
        status(0.8f + 0.2f * std::chrono::duration<float>(std::chrono::steady_clock::now() - start) / std::chrono::duration<float>(limit),
               TR("Verifying"));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        busy = false;
        for (const auto& now : FindNekoVrRadios()) {
          if (now.hub != r.hub || now.port != r.port) continue;
          if (now.state == NekoVrRadio::State::Busy) busy = true;
          // Back as asked: a stock app (either name: a synced receiver's names itself as NekoVR's, an Index HMD one's as
          // Valve's); Doorman as the build for its receiver.
          if (restore ? now.state == NekoVrRadio::State::NekoVr || now.state == NekoVrRadio::State::Valve
                      : now.state == NekoVrRadio::State::Doorman && now.dongle.firmware == version && now.dongle.NekoRadio() &&
                            now.dongle.NekoSync() == sync && now.dongle.Tundra() == tundra && now.dongle.Banked())
            ok = true;
        }
      }
      if (!ok && busy && !restore) {   // stop: a build that boots but never answers mustn't go on every radio
        j.Log("Radio " + std::to_string(r.port) + ": flashed, firmware not confirmed (busy)");
        std::string text = lh::i18n::Fmt(TR("Radio %d is on Doorman but isn't answering: close SteamVR and the dongle manager"), r.port);
        if (i + 1 < list.size()) text += ". " + std::string(TR("Then press Flash all again to do the rest."));
        j.Fail(text);
        return false;
      }
      if (!ok) error = TR("it didn't come back as expected: unplug the receiver, plug it back in and flash it again");
    }
    if (!ok) {
      std::string text = name + ": " + error;
      if (i + 1 < list.size()) text += ". " + std::string(TR("The radios after it weren't touched."));
      j.Fail(text);
      return false;
    }
    j.Log("Radio " + std::to_string(r.port) + ": done");   // the log is English, as the Index job's
  }
  if (!restore) NekoVrUsbCheck(j, radios.front().hub);
  j.Status(1, TR("Done"));
  return true;
}

std::vector<DoormanDongleInfo> FindDongleUpdates() {
  auto dongles = FindDoormanDongles();
  for (auto& d : dongles) {
    if (d.NekoRadio()) d.hubPort = lh::dfu::NekoVrHubPort(0x6767, 0x0727, d.serial, &d.hub);
    int n = 0;
    for (const auto& s : ScanDongleSlots(d)) n += RadioNeedsUpdate(s) || StoredRadioNeedsUpdate(s);
    d.oldRadios = n;
  }
  return dongles;
}

// The dongle's firmware or one of its devices' radios differs from this package's.
bool HasUpdate(const DoormanDongleInfo& d) {
  const uint16_t packaged = PackagedDongleVersion();
  return (packaged && (d.firmware != packaged || d.ValveSingleImage())) || d.oldRadios > 0;
}


}  // namespace

void Job::Start(std::function<bool(Job&)> work, bool devices) {
  Reset();
  running_ = true;
  thread_ = std::thread([this, work, devices] {
    bool ok = false;
    std::unique_lock lock(g_deviceMutex, std::defer_lock);
    if (devices) lock.lock();  // a stopped scan may still be finishing
    try {
      ok = work(*this);
    } catch (const std::exception& e) {
      Fail(e.what());
    }
    ok_ = ok;
    finished_ = true;
    running_ = false;
  });
}

void Ui::SetUpImGui(float k) {
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  ImGui::GetStyle() = ImGuiStyle();
  ImGui::StyleColorsDark();
  ImGuiStyle& style = ImGui::GetStyle();
  style.WindowRounding = 0;
  style.FrameRounding = 2;
  style.FramePadding = ImVec2(10, 7);
  style.ItemSpacing = ImVec2(10, 9);
  style.WindowPadding = ImVec2(18, 14);
  style.ScaleAllSizes(k);
  style.FontScaleMain = k;
  lh::ui::ApplyTheme(k);
}

// Shortcuts are asked for: unticked once, later installs (and updates) leave them out too.
bool WantShortcuts() {
  std::error_code ec;
  return !fs::exists(ConfigDirectory() / "installer_no_shortcuts", ec);
}

bool WantDesktop() {
  std::error_code ec;
  return !fs::exists(ConfigDirectory() / "installer_no_desktop", ec);
}

void SetWant(const char* name, bool want) {
  std::error_code ec;
  const fs::path file = ConfigDirectory() / name;
  if (want) { fs::remove(file, ec); return; }
  fs::create_directories(file.parent_path(), ec);
  std::ofstream out(file, std::ios::binary);
  if (out) out << "1\n";
}

void SetWantShortcuts(bool want) { SetWant("installer_no_shortcuts", want); }
void SetWantDesktop(bool want) { SetWant("installer_no_desktop", want); }

bool SetupDismissed() {
  std::error_code ec;
  return fs::exists(ConfigDirectory() / "installer_setup_done", ec);
}

void MarkSetupDone() {
  std::error_code ec;
  const fs::path dir = ConfigDirectory();
  fs::create_directories(dir, ec);
  std::ofstream out(dir / "installer_setup_done", std::ios::binary);
  if (out) out << "1\n";
}

Ui::Ui() {
  steamvr_ = FindSteamVR();
  askSteamVR_ = steamvr_.root.empty();
  shortcuts_ = WantShortcuts();
  desktop_ = WantDesktop();
  RefreshStatus();
  // Opened with no openhouse installed: the guided setup, until it's finished or skipped once.
  if (!status_.openhouse && !Replaced() && !SetupDismissed()) {
    inSetupGuide_ = true;
    guideStep_ = GuideStep::Welcome;
    page_ = Page::SetupGuide;
  }
}

bool Ui::PackageNewer() {
  if (!status_.openhouse) return false;
  // Installed before the version marker (1.0.3 or older): anything here is newer.
  if (status_.version.empty()) return true;
  if (!order_ || orderFor_ != status_.version) {
    orderFor_ = status_.version;
    order_ = std::make_shared<std::atomic<int>>(-1);
    const std::string installed = status_.version;
    // Numbers alone answer at once; a GitHub compare (two builds of one version) on a thread.
    // Anything that isn't a clear "newer" (older, the same, no answer) stays a reinstall.
    static const char* const kOrder[] = {"older", "the same", "newer", "unknown"};
    const auto decided = [installed](lh::BuildOrder o, const char* how) {
      std::fprintf(stderr, "openhouse-installer: installed v%s, this package v%s is %s (%s): %s\n", installed.c_str(),
                   lh::kVersion, kOrder[int(o)], how, o == lh::BuildOrder::Newer ? "update" : "reinstall");
    };
    lh::BuildOrder quick = lh::CompareBuilds(installed, lh::kVersion, [](const std::string&) { return std::string(); });
    // Two builds of one version: whichever was built later, when both say (no GitHub needed).
    if (quick == lh::BuildOrder::Unknown && status_.buildTime > 0)
      quick = LH_BUILD_TIME > status_.buildTime ? lh::BuildOrder::Newer
            : LH_BUILD_TIME < status_.buildTime ? lh::BuildOrder::Older : lh::BuildOrder::Same;
    if (quick != lh::BuildOrder::Unknown) { order_->store(int(quick)); decided(quick, "by version"); }
    else std::thread([order = order_, installed, decided] {
      const lh::BuildOrder o = lh::CompareBuilds(installed, lh::kVersion, lh::GithubGet);
      order->store(int(o));
      decided(o, "GitHub compare");
    }).detach();
  }
  return order_->load() == int(lh::BuildOrder::Newer);
}

// openhouse was installed and SteamVR doesn't run it: a SteamVR update put its own driver file back
// over openhouse's, or (openhouse as a driver of its own, status_.registered) SteamVR's settings
// have its own lighthouse driver on again or openhouse's turned off.
bool Ui::Replaced() const {
  if (status_.openhouse || !status_.driverFound) return false;
  std::error_code ec;
  const fs::path data = DataDirectory();
  return status_.registered || status_.backup || fs::exists(data / "package", ec) || fs::exists(data / "openhouse-overlay.vrmanifest", ec);
}

int Ui::InstallAction() { return Replaced() ? 3 : !status_.openhouse ? 0 : PackageNewer() ? 1 : 2; }

void Ui::RefreshStatus() { status_ = steamvr_.root.empty() ? DriverStatus{} : ReadStatus(steamvr_.root); }

void Ui::ShowForTest(const std::string& page) {
  if (page == "kuroshin") { Go(Page::Dongle); dongleBoard_ = 3; dongleStep_ = DongleStep::Detect; }
  else if (page == "dongle") Go(Page::Dongle);
  else if (page == "install") Go(Page::Install);
  else if (page == "slimevr") { Go(Page::Dongle); dongleStep_ = DongleStep::SlimeVr; }
  else if (page == "others") { Go(Page::Dongle); dongleStep_ = DongleStep::Other; }
  else if (page == "generic840") { Go(Page::Dongle); dongleBoard_ = 5; dongleStep_ = DongleStep::Detect; }
  else if (page == "holyiot") { Go(Page::Dongle); dongleBoard_ = 1; dongleStep_ = DongleStep::Detect; }
  else if (page == "nordic") { Go(Page::Dongle); dongleBoard_ = 2; dongleStep_ = DongleStep::Detect; }
  else if (page == "promicro") { Go(Page::Dongle); dongleBoard_ = 0; dongleStep_ = DongleStep::Detect; }
  else if (page == "home") Go(Page::Home);
  else if (page == "pick") Go(Page::DongleUpdatePick);
  else if (page == "setup") StartGuide();
  else if (page == "choose") { StartGuide(); guideStep_ = GuideStep::Choose; }
  else if (page == "doormanmenu") { inSetupGuide_ = true; guideStep_ = GuideStep::Choose; Go(Page::DoormanMenu); }
  else if (page == "dongleguide") { inSetupGuide_ = true; guideStep_ = GuideStep::Choose; doormanAccepted_ = true; Go(Page::ReceiverMenu); }
  else if (page == "devicesguide") { inSetupGuide_ = true; Go(Page::RadioMenu); }
  else if (page == "valvedfu") Go(Page::ValveDfu);
  else if (page == "valvedfu-pick") { Go(Page::ValveDfu); valveDfuStep_ = ValveDfuStep::Pick; valveDfu_.Start(FindValveDfuDevices, 2.0); }
  else if (page == "valvedfu-kind") { Go(Page::ValveDfu); valveDfuStep_ = ValveDfuStep::Kind; }
  else if (page == "valvedfu-doorman") { Go(Page::ValveDfu); valveDfuStep_ = ValveDfuStep::Firmware; valveDfuDoorman_ = true; }
  else if (page == "valvedfu-stock") { Go(Page::ValveDfu); valveDfuStep_ = ValveDfuStep::Firmware; valveDfuDoorman_ = false; }
  else if (page == "pairguide") { inSetupGuide_ = true; Go(Page::PairGuide); }
  else if (page == "wireddone") {    // devices just flashed (nothing written)
    inSetupGuide_ = true;
    Go(Page::RadioWired);
    radioStep_ = RadioStep::Done;
    job_.Start([](Job&) { return true; });
  }
  else if (page == "wiredfailed") {
    inSetupGuide_ = true;
    Go(Page::RadioWired);
    radioStep_ = RadioStep::Done;
    job_.Start([](Job& j) { j.Fail(NOTR("test")); return false; });
  }
  else if (page == "dongledone") {   // a dongle just flashed (nothing written)
    Go(Page::Dongle);
    dongleStep_ = DongleStep::Flashing;
    job_.Start([](Job&) { return true; });
  }
  else if (page == "others2") Go(Page::MultiDongleMenu);
  else if (page == "devicetype") Go(Page::DeviceType);
  else if (page == "advanced" || page == "tools") Go(Page::Advanced);
  else if (page == "flash") Go(Page::FlashMenu);
  else if (page == "doorman") Go(Page::DoormanMenu);
  else if (page == "doormanpick") { Go(Page::DoormanMenu); doormanAccepted_ = true; }
  else if (page == "receiver") Go(Page::ReceiverMenu);
  else if (page == "radio") Go(Page::RadioMenu);
  else if (page == "wireless") Go(Page::RadioWireless);
  else if (page == "wired") Go(Page::RadioWired);
  else if (page == "base") Go(Page::BaseStation);
  else if (page == "restore") Go(Page::RestoreMenu);
  else if (page == "neko") { Go(Page::Dongle); indexRestoreOnly_ = false; nekoPicked_.reset(); WatchNekoVr(); }
  else if (page.rfind("page:", 0) == 0) {   // any page by number, except the one that downloads and installs
    testOnly_ = true;
    if (Page(std::atoi(page.c_str() + 5)) != Page::SelfUpdate) Go(Page(std::atoi(page.c_str() + 5)));
  }
  else if (page == "update") {
    testOnly_ = true;   // a snapshot never updates anything
    const auto dongles = FindDoormanDongles();
    if (!dongles.empty()) updateDongle_ = dongles.front();
    Go(Page::DongleUpdate);
  }
}

void Ui::Go(Page page) {
  baseDrives_.Stop();
  dongleSeen_.Stop();
  wired_.Stop();
  wireless_.Stop();
  homeDongles_.Stop();
  homeWatching_ = false;
  updateSlots_.Stop();
  valveDfu_.Stop();
  if (!job_.Running()) job_.Reset();
  page_ = page;
  checked_.clear();
  acceptShown_.clear();
  if (page == Page::Home || page == Page::Advanced) inSetupGuide_ = false;
  // Doorman's notice is read again on the way in: from the flash menu, the guided setup or Home.
  if (page == Page::Home || page == Page::Advanced || page == Page::FlashMenu || page == Page::SetupGuide) doormanAccepted_ = false;
  if (page == Page::DeviceType) deviceTypeAccepted_ = false;
  if (page == Page::Home) ReleaseDeviceHandles();
  RefreshStatus();
  installAction_ = InstallAction();
  switch (page) {
    case Page::BaseStation:
    case Page::RestoreBase:
      baseStep_ = BaseStep::Warning;
      confirmed10_ = false;
      break;
    case Page::Dongle: dongleStep_ = DongleStep::Board; nekoJob_ = false; indexRestore_ = false; break;
    case Page::ValveDfu:
      valveDfuStep_ = ValveDfuStep::Warning;
      valveDfuPicked_.clear();
      valveDfuImage_ = -1;
      break;
    case Page::RadioWired:
    case Page::RestoreRadio:
      radioStep_ = RadioStep::Choose;
      stockChoice_.clear();
      stockModels_ = steamvr_.root.empty() ? std::vector<StockModel>{} : StockModels(steamvr_.root);
      wired_.Start(FindWiredDevices, 2.0);
      break;
    case Page::DongleUpdate: {
      std::lock_guard l(updateMutex_);
      updateResults_.clear();
      updateSnapshot_.clear();
      const DoormanDongleInfo dongle = updateDongle_;
      updateSlots_.Start([dongle] { return ScanDongleSlots(dongle); }, 2.0);
      break;
    }
    case Page::DeviceType: {
      std::lock_guard l(kindsMutex_);
      kinds_.clear();  // read again: a device may have been switched elsewhere meanwhile
      kindTarget_.clear();
      wired_.Start(FindWiredDevices, 2.0);
      break;
    }
    case Page::RadioWireless:
    case Page::RestoreRadioWireless:
      radioStep_ = RadioStep::Choose;
      stockChoice_.clear();
      stockModels_ = steamvr_.root.empty() ? std::vector<StockModel>{} : StockModels(steamvr_.root);
      wireless_.Start(FindWirelessDevices, 3.0);
      break;
    default: break;
  }
}

void Ui::Back(Page to) {
  RegisterBack([this, to] { Go(to); }, to == Page::Home ? TR("< Home") : TR("< Back"));
}

void Ui::RegisterBack(std::function<void()> action, const char* label) {
  backAction_ = std::move(action);
  backLabel_ = label ? label : TR("< Back");
}

void Ui::Draw(float width, float height) {
  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(ImVec2(width, height));
  ImGui::Begin(TR("openhouse installer"), nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
  lh::ui::Snow(ImGui::GetWindowDrawList(), ImVec2(0, 0), ImVec2(width, height));
  Header();
  ImGui::Separator();
  ImGui::Spacing();
  // A fixed strip at the top for the page's back button. The page registers its back action while it draws
  // (RegisterBack / Back), and the button is drawn into this strip afterwards, so it keeps the same spot no
  // matter how far the content below it runs or scrolls.
  const ImVec2 backAt = ImGui::GetCursorScreenPos();
  const float backH = ImGui::GetFontSize() * 2.1f;
  backAction_ = nullptr;
  ImGui::Dummy(ImVec2(0, backH));
  ImGui::BeginChild("page", ImVec2(0, -(ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2)));
  switch (page_) {
    case Page::Home: Home(); break;
    case Page::SelfUpdate: SelfUpdatePage(); break;
    case Page::Install: InstallPage(true); break;
    case Page::Uninstall: InstallPage(false); break;
    case Page::FlashMenu: FlashMenu(); break;
    case Page::BaseStation: BaseStationPage(false); break;
    case Page::DoormanMenu: DoormanMenu(); break;
    case Page::ReceiverMenu: ReceiverMenu(); break;
    case Page::MultiDongleMenu: MultiDongleMenu(); break;
    case Page::Dongle: DonglePage(); break;
    case Page::RadioMenu: RadioMenu(); break;
    case Page::ValveDfu: ValveDfuPage(); break;
    case Page::PairGuide: PairGuidePage(); break;
    case Page::RadioWired: RadioWiredPage(false); break;
    case Page::RadioWireless: RadioWirelessPage(false); break;
    case Page::RestoreRadioWireless: RadioWirelessPage(true); break;
    case Page::RestoreRadioMenu: RestoreRadioMenu(); break;
    case Page::RestoreMenu: RestoreMenu(); break;
    case Page::RestoreBase: BaseStationPage(true); break;
    case Page::RestoreRadio: RadioWiredPage(true); break;
    case Page::DeviceType: DeviceTypePage(); break;
    case Page::DongleUpdatePick: DongleUpdatePick(); break;
    case Page::DongleUpdate: DongleUpdatePage(); break;
    case Page::Advanced: AdvancedPage(); break;
    case Page::SetupGuide: SetupGuidePage(); break;
  }
  ImGui::EndChild();
  Footer();
  SteamVRPrompt();
  if (backAction_) {
    ImGui::SetCursorScreenPos(backAt);
    ImGui::BeginDisabled(job_.Running());
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetFontSize() * 1.2f, ImGui::GetFontSize() * 0.4f));
    if (ImGui::Button(backLabel_)) backAction_();
    ImGui::PopStyleVar();
    ImGui::EndDisabled();
  }
  ImGui::End();
}

void Ui::Header() {
  const float side = ImGui::GetFontSize() * 4;
  if (logo_) {
    ImGui::Image(static_cast<ImTextureID>(logo_), ImVec2(side, side));
    ImGui::SameLine();
  }
  ImGui::BeginGroup();
  ImGui::PushFont(nullptr, lh::ui::kLargeSize);
  ImGui::TextUnformatted(NOTR("openhouse"));
  ImGui::PopFont();
  ImGui::TextColored(kMuted, TR("Installer v%s"), lh::kVersion);
  ImGui::EndGroup();
  {
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float w = lh::ui::LanguageComboWidth() + (drawScale_ ? gap + lh::ui::ScaleComboWidth() : 0);
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - w));
    lh::ui::LanguageCombo();
    if (drawScale_) {
      ImGui::SameLine(0, gap);
      drawScale_();
    }
  }
}

// Bottom: what's installed now, and where SteamVR is.
void Ui::Footer() {
  ImGui::Separator();
  if (steamvr_.root.empty()) {
    ImGui::TextColored(kBad, TR("SteamVR not found"));
  } else if (!status_.driverFound) {
    ImGui::TextColored(kBad, TR("SteamVR's lighthouse driver not found"));
  } else if (status_.openhouse) {
    if (status_.version.empty()) ImGui::TextColored(kGood, TR("Installed: openhouse (1.0.3 or older)"));
    else ImGui::TextColored(kGood, TR("Installed: openhouse v%s"), status_.version.c_str());
  } else {
    ImGui::TextColored(kMuted, TR("Installed: SteamVR's own driver"));
  }
  const char* label = steamvr_.root.empty() ? TR("Choose SteamVR folder") : TR("Change SteamVR folder");
  if (!steamvr_.root.empty()) {
    ImGui::SameLine(0, ImGui::GetFontSize() * 2);
    // Long paths lose their start, so the button always fits.
    const float room = ImGui::GetWindowWidth() - ImGui::GetCursorPosX() - ImGui::GetStyle().WindowPadding.x -
                       ImGui::CalcTextSize(label).x - ImGui::GetFontSize() * 3;
    if (FlatpakSteam(steamvr_.root)) {
      // The path says little here; that it's Flatpak's matters.
      ImGui::TextColored(kWarn, TR("SteamVR: Flatpak (not fully tested)"));
    } else {
      // Too wide: the path loses whole characters from its start, after a fixed "SteamVR: ..." of any length.
      std::string path = Utf8(steamvr_.root), where = "SteamVR: " + path;
      while (!path.empty() && ImGui::CalcTextSize(where.c_str()).x > room) {
        size_t cut = 1;
        while (cut < path.size() && (static_cast<unsigned char>(path[cut]) & 0xC0) == 0x80) ++cut;
        path.erase(0, cut);
        where = TR("SteamVR: ...") + path;
      }
      ImGui::TextColored(kMuted, "%s", where.c_str());
    }
  }
  ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x -
                                                         ImGui::CalcTextSize(label).x - ImGui::GetStyle().FramePadding.x * 2));
  ImGui::BeginDisabled(job_.Running());
  if (ImGui::SmallButton(label)) askSteamVR_ = true;
  ImGui::EndDisabled();
}

void Ui::SteamVRPrompt() {
  if (askSteamVR_) {
    ImGui::OpenPopup(TR("SteamVR folder"));
    askSteamVR_ = false;
    std::snprintf(steamvrInput_, sizeof steamvrInput_, "%s", Utf8(steamvr_.root).c_str());
    steamvrError_.clear();
  }
  ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 44, 0));
  if (!ImGui::BeginPopupModal(TR("SteamVR folder"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
  if (steamvr_.root.empty()) {
    ImGui::TextColored(kWarn, TR("SteamVR not found. Pick its folder"));
  }
  ImGui::TextColored(kMuted, TR("Usually Steam/steamapps/common/SteamVR"));
#ifndef _WIN32
  ImGui::TextColored(kMuted, TR("Flatpak Steam isn't fully tested"));
#endif
  ImGui::Spacing();
  ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 7);
  ImGui::InputText("##steamvr", steamvrInput_, sizeof steamvrInput_);
  ImGui::SameLine();
  if (ImGui::Button(TR("Browse..."), ImVec2(-1, 0))) {
    const std::string picked = PickFolder(TR("Choose the SteamVR folder"));
    if (!picked.empty()) std::snprintf(steamvrInput_, sizeof steamvrInput_, "%s", picked.c_str());
  }
  if (!steamvrError_.empty()) ImGui::TextColored(kBad, "%s", steamvrError_.c_str());
  ImGui::Spacing();
  if (BigButton(TR("Use this folder"), ImGui::GetFontSize() * 14)) {
    fs::path chosen = Path(steamvrInput_);
    // A Steam library or Steam itself picked by mistake: the SteamVR folder in it.
    for (const fs::path& c : {chosen, chosen / "SteamVR", chosen / "common" / "SteamVR", chosen / "steamapps" / "common" / "SteamVR"})
      if (IsSteamVRFolder(c)) { chosen = c; break; }
    if (IsSteamVRFolder(chosen)) {
      steamvr_.root = chosen;
      steamvr_.saved = true;
      RememberSteamVR(chosen);
      RefreshStatus();
      ImGui::CloseCurrentPopup();
    } else {
      steamvrError_ = TR("That isn't a SteamVR folder");
    }
  }
  ImGui::SameLine();
  if (BigButton(steamvr_.root.empty() ? TR("Not now") : TR("Cancel"), ImGui::GetFontSize() * 10)) ImGui::CloseCurrentPopup();
  ImGui::EndPopup();
}

// Linux, before talking to devices: the udev rule that lets this user open them.
bool Ui::DeviceAccess() {
  if (Now() - accessChecked_ > 2.0) {
    haveAccess_ = DeviceAccessInstalled();
    accessChecked_ = Now();
  }
  if (haveAccess_) return true;
  ImGui::TextColored(kWarn, TR("Device access isn't set up"));
  ImGui::BeginDisabled(closeJob_.Running());
  if (BigButton(closeJob_.Running() ? TR("Setting up...") : TR("Set up device access"))) {
    closeJob_.Start([](Job& j) {
      std::string error;
      if (!InstallDeviceAccess(&error)) { j.Fail(error); return false; }
      return true;
    }, false);
    accessChecked_ = -1;
  }
  ImGui::EndDisabled();
  if (closeJob_.Finished()) {
    if (!closeJob_.Ok()) ImGui::TextColored(kBad, TR("Failed: %s"), closeJob_.Error().c_str());
    accessChecked_ = -1;
  }
  return false;
}

bool Ui::RuntimesClosed() {
  if (Now() - runningChecked_ > 1.0) {
    running_ = RunningRuntimes();
    runningChecked_ = Now();
  }
  if (running_.empty()) return true;
  // --install: the user already chose to update from the overlay.
  if (autoInstall_ && !autoClosed_ && !closeJob_.Running()) {
    autoClosed_ = true;
    closeJob_.Start([](Job& j) {
      if (!CloseRuntimes()) { j.Fail(TR("Couldn't close them, close them manually")); return false; }
      return true;
    }, false);
  }
  std::string list;
  for (const auto& n : running_) list += (list.empty() ? "" : ", ") + n;
  ImGui::PushTextWrapPos(0);
  ImGui::TextColored(kWarn, TR("Close these first: %s"), list.c_str());
  ImGui::PopTextWrapPos();
  ImGui::BeginDisabled(closeJob_.Running());
  if (BigButton(closeJob_.Running() ? TR("Closing...") : TR("Close them"))) {
    closeJob_.Start([](Job& j) {
      if (!CloseRuntimes()) { j.Fail(TR("Couldn't close them, close them manually")); return false; }
      return true;
    }, false);
  }
  ImGui::EndDisabled();
  if (closeJob_.Finished() && !closeJob_.Ok()) ImGui::TextColored(kBad, "%s", closeJob_.Error().c_str());
  return false;
}

// ---- home ----

void Ui::Home() {
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.6f));
  // Doorman Dongles on other firmware than this package's.
  if (!homeWatching_) {
    homeDongles_.Start(FindDongleUpdates, 5.0, true);
    homeWatching_ = true;
  }
  int outdated = 0;
  for (const auto& d : homeDongles_.Value()) outdated += HasUpdate(d);
  static std::string installSub;
  const bool installed = status_.openhouse;
  const bool replaced = Replaced();
  const bool newer = installed && PackageNewer();
  const bool showDriverOnHome = !installed || replaced || newer;
  if (replaced) installSub = status_.registered ? TR("openhouse is turned off in SteamVR. Click to turn it back on")
                                                : TR("SteamVR replaced openhouse. Click to restore the openhouse driver");
  else if (!installed) installSub = lh::i18n::Fmt(TR("Replaces SteamVR's tracking driver (v%s) for better tracking and stability"), lh::kVersion);
  else installSub = lh::i18n::Fmt(TR("Updates the SteamVR tracking driver to v%s"), lh::kVersion);
  const char* dongleSub = outdated ? TR("Update available for connected Doorman devices")
                                   : TR("Update already-flashed Doorman dongles & devices to match this version");
#ifdef _WIN32
  static const fs::path manager = ExeDirectory() / "apps" / "doorman-dongle-manager.exe";
#else
  static const fs::path manager = ExeDirectory() / "apps" / "doorman-dongle-manager";
#endif
  const float fs = ImGui::GetFontSize();
  const float rowW = ImGui::GetContentRegionAvail().x;
  if (!showDriverOnHome) {
    const std::string readyText = status_.version.empty()
                                      ? std::string(TR("openhouse driver is installed and ready"))
                                      : lh::i18n::Fmt(TR("openhouse v%s is installed and ready"), status_.version.c_str());
    const float pillW = std::min(rowW, ImGui::CalcTextSize(readyText.c_str()).x + fs * 4.2f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (rowW - pillW) / 2);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.22f, 0.14f, 0.88f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.24f, 0.62f, 0.34f, 0.85f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, fs * 0.6f);
    ImGui::BeginChild("##installed_banner", ImVec2(pillW, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = fs * 0.52f;
    const ImVec2 c(p.x + r + fs * 0.1f, p.y + fs * 0.52f);
    dl->AddCircleFilled(c, r, IM_COL32(46, 160, 67, 55), 24);
    dl->AddCircle(c, r, IM_COL32(72, 204, 102, 255), 24, 1.5f);
    const ImVec2 pts[3] = {
        ImVec2(c.x - r * 0.42f, c.y + r * 0.02f),
        ImVec2(c.x - r * 0.10f, c.y + r * 0.36f),
        ImVec2(c.x + r * 0.46f, c.y - r * 0.34f),
    };
    dl->AddPolyline(pts, 3, IM_COL32(72, 204, 102, 255), 0, 2.0f);
    ImGui::Indent(fs * 1.7f);
    ImGui::TextColored(kGood, "%s", readyText.c_str());
    ImGui::Unindent(fs * 1.7f);
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    ImGui::Dummy(ImVec2(0, fs * 0.6f));
  }
  Prompt(TR("What would you like to do?"));
  const char* driverBadge = (!installed || replaced) ? TR("Required") : nullptr;
  const TileSpec flashTile{Icon::Chip, TRC("home tile", "Flash Firmware"), TR("Doorman for dongles and devices, lhbs for 1.0 base stations"), Tint::None, TR("Optional")};
  const TileSpec updateTile{Icon::Update, TR("Update Devices"), dongleSub, outdated ? Tint::Yellow : Tint::None};
  const TileSpec managerTile{Icon::Dongle, TR("Dongle Manager"), TR("Pair trackers and manage dongles running Doorman firmware")};
  const TileSpec advTile{Icon::Settings, TR("Advanced"),
                         TR("Reinstall or uninstall the driver, restore stock firmware, convert device configs")};

  if (showDriverOnHome) {
    const TileSpec driverTile =
        replaced ? TileSpec{Icon::Wrench, TR("Repair Driver"), installSub.c_str(), Tint::Yellow, driverBadge}
                 : TileSpec{Icon::Download, installed ? TR("Update Driver") : TR("Install Driver"),
                            installSub.c_str(), Tint::Green, driverBadge};
    switch (TileGrid({driverTile, flashTile}, 2, rowW)) {
      case 0: Go(Page::Install); break;
      case 1: Go(Page::FlashMenu); break;
      default: break;
    }
    ImGui::Dummy(ImVec2(0, fs * 0.4f));
    switch (TileGrid({updateTile, managerTile, advTile}, 3, rowW)) {
      case 0:
        if (const fs::path u = UpdaterApp(); !u.empty()) StartApp(u);
        else Go(Page::DongleUpdatePick);
        break;
      case 1:
        homeDongles_.Stop();
        homeWatching_ = false;
        ReleaseAllDeviceHandles();
        StartApp(manager);
        break;
      case 2: Go(Page::Advanced); break;
      default: break;
    }
  } else {
    switch (TileGrid({flashTile, updateTile, managerTile, advTile}, 2, rowW)) {
      case 0: Go(Page::FlashMenu); break;
      case 1:
        if (const fs::path u = UpdaterApp(); !u.empty()) StartApp(u);
        else Go(Page::DongleUpdatePick);
        break;
      case 2:
        homeDongles_.Stop();
        homeWatching_ = false;
        ReleaseAllDeviceHandles();
        StartApp(manager);
        break;
      case 3: Go(Page::Advanced); break;
      default: break;
    }
  }
  ImGui::Dummy(ImVec2(0, fs * 0.8f));
  if (CentredButton(TR("Guided Setup"), fs * 14)) StartGuide();
}

// ---- advanced ----

void Ui::AdvancedPage() {
  Title(TR("Advanced & Maintenance"));
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize()));
  const bool installed = status_.openhouse;
  const bool replaced = Replaced();
  static std::string reinstallSub;
  reinstallSub = installed ? lh::i18n::Fmt(TR("Reinstalls the SteamVR tracking driver (v%s)"), lh::kVersion)
                           : TR("openhouse isn't installed");
  const std::vector<TileSpec> tiles{
      {Icon::Refresh, TRC("home tile", "Reinstall Driver"),
       reinstallSub.c_str(),
       Tint::Yellow, nullptr, !installed || replaced},
      {Icon::Trash, TRC("home tile", "Uninstall openhouse"),
       replaced ? TR("Cleans up what's left of openhouse") : installed ? TR("Removes openhouse apps, shortcuts, and restores SteamVR's driver") : TR("openhouse isn't installed"),
       Tint::Red, nullptr, !installed && !replaced},
      {Icon::Restore, TR("Restore Stock Firmware"), TR("Replaces openhouse's firmware with Valve's")},
      {Icon::Tracker, TR("Convert Device Config"), TR("Turn controllers into trackers and back"), Tint::Yellow},
      {Icon::Chip, TR("Flash Valve DFU"), TR("Flash any device with Valve's bootloader. Advanced users only"), Tint::Red}};
  switch (TileGrid(tiles, 2)) {
    case 0: Go(Page::Install); break;
    case 1: Go(Page::Uninstall); break;
    case 2: Go(Page::RestoreMenu); break;
    case 3: Go(Page::DeviceType); break;
    case 4: Go(Page::ValveDfu); break;
    default: break;
  }
  Back(Page::Home);
}

// ---- guided setup ----

void Ui::StartGuide() {
  inSetupGuide_ = true;
  guideStep_ = GuideStep::Welcome;
  Go(Page::SetupGuide);
}

bool Ui::Accept(const char* label, bool* value, bool wait) {
  const double now = ImGui::GetTime();
  const double shown = acceptShown_.try_emplace(label, now).first->second;
  const int left = inSetupGuide_ || wait ? int(std::ceil(5.0 - (now - shown))) : 0;
  if (left > 0) *value = false;
  ImGui::BeginDisabled(left > 0);
  const bool changed = ImGui::Checkbox(label, value);
  ImGui::EndDisabled();
  if (left > 0) {
    ImGui::SameLine(0, ImGui::GetFontSize());
    ImGui::TextColored(kWarn, TR("Please read the above first (%d)"), left);
  }
  return changed;
}

// The guided setup, for someone who downloaded openhouse and opened it without reading anything: what openhouse is,
// its driver's install page, then how they'd like to use it. Doorman and lhbs open their own pages, with every
// warning they have, and each comes back here.
void Ui::SetupGuidePage() {
  const float fs = ImGui::GetFontSize(), avail = ImGui::GetContentRegionAvail().x;
  const auto centred = [&](const char* text, ImVec4 col) {
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (avail - ImGui::CalcTextSize(text).x) / 2));
    ImGui::TextColored(col, "%s", text);
  };
  const auto wrappedCentred = [&](const char* text, float width) {   // a paragraph, each line centred
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 at(ImGui::GetCursorScreenPos().x + std::max(0.f, (avail - width) / 2), ImGui::GetCursorScreenPos().y);
    const int lines = WrapText(dl, at, width, ImGui::GetColorU32(ImGuiCol_Text), text);
    ImGui::Dummy(ImVec2(avail, ImGui::GetFontSize() * 1.25f * float(lines)));
  };
  const auto grey = [] {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.22f, 0.28f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.28f, 0.31f, 0.39f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.16f, 0.18f, 0.23f, 1));
  };
  const auto green = [] {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.50f, 0.28f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.27f, 0.60f, 0.34f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.19f, 0.43f, 0.24f, 1));
  };
  const auto finish = [this] {
    MarkSetupDone();
    inSetupGuide_ = false;
    Go(Page::Home);
  };

  if (guideStep_ == GuideStep::Welcome) {
    ImGui::Dummy(ImVec2(0, fs * 2.5f));
    if (logo_) {
      const float side = fs * 7;
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - side) / 2);
      ImGui::Image(static_cast<ImTextureID>(logo_), ImVec2(side, side));
      ImGui::Spacing();
    }
    ImGui::PushFont(nullptr, lh::ui::kTitleSize * 2);
    centred(NOTR("openhouse"), ImGui::GetStyleColorVec4(ImGuiCol_Text));
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, fs * 0.8f));
    ImGui::PushFont(nullptr, lh::ui::kTitleSize);
    wrappedCentred(TR("openhouse is a replacement driver for SteamVR Lighthouse Tracking to improve your tracking experience!"),
                   std::min(avail, fs * 44));
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, fs * 2.5f));
    const float bw = fs * 14, gap = fs * 1.5f;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (avail - bw * 2 - gap) / 2));
    green();
    if (BigButton(TR("Next"), bw, fs * 3)) Go(Page::Install);
    ImGui::PopStyleColor(3);
    ImGui::SameLine(0, gap);
    grey();
    if (BigButton(TR("Skip Guided Setup"), bw, fs * 3)) skipAsked_ = true;
    ImGui::PopStyleColor(3);
    if (skipAsked_) {
      ImGui::OpenPopup(TR("Skip the guided setup?"));
      skipAsked_ = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(TR("Skip the guided setup?"), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
      ImGui::PushTextWrapPos(fs * 30);
      ImGui::PushFont(nullptr, lh::ui::kTitleSize);
      ImGui::TextColored(kWarn, "%s", TR("Skip the guided setup?"));
      ImGui::PopFont();
      ImGui::Spacing();
      ImGui::TextUnformatted(TR("If you're new to openhouse, it's recommended to go through the guided setup!"));
      ImGui::PopTextWrapPos();
      ImGui::Spacing();
      if (BigButton(TR("Go through it"), fs * 12)) ImGui::CloseCurrentPopup();
      ImGui::SameLine();
      grey();
      if (BigButton(TR("Skip"), fs * 12)) { ImGui::CloseCurrentPopup(); finish(); }
      ImGui::PopStyleColor(3);
      ImGui::EndPopup();
    }
    if (status_.openhouse || SetupDismissed()) RegisterBack([this] { Go(Page::Home); }, TR("< Home"));
    return;
  }

  // GuideStep::Choose: the driver is in; Doorman and lhbs are optional.
  ImGui::Dummy(ImVec2(0, fs * 0.6f));
  Prompt(TR("How would you like to use openhouse?"));
  ImGui::PushFont(nullptr, 0.f);
  wrappedCentred(TR("openhouse is ready to be used! If you don't want to flash Doorman or lhbs, click Finish Install to finish the "
                    "installer. Otherwise, click Install Doorman or Install lhbs to continue with those steps."),
                 std::min(avail, fs * 50));
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, fs * 1.2f));
  TileSpec done{Icon::Check, TR("Finish Install"), TR("Finish and go to the main menu"), Tint::Green};
  TileSpec doorman{Icon::Wireless, TR("Install Doorman"),
                   TR("Doorman is openhouse's wireless protocol which lets you use up to 10 devices with a single dongle! It works "
                      "with supported dongles and select VR headsets"),
                   Tint::Yellow, TR("Optional")};
  TileSpec lhbs{Icon::BaseStation, TR("Install lhbs"),
                TR("lhbs is openhouse's custom 1.0 base station firmware that lets you use up to 4 1.0 base stations at the same time!"),
                Tint::None, TR("Optional")};
  done.outlined = doorman.outlined = lhbs.outlined = true;
  switch (Tiles({done, doorman, lhbs}, fs * 19)) {
    case 0: finish(); return;
    case 1: Go(Page::DoormanMenu); return;
    case 2: Go(Page::BaseStation); return;
    default: break;
  }
  ImGui::Dummy(ImVec2(0, fs * 1.5f));
  grey();
  if (CentredButton(TR("Open openhouse Wiki"), fs * 16))
    OpenInFileManager(Path("https://github.com/YusufOzmen01/openhouse#readme"));
  ImGui::PopStyleColor(3);
  RegisterBack([this] { Go(Page::Install); });
}

// ---- install / uninstall ----

void Ui::InstallPage(bool install) {
  // What Install does here, decided when the page opened (the status changes once it's done).
  // whole sentences each (translations can't glue words the English way)
  const char* const kActions[] = {TR("Install"), TR("Update"), TR("Reinstall"), TR("Repair")};
  const char* const kTitle[] = {TR("Install Driver"), TR("Update Driver"), TR("Reinstall Driver"), TR("Repair Driver")};
  const char* const kDoing[] = {TR("Installing openhouse..."), TR("Updating openhouse..."), TR("Reinstalling openhouse..."),
                                TR("Repairing openhouse...")};
  const char* const kDone[] = {TR("openhouse has been installed"), TR("openhouse has been updated"),
                               TR("openhouse has been reinstalled"), TR("openhouse has been repaired")};
  const char* const kFailed[] = {TR("Install failed"), TR("Update failed"), TR("Reinstall failed"), TR("Repair failed")};
  // Until it starts, a GitHub compare still going may turn a reinstall into an update.
  if (install && !job_.Running() && !job_.Finished()) installAction_ = InstallAction();
  const int a = install ? installAction_ : 0;
  Title(install ? kTitle[a] : TR("Uninstall openhouse"));
  if (job_.Finished() && !statusFresh_) {
    RefreshStatus();
    statusFresh_ = true;
  }
  if (job_.Finished()) {
    if (job_.Ok()) {
      ImGui::PushFont(nullptr, lh::ui::kTitleSize);
      ImGui::TextColored(kGood, "%s", install ? kDone[a] : TR("openhouse has been uninstalled"));
      ImGui::PopFont();
      // Started from the overlay (Update, Fix): VR was closed for this.
#ifdef _WIN32
      if (autoInstall_) ImGui::TextUnformatted(TR("You can start SteamVR again"));
#else
      if (autoInstall_) ImGui::TextUnformatted(TR("You can start SteamVR or Monado again"));
#endif
      if (install && inSetupGuide_) GuideContinue();
      if (install) DongleUpdateOffer();
    } else {
      ImGui::PushFont(nullptr, lh::ui::kTitleSize);
      ImGui::TextColored(kBad, "%s", install ? kFailed[a] : TR("Uninstall failed"));
      ImGui::PopFont();
      Wrapped(job_.Error().c_str());
      ImGui::Spacing();
      if (BigButton(TR("Try again"), ImGui::GetFontSize() * 14)) job_.Reset();
    }
    InstallBack(install);
    return;
  }
  if (job_.Running()) {
    ImGui::TextUnformatted(install ? kDoing[a] : TR("Uninstalling openhouse..."));
    return;
  }
  if (steamvr_.root.empty()) {
    ImGui::TextColored(kBad, TR("SteamVR not found"));
    if (BigButton(TR("Choose SteamVR folder"))) askSteamVR_ = true;
    InstallBack(install);
    return;
  }
  if (install) {
    if (!PackageHasDriver()) {
      ImGui::TextColored(kBad, TR("Driver not found next to the installer. Extract the whole package first"));
      InstallBack(install);
      return;
    }
    // The guided setup, with this version already in: on to the next step (or install it again).
    if (inSetupGuide_ && a == 2) {
      ImGui::PushFont(nullptr, lh::ui::kTitleSize);
      ImGui::TextColored(kGood, TR("openhouse v%s is already installed"), status_.version.empty() ? lh::kVersion : status_.version.c_str());
      ImGui::PopFont();
      GuideContinue();
      if (!RuntimesClosed()) { InstallBack(install); return; }
      if (CentredButton(TR("Reinstall"), ImGui::GetFontSize() * 14)) StartInstall(true);
      InstallBack(install);
      return;
    }
    const std::string installed = status_.version.empty() ? TR("1.0.3 or older") : "v" + status_.version;
    if (a == 3 && status_.registered) ImGui::Text(TR("openhouse is turned off in SteamVR. Turns openhouse v%s back on"), lh::kVersion);
    else if (a == 3) ImGui::Text(TR("SteamVR replaced the openhouse driver. Puts openhouse v%s back"), lh::kVersion);
    else if (a == 1) ImGui::Text(TR("Updates openhouse %s to v%s"), installed.c_str(), lh::kVersion);
    else if (a == 2) ImGui::Text(TR("openhouse %s is installed. Reinstalls v%s"), installed.c_str(), lh::kVersion);
    else ImGui::Text(TR("Installs openhouse v%s"), lh::kVersion);
    // What this install does to SteamVR (driver_install.hpp, InstallMode::Registered): nothing in its folder.
    if (Mode() == InstallMode::Registered) {
      ImGui::PushTextWrapPos(0);
      ImGui::TextColored(kMuted, "%s", TR("SteamVR's own files stay as they are: openhouse is added as a driver of its own, and SteamVR's lighthouse driver is switched off in SteamVR's settings"));
      // An older install put openhouse in SteamVR's driver's place: that is undone.
      if (status_.openhouse && !status_.registered)
        ImGui::TextColored(kMuted, "%s", TR("SteamVR's own driver file is put back in its folder"));
      ImGui::PopTextWrapPos();
    }
    ImGui::Spacing();
#ifdef _WIN32
    ImGui::Checkbox(TR("Add shortcuts to the Start menu"), &shortcuts_);
    ImGui::Checkbox(TR("Add shortcuts to the desktop"), &desktop_);
#else
    ImGui::Checkbox(TR("Add shortcuts to the app menu"), &shortcuts_);
    if (FlatpakSteam(steamvr_.root)) ImGui::TextColored(kWarn, TR("Flatpak Steam isn't fully tested and may cause problems"));
    MonadoChoice();
    // Their update check, when openhouse is installed for them: as a driver of its own it isn't what they load.
    if (Mode() == InstallMode::DropIn) {
      // One or the other (or neither): ticking one unticks the other.
      bool envision = monadoCheck_ == MonadoCheck::Envision, systemd = monadoCheck_ == MonadoCheck::Systemd;
      if (ImGui::Checkbox(TR("Update check with Envision"), &envision)) monadoCheck_ = envision ? MonadoCheck::Envision : MonadoCheck::None;
      ImGui::SameLine();
      ImGui::TextColored(kMuted, TR("Envision plugin"));
      if (ImGui::Checkbox(TR("Update check with systemd"), &systemd)) monadoCheck_ = systemd ? MonadoCheck::Systemd : MonadoCheck::None;
      ImGui::SameLine();
      ImGui::TextColored(kMuted, TR("Monado / WiVRn"));
    }
#endif
  } else {
    if (Replaced() && status_.registered) ImGui::TextUnformatted(TR("openhouse is turned off in SteamVR. Cleans up what's left of openhouse"));
    else if (Replaced()) ImGui::TextUnformatted(TR("SteamVR replaced the openhouse driver. Cleans up what's left of openhouse"));
    else if (!status_.openhouse) ImGui::TextColored(kMuted, TR("openhouse isn't installed"));
    ImGui::TextUnformatted(TR("Removes openhouse apps, shortcuts, and restores SteamVR's driver. Your room and settings are kept"));
  }
  ImGui::Spacing();
  if (!RuntimesClosed()) { InstallBack(install); return; }
  if (!install) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.24f, 0.24f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.74f, 0.30f, 0.30f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.52f, 0.18f, 0.18f, 1));
  }
  if (install && (a == 1 || a == 3)) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.50f, 0.28f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.27f, 0.60f, 0.34f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.19f, 0.43f, 0.24f, 1));
  } else if (install && a == 2) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.50f, 0.16f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.74f, 0.60f, 0.20f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.53f, 0.43f, 0.14f, 1));
  }
  bool start = BigButton(install ? kActions[a] : TR("Uninstall"), ImGui::GetFontSize() * 14);
  if (autoInstall_ && !autoStarted_) start = autoStarted_ = true;
  if (install && a != 0) ImGui::PopStyleColor(3);
  if (!install) ImGui::PopStyleColor(3);
  if (start) StartInstall(install);
  InstallBack(install);
}

// Which way this install puts the driver in (driver_install.hpp): the box's, and in the place of SteamVR's
// driver file wherever a driver of its own can't be (Flatpak Steam).
InstallMode Ui::Mode() const { return CanRegister(steamvr_.root) ? installMode_ : InstallMode::DropIn; }

// Linux: whether this install is for Monado and WiVRn too. They load the lighthouse driver file out of
// SteamVR's folder and know nothing of SteamVR's other drivers, so for them openhouse goes in that file's
// place; for SteamVR alone it is a driver of its own, and SteamVR's files stay as they are. The box starts
// ticked where one of them is found on the computer (MonadoOrWivrnHere) or an earlier install had it so.
void Ui::MonadoChoice() {
  if (!CanRegister(steamvr_.root)) return;   // only the one way there
  bool monado = installMode_ == InstallMode::DropIn;
  if (ImGui::Checkbox(TR("I use Monado or WiVRn"), &monado)) {
    installMode_ = monado ? InstallMode::DropIn : InstallMode::Registered;
    modePicked_ = true;
  }
  ImGui::PushTextWrapPos(0);
  if (monado)
    ImGui::TextColored(kMuted, "%s", TR("They load the lighthouse driver out of SteamVR's folder, so openhouse takes the place of SteamVR's driver file, and SteamVR's own is kept next to it"));
  else if (!MonadoOrWivrnHere().empty())
    ImGui::TextColored(kMuted, "%s", TR("They are on this computer, and would run SteamVR's own lighthouse driver"));
  ImGui::PopTextWrapPos();
}

void Ui::StartInstall(bool install) {
  statusFresh_ = false;
  const fs::path root = steamvr_.root;
  InstallOptions options;
  options.mode = Mode();
  options.rememberMode = modePicked_;
  options.monadoCheck = monadoCheck_;
  options.shortcuts = shortcuts_;
  options.desktop = desktop_;
  if (install) { SetWantShortcuts(shortcuts_); SetWantDesktop(desktop_); }
  job_.Start([root, options, install](Job& j) {
    auto log = [&j](const std::string& line) { j.Log(line); };
    if (install) InstallDriver(root, options, log);
    else UninstallDriver(root, log);
    return true;
  }, false);
}

// The install page's back: in the guided setup, to its welcome page.
void Ui::InstallBack(bool install) {
  if (install && inSetupGuide_) RegisterBack([this] { guideStep_ = GuideStep::Welcome; Go(Page::SetupGuide); });
  else Back(Page::Home);
}

// The guided setup's way on from the install page, big and in the middle.
void Ui::GuideContinue() {
  const float fs = ImGui::GetFontSize();
  ImGui::Dummy(ImVec2(0, fs * 1.5f));
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.50f, 0.28f, 1));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.27f, 0.60f, 0.34f, 1));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.19f, 0.43f, 0.24f, 1));
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (ImGui::GetContentRegionAvail().x - fs * 14) / 2));
  if (BigButton(TR("Continue"), fs * 14, fs * 3)) {
    guideStep_ = GuideStep::Choose;
    Go(Page::SetupGuide);
  }
  ImGui::PopStyleColor(3);
  ImGui::Dummy(ImVec2(0, fs));
}

void Ui::StartSelfUpdate() {
  inSetupGuide_ = false;
  Go(Page::SelfUpdate);
}

void Ui::StartAutoInstall() {
  inSetupGuide_ = false;
  autoInstall_ = true;
  Go(Page::Install);
}

void Ui::StartDongleUpdate() {
  inSetupGuide_ = false;
  autoInstall_ = true;   // the user agreed to close VR in the overlay's warning
  Go(Page::DongleUpdatePick);
}

void Ui::StartAutoUninstall() {
  inSetupGuide_ = false;
  autoInstall_ = true;
  Go(Page::Uninstall);
}

// After installing: Doorman Dongles on older firmware than this package's.
void Ui::DongleUpdateOffer() {
  if (!homeWatching_) {
    homeDongles_.Start(FindDongleUpdates, 5.0, true);
    homeWatching_ = true;
  }
  int outdated = 0;
  for (const auto& d : homeDongles_.Value()) outdated += HasUpdate(d);
  // OPENHOUSE_TEST_DONGLE_OUTDATED (testing): as if a dongle had older firmware.
  if (std::getenv("OPENHOUSE_TEST_DONGLE_OUTDATED")) outdated = std::max(outdated, 1);
  if (!outdated) return;
  // In the middle of the page, hard to miss: the dongle and its devices need the new firmware.
  const float fs = ImGui::GetFontSize(), w = ImGui::GetContentRegionAvail().x;
  ImGui::Dummy(ImVec2(0, fs * 2));
  const char* text = outdated == 1 ? TR("Your Doorman Dongle needs to be updated!") : TR("Your Doorman Dongles need to be updated!");
  ImGui::PushFont(nullptr, lh::ui::kTitleSize);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (w - ImGui::CalcTextSize(text).x) / 2));
  ImGui::TextColored(kWarn, "%s", text);
  ImGui::PopFont();
  ImGui::Spacing();
  const float bw = fs * 14;
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (w - bw) / 2));
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.50f, 0.16f, 1));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.74f, 0.60f, 0.20f, 1));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.53f, 0.43f, 0.14f, 1));
  if (BigButton(TR("Update"), bw)) {
    // openhouse-updater; the installer goes back to its home menu
    if (const fs::path u = UpdaterApp(); !u.empty()) { StartApp(u); Go(Page::Home); }
    else Go(Page::DongleUpdatePick);
  }
  ImGui::PopStyleColor(3);
  ImGui::Dummy(ImVec2(0, fs));
}

void Ui::SelfUpdatePage() {
  Title(TR("Update openhouse"));
  if (!job_.Running() && !job_.Finished()) {
    job_.Start([this](Job& j) {
      std::string tag;
      const fs::path installer = DownloadLatestPackage([&j](float p, const std::string& s) { j.Status(p, s); }, &tag);
      j.Log("Downloaded " + tag);
      if (!StartDetached(installer, "--install")) { j.Fail(TR("Couldn't start the new installer")); return false; }
      quit_ = true;  // the new one takes over
      return true;
    });
  }
  if (job_.Finished() && !job_.Ok()) {
    ImGui::PushFont(nullptr, lh::ui::kTitleSize);
    ImGui::TextColored(kBad, TR("Update failed"));
    ImGui::PopFont();
    Wrapped(job_.Error().c_str());
    if (BigButton(TR("Try again"))) job_.Reset();
    ImGui::SameLine();
    if (BigButton(TR("Open releases page"))) OpenInFileManager(Path("https://github.com/YusufOzmen01/openhouse/releases/latest"));
    Back(Page::Home);
    return;
  }
  const std::string status = job_.StatusText();
  ImGui::Text("%s...", status.empty() ? TR("Starting") : status.c_str());
  ImGui::ProgressBar(job_.Progress(), ImVec2(ImGui::GetFontSize() * 30, 0), "");
}

// ---- menus ----

namespace {
#define kWirelessHint TR("Only if your devices already run Doorman radio firmware and are paired to a Doorman dongle")
}

void Ui::FlashMenu() {
  Title(TR("Flash Firmware"));
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize()));
  Prompt(TR("What do you want to set up?"));
  switch (Tiles({{Icon::BaseStation, TR("lhbs (1.0 Base Stations)"), TR("To use more than 2 1.0 base stations at the same time")},
                 {Icon::Wireless, TR("Doorman"), TR("Connect up to 10 trackers & controllers to a single compatible dongle")}})) {
    case 0: Go(Page::BaseStation); break;
    case 1: Go(Page::DoormanMenu); break;
  }
  Back(Page::Home);
}

// ---- device type ----

void Ui::DeviceTypePage() {
  Title(TR("Convert Device Config"));
  if (!deviceTypeAccepted_) {
    Warning(TR("Only for advanced users!"),
            TR("This converts devices that aren't trackers into trackers and back, such as using HTC Vive controllers as "
               "trackers and later restoring them."), true);
    ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.6f));
    const float x0 = ColumnX();
    static bool understood = false;
    if (!acceptShown_.count(TR("I understand"))) understood = false;
    ImGui::SetCursorPosX(x0);
    Accept(TR("I understand"), &understood);
    ImGui::SetCursorPosX(x0);
    ImGui::BeginDisabled(!understood);
    if (GreenButton(TR("Continue"), ImGui::GetFontSize() * 12)) deviceTypeAccepted_ = true;
    ImGui::EndDisabled();
    Back(Page::Advanced);
    return;
  }
  Wrapped(TR("Plug the device in with a USB cable."));
  if (steamvr_.root.empty()) {
    ImGui::TextColored(kBad, TR("SteamVR not found"));
    if (BigButton(TR("Choose SteamVR folder"))) askSteamVR_ = true;
    Back(Page::Advanced);
    return;
  }
  if (!RuntimesClosed() || !DeviceAccess()) { Back(Page::Advanced); return; }
  const fs::path root = steamvr_.root;
  const auto devices = wired_.Value();

  // Each new device's type, read from its config once.
  std::vector<std::string> unread;
  {
    std::lock_guard l(kindsMutex_);
    for (const auto& d : devices)
      if (!kinds_.count(d.serial) && d.serial.rfind("LHR-", 0) == 0) unread.push_back(d.serial);
    if (!unread.empty() && !kindJob_.Running() && !job_.Running())
      for (const auto& s : unread) kinds_[s] = "";
    else
      unread.clear();
  }
  if (!unread.empty()) {
    kindJob_.Start([this, unread, root](Job&) {
      for (const auto& serial : unread) {
        std::string text, error, kind;
        if (ReadDeviceConfig(root, serial, &text, &error)) {
          kind = KindName(KindOf(nlohmann::json::parse(text, nullptr, false)));
          if (kind == "unknown") kind = TR("can't tell from its config");
        } else {
          kind = lh::i18n::Fmt(TR("couldn't read its config: %s"), error.c_str());
        }
        std::lock_guard l(kindsMutex_);
        kinds_[serial] = kind;
      }
      return true;
    });
  }

  ImGui::Spacing();
  ImGui::BeginChild("types", ImVec2(0, -DeviceListReserve()), ImGuiChildFlags_Borders);
  if (devices.empty()) ImGui::TextColored(kMuted, TR("Waiting for devices..."));
  for (const auto& d : devices) {
    if (d.serial.rfind("LHR-", 0) != 0) continue;  // a wand in its bootloader: no config to read there
    std::string kind;
    {
      std::lock_guard l(kindsMutex_);
      kind = kinds_[d.serial];
    }
    ImGui::PushID(d.serial.c_str());
    ImGui::TextUnformatted((d.model.name + "  " + d.serial).c_str());
    ImGui::SameLine();
    if (kind.empty()) {
      ImGui::TextColored(kMuted, TR("Reading..."));
    } else if (kind == "controller" || kind == "tracker") {
      ImGui::TextColored(kGood, "%s", kind == NOTR("controller") ? TR("Controller") : TR("Tracker"));
      ImGui::SameLine();
      const bool toTracker = kind == "controller";
      ImGui::BeginDisabled(job_.Running() || kindJob_.Running());
      if (ImGui::Button(toTracker ? TR("Make it a tracker") : TR("Make it a controller"))) {
        kindTarget_ = d.serial;
        const std::string serial = d.serial;
        const uint16_t pid = d.pid;
        const DeviceKind to = toTracker ? DeviceKind::Tracker : DeviceKind::Controller;
        job_.Start([this, root, serial, pid, to](Job& j) {
          std::string error;
          const bool ok = SetDeviceKind(root, serial, pid, to, [&](const std::string& s) { j.Log(s); }, &error);
          if (!ok) j.Fail(error);
          std::lock_guard l(kindsMutex_);
          if (ok) kinds_[serial] = KindName(to);
          else kinds_.erase(serial);  // read it again
          return ok;
        });
      }
      ImGui::EndDisabled();
    } else if (kind == "headset") {
      ImGui::TextColored(kMuted, TR("(headset, not changed here)"));
    } else {
      ImGui::TextColored(kWarn, "%s", kind.c_str());
    }
    ImGui::PopID();
  }
  ImGui::EndChild();
  if (!kindTarget_.empty()) {
    if (job_.Running()) {
      const auto log = job_.LogLines();
      ImGui::TextColored(kWarn, "%s...", log.empty() ? TR("Working") : log.back().c_str());
    } else if (job_.Finished()) {
      const auto log = job_.LogLines();
      if (job_.Ok()) ImGui::TextColored(kGood, TR("%s. Unplug it and turn it on."), log.empty() ? TR("Done") : log.back().c_str());
      else ImGui::TextColored(kBad, TR("Failed: %s"), job_.Error().c_str());
    }
  } else {
    ImGui::TextColored(kMuted, TR("Configs are backed up to %s before they're changed."), Utf8(DeviceConfigBackups()).c_str());
  }
  Back(Page::Advanced);
}

void Ui::DoormanMenu() {
  const float fs = ImGui::GetFontSize();
  const Page out = inSetupGuide_ ? Page::SetupGuide : Page::FlashMenu;
  // First, what Doorman is and isn't: most people don't need it, and HTC's dongles can't run it.
  if (!doormanAccepted_) {
    Title(TR("Doorman"));
    Notice("##doorman_notice", {{TR("DOORMAN IS NOT REQUIRED TO BE USED! YOUR EXISTING DONGLES WILL CONTINUE TO WORK!"), true, true},
                                {TR("Doorman is only for you if you have a compatible dongle or a device to flash it to.")},
                                {TR("HTC dongles are NOT compatible!"), true}});
    ImGui::Dummy(ImVec2(0, fs * 0.6f));
    Notice("##doorman_about", {{TR("Doorman is openhouse's own wireless protocol, which lets a single dongle serve up to 10 devices! You can "
                                   "flash it to supported dongles or select VR headsets. To learn more about Doorman, check out "
                                   "openhouse's documentation.")}});
    ImGui::Spacing();
    if (CentredButton(TR("Open the Doorman documentation"), fs * 18))
      OpenInFileManager(Path("https://github.com/YusufOzmen01/openhouse/blob/master/docs/doorman.md"));
    ImGui::Dummy(ImVec2(0, fs * 0.6f));
    // Under the notices, at their left edge.
    const float x0 = ImGui::GetCursorPosX() + std::max(0.f, (ImGui::GetContentRegionAvail().x - std::min(ImGui::GetContentRegionAvail().x, fs * 52)) / 2);
    static bool understood = false;
    if (!acceptShown_.count(TR("I understand, I have a compatible dongle or device"))) understood = false;
    ImGui::SetCursorPosX(x0);
    Accept(TR("I understand, I have a compatible dongle or device"), &understood);
    ImGui::SetCursorPosX(x0);
    ImGui::BeginDisabled(!understood);
    if (GreenButton(TR("Continue"), fs * 12)) {
      doormanAccepted_ = true;
      acceptShown_.clear();
      if (inSetupGuide_) Go(Page::ReceiverMenu);   // one step at a time there: the receiver, then the devices
    }
    ImGui::EndDisabled();
    Back(out);
    return;
  }
  // Both ends need Doorman: the receiver, then what connects to it.
  Title(TR("Flash Doorman"));
  ImGui::Dummy(ImVec2(0, fs));
  Prompt(TR("What do you want to flash?"));
  switch (Tiles({{Icon::Dongle, TR("Flash Receiver"), TR("The dongle or headset your devices connect to. Flash this first")},
                 {Icon::Tracker, TR("Flash Controller/Tracker"), TR("The devices that connect to your Doorman receiver")}})) {
    case 0: Go(Page::ReceiverMenu); break;
    case 1: Go(Page::RadioMenu); break;
  }
  Back(out);
}

void Ui::ReceiverMenu() {
  Title(TR("Flash Receiver"));
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize()));
  Prompt(inSetupGuide_ ? TR("First, flash the receiver your devices will connect to") : TR("Which receiver do you have?"));
  std::vector<TileSpec> tiles{{Icon::Dongle, TR("Dongle"), TR("Holyiot, Nordic, ProMicro and more")},
                              {Icon::Headset, TR("Other Receivers"), TR("Valve Index, NekoVR or Tundra")}};
  if (inSetupGuide_) tiles.push_back({Icon::Check, TR("Already flashed"), TR("Go to the next step"), Tint::Green});
  switch (Tiles(tiles)) {
    case 0: Go(Page::Dongle); break;
    case 1: Go(Page::MultiDongleMenu); break;
    case 2: Go(Page::RadioMenu); break;
  }
  Back(inSetupGuide_ ? Page::SetupGuide : Page::DoormanMenu);
}

void Ui::FinishFlashing() {
  if (inSetupGuide_) { Go(Page::SetupGuide); guideStep_ = GuideStep::Choose; }
  else Go(Page::Home);
}

void Ui::MultiDongleMenu() {
  Title(TR("Other Receivers"));
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize()));
  Prompt(TR("Which receiver do you have?"));
  switch (Tiles({{Icon::Headset, TR("Valve Index"), TR("Use Valve Index as a Doorman Dongle"), Tint::Yellow},
                 {Icon::Dongle, TR("NekoVR Receiver"), TR("Use NekoVR Receiver as a Doorman Dongle"), Tint::Yellow},
                 {Icon::Dongle, TR("Tundra Receiver"), TR("Use a Tundra Labs SW receiver as a Doorman Dongle"), Tint::Yellow}})) {
    case 0: Go(Page::Dongle); confirmedIndex_ = false; indexRestoreOnly_ = false; dongleStep_ = DongleStep::IndexWarning; break;
    case 1: Go(Page::Dongle); indexRestoreOnly_ = false; receiverTundra_ = false; nekoPicked_.reset(); WatchNekoVr(); break;
    case 2: Go(Page::Dongle); indexRestoreOnly_ = false; receiverTundra_ = true; WatchNekoVr(); break;
  }
  Back(Page::ReceiverMenu);
}

void Ui::RadioMenu() {
  Title(TR("Flash Controller/Tracker"));
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize()));
  const TileSpec wired{Icon::Wire, TR("Wired"), TR("Plug the device in with a USB cable"), Tint::None, TR("Recommended")};
  if (inSetupGuide_) {   // no wireless here: it only works on devices that run Doorman already
    Prompt(TR("Next, flash your trackers and controllers"));
    switch (Tiles({wired, {Icon::Check, TR("Already flashed"), TR("How to pair your devices"), Tint::Green}})) {
      case 0: Go(Page::RadioWired); break;
      case 1: Go(Page::PairGuide); break;
    }
    Back(Page::ReceiverMenu);
    return;
  }
  Prompt(TR("How are your devices connected?"));
  switch (Tiles({wired, {Icon::Wireless, TR("Wireless"), kWirelessHint}})) {
    case 0: Go(Page::RadioWired); break;
    case 1: Go(Page::RadioWireless); break;
  }
  Back(Page::DoormanMenu);
}

void Ui::RestoreRadioMenu() {
  Title(TR("Restore Tracker/Controller Radio Firmware"));
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize()));
  Prompt(TR("How are your devices connected?"));
  switch (Tiles({{Icon::Wire, TR("Wired"), TR("Plug the device in with a USB cable"), Tint::None, TR("Recommended")},
                 {Icon::Wireless, TR("Wireless"), kWirelessHint}})) {
    case 0: Go(Page::RestoreRadio); break;
    case 1: Go(Page::RestoreRadioWireless); break;
  }
  Back(Page::RestoreMenu);
}

void Ui::RestoreMenu() {
  Title(TR("Restore Stock Firmware"));
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize()));
  Prompt(TR("What do you want to restore?"));
  switch (Tiles({{Icon::BaseStation, TR("1.0 Base Stations"), TR("Puts Valve's base station firmware back")},
                 {Icon::Tracker, TR("Trackers & Controllers"), TR("Puts the original radio firmware back")},
                 {Icon::Headset, TR("Valve Index"), TR("Puts SteamVR's radio firmware back")},
                 {Icon::Dongle, TR("NekoVR Receiver"), TR("Puts its original radio firmware back")},
                 {Icon::Dongle, TR("Tundra Receiver"), TR("Puts its original radio firmware back")}})) {
    case 0: Go(Page::RestoreBase); break;
    case 1: Go(Page::RestoreRadioMenu); break;
    case 2: Go(Page::Dongle); WatchDongles(4); indexRestoreOnly_ = true; break;
    case 3: Go(Page::Dongle); indexRestoreOnly_ = true; receiverTundra_ = false; nekoPicked_.reset(); WatchNekoVr(); break;
    case 4: Go(Page::Dongle); indexRestoreOnly_ = true; receiverTundra_ = true; WatchNekoVr(); break;
  }
  Back(Page::Advanced);
}

// The end of Doorman: how its devices are paired, and what to know from now on.
void Ui::PairGuidePage() {
  const float fs = ImGui::GetFontSize();
  Title(TR("Pairing your devices"));
  // Side by side: one below the other, the buttons ran off the page.
  ImGui::BeginTable("##pair", 2, ImGuiTableFlags_SizingStretchSame);
  ImGui::TableNextColumn();
  Notice("##pair_how", {{TR("How to pair"), false, true},
                        {TR("1. Close the installer and start SteamVR")},
                        {TR("2. In SteamVR, go to Devices > Pair Controller")},
                        {TR("3. Hold the system button on your tracker or controller until its light blinks blue")},
                        {TR("4. Wait until it shows up in SteamVR, then pair the next one")},
                        {TR("You can also pair from the Doorman Dongle Manager with Pair a device. One dongle takes up to 10 devices")}});
  ImGui::TableNextColumn();
  Notice("##pair_next", {{TR("What's next"), false, true},
                         {TR("Your devices only pair with Doorman dongles now. To use them with your old dongles again, restore them from Advanced > Restore Stock Firmware")},
                         {TR("When openhouse updates, it updates your dongle and devices too. Keep them turned on when it asks")},
                         {TR("If a device doesn't connect, make sure both the dongle and the device were flashed with Doorman"), true}});
  ImGui::EndTable();
  ImGui::Dummy(ImVec2(0, fs * 0.6f));
  static const fs::path manager = ExeDirectory() / "apps" /
#ifdef _WIN32
                                  "doorman-dongle-manager.exe";
#else
                                  "doorman-dongle-manager";
#endif
  std::error_code ec;
  if (GreenButton(TR("Finish"), fs * 12)) FinishFlashing();
  ImGui::SameLine();
  ImGui::BeginDisabled(!fs::exists(manager, ec));
  if (BigButton(TR("Open Dongle Manager"), fs * 16)) {
    ReleaseAllDeviceHandles();
    StartApp(manager);
  }
  ImGui::EndDisabled();
  Back(Page::RadioMenu);
}

// ---- Flash Valve DFU (Advanced) ----

// Any device with Valve's bootloader (a headset's radio, a Watchman dongle, a receiver's radio, a custom one): Doorman
// for that bootloader, or Valve's firmware back. Nothing here checks the device matches the firmware: it's for people
// who know what they hold. Each is signed at the version its bootloader holds (the sync build's for the Valve VR Radio
// images), with SteamVR's Index radio package as the reference.
void Ui::ValveDfuPage() {
  const float fs = ImGui::GetFontSize();
  Title(TR("Flash Valve DFU"));
  switch (valveDfuStep_) {
    case ValveDfuStep::Warning: {
      Warning(TR("For advanced users only!"),
              TR("This can have irreversible effects! It flashes Valve DFU devices such as custom Watchman dongles or headset "
                 "radios (based on nRF52) with Doorman firmware or the backup firmwares. DO NOT USE THIS UNLESS YOU KNOW WHAT "
                 "YOU ARE DOING!"), true);
      ImGui::Dummy(ImVec2(0, fs * 0.6f));
      const float x0 = ColumnX();
      static bool understood = false;
      if (!acceptShown_.count(TR("I know what I'm doing"))) understood = false;
      ImGui::SetCursorPosX(x0);
      Accept(TR("I know what I'm doing"), &understood, true);
      ImGui::SetCursorPosX(x0);
      ImGui::BeginDisabled(!understood);
      if (GreenButton(TR("Next"), fs * 12)) {
        valveDfuStep_ = ValveDfuStep::Pick;
        valveDfu_.Start(FindValveDfuDevices, 2.0);
      }
      ImGui::EndDisabled();
      Back(Page::Advanced);
      return;
    }
    case ValveDfuStep::Pick: {
      const auto back = [this] { valveDfu_.Stop(); valveDfuStep_ = ValveDfuStep::Warning; acceptShown_.clear(); };
      RegisterBack(back);
      if (steamvr_.root.empty()) {   // its Index radio package signs every install
        ImGui::TextColored(kBad, TR("SteamVR not found"));
        if (BigButton(TR("Choose SteamVR folder"))) askSteamVR_ = true;
        return;
      }
      ImGui::TextUnformatted(TR("Plug your devices in and pick the ones to flash"));
      if (!RuntimesClosed() || !DeviceAccess()) return;
      const auto devices = valveDfu_.Value();
      ImGui::Spacing();
      ImGui::BeginChild("valvedfu", ImVec2(0, -DeviceListReserve()), ImGuiChildFlags_Borders);
      if (devices.empty()) ImGui::TextColored(kMuted, TR("Waiting for devices..."));
      for (const auto& d : devices) {
        bool on = checked_.count(d.serial) > 0;
        if (ImGui::Checkbox(d.serial.c_str(), &on)) { if (on) checked_.insert(d.serial); else checked_.erase(d.serial); }
        ImGui::SameLine();
        ImGui::TextColored(d.doorman ? kGood : kMuted, "%s", d.what.c_str());
        if (!d.where.empty()) { ImGui::SameLine(); ImGui::TextColored(kWarn, "%s", d.where.c_str()); }
      }
      ImGui::EndChild();
      std::vector<ValveDfuDevice> chosen;
      for (const auto& d : devices) if (checked_.count(d.serial)) chosen.push_back(d);
      ImGui::BeginDisabled(chosen.empty());
      if (GreenButton(TR("Next"), fs * 12)) {
        valveDfu_.Stop();
        valveDfuPicked_ = chosen;
        valveDfuStep_ = ValveDfuStep::Kind;
      }
      ImGui::EndDisabled();
      return;
    }
    case ValveDfuStep::Kind: {
      RegisterBack([this] { valveDfuStep_ = ValveDfuStep::Pick; valveDfu_.Start(FindValveDfuDevices, 2.0); });
      ImGui::Dummy(ImVec2(0, fs));
      Prompt(TR("What do you want to flash?"));
      switch (Tiles({{Icon::Wireless, TR("Flash Doorman"), TR("openhouse's wireless firmware, built for Valve's bootloader")},
                     {Icon::Restore, TR("Flash Watchman (Stock)"), TR("Valve's own radio firmware"), Tint::Yellow}})) {
        case 0: valveDfuDoorman_ = true; valveDfuStep_ = ValveDfuStep::Firmware; break;
        case 1: valveDfuDoorman_ = false; valveDfuStep_ = ValveDfuStep::Firmware; break;
        default: break;
      }
      return;
    }
    case ValveDfuStep::Firmware: {
      RegisterBack([this] { valveDfuStep_ = ValveDfuStep::Kind; });
      if (!valveDfuDoorman_) {
        Warning(TR("Warning"), TR("Firmwares provided here might not perfectly match your device! Use at your own risk"));
        ImGui::Dummy(ImVec2(0, fs * 0.6f));
      }
      Prompt(valveDfuDoorman_ ? TR("Which Doorman firmware?") : TR("Which stock firmware?"));
      // Read once per kind and SteamVR folder: the Doorman images come out of their zips.
      static std::map<std::pair<bool, std::string>, std::vector<ValveDfuImage>> cache;
      const auto key = std::make_pair(valveDfuDoorman_, Utf8(steamvr_.root));
      if (!cache.count(key)) cache[key] = ValveDfuImages(valveDfuDoorman_, steamvr_.root);
      const auto& images = cache[key];
      std::vector<TileSpec> tiles;
      for (const auto& img : images)
        tiles.push_back({valveDfuDoorman_ ? Icon::Dongle : Icon::Restore, img.title, img.found ? img.note : TR("Firmware not found"),
                         Tint::None, nullptr, !img.found});
      if (const int picked = TileGrid(tiles, 2); picked >= 0) {
        valveDfuImage_ = picked;
        ImGui::OpenPopup("##valvedfu-confirm");
      }
      ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
      if (ImGui::BeginPopupModal("##valvedfu-confirm", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        const bool valid = valveDfuImage_ >= 0 && valveDfuImage_ < int(images.size());
        ImGui::PushTextWrapPos(fs * 30);
        ImGui::PushFont(nullptr, lh::ui::kTitleSize);
        ImGui::TextColored(kWarn, "%s", valid ? images[size_t(valveDfuImage_)].title : "");
        ImGui::PopFont();
        ImGui::Spacing();
        ImGui::TextUnformatted(lh::i18n::Fmt(TRN("Flash it on %d device?", "Flash it on %d devices?", int(valveDfuPicked_.size())),
                                             int(valveDfuPicked_.size())).c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        if (valid && GreenButton(TR("Flash"), fs * 9)) {
          ImGui::CloseCurrentPopup();
          const ValveDfuImage img = images[size_t(valveDfuImage_)];
          const std::string image = img.path, title = img.title;
          const bool sync = img.sync;
          const auto devices = valveDfuPicked_;
          const std::string package = IndexRadioPackage(Utf8(steamvr_.root));
          valveDfuStep_ = ValveDfuStep::Flashing;
          total_ = int(devices.size());
          current_ = 0;
          job_.Start([this, devices, image, title, sync, package](Job& j) {
            j.Log("Firmware: " + title + (image.empty() ? " (SteamVR's, from " + package.substr(package.find_last_of("/\\") + 1) + ")"
                                                        : " (" + Utf8(fs::u8path(image).filename()) + ")"));
            const float n = float(devices.size());
            for (size_t i = 0; i < devices.size(); ++i) {
              ++current_;
              const auto& d = devices[i];
              const DoormanDongleInfo dongle = d.dongle;
              const EnterDfu enter = d.doorman ? EnterDfu([dongle](std::string& s, std::string* why) { return DoormanBootloader(dongle, s, why); })
                                               : EnterDfu([](std::string& s, std::string*) { return TriggerIndexRadioDfu(s); });
              std::string error;
              const bool ok = FlashIndexRadio(d.doorman ? "" : d.serial, enter, false, "", package,
                                              [&](float f, const std::string& what) { j.Status((float(i) + f) / n, d.serial + ": " + what); },
                                              &error, [image, sync, &j, &d](uint32_t& version) {
                                                const uint32_t held = version;
                                                version = lh::valve_radio::NekoSignVersion(sync, held);
                                                j.Log(d.serial + ": held " + std::to_string(held) + ", signed at " + std::to_string(version));
                                                return image;
                                              });
              j.Log(d.serial + (ok ? ": done" : ": failed (" + error + ")"));
              if (!ok) { j.Fail(d.serial + ": " + error); return false; }
            }
            return true;
          });
        }
        ImGui::SameLine();
        if (BigButton(TR("Cancel"), fs * 9)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
      }
      return;
    }
    case ValveDfuStep::Flashing: {
      JobLog(job_);
      if (job_.Running()) { ProgressBar(job_); return; }
      ImGui::Spacing();
      if (job_.Ok()) {
        ImGui::PushFont(nullptr, lh::ui::kTitleSize);
        ImGui::TextColored(kGood, TR("Flashed"));
        ImGui::PopFont();
      } else {
        ImGui::TextColored(kBad, TR("Failed: %s"), job_.Error().c_str());
      }
      switch (DoneTiles({Icon::Check, TR("Done"), TR("Back to Advanced"), Tint::Green}, nullptr, !job_.Ok())) {
        case 0: Go(Page::Advanced); break;
        case 1:
          checked_.clear();
          valveDfuPicked_.clear();
          valveDfuStep_ = ValveDfuStep::Pick;
          valveDfu_.Start(FindValveDfuDevices, 2.0);
          break;
      }
      return;
    }
  }
}

// ---- 1.0 base station ----

void Ui::BaseStationPage(bool restore) {
  Title(restore ? TR("Restore 1.0 Base Station Firmware") : TR("Flash 1.0 Lighthouse (lhbs) Firmware"));
  const Page back = restore ? Page::RestoreMenu : inSetupGuide_ ? Page::SetupGuide : Page::FlashMenu;
  switch (baseStep_) {
    case BaseStep::Warning: {
      Warning(TR("ONLY for Lighthouse 1.0 base stations!"),
              TR("This firmware is only for the 1.0 base stations that came with the original HTC Vive. "
                 "It WILL BRICK 2.0 base stations!"), true);
      if (!restore) {
        ImGui::Spacing();
        Warning(TR("Only needed for more than 2 base stations!"),
                TR("With 1 or 2 base stations openhouse works without lhbs, so you don't need to flash it"), true);
      }
      ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.6f));
      const float x0 = ColumnX();
      ImGui::SetCursorPosX(x0);
      if (restore && (steamvr_.root.empty() || StockBaseStationImage(steamvr_.root).empty())) {
        ImGui::TextColored(kBad, steamvr_.root.empty() ? TR("SteamVR not found") : TR("SteamVR's base station firmware not found"));
        if (steamvr_.root.empty() && BigButton(TR("Choose SteamVR folder"))) askSteamVR_ = true;
        Back(back);
        return;
      } else if (!restore && OurBaseStationImage().empty()) {
        ImGui::TextColored(kBad, TR("lhbs firmware not found in the firmwares folder"));
        Back(back);
        return;
      }
      ImGui::SetCursorPosX(x0);
      Accept(TR("This is a Lighthouse 1.0 base station"), &confirmed10_);
      ImGui::SetCursorPosX(x0);
      ImGui::BeginDisabled(!confirmed10_);
      if (GreenButton(TR("Continue"), ImGui::GetFontSize() * 12)) {
        const fs::path image = restore ? StockBaseStationImage(steamvr_.root) : OurBaseStationImage();
        std::string error;
        if (!ReadFile(image, &baseImage_)) error = lh::i18n::Fmt(TR("couldn't read %s"), Utf8(image).c_str());
        else error = CheckBaseStationImage(baseImage_);
        baseImageName_ = Utf8(image.filename());
        if (error.empty()) {
          baseStep_ = BaseStep::Waiting;
          baseDrives_.Start(FindBaseStations, 1.0);
        } else {
          job_.Reset();
          job_.Fail(baseImageName_ + ": " + error);
          baseStep_ = BaseStep::Done;
        }
      }
      ImGui::EndDisabled();
      Back(back);
      return;
    }
    case BaseStep::Waiting:
    case BaseStep::Ready: {
      const auto drives = baseDrives_.Value();
      if (drives.empty()) {
        baseStep_ = BaseStep::Waiting;
        Step(1, TR("Unplug the base station's power cable"));
        Step(2, TR("Hold the button on the back"));
        Step(3, TR("Plug the micro-USB cable to your PC, then plug the power cable and let go of the button"));
        ImGui::Spacing();
        ImGui::TextColored(kMuted, TR("Waiting for the base station..."));
      } else {
        baseStep_ = BaseStep::Ready;
        baseDrive_ = drives.front();
        ImGui::TextColored(kGood, TR("Base station found (%s)"), baseDrive_.name.c_str());
        ImGui::Text(TR("Firmware: %s"), baseImageName_.c_str());
        ImGui::Spacing();
        if (GreenButton(restore ? TR("Restore") : TR("Flash"), ImGui::GetFontSize() * 12)) {
          baseDrives_.Stop();
          baseStep_ = BaseStep::Writing;
          const Drive drive = baseDrive_;
          const std::string image = baseImage_;
          job_.Start([this, drive, image](Job& j) {
            alreadyInstalled_ = false;
            std::string current;
            if (ReadBaseStation(drive, &current) && current.compare(0, image.size(), image) == 0) {
              alreadyInstalled_ = true;
              Eject(drive);
              return true;
            }
            std::string error;
            if (!WriteBaseStation(drive, image, &error, [&](float f) { j.Status(f, TR("Writing")); })) { j.Fail(error); return false; }
            Eject(drive);
            return true;
          });
        }
      }
      RegisterBack([this] { baseDrives_.Stop(); baseStep_ = BaseStep::Warning; });
      return;
    }
    case BaseStep::Writing: {
      JobLog(job_);
      if (job_.Running()) { ProgressBar(job_); return; }
      if (!job_.Ok() || alreadyInstalled_) { baseStep_ = BaseStep::Done; return; }
      baseStep_ = BaseStep::Replug;
      sawUnplug_ = false;
      baseDrives_.Start(FindBaseStations, 1.0);
      return;
    }
    case BaseStep::Replug: {
      JobLog(job_);
      ImGui::Spacing();
      ImGui::TextColored(kWarn, TR("Verifying:"));
      Step(1, TR("Unplug the base station's power cable"));
      Step(2, TR("Hold the button again and plug the power cable back in"));
      const auto drives = baseDrives_.Value();
      if (drives.empty()) sawUnplug_ = true;
      if (sawUnplug_ && !drives.empty() && baseDrives_.Have()) {
        baseDrives_.Stop();
        baseStep_ = BaseStep::Verifying;
        const Drive drive = drives.front();
        const std::string image = baseImage_;
        job_.Start([drive, image](Job& j) {
          j.Status(0.5f, TR("Verifying"));
          std::string check;
          const bool read = ReadBaseStation(drive, &check);
          Eject(drive);
          if (!read || check.compare(0, image.size(), image) != 0) {
            j.Fail(TR("verification failed, try again"));
            return false;
          }
          return true;
        });
      } else {
        ImGui::TextColored(kMuted, sawUnplug_ ? TR("Waiting for the base station...") : TR("Waiting for it to be unplugged..."));
        RegisterBack([this] { baseDrives_.Stop(); baseStep_ = BaseStep::Warning; });
      }
      return;
    }
    case BaseStep::Verifying:
      if (job_.Running()) { ProgressBar(job_); return; }
      baseStep_ = BaseStep::Done;
      return;
    case BaseStep::Done: {
      JobLog(job_);
      ImGui::Spacing();
      if (job_.Ok()) {
        ImGui::PushFont(nullptr, lh::ui::kTitleSize);
        ImGui::TextColored(kGood, alreadyInstalled_ ? TR("This firmware is already installed") : restore ? TR("Stock firmware has been restored") : TR("lhbs has been installed"));
        ImGui::PopFont();
        ImGui::TextUnformatted(TR("Unplug the USB cable and power cycle the base station"));
      } else {
        ImGui::TextColored(kBad, TR("Failed: %s"), job_.Error().c_str());
      }
      switch (DoneTiles(DoneSpec(inSetupGuide_ && !restore), restore ? TR("Restore another device") : nullptr, !job_.Ok())) {
        case 0: if (restore) Go(Page::Home); else FinishFlashing(); break;
        case 1: Go(restore ? Page::RestoreBase : Page::BaseStation); break;
      }
      return;
    }
  }
}

// ---- dongle ----

// Watches for a board's dongles (and, for the Index, its radios and Valve bootloaders): the Detect step.
void Ui::WatchDongles(int board) {
  dongleBoard_ = board;
  indexRestoreOnly_ = false;
  dongleStep_ = DongleStep::Detect;
  dongleSeen_.Start([board] {
    DongleSeen s;
    const auto* b = lh::doorman_boards::Find(board, false);
    const auto dongles = FindDoormanDongles();
    std::set<std::string> neko;   // a NekoVR receiver's radios: on its own page, never on the Index's
    if (b && b->indexRadio) {
      s.indexRadios = FindIndexRadios();
      for (const auto& p : lh::dfu::FindValveBootloaders()) s.indexBootloaders.push_back(p.serial);
      s.neko = FindNekoVrRadios(s.indexRadios, s.indexBootloaders, dongles);
      for (const auto& r : s.neko) neko.insert(r.serial);
      std::erase_if(s.indexRadios, [&](const std::string& serial) { return neko.count(serial) > 0; });
      std::erase_if(s.indexBootloaders, [&](const std::string& serial) { return neko.count(serial) > 0; });
    } else if (b && std::strcmp(b->bootloader, "nordic_dfu") == 0) {
      s.ports = lh::dfu::FindBootloaderPortsWithIdentity();
    } else {
      s.drives = FindUf2Drives();
    }
    // An Index or NekoVR radio that doesn't answer reads as board 0 (the UF2 board's id): only its product string says what it is.
    const bool indexPage = b && b->indexRadio;
    for (const auto& d : dongles)
      if (d.board == board && !neko.count(d.serial) && (indexPage || (d.product != "Doorman Valve Index Radio" && d.product != "Doorman NekoVR Radio" &&
                                                                         d.product != "Doorman NekoVR Sync Radio" && d.product != "Doorman Tundra Radio"))) s.dongles.push_back(d);
    // receivers still on SlimeVR's firmware, for a board that has a SlimeVR build
    for (const auto& e : lh::doorman_boards::kBoards)
      if (e.id == board && e.slimevrBoard && e.slimevrBoard[0]) { s.slimeReceivers = lh::dfu::FindSlimeVrReceivers(); break; }
    return s;
  }, 1.0);
}

// Watches for NekoVR receivers' radios: the NekoVR page.
void Ui::WatchNekoVr() {
  dongleStep_ = DongleStep::Neko;
  nekoVersion_ = NekoVersion();
  dongleSeen_.Start([] {
    DongleSeen s;
    s.neko = FindNekoVrRadios();
    return s;
  }, 1.0);
}

// Nordic DFU can follow a receiver by USB location. A UF2 drive needs a serial number.
static bool CanVerifySlimeVrReceiver(const lh::dfu::SlimeVrPort& receiver, const lh::doorman_boards::Board& board, std::string* error) {
  const bool nordic = std::strcmp(board.bootloader, "nordic_dfu") == 0;
  return lh::slimevr_flash::HasVerificationIdentity(receiver.serial, nordic ? receiver.location : "", board, error);
}

// A receiver running SlimeVR's firmware: its `dfu` command restarts it into its bootloader, which is then told
// apart from any other by its serial (or USB port), checked against the board picked, and flashed; then the
// Doorman firmware's answer is checked.
bool FlashSlimeVrReceiver(Job& j, const lh::dfu::SlimeVrPort& receiver, const lh::doorman_boards::Board& b) {
  const int boardId = b.id;
  const bool nordicDfu = std::strcmp(b.bootloader, "nordic_dfu") == 0;
  const std::string disp = b.display, expectedSerial = receiver.serial, expectedSoc = b.soc;

  auto toUf2Candidates = [](const std::vector<Uf2Drive>& ds) {
    std::vector<lh::slimevr_flash::Uf2Candidate> out;
    out.reserve(ds.size());
    for (const auto& d : ds) out.push_back({Utf8(d.mount), d.usbSerial, d.is52833, d.is52840});
    return out;
  };
  auto toSerialCandidates = [](const std::vector<lh::dfu::BootloaderPort>& ps) {
    std::vector<lh::slimevr_flash::SerialCandidate> out;
    out.reserve(ps.size());
    for (const auto& p : ps) out.push_back({p.port, p.serial, p.location});
    return out;
  };
  const auto donglesBefore = ConnectedDongleSerials();
  const auto drivesBefore = toUf2Candidates(FindUf2Drives());
  const auto portsBefore = toSerialCandidates(lh::dfu::FindBootloaderPortsWithIdentity());
  j.Log("Board: " + disp);
  if (!expectedSerial.empty()) j.Log("Receiver serial: " + expectedSerial);
  std::string error;
  const auto* targetBoard = lh::doorman_boards::Find(boardId, false);
  if (!targetBoard || !CanVerifySlimeVrReceiver(receiver, *targetBoard, &error)) {
    j.Fail(error.empty() ? TR("selected board not found") : error);
    return false;
  }
  j.Status(0.05f, TR("Entering DFU bootloader"));
  j.Log("Sending dfu command to " + receiver.port);
  if (!lh::dfu::SendSlimeVrDfu(receiver, &error)) { j.Fail(error); return false; }
  for (int i = 0; i < 150; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (nordicDfu) {
      const auto portsNowRaw = lh::dfu::FindBootloaderPortsWithIdentity();
      size_t chosen = 0;
      const auto st = lh::slimevr_flash::SelectNewNordicDfuPort(
          portsBefore, toSerialCandidates(portsNowRaw), expectedSerial, receiver.location, &chosen, &error);
      if (st == lh::slimevr_flash::PickStatus::Error) { j.Fail(error); return false; }
      if (st == lh::slimevr_flash::PickStatus::Matched) {
        const std::string& dfuPort = portsNowRaw[chosen].port;
        const auto* exactBoard = lh::doorman_boards::FindExact(boardId, false);
        if (!exactBoard) { j.Fail(TR("this board has no packaged Nordic DFU firmware variant")); return false; }
        const fs::path file = Extracted(*exactBoard, lh::doorman_boards::InstallEntry(*exactBoard));
        if (file.empty()) { j.Fail(TR("firmware not found in the firmwares folder")); return false; }
        j.Log("Firmware: " + lh::doorman_boards::ZipName(*exactBoard));
        lh::dfu::Image image;
        if (!lh::dfu::LoadHex(Utf8(file), 0x1000, 0xDA000, &image, &error)) { j.Fail(error); return false; }
        if (image.base != 0x1000) { j.Fail(TR("this firmware isn't built for this bootloader")); return false; }
        j.Log("Bootloader on " + dfuPort);
        if (!lh::dfu::Flash(dfuPort, image, [&](float f) { j.Status(0.1f + f * 0.7f, TR("Flashing")); }, &error)) { j.Fail(error); return false; }
        return VerifyFlashedDongle(j, expectedSerial, *exactBoard, donglesBefore, expectedSerial.empty() ? receiver.location : "");
      }
    } else {
      const auto drivesNowRaw = FindUf2Drives();
      size_t chosen = 0;
      const auto st = lh::slimevr_flash::SelectNewUf2Drive(
          drivesBefore, toUf2Candidates(drivesNowRaw), expectedSerial, expectedSoc, &chosen, &error);
      if (st == lh::slimevr_flash::PickStatus::Error) { j.Fail(error); return false; }
      if (st == lh::slimevr_flash::PickStatus::Matched) {
        const auto& drive = drivesNowRaw[chosen];
        const lh::doorman_boards::Board* exactBoard = nullptr;
        if (!lh::slimevr_flash::ValidateUf2Layout(boardId, drive.softDevice, &exactBoard, &error)) {
          j.Fail(error);
          return false;
        }
        const fs::path package = lh::dongle_firmware::Zip(DongleFolder(), *exactBoard);
        j.Log("Firmware: " + lh::doorman_boards::ZipName(*exactBoard));
        if (!CopyUf2(drive, package, &error, [&](float f) { j.Status(0.1f + f * 0.7f, TR("Flashing")); })) { j.Fail(error); return false; }
        return VerifyFlashedDongle(j, expectedSerial, *exactBoard, donglesBefore);
      }
    }
  }
  j.Fail(TR("couldn't find the receiver in its bootloader. Flash again and pick its board and port"));
  return false;
}

void Ui::StartDongleFlash(std::function<bool(Job&)> work) {
  dongleSeen_.Stop();
  dongleStep_ = DongleStep::Flashing;
  job_.Start(std::move(work));
}

void Ui::StartSlimeVrFlash(const lh::dfu::SlimeVrPort& receiver, const lh::doorman_boards::Board& board) {
  dongleBoard_ = board.id;
  StartDongleFlash([receiver, board](Job& j) { return FlashSlimeVrReceiver(j, receiver, board); });
}

void Ui::DetectedSlimeVrReceivers() {
  ImGui::SeparatorText(TR("Detected receivers"));
  if (!DeviceAccess()) {
    dongleSeen_.Stop();
    return;
  }
  // Start here so returning from a manually selected board also starts a fresh scan.
  if (!dongleSeen_.Active()) {
    dongleSeen_.Start([] {
      DongleSeen s;
      s.slimeReceivers = lh::dfu::FindSlimeVrReceivers();
      return s;
    }, 1.0);
  }
  const auto receivers = dongleSeen_.Value().slimeReceivers;
  if (receivers.empty()) {
    ImGui::TextColored(kMuted, "%s", TR("Waiting for a receiver running SlimeVR firmware..."));
    return;
  }

  // At most three visible rows, leaving room for manual selection even with many receivers.
  const float rowH = ImGui::GetFrameHeight() + 2 * ImGui::GetStyle().CellPadding.y;
  const float height = rowH * std::min<size_t>(receivers.size(), 3);
  const auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_PadOuterX | ImGuiTableFlags_ScrollY;
  if (!ImGui::BeginTable("##slimevr", 4, flags, ImVec2(0, height))) return;
  ImGui::TableSetupColumn("##model", ImGuiTableColumnFlags_WidthStretch, 2.5f);
  ImGui::TableSetupColumn("##chip", ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableSetupColumn("##port", ImGuiTableColumnFlags_WidthStretch, 2.f);
  ImGui::TableSetupColumn("##action", ImGuiTableColumnFlags_WidthFixed);
  for (const auto& sr : receivers) {
    ImGui::TableNextRow(0, rowH);
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    const bool pending = sr.board.empty() || sr.target.empty();
    const auto* b = lh::slimevr_flash::AutoDetectBoard(sr.board, sr.target);
    if (pending) ImGui::TextColored(kMuted, "%s", TR("No response. Retrying..."));
    else ImGui::TextUnformatted(b ? b->display : sr.board.c_str());
    ImGui::TableNextColumn();
    if (b) ImGui::TextColored(kMuted, "%s", std::strcmp(b->soc, "nrf52833") == 0 ? "nRF52833" : "nRF52840");
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(sr.port.c_str());
    if (!sr.serial.empty()) {
      ImGui::SameLine();
      const std::string suffix = sr.serial.substr(sr.serial.size() > 6 ? sr.serial.size() - 6 : 0);
      ImGui::TextColored(kMuted, "#%s", suffix.c_str());
      ImGui::SetItemTooltip("%s", sr.serial.c_str());
    }
    ImGui::TableNextColumn();
    if (pending) continue;
    if (!b) {
      const std::string reason = lh::doorman_boards::SlimeVrUnsupportedReason(sr.board, sr.target);
      ImGui::TextColored(kWarn, "%s", reason.empty() ? TR("Unknown board") : TR("Unsupported board"));
      ImGui::SetItemTooltip("%s", reason.empty() ? sr.target.c_str() : reason.c_str());
      continue;
    }
    std::string reason;
    if (!CanVerifySlimeVrReceiver(sr, *b, &reason)) {
      ImGui::TextColored(kWarn, "%s", TR("Missing USB identity"));
      ImGui::SetItemTooltip("%s", reason.c_str());
      continue;
    }
    ImGui::PushID((sr.port + "|" + sr.serial).c_str());
    if (ImGui::Button(TR("Install Doorman"))) StartSlimeVrFlash(sr, *b);
    ImGui::PopID();
  }
  ImGui::EndTable();
}

// The dongle page's title: the receiver it's about.
const char* Ui::DongleTitle() const {
  if (dongleStep_ == DongleStep::Neko || (dongleStep_ == DongleStep::Flashing && nekoJob_))
    return receiverTundra_ ? TR("Tundra Receiver") : TR("NekoVR Receiver");
  if (dongleStep_ == DongleStep::IndexWarning ||
      (dongleBoard_ == 4 && (dongleStep_ == DongleStep::Detect || dongleStep_ == DongleStep::Flashing)))
    return TR("Valve Index");
  return TR("Dongle Firmware");
}

void Ui::DonglePage() {
  Title(DongleTitle());
  switch (dongleStep_) {
    case DongleStep::Board: {
      ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.5f));
      Prompt(TR("Which dongle do you have?"));
      Note(TR("Regular HTC Vive tracker dongles cannot be used with Doorman."));
      ImGui::Spacing();
      const auto watch = [this](int board) { WatchDongles(board); };
      // Board ids (DoormanDongleInfo::board) in tile order. SlimeVR receivers and the other generic boards
      // are on their own pages (tiles 4 and 5). Index and NekoVR receivers are flashed from the Doorman menu.
      static constexpr int kBoards[] = {1, 2, 0, 3};
      const int tile = TileGrid({{Icon::Dongle, TR("Holyiot 21017"), TR("Nordic bootloader"), Tint::None, TR("Recommended")},
                                 {Icon::Dongle, TR("Nordic PCA10059 Dongle"), TR("Nordic bootloader")},
                                 {Icon::Dongle, TR("ProMicro nRF52840"), TR("Adafruit bootloader")},
                                 {Icon::Dongle, TR("Kuroshin"), TR("Nordic bootloader")},
                                 {Icon::Dongle, TR("SlimeVR Receivers"), TR("Use SlimeVR Receivers (nRF) as Doorman Dongle")},
                                 {Icon::Dongle, TR("Other Dongles"), TR("Generic and community-added dongles for nRF52840 and nRF52833. Not all dongles are tested")}},
                                3);
      if (tile == 4) dongleStep_ = DongleStep::SlimeVr;
      else if (tile == 5) dongleStep_ = DongleStep::Other;
      else if (tile >= 0) watch(kBoards[tile]);
      Back(Page::ReceiverMenu);
      return;
    }
    case DongleStep::Other:
    case DongleStep::SlimeVr: {
      // Every board past openhouse's own (doorman/boards), one row per name and bootloader: a board built
      // with and without a SoftDevice is one row, the bootloader's drive says which (INFO_UF2.TXT). SlimeVR
      // receivers get their own page; the Other Dongles page lists the rest.
      const bool slime = dongleStep_ == DongleStep::SlimeVr;
      ImGui::Dummy(ImVec2(0, ImGui::GetFontSize()));
      Prompt(slime ? TR("SlimeVR Receivers") : TR("Other Dongles"));
      const float fs = ImGui::GetFontSize();
      if (slime) {
        DetectedSlimeVrReceivers();
        if (dongleStep_ == DongleStep::Flashing) return;
        ImGui::SeparatorText(TR("Select a board manually"));
      }
      struct Row { const lh::doorman_boards::Board* b; std::string layouts; };
      std::vector<Row> rows;
      for (const auto& b : lh::doorman_boards::kBoards) {
        if (!lh::doorman_boards::Other(b)) continue;
        if (b.indexRadio || b.nekoRadio) continue;   // the Index and NekoVR radios flash from their own menu entries
        if ((b.slimevrBoard[0] != '\0') != slime) continue;
        const char* layout = b.softdevice ? "sd" : "std";   // (the chip has its own column)
        auto it = std::find_if(rows.begin(), rows.end(), [&](const Row& r) {
          return std::strcmp(r.b->display, b.display) == 0 && std::strcmp(r.b->bootloader, b.bootloader) == 0;
        });
        if (it == rows.end()) rows.push_back({&b, layout});
        else it->layouts += std::string(", ") + layout;
      }
      // Column starts, as a share of the row's width.
      static constexpr float kCol[] = {0.0f, 0.30f, 0.43f, 0.62f, 0.74f};
      const float pad = fs * 0.8f;
      const auto columns = [&](float x, float w, float y, const char* const* text, bool muted) {
        for (int c = 0; c < 5; ++c) {
          ImGui::SetCursorScreenPos(ImVec2(x + pad + (w - pad * 2) * kCol[c], y));
          if (muted || c) ImGui::TextColored(muted ? kMuted : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s", text[c]);
          else ImGui::TextUnformatted(text[c]);
        }
      };
      {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const char* const kHead[] = {TR("Name"), TR("Chip"), TR("Bootloader"), TR("Layout"), TR("Note")};
        columns(at.x, ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ScrollbarSize, at.y, kHead, true);
        ImGui::SetCursorScreenPos(at);
        ImGui::Dummy(ImVec2(0, fs * 1.2f));
      }
      ImGui::BeginChild("##others", ImVec2(0, ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 1.6f),
                        ImGuiChildFlags_None);
      const float rowH = fs * 2.2f, rounding = fs * 0.4f;
      const float w = ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ScrollbarSize;
      ImDrawList* draw = ImGui::GetWindowDrawList();
      for (const auto& r : rows) {
        const auto& b = *r.b;
        ImGui::PushID(b.name);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const bool pressed = ImGui::InvisibleButton("##row", ImVec2(w, rowH));
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) draw->AddRectFilled(at, ImVec2(at.x + w, at.y + rowH), ImGui::GetColorU32(ImGuiCol_HeaderHovered), rounding);
        draw->AddRect(at, ImVec2(at.x + w, at.y + rowH),
                      ImGui::GetColorU32(hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Border), rounding, 0, fs * 0.08f);
        const char* text[] = {b.display, std::strcmp(b.soc, "nrf52833") == 0 ? "nRF52833" : "nRF52840",
                              std::strcmp(b.bootloader, "uf2") == 0 ? TR("Adafruit (UF2)") : TR("Nordic DFU"),
                              r.layouts.c_str(), b.note[0] ? b.note : "-"};
        columns(at.x, w, at.y + (rowH - fs) * 0.5f, text, false);
        ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + rowH));
        ImGui::Dummy(ImVec2(0, fs * 0.3f));
        ImGui::PopID();
        if (pressed) WatchDongles(b.id);
      }
      ImGui::EndChild();
      RegisterBack([this] {
        dongleSeen_.Stop();
        dongleStep_ = DongleStep::Board;
      });
      return;
    }
    case DongleStep::IndexWarning: {
      Warning(TR("ONLY for the Valve Index!"),
              TR("It can brick any headset other than the Valve Index.\n"
              "Do not use it if you are not certain you want to flash your Index, or if you use a wired headset other than the Index!"));
      ImGui::Spacing();
      Accept(TR("I understand, this is a Valve Index"), &confirmedIndex_);
      ImGui::BeginDisabled(!confirmedIndex_);
      if (GreenButton(TR("Continue"), ImGui::GetFontSize() * 12)) WatchDongles(4);
      ImGui::EndDisabled();
      RegisterBack([this] { Go(Page::MultiDongleMenu); });
      return;
    }
    case DongleStep::Detect: {
      const DongleSeen seen = dongleSeen_.Value();
      // Back: to the board picker.
      const auto back = [this] {
        RegisterBack([this] {
          dongleSeen_.Stop();
          if (indexRestoreOnly_) Go(Page::RestoreMenu);
          else {
            // Back to the list it was picked from (SlimeVR receivers have their own page).
            const auto* b = lh::doorman_boards::Find(dongleBoard_, false);
            if (dongleBoard_ == 4) { Go(Page::MultiDongleMenu); return; }   // the Index: picked from the receiver menu
            dongleStep_ = b && lh::doorman_boards::Other(*b)
                              ? (b->slimevrBoard[0] ? DongleStep::SlimeVr : DongleStep::Other)
                              : DongleStep::Board;
          }
        });
      };
      if (!DeviceAccess()) { back(); return; }
      Step(1, dongleBoard_ == 4 ? TR("Plug the headset in and close SteamVR") : TR("Plug the dongle in"));
      Step(2, dongleBoard_ == 4 ? (indexRestoreOnly_ ? TR("The radio running Doorman gets SteamVR's firmware back")
                                                     : TR("One of the headset's two radios gets Doorman, the other stays with SteamVR"))
              : dongleBoard_ == 3 ? TR("If it doesn't show up, open the dongle and briefly short pads 1 and 5 to put it in DFU mode")
              : dongleBoard_ == 1 ? TR("If it doesn't show up, bring a magnet close to the dongle's LED window to put it in DFU mode")
              : dongleBoard_ == 0 ? TR("If it doesn't show up, short the RST and GND pins twice to put it in DFU mode")
              : PickedNordicDfu(dongleBoard_) ? TR("If it doesn't show up, press its RESET button to put it in DFU mode")
                                              : TR("If it doesn't show up, press its RESET button twice to put it in DFU mode"));
      if (!indexRestoreOnly_) Step(3, TR("Click it when it shows up below to flash it"));
      if (dongleBoard_ == 1 || dongleBoard_ == 2) {
        ImGui::Spacing();
        if (dongleBoard_ == 1) HolyiotMagnet();
        else NordicReset();
      }
      if (dongleBoard_ == 0) {
        ImGui::Spacing();
        ImGui::BeginGroup();
        ProMicroAntenna();
        ImGui::EndGroup();
        ImGui::SameLine(0, ImGui::GetFontSize() * 1.5f);
        ImGui::BeginGroup();
        ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 2));
        ImGui::TextColored(kWarn, TR("Adding an antenna is optional but highly recommended"));
        Wrapped(TR("Solder a 31.2 mm wire to the end of the board's antenna, at the bottom right"));
        ImGui::EndGroup();
      }
      if (dongleBoard_ == 3) {
        ImGui::Spacing();
        ImGui::BeginGroup();
        KuroshinPads();
        ImGui::EndGroup();
        ImGui::SameLine(0, ImGui::GetFontSize() * 1.5f);
        ImGui::BeginGroup();
        ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 2));
        Wrapped(TR("Chip side up, USB plug at the bottom"));
        Wrapped(TR("Pads 1 and 5 are the first and the last of the row above the chip"));
        Wrapped(TR("Touch them together for a moment with tweezers or a wire"));
        ImGui::Spacing();
        ImGui::TextColored(kWarn, TR("Only the version with the anime character on the board is tested"));
        ImGui::EndGroup();
      }
      ImGui::Spacing();
      if (seen.drives.empty() && seen.ports.empty() && seen.dongles.empty() && seen.indexRadios.empty() && seen.indexBootloaders.empty())
        ImGui::TextColored(kMuted, dongleBoard_ == 4 ? TR("Waiting for the headset...") : TR("Waiting for the dongle..."));
      static const auto flashUf2 = [](Job& j, const Uf2Drive& drive, int board, const std::string& expectedSerial) {
        const lh::doorman_boards::Board* exactBoard = nullptr;
        std::string error;
        if (!lh::slimevr_flash::ValidateUf2Layout(board, drive.softDevice, &exactBoard, &error)) {
          j.Fail(error);
          return false;
        }
        if ((std::strcmp(exactBoard->soc, "nrf52833") == 0 && drive.is52840) ||
            (std::strcmp(exactBoard->soc, "nrf52840") == 0 && drive.is52833)) {
          j.Fail(TR("UF2 bootloader SoC does not match the selected board; refusing to flash"));
          return false;
        }
        if (!lh::slimevr_flash::HasVerificationIdentity(expectedSerial, "", *exactBoard, &error)) {
          j.Fail(error);
          return false;
        }
        const fs::path package = lh::dongle_firmware::Zip(DongleFolder(), *exactBoard);
        j.Log("Firmware: " + lh::doorman_boards::ZipName(*exactBoard));
        const auto before = ConnectedDongleSerials();
        if (!CopyUf2(drive, package, &error, [&](float f) { j.Status(f * 0.8f, TR("Flashing")); })) { j.Fail(error); return false; }
        return VerifyFlashedDongle(j, expectedSerial, *exactBoard, before);
      };
      static const auto flashDfu = [](Job& j, const lh::dfu::BootloaderPort& port, int board, const std::string& expectedSerial) {
        const auto* exactBoard = lh::doorman_boards::FindExact(board, false);
        if (!exactBoard) { j.Fail(TR("this board has no packaged Nordic DFU firmware variant")); return false; }
        std::string error;
        if (!lh::slimevr_flash::HasVerificationIdentity(expectedSerial, port.location, *exactBoard, &error)) {
          j.Fail(error);
          return false;
        }
        const fs::path file = Extracted(*exactBoard, lh::doorman_boards::InstallEntry(*exactBoard));
        if (file.empty()) { j.Fail(TR("firmware not found in the firmwares folder")); return false; }
        j.Log("Firmware: " + lh::doorman_boards::ZipName(*exactBoard));
        lh::dfu::Image image;
        // App space of Nordic's open bootloader: after the MBR, below the pairing page and the bootloader.
        if (!lh::dfu::LoadHex(Utf8(file), 0x1000, 0xDA000, &image, &error)) { j.Fail(error); return false; }
        if (image.base != 0x1000) { j.Fail(TR("this firmware isn't built for this bootloader")); return false; }
        j.Log("Bootloader on " + port.port);
        const auto before = ConnectedDongleSerials();
        if (!lh::dfu::Flash(port.port, image, [&](float f) { j.Status(f * 0.8f, TR("Flashing")); }, &error)) { j.Fail(error); return false; }
        return VerifyFlashedDongle(j, expectedSerial, *exactBoard, before, port.location);
      };
      if (dongleBoard_ == 4) {
        ImGui::Spacing();
        ImGui::TextColored(kWarn, TR("Only for the Valve Index. Don't use it on any other headset"));
        if (!indexRestoreOnly_)
        {
          ImGui::TextColored(kMuted, "%s", TR("You can put SteamVR's firmware back later from Advanced > Restore Stock Firmware"));
        }
        if (!seen.neko.empty())
          ImGui::TextColored(kMuted, "%s", NekoVrPageHint(indexRestoreOnly_));
        ImGui::Spacing();
        if (steamvr_.root.empty()) {
          ImGui::TextColored(kBad, TR("SteamVR not found"));
          if (BigButton(TR("Choose SteamVR folder"))) askSteamVR_ = true;
          back();
          return;
        }
        // serial: the radio's USB serial ("" for ours: the bootloader that appears). enter: into its bootloader.
        // restore: SteamVR's stock radio firmware back on it.
        // The popup is opened after the buttons: some of them are inside a PushID, which its id would then include.
        bool openPopup = false;
        const auto ask = [this, &openPopup](const std::string& serial, EnterDfu enter, bool restore, const std::string& expectedDoorman = {}) {
          indexRestore_ = restore;
          confirmedIndexFlash_ = false;
          indexFlash_ = [serial, enter, restore, expectedDoorman, restoreOnly = indexRestoreOnly_, steam = Utf8(steamvr_.root)](Job& j) {
            // A receiver being plugged in shows its radios one by one: one picked from a scan before it counted is on its page.
            const auto receiver = FindNekoVrRadios();
            const std::string& picked = serial.empty() ? expectedDoorman : serial;   // ours: its Doorman serial
            if (!picked.empty() && std::any_of(receiver.begin(), receiver.end(), [&](const NekoVrRadio& r) { return r.serial == picked; })) {
              j.Fail(NekoVrPageHint(restoreOnly));
              return false;
            }
            const std::string package = IndexRadioPackage(steam);
            const fs::path image = IndexImage();
            j.Log("Firmware: " + (restore ? "stock, from " + package.substr(package.find_last_of("/\\") + 1) : Utf8(image.filename())));
            if (!serial.empty()) j.Log("Radio: " + serial);
            const auto before = ConnectedDongleSerials();
            const size_t stockBefore = StockOffNekoVr(FindDoormanDongles()).size();
            std::string error;
            if (!FlashIndexRadio(serial, enter, restore, Utf8(image), package,
                                 [&](float f, const std::string& what) { j.Status(f * 0.8f, what); }, &error)) {
              j.Fail(error);
              return false;
            }
            if (!restore) return VerifyFlashedDongle(j, expectedDoorman, *lh::doorman_boards::Find(4, false), before);
            // Back as a stock radio: a bootloader's comes back under its serial; ours as one more 28DE:2102 than
            // before, with its Doorman serial gone (another Doorman radio may stay).
            for (int i = 0; i < 100; ++i) {
              j.Status(0.8f + 0.2f * float(i) / 100.f, TR("Verifying"));
              std::this_thread::sleep_for(std::chrono::milliseconds(200));
              const auto ours = FindDoormanDongles();
              const auto stock = StockOffNekoVr(ours);
              if (serial.empty() ? stock.size() > stockBefore && std::none_of(ours.begin(), ours.end(), [&](const DoormanDongleInfo& d) {
                                     return d.serial == expectedDoorman;
                                   })
                                 : std::any_of(stock.begin(), stock.end(), [&](const std::string& s) {   // by chip, as FlashIndexRadio
                                     return Chip(s) == Chip(serial);
                                   })) {
                j.Log("The radio is back on SteamVR's firmware");
                j.Status(1, TR("Done"));
                return true;
              }
            }
            j.Fail(TR("the radio didn't come back: unplug it (or power cycle the headset) and plug it back in"));
            return false;
          };
          openPopup = true;
        };
        const float bw = ImGui::GetFontSize() * 34;
        bool ours = false;
        for (const auto& d : seen.dongles) {
          if (!d.IndexRadio()) continue;
          ours = true;   // one radio already runs Doorman: never a second one
          const std::string label = DongleLabel(d);
          ImGui::PushID(d.path.c_str());
          if (!indexRestoreOnly_ && BigButton(label.c_str(), bw)) ask("", [d](std::string& s, std::string* why) { return DoormanBootloader(d, s, why); }, false, d.serial);
          if (BigButton(TR("Restore SteamVR's radio firmware"), bw)) ask("", [d](std::string& s, std::string* why) { return DoormanBootloader(d, s, why); }, true, d.serial);
          ImGui::PopID();
        }
        // A radio in its bootloader is the one to recover: offer no other until it's back.
        const std::string pick = ours || indexRestoreOnly_ || !seen.indexBootloaders.empty() ? "" : PickIndexRadio(seen.indexRadios);
        if (!pick.empty() && BigButton(lh::i18n::Fmt(TR("Valve Index radio %s"), pick.c_str()).c_str(), bw)) ask(pick, [pick](std::string&, std::string*) { return TriggerIndexRadioDfu(pick); }, false);
        if (!ours)
          for (const auto& serial : seen.indexBootloaders) {
            ImGui::PushID(serial.c_str());
            if (!indexRestoreOnly_ && BigButton(lh::i18n::Fmt(TR("Index radio in its bootloader %s"), serial.c_str()).c_str(), bw)) ask(serial, [](std::string&, std::string*) { return true; }, false);
            if (BigButton(lh::i18n::Fmt(TR("Restore SteamVR's radio firmware on %s"), serial.c_str()).c_str(), bw)) ask(serial, [](std::string&, std::string*) { return true; }, true);
            ImGui::PopID();
          }
        if (openPopup) ImGui::OpenPopup(TR("Flash the Index?"));
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (ImGui::BeginPopupModal(TR("Flash the Index?"), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
          const float fs = ImGui::GetFontSize();
          ImGui::PushTextWrapPos(fs * 30);
          ImGui::TextColored(kWarn, TR("This is only for the Valve Index, not for any other headset."));
          if (indexRestore_)
            ImGui::TextUnformatted(TR("The radio gets SteamVR's firmware back. If it's interrupted, just do it again. Continue?"));
          else {
            ImGui::TextColored(kBad, TR("Don't use it on other headsets, it can brick them"));
            ImGui::TextUnformatted(TR("SteamVR can't turn base stations on and off through the headset afterwards."));
            ImGui::TextUnformatted(TR("If it's interrupted, just flash it again. Continue?"));
          }
          ImGui::PopTextWrapPos();
          ImGui::Spacing();
          if (!indexRestore_) ImGui::Checkbox(TR("I understand, flash my Valve Index"), &confirmedIndexFlash_);
          ImGui::BeginDisabled(!indexRestore_ && !confirmedIndexFlash_);
          if (BigButton(TR("Continue"), fs * 9)) { ImGui::CloseCurrentPopup(); StartDongleFlash(indexFlash_); }
          ImGui::EndDisabled();
          ImGui::SameLine();
          if (BigButton(TR("Cancel"), fs * 9)) ImGui::CloseCurrentPopup();
          ImGui::EndPopup();
        }
        back();
        return;
      }
      for (const auto& d : seen.drives) {
        const std::string label = d.name + (d.board.empty() ? "" : "  (" + d.board + ")");
        if (BigButton(label.c_str(), ImGui::GetFontSize() * 34))
          StartDongleFlash([d, board = dongleBoard_](Job& j) { return flashUf2(j, d, board, d.usbSerial); });
      }
      for (const auto& port : seen.ports) {
        const std::string label = TR("Nordic DFU bootloader (") + port.port + ")";
        if (BigButton(label.c_str(), ImGui::GetFontSize() * 34))
          StartDongleFlash([port, board = dongleBoard_](Job& j) { return flashDfu(j, port, board, ""); });
      }
      for (const auto& sr : seen.slimeReceivers) {   // on SlimeVR's firmware: into DFU mode, then flashed
        if (sr.board.empty() || sr.target.empty()) {
          ImGui::TextColored(kMuted, TR("Reading the SlimeVR receiver on %s..."), sr.port.c_str());
          continue;
        }
        const lh::doorman_boards::Board* b = lh::doorman_boards::BySlimeVrBoard(sr.board, sr.target);
        if (!b || b->id != dongleBoard_) continue;   // another board's
        const std::string label = lh::i18n::Fmt(TR("SlimeVR receiver (%s): put into DFU mode and flash"), sr.port.c_str());
        if (BigButton(label.c_str(), ImGui::GetFontSize() * 34)) StartSlimeVrFlash(sr, *b);
      }
      for (const auto& d : seen.dongles) {
        const std::string label = DongleLabel(d);
        if (!BigButton(label.c_str(), ImGui::GetFontSize() * 34)) continue;
        const DoormanDongleInfo dongle = d;
        if (dongle.Banked()) {   // updates itself: the firmware for the bank it isn't running
          StartDongleFlash([dongle](Job& j) {
            std::vector<uint8_t> image = BankImage(dongle);
            if (image.size() < 1024) { j.Fail(TR("firmware not found in the firmwares folder")); return false; }
            j.Log("Firmware: " + lh::doorman_boards::ZipName(*dongle.Board()) + ", " + lh::doorman_boards::BankEntry(dongle.bank));
            std::string error;
            if (!BankUpdate(dongle, std::move(image), [&](float f) { j.Status(f * 0.8f, TR("Flashing")); }, &error)) { j.Fail(error); return false; }
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));   // it restarts into the new bank
            return VerifyFlashedDongle(j, dongle.serial, *dongle.Board(), {});
          });
          continue;
        }
        // Older firmware: restarts it in its update mode, then flashes what appears.
        StartDongleFlash([dongle](Job& j) {
          const auto drivesBefore = FindUf2Drives();
          const auto portsBefore = lh::dfu::FindBootloaderPorts();
          const auto location = lh::dfu::DoormanUsbLocation(dongle.serial);
          j.Status(0, TR("Rebooting into DFU mode"));
          if (!RebootToBootloader(dongle)) { j.Fail(TR("couldn't open the dongle, close SteamVR and doorman-dongle-manager")); return false; }
          for (int i = 0; i < 150; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (dongle.NordicDfu()) {
              for (const auto& port : lh::dfu::FindBootloaderPortsWithIdentity()) {
                if (std::find(portsBefore.begin(), portsBefore.end(), port.port) != portsBefore.end()) continue;
                if (lh::slimevr_flash::MatchesNordicBootloader({port.port, port.serial, port.location}, dongle.serial, location))
                  return flashDfu(j, port, dongle.board, dongle.serial);
              }
            } else {
              for (const auto& drive : FindUf2Drives())
                if (lh::slimevr_flash::SerialMatches(drive.usbSerial, dongle.serial) &&
                    std::none_of(drivesBefore.begin(), drivesBefore.end(), [&](const Uf2Drive& b) { return b.mount == drive.mount; }))
                  return flashUf2(j, drive, dongle.board, dongle.serial);
            }
          }
          j.Fail(dongle.NordicDfu() ? TR("the dongle didn't enter DFU mode, press its RESET button and try again")
                                : TR("the dongle didn't enter DFU mode, short RST and GND twice and try again"));
          return false;
        });
      }
      back();
      return;
    }
    case DongleStep::Neko: {
      const auto back = [this] {
        RegisterBack([this] {
          if (!receiverTundra_ && nekoPicked_) { nekoPicked_.reset(); return; }   // back to which version
          dongleSeen_.Stop();
          if (indexRestoreOnly_) Go(Page::RestoreMenu);
          else Go(Page::MultiDongleMenu);
        });
      };
      if (!DeviceAccess()) { back(); return; }
      // NekoVR: which version it is, first (its order lists it). Tundra has one.
      if (!receiverTundra_ && !nekoPicked_) {
        ImGui::Dummy(ImVec2(0, ImGui::GetFontSize()));
        Prompt(TR("Which NekoVR Receiver do you have?"));
        switch (Tiles({{Icon::Headset, TR("Index HMD Version"), TR("Uses the Index headset's radio firmware")},
                       {Icon::Dongle, TR("Valve VR Radio Version"), TR("Uses the Valve VR Radio firmware")}})) {
          case 0: nekoPicked_ = false; break;
          case 1: nekoPicked_ = true; break;
        }
        ImGui::Spacing();
        const char* hint = TR("Your NekoVR order lists it.");
        ImGui::SetCursorPosX((ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(hint).x) / 2);
        ImGui::TextColored(kMuted, "%s", hint);
        back();
        return;
      }
      Step(1, TR("Plug the receiver in and close SteamVR"));
      ImGui::Spacing();
      if (steamvr_.root.empty()) {
        ImGui::TextColored(kBad, "%s", TR("SteamVR not found"));
        if (BigButton(TR("Choose SteamVR folder"))) askSteamVR_ = true;
        back();
        return;
      }
      // The receivers of the kind picked (NekoVR or Tundra), all of their radios, sorted by hub, then hub port.
      std::vector<NekoVrRadio> radios = dongleSeen_.Value().neko;
      std::erase_if(radios, [this](const NekoVrRadio& r) { return r.tundra != receiverTundra_; });
      if (radios.empty()) ImGui::TextColored(kMuted, "%s", TR("Waiting for the receiver..."));
      const uint16_t version = nekoVersion_;
      // What Flash skips: a radio already on this Doorman (and everything when the package's version can't be read).
      // What Restore takes: Doorman and bootloader radios (Valve's firmware is already on the others, or NekoVR's, which
      // a restore would only take away).
      // A radio on the Index HMD build on a hub that runs the synced one is flashed again (it lost what it held).
      const auto wanted = [version, &radios](const NekoVrRadio& r, bool restore) {
        using S = NekoVrRadio::State;
        return restore ? r.state == S::Doorman || r.state == S::Bootloader
                       : version && r.state != S::Busy && !(r.state == S::Doorman && r.dongle.firmware == version && r.dongle.NekoRadio() && r.dongle.Banked() &&
                                                            r.dongle.Tundra() == r.tundra && r.dongle.NekoSync() == HubRunsSyncBuild(radios, r.hub));
      };
      if (!version && !indexRestoreOnly_) ImGui::TextColored(kBad, "%s", TR("couldn't read the firmware version from the selected board package"));
      bool openPopup = false;
      const auto ask = [&](std::vector<NekoVrRadio> pick, bool restore) {
        indexRestore_ = restore;
        nekoCount_ = int(pick.size());
        indexFlash_ = [this, pick, restore, steam = Utf8(steamvr_.root)](Job& j) {
          return FlashNekoVrRadios(j, pick, restore, steam, nekoChosen_, &nekoAsk_);
        };
        openPopup = true;
      };
      const float fs = ImGui::GetFontSize();
      // Columns as wide as the widest radio name and state (they're longer in some languages).
      float nameW = 0, stateW = 0;
      for (const auto& r : radios) {
        nameW = std::max(nameW, ImGui::CalcTextSize(lh::i18n::Fmt(TR("Radio %d"), r.port).c_str()).x);
        stateW = std::max(stateW, ImGui::CalcTextSize(NekoVrState(r).c_str()).x);
      }
      ImGui::BeginChild("##neko", ImVec2(0, ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 1.6f));
      for (size_t i = 0; i < radios.size();) {
        size_t end = i;
        while (end < radios.size() && radios[end].hub == radios[i].hub) ++end;
        const std::vector<NekoVrRadio> board(radios.begin() + long(i), radios.begin() + long(end));
        ImGui::PushID(radios[i].hub.c_str());
        ImGui::SeparatorText(lh::i18n::Fmt(receiverTundra_ ? TRN("Tundra Receiver, %d radio", "Tundra Receiver, %d radios", int(board.size()))
                                                           : TRN("NekoVR Receiver, %d radio", "NekoVR Receiver, %d radios", int(board.size())),
                                           int(board.size())).c_str());
        // Busy radios count toward the receiver but get no row: the "all" buttons wait for every radio to answer.
        const int busy = int(std::count_if(board.begin(), board.end(), [](const NekoVrRadio& r) { return r.state == NekoVrRadio::State::Busy; }));
        if (busy)
          ImGui::TextColored(kWarn, "%s", lh::i18n::Fmt(TRN("%d radio not answering: close SteamVR and the dongle manager",
                                                            "%d radios not answering: close SteamVR and the dongle manager", busy), busy).c_str());
        for (const auto& r : board) {
          if (r.state == NekoVrRadio::State::Busy) continue;
          ImGui::PushID(r.port);
          ImGui::AlignTextToFramePadding();
          ImGui::TextUnformatted(lh::i18n::Fmt(TR("Radio %d"), r.port).c_str());
          ImGui::SameLine(nameW + fs);
          ImGui::TextUnformatted(NekoVrState(r).c_str());
          ImGui::SameLine(nameW + stateW + fs * 2);
          if (!indexRestoreOnly_ && wanted(r, false)) {
            if (ImGui::Button(TR("Flash"))) ask({r}, false);
            ImGui::SameLine();
          }
          if (wanted(r, true)) {
            if (ImGui::Button(TR("Restore"))) ask({r}, true);
            ImGui::SameLine();
          }
          ImGui::NewLine();
          ImGui::PopID();
        }
        for (const bool restore : {false, true}) {
          if (!restore && indexRestoreOnly_) continue;
          std::vector<NekoVrRadio> pick;
          for (const auto& r : board)   // Restore all leaves bootloader radios out: most still hold NekoVR's app
            if (wanted(r, restore) && !(restore && r.state == NekoVrRadio::State::Bootloader)) pick.push_back(r);
          ImGui::BeginDisabled(pick.empty() || busy > 0);
          if (BigButton(restore ? TR("Restore all") : TR("Flash all"), fs * 12)) ask(pick, restore);
          ImGui::EndDisabled();
          ImGui::SameLine();
        }
        ImGui::NewLine();
        if (std::any_of(board.begin(), board.end(), [](const NekoVrRadio& r) { return r.state == NekoVrRadio::State::Bootloader; })) {
          ImGui::PushTextWrapPos(0);
          ImGui::TextColored(kMuted, "%s", TR("Restore all skips radios in their bootloader. Unplug the receiver and plug it back in. If a radio "
                                              "stays in its bootloader, use its own Restore button"));
          ImGui::PopTextWrapPos();
        }
        ImGui::PopID();
        i = end;
      }
      ImGui::EndChild();
      const char* popup = receiverTundra_ ? TR("Flash the Tundra Receiver?") : TR("Flash the NekoVR Receiver?");
      if (openPopup) ImGui::OpenPopup(popup);
      ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
      if (ImGui::BeginPopupModal(popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        ImGui::PushTextWrapPos(fs * 30);
        ImGui::TextUnformatted(lh::i18n::Fmt(indexRestore_ ? TRN("Its original firmware goes back on %d radio, one at a time.",
                                                                 "Their original firmware goes back on %d radios, one at a time.", nekoCount_)
                                                           : TRN("Doorman goes on %d radio, one at a time.",
                                                                 "Doorman goes on %d radios, one at a time.", nekoCount_),
                                             nekoCount_).c_str());
        ImGui::TextUnformatted(TR("If it's interrupted, just flash it again. Continue?"));
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        if (BigButton(TR("Continue"), fs * 9)) {
          ImGui::CloseCurrentPopup();
          dongleSeen_.Stop();
          dongleStep_ = DongleStep::Flashing;
          nekoJob_ = true;
          nekoAsk_ = false;
          nekoChosen_ = receiverTundra_ ? std::nullopt : nekoPicked_;
          job_.Start(indexFlash_);
        }
        ImGui::SameLine();
        if (BigButton(TR("Cancel"), fs * 9)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
      }
      back();
      return;
    }
    case DongleStep::Flashing:
      // the devices must be on the same air protocol as the receiver: Doorman's radio firmware, or Valve's
      ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.5f));
      Warning(TR("Warning"),
              indexRestore_ ? TR("Restore your trackers and controllers as well from Advanced > Restore Stock Firmware! "
                                 "Devices still on the Doorman radio firmware WILL NOT PAIR with this receiver.")
                            : TR("Flash your trackers and controllers with Doorman as well! "
                                 "Devices still on their original radio firmware WILL NOT PAIR with this dongle."));
      ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.8f));
      JobLog(job_);
      if (job_.Running()) { ProgressBar(job_); return; }
      ImGui::Spacing();
      if (job_.Ok()) {
        ImGui::PushFont(nullptr, lh::ui::kTitleSize);
        ImGui::TextColored(kGood, TR("Flashed"));
        ImGui::PopFont();
      } else {
        ImGui::TextColored(kBad, TR("Failed: %s"), job_.Error().c_str());
        if (nekoJob_ && nekoAsk_) {   // no radio said which firmware the receiver came with: the same job, with the answer
          ImGui::Spacing();
          ImGui::TextUnformatted(TR("Which did this receiver come with? Your NekoVR order lists it."));
          for (const bool sync : {true, false}) {
            if (BigButton(sync ? NOTR("Valve VR Radio") : NOTR("Index HMD"), ImGui::GetFontSize() * 12)) {
              nekoChosen_ = sync;
              nekoAsk_ = false;
              dongleStep_ = DongleStep::Flashing;
              job_.Start(indexFlash_);
            }
            ImGui::SameLine();
          }
          ImGui::NewLine();
        }
      }
      {
        // Doorman on the dongle: its devices are next. A restore (or a failure) only ends here.
        const bool next = job_.Ok() && !indexRestore_ && inSetupGuide_;   // the guided setup only
        const TileSpec first = next ? TileSpec{Icon::Next, TR("Go to the next step"), TR("Flash your trackers and controllers"), Tint::Green}
                                    : DoneSpec(inSetupGuide_ && !indexRestore_);
        switch (DoneTiles(first, indexRestore_ ? TR("Restore another device") : TR("Flash another receiver"), !job_.Ok())) {
          case 0:
            if (next) Go(Page::RadioMenu);
            else if (indexRestore_) Go(Page::Home);
            else FinishFlashing();
            break;
          case 1: {
            // NekoVR or Tundra: back to its list, in the same mode. Others: failed, the same page again. Done, where it was picked.
            const bool failed = !job_.Ok(), neko = nekoJob_, restoreOnly = indexRestoreOnly_;
            if (!neko && !failed && dongleBoard_ == 4) { Go(restoreOnly ? Page::RestoreMenu : Page::MultiDongleMenu); break; }
            Go(Page::Dongle);
            if (neko) WatchNekoVr();
            else if (failed) { WatchDongles(dongleBoard_); indexRestoreOnly_ = restoreOnly; }
            break;
          }
        }
      }
      return;
  }
}

// ---- radios, wired ----

void Ui::RadioWiredPage(bool restore) {
  Title(restore ? TR("Restore Tracker/Controller Radio Firmware") : TR("Flash Controller/Tracker"));
  const Page back = restore ? Page::RestoreRadioMenu : Page::RadioMenu;
  if (steamvr_.root.empty()) {
    ImGui::TextColored(kBad, TR("SteamVR not found"));
    if (BigButton(TR("Choose SteamVR folder"))) askSteamVR_ = true;
    Back(back);
    return;
  }
  if (radioStep_ != RadioStep::Choose) {
    JobLog(job_);
    if (job_.Running()) {
      char text[256];
      std::snprintf(text, sizeof text, TR("Device %d of %d"), current_.load(), total_);
      ProgressBar(job_, TR("Don't unplug them until it's done"));
      ImGui::TextColored(kMuted, "%s", text);
      return;
    }
    ImGui::Spacing();
    if (job_.Ok()) {
      ImGui::PushFont(nullptr, lh::ui::kTitleSize);
      ImGui::TextColored(kGood, "%s", restore ? TR("Stock firmware has been restored") : TR("Flashed"));
      ImGui::PopFont();
      ImGui::TextUnformatted(TR("Unplug the devices and turn them on"));
    } else {
      ImGui::TextColored(kBad, TR("Failed: %s"), job_.Error().c_str());
    }
    // Doorman on the devices: how to pair them is next. A restore only ends here.
    // (the guided setup only: elsewhere it ends here)
    const bool guided = inSetupGuide_ && !restore, next = guided && job_.Ok();
    switch (DoneTiles(next ? TileSpec{Icon::Next, TR("Go to the next step"), TR("How to pair your devices"), Tint::Green} : DoneSpec(guided),
                      restore ? TR("Restore another device") : nullptr, !job_.Ok())) {
      case 0: if (next) Go(Page::PairGuide); else if (guided) FinishFlashing(); else Go(Page::Home); break;
      case 1: Go(restore ? Page::RestoreRadio : Page::RadioWired); break;
    }
    return;
  }
  ImGui::PushFont(nullptr, lh::ui::kTitleSize);
  ImGui::TextUnformatted(TR("Plug them in with USB cables"));
  ImGui::PopFont();
  ImGui::TextColored(kMuted, "%s", restore ? TR("Several at once is fine. Tick them and click Restore") : TR("Several at once is fine. Tick them and click Flash"));
  if (!RuntimesClosed() || !DeviceAccess()) { Back(back); return; }
  const auto devices = wired_.Value();
  ImGui::Spacing();
  ImGui::BeginChild("wired", ImVec2(0, -DeviceListReserve()), ImGuiChildFlags_Borders);
  if (devices.empty()) ImGui::TextColored(kMuted, TR("Waiting for devices..."));
  // The stock image: by hardware id, or for one in its bootloader, the type the user picked.
  const auto stockFor = [this](const WiredDevice& d) -> fs::path {
    if (!d.bootloader) return StockRadioImage(steamvr_.root, d.model.hwid);
    const auto c = stockChoice_.find(d.serial);
    return c != stockChoice_.end() ? stockModels_[size_t(c->second)].image : fs::path();
  };
  int trackers10 = 0;
  for (const auto& d : devices) {
    trackers10 += d.model.family == RadioFamily::Tracker10;
    const bool supported = d.model.family != RadioFamily::Unsupported;
    const fs::path image = restore ? stockFor(d) : OurRadioImage(d.model.family);
    const bool haveImage = supported && !image.empty();
    const bool allowed = d.model.known;   // an unknown device is never flashed
    if (!allowed) checked_.erase(d.serial);
    bool on = checked_.count(d.serial) > 0;
    ImGui::BeginDisabled(!haveImage || !allowed);
    const std::string label = d.model.name + "  " + d.serial;
    const RadioState radio = DescribeRadio(d.radioVersion, d.model.family);
    if (radio.color) ImGui::PushStyleColor(ImGuiCol_Text, *radio.color);
    if (ImGui::Checkbox(label.c_str(), &on)) { if (on) checked_.insert(d.serial); else checked_.erase(d.serial); }
    if (radio.color) ImGui::PopStyleColor();
    if (d.model.known && supported && !d.bootloader) { ImGui::SameLine(); ImGui::TextColored(radio.color ? *radio.color : kMuted, "%s", radio.text.c_str()); }
    ImGui::EndDisabled();
    if (d.bootloader && restore) {
      ImGui::SameLine();
      const auto c = stockChoice_.find(d.serial);
      ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
      if (ImGui::BeginCombo(("##type" + d.serial).c_str(), c != stockChoice_.end() ? stockModels_[size_t(c->second)].name.c_str() : TR("Device type..."))) {
        for (size_t i = 0; i < stockModels_.size(); ++i)
          if (stockModels_[i].family == RadioFamily::Newer && ImGui::Selectable(stockModels_[i].name.c_str())) stockChoice_[d.serial] = int(i);
        ImGui::EndCombo();
      }
      continue;
    }
    if (!d.model.known) {
      char usb[16];
      std::snprintf(usb, sizeof usb, "28DE:%04X", d.pid);
      UnknownDevice(d.model.hwid, d.serial, usb, d.serial);
    }
    else if (!supported) { ImGui::SameLine(); ImGui::TextColored(kMuted, TR("(not supported)")); }
    else if (!haveImage) { ImGui::SameLine(); ImGui::TextColored(kMuted, TR("(firmware not found)")); }
  }
  ImGui::EndChild();
  std::vector<WiredDevice> chosen;
  for (const auto& d : devices) if (checked_.count(d.serial)) chosen.push_back(d);
  const int chosen10 = int(std::count_if(chosen.begin(), chosen.end(), [](const WiredDevice& d) { return d.model.family == RadioFamily::Tracker10; }));
  if (trackers10 > 1 && chosen10 > 0)
    ImGui::TextColored(kWarn, TR("Only one VIVE Tracker 1.0 or VIVE Controller can be plugged in while flashing"));
  ImGui::BeginDisabled(chosen.empty() || (trackers10 > 1 && chosen10 > 0));
  if (GreenButton(restore ? TR("Restore") : TR("Flash"), ImGui::GetFontSize() * 12)) {
    wired_.Stop();
    radioStep_ = RadioStep::Flashing;
    total_ = int(chosen.size());
    current_ = 0;
    const fs::path root = steamvr_.root;
    job_.Start([this, chosen, root, restore, stockFor](Job& j) {
      bool all = true;
      for (const auto& d : chosen) {
        ++current_;
        const fs::path image = restore ? stockFor(d) : OurRadioImage(d.model.family);
        std::string error;
        const bool ok = FlashWired(root, d, image, [&](float f, const std::string& s) { j.Status(f, d.serial + ": " + s); }, &error);
        j.Log(d.model.name + " " + d.serial + (ok ? ": done" : ": failed (" + error + ")"));
        all = all && ok;
        if (!ok) j.Fail(d.serial + ": " + error);
      }
      return all;
    });
  }
  ImGui::EndDisabled();
  Back(back);
}

// ---- radios, wireless ----

void Ui::RadioWirelessPage(bool restore) {
  Title(restore ? TR("Restore Radio Firmware: Wireless") : TR("Flash Controller/Tracker"));
  const Page back = restore ? Page::RestoreRadioMenu : Page::RadioMenu;
  if (restore && steamvr_.root.empty()) {
    ImGui::TextColored(kBad, TR("SteamVR not found"));
    if (BigButton(TR("Choose SteamVR folder"))) askSteamVR_ = true;
    Back(back);
    return;
  }
  // The stock image for a device: by its hardware id. Behind a Doorman Dongle the user picks it
  // only when the device didn't say which it is.
  auto stockFor = [this](const WirelessDevice& d) -> fs::path {
    if (d.route == Route::Watchman || !IsDoormanRadio(d.model.hwid)) return StockRadioImage(steamvr_.root, d.model.hwid);
    const auto c = stockChoice_.find(d.Key());
    if (c != stockChoice_.end()) return stockModels_[size_t(c->second)].image;
    std::vector<int> fits;
    for (size_t i = 0; i < stockModels_.size(); ++i) if (stockModels_[i].family == d.model.family) fits.push_back(int(i));
    return fits.size() == 1 ? stockModels_[size_t(fits[0])].image : fs::path();
  };
  if (radioStep_ != RadioStep::Choose) {
    JobLog(job_);
    if (job_.Running()) {
      char text[256];
      std::snprintf(text, sizeof text, TR("Device %d of %d"), current_.load(), total_);
      ProgressBar(job_, TR("Keep them on until it's done"));
      ImGui::TextColored(kMuted, "%s", text);
      return;
    }
    ImGui::Spacing();
    if (job_.Ok()) {
      ImGui::PushFont(nullptr, lh::ui::kTitleSize);
      ImGui::TextColored(kGood, "%s", restore ? TR("Stock firmware has been restored") : TR("Flashed"));
      ImGui::PopFont();
      ImGui::TextUnformatted(restore ? TR("Turn the devices back on. Pair them to their original dongle again") : TR("Turn the devices back on. You can pair them to a Doorman Dongle now"));
    } else {
      ImGui::TextColored(kBad, TR("Failed: %s"), job_.Error().c_str());
    }
    // Doorman on the devices: how to pair them is next. A restore only ends here.
    // (the guided setup only: elsewhere it ends here)
    const bool guided = inSetupGuide_ && !restore, next = guided && job_.Ok();
    switch (DoneTiles(next ? TileSpec{Icon::Next, TR("Go to the next step"), TR("How to pair your devices"), Tint::Green} : DoneSpec(guided),
                      restore ? TR("Restore another device") : nullptr, !job_.Ok())) {
      case 0: if (next) Go(Page::PairGuide); else if (guided) FinishFlashing(); else Go(Page::Home); break;
      case 1: Go(restore ? Page::RestoreRadioWireless : Page::RadioWireless); break;
    }
    return;
  }
  ImGui::TextUnformatted(TR("Turn your devices on. They need to be paired to a dongle"));
  if (!RuntimesClosed() || !DeviceAccess()) { Back(back); return; }
  const auto devices = wireless_.Value();
  ImGui::Spacing();
  ImGui::BeginChild("wireless", ImVec2(0, -DeviceListReserve()), ImGuiChildFlags_Borders);
  if (devices.empty()) ImGui::TextColored(kMuted, TR("Waiting for devices..."));
  for (const auto& d : devices) {
    const bool supported = d.model.family != RadioFamily::Unsupported && !OurRadioImage(d.model.family).empty();
    const bool needsPick = restore && d.route == Route::Doorman && stockFor(d).empty();
    const bool allowed = d.model.known;   // an unknown device is never flashed
    if (!allowed) checked_.erase(d.Key());
    bool on = checked_.count(d.Key()) > 0;
    ImGui::BeginDisabled(!supported || !allowed);
    const std::string label = d.model.name + "  " + d.serial + "  (" + (d.route == Route::Doorman ? lh::i18n::Fmt(TR("Doorman Dongle %s"), ShortSerial(d.dongle).c_str()) : "dongle " + d.dongle) + ")";
    const RadioState radio = DescribeRadio(d.radioVersion, d.model.family);
    if (radio.color) ImGui::PushStyleColor(ImGuiCol_Text, *radio.color);
    if (ImGui::Checkbox(label.c_str(), &on)) { if (on) checked_.insert(d.Key()); else checked_.erase(d.Key()); }
    if (radio.color) ImGui::PopStyleColor();
    if (d.model.known && supported) { ImGui::SameLine(); ImGui::TextColored(radio.color ? *radio.color : kMuted, "%s", radio.text.c_str()); }
    ImGui::EndDisabled();
    if (!d.model.known) UnknownDevice(d.model.hwid, d.serial, "", d.Key());   // over the air: no USB id of its own
    else if (!supported) { ImGui::SameLine(); ImGui::TextColored(kMuted, TR("(not supported)")); }
    if (restore && supported && d.model.known && d.route == Route::Doorman && IsDoormanRadio(d.model.hwid)) {
      ImGui::SameLine();
      const auto c = stockChoice_.find(d.Key());
      const std::string current = c != stockChoice_.end() ? stockModels_[size_t(c->second)].name : needsPick ? TR("Device type...") : "";
      ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16);
      if (ImGui::BeginCombo(("##type" + d.Key()).c_str(), current.c_str())) {
        for (size_t i = 0; i < stockModels_.size(); ++i)
          if (stockModels_[i].family == d.model.family && ImGui::Selectable(stockModels_[i].name.c_str())) stockChoice_[d.Key()] = int(i);
        ImGui::EndCombo();
      }
    } else if (restore && supported && stockFor(d).empty()) {
      ImGui::SameLine();
      ImGui::TextColored(kMuted, TR("(firmware not found)"));
    }
  }
  ImGui::EndChild();
  std::vector<std::pair<WirelessDevice, fs::path>> chosen;
  for (const auto& d : devices)
    if (checked_.count(d.Key())) chosen.emplace_back(d, restore ? stockFor(d) : OurRadioImage(d.model.family));
  const bool missing = std::any_of(chosen.begin(), chosen.end(), [](const auto& c) { return c.second.empty(); });
  if (missing) ImGui::TextColored(kWarn, TR("Pick the device type for each selected device"));
  ImGui::BeginDisabled(chosen.empty() || missing);
  if (GreenButton(restore ? TR("Restore") : TR("Flash"), ImGui::GetFontSize() * 12)) {
    wireless_.Stop();
    radioStep_ = RadioStep::Flashing;
    total_ = int(chosen.size());
    current_ = 0;
    job_.Start([this, chosen](Job& j) {
      bool all = true;
      for (const auto& [d, file] : chosen) {
        ++current_;
        RadioImage image;
        std::string error;
        bool ok = LoadRadioImage(file, &image, &error) &&
                  FlashWireless(d, image, [&](float f, const std::string& s) { j.Status(f, d.serial + ": " + s); }, &error);
        j.Log(d.model.name + " " + d.serial + (ok ? ": done" : ": failed (" + error + ")"));
        all = all && ok;
        if (!ok) j.Fail(d.serial + ": " + error);
      }
      return all;
    });
  }
  ImGui::EndDisabled();
  Back(back);
}

// ---- dongle update ----

void Ui::DongleUpdatePick() {
  Title(TR("Update Dongles"));
  if (autoInstall_) RuntimesClosed();   // --dongles: VR closes from the start (the user agreed in the overlay)
  if (!homeWatching_) {
    homeDongles_.Start(FindDongleUpdates, 5.0, true);
    homeWatching_ = true;
  }
  Prompt(TR("Select the dongle"));
  ImGui::Spacing();
  int shown = 0;
  // A NekoVR receiver's radios: one tile, to its own page (every radio there, Flash all).
  std::map<std::string, std::vector<DoormanDongleInfo>> receivers;
  for (const auto& d : homeDongles_.Value())
    if (d.hubPort) receivers[d.hub].push_back(d);
  for (const auto& [hub, radios] : receivers) {
    ++shown;
    const bool update = std::any_of(radios.begin(), radios.end(), [](const DoormanDongleInfo& d) { return HasUpdate(d); });
    const auto* b = radios.front().Board();
    const std::string title = std::string(b ? b->display : TR("NekoVR Receiver")) + "  " +
                              lh::i18n::Fmt(TRN("%d radio", "%d radios", int(radios.size())), int(radios.size()));
    ImGui::PushID(hub.c_str());
    if (TileGrid({{Icon::Dongle, title.c_str(), update ? TR("Update available") : TR("Up to date"), update ? Tint::Yellow : Tint::None}}, 1) == 0) {
      homeDongles_.Stop();
      homeWatching_ = false;
      Go(Page::Dongle);
      indexRestoreOnly_ = false;
      // On Doorman already: its build says which it is (an Index HMD one may have lost its label: the flash checks)
      receiverTundra_ = std::any_of(radios.begin(), radios.end(), [](const DoormanDongleInfo& d) { return d.Tundra(); });
      nekoPicked_ = std::any_of(radios.begin(), radios.end(), [](const DoormanDongleInfo& d) { return d.NekoSync(); });
      WatchNekoVr();
    }
    ImGui::PopID();
  }
  for (const auto& d : homeDongles_.Value()) {
    if (d.hubPort) continue;
    ++shown;
    const bool update = HasUpdate(d);
    char sub[256];
    if (update) std::snprintf(sub, sizeof sub, TR("Update available (firmware %04X)"), d.firmware);
    else std::snprintf(sub, sizeof sub, TR("Up to date (firmware %04X)"), d.firmware);
    const std::string title = DongleLabel(d);
    ImGui::PushID(d.serial.c_str());
    if (TileGrid({{d.IndexRadio() ? Icon::Headset : Icon::Dongle, title.c_str(), sub, update ? Tint::Yellow : Tint::None}}, 1) == 0) {   // sized to its text
      updateDongle_ = d;
      Go(Page::DongleUpdate);
    }
    ImGui::PopID();
  }
  if (!shown) ImGui::TextColored(kMuted, homeDongles_.Have() ? TR("No Doorman Dongles plugged in") : TR("Looking for dongles..."));
  Back(Page::Home);
}

void Ui::StartDongleUpdate(const std::vector<DongleSlot>& slots) {
  if (testOnly_) return;
  updateSlots_.Stop();
  {
    std::lock_guard l(updateMutex_);
    updateSnapshot_ = slots;
    updateResults_.clear();
  }
  const DoormanDongleInfo dongle = updateDongle_;
  const uint16_t packaged = PackagedDongleVersion();
  job_.Start([this, dongle, slots, packaged](Job& j) {
    auto set = [this](int slot, int state, const std::string& text) {
      std::lock_guard l(updateMutex_);
      updateResults_[slot] = {state, text};
    };
    // The devices first: the dongle restarting can't cut one off halfway.
    std::vector<const DongleSlot*> todo;
    for (const auto& s : slots)
      if (RadioNeedsUpdate(s)) todo.push_back(&s);
    int step = 0;
    const int steps = int(todo.size()) + 1;
    // The versions just installed, told to the dongle again once it's done: a dongle before 0x002D
    // couldn't take them during the radio updates, and keeps the old ones over its own update.
    std::vector<std::pair<int, uint32_t>> updated;
    auto remember = [&] {
      for (const auto& d : FindDoormanDongles())
        if (d.serial == dongle.serial)
          for (const auto& [slot, version] : updated) SetRememberedRadio(d.path, slot, version);
    };
    for (const DongleSlot* s : todo) {
      RadioImage image;
      std::string error;
      if (!LoadRadioImage(OurRadioImage(s->device.model.family), &image, &error)) {
        set(s->slot, 3, TR("Firmware not found in the firmwares folder"));
        ++step;
        continue;
      }
      bool ok = false;
      constexpr int kTries = 3;
      for (int attempt = 1; attempt <= kTries && !ok; ++attempt) {
        set(s->slot, 1, attempt == 1 ? TR("Updating") : lh::i18n::Fmt(TR("Updating, try %d of %d"), attempt, kTries));
        error.clear();
        ok = FlashWireless(s->device, image, [&](float f, const std::string&) { j.Status((float(step) + f) / float(steps), lh::i18n::Fmt(TR("Updating slot %d"), s->slot + 1)); }, &error);
        if (!ok) {
          j.Log("Slot " + std::to_string(s->slot + 1) + ": " + error);
          std::this_thread::sleep_for(std::chrono::seconds(3));   // let it reconnect
        }
      }
      if (ok) { set(s->slot, 2, TR("Updated, turned off")); updated.emplace_back(s->slot, image.version); }
      else set(s->slot, 3, TR("Failed. Connect it with a cable and flash it from Flash Firmware"));
      ++step;
    }
    // Then the dongle.
    if (packaged && dongle.firmware == packaged && !dongle.ValveSingleImage()) { set(-1, 2, TR("Up to date")); remember(); return true; }
    if (dongle.ValveSingleImage()) {   // Index or NekoVR before its bank build: through Valve's bootloader, with SteamVR's package as the reference
      set(-1, 1, TR("Updating"));
      std::string error;
      const std::string package = IndexRadioPackage(Utf8(steamvr_.root));
      // Asked first: a radio that fails is gone from USB. Behind a WCH hub it's flashed by its hub port
      // (DoormanBootloader); its failure points to the NekoVR page only for a radio the page lists.
      const auto nekoRadios = FindNekoVrRadios();
      const auto it = std::find_if(nekoRadios.begin(), nekoRadios.end(), [&](const NekoVrRadio& r) { return r.serial == dongle.serial; });
      const bool neko = it != nekoRadios.end();
      // A receiver's radio gets the build for its receiver: synced if it holds kNekoSyncVersion or a radio on its hub runs
      // the synced build (one still on the Index build moves over).
      const fs::path image = IndexImage();
      const bool tundra = dongle.Tundra() || (neko && it->tundra);
      const bool hubSync = neko && HubRunsSyncBuild(nekoRadios, it->hub);
      const lh::valve_radio::ImageFor imageFor =
          dongle.NekoRadio() || neko ? lh::valve_radio::ImageFor([hubSync, tundra](uint32_t& version) {
                                         const bool sync = !tundra && (hubSync || version == lh::valve_radio::kNekoSyncVersion);
                                         version = lh::valve_radio::NekoSignVersion(sync, version);
                                         return NekoImageFor(sync, false, tundra);
                                       })
                                     : lh::valve_radio::ImageFor();
      const auto enter = [&](std::string& serial, std::string* why) {
        return neko ? DoormanBootloader(dongle, serial, why, it->hub, it->port) : DoormanBootloader(dongle, serial, why);
      };
      if (FlashIndexRadio("", enter, false, Utf8(image), package,
                          [&](float p, const std::string&) { j.Status((float(step) + p) / float(steps), TR("Updating the radio")); }, &error,
                          imageFor)) {
        for (int i = 0; i < 100; ++i) {
          std::this_thread::sleep_for(std::chrono::milliseconds(200));
          for (const auto& d : FindDoormanDongles())
            if (lh::slimevr_flash::SerialMatches(d.serial, dongle.serial) && d.firmware == packaged && d.Banked()) { set(-1, 2, TR("Updated")); j.Status(1, TR("Done")); remember(); return true; }
        }
        error = TR("it didn't come back with the new firmware");
      }
      j.Log("Radio: " + error);
      set(-1, 3, neko ? (tundra ? TR("Failed. Unplug the receiver, plug it back in and try again")
                                : TR("Failed. Unplug the receiver, plug it back in and try again"))
                      : TR("Failed. Unplug the radio or turn the headset off and on, plug it back in and try again"));
      j.Fail(TR("the radio wasn't updated"));
      return false;
    }
    if (!dongle.Banked()) {
      set(-1, 3, TR("Its firmware is too old to update here. Flash it again from Flash Firmware > Doorman"));
      j.Fail(TR("the dongle wasn't updated"));
      return false;
    }
    if (BankImage(dongle).size() < 1024) { set(-1, 3, TR("Firmware not found in the firmwares folder")); j.Fail(TR("the dongle wasn't updated")); return false; }
    for (int attempt = 1; attempt <= 3; ++attempt) {
      set(-1, 1, attempt == 1 ? TR("Updating") : lh::i18n::Fmt(TR("Updating, try %d of %d"), attempt, 3));
      // Its bank changes with every update: find it again for the current one.
      DoormanDongleInfo now = dongle;
      for (const auto& d : FindDoormanDongles())
        if (d.serial == dongle.serial) now = d;
      if (now.firmware == packaged) { set(-1, 2, TR("Updated")); remember(); return true; }
      std::string error;
      std::vector<uint8_t> img = BankImage(now);
      if (BankUpdate(now, std::move(img), [&](float p) { j.Status((float(step) + p) / float(steps), TR("Updating the dongle")); }, &error)) {
        for (int i = 0; i < 100; ++i) {   // it restarts into the new bank
          std::this_thread::sleep_for(std::chrono::milliseconds(200));
          for (const auto& d : FindDoormanDongles())
            if (d.serial == dongle.serial && d.firmware == packaged) { set(-1, 2, TR("Updated")); j.Status(1, TR("Done")); remember(); return true; }
        }
        error = TR("it didn't come back with the new firmware");
      }
      j.Log("Dongle: " + error);
      std::this_thread::sleep_for(std::chrono::seconds(2));
    }
    set(-1, 3, TR("Failed. Unplug it, plug it back in and try again"));
    j.Fail(TR("the dongle wasn't updated"));
    return false;
  });
}

void Ui::DongleUpdatePage() {
  Title(lh::i18n::Fmt(TR("Update %s"), DongleLabel(updateDongle_).c_str()).c_str());
  const bool started = job_.Running() || job_.Finished();
  std::vector<DongleSlot> slots;
  std::map<int, SlotResult> results;
  {
    std::lock_guard l(updateMutex_);
    results = updateResults_;
    if (started) slots = updateSnapshot_;
  }
  if (!started) slots = updateSlots_.Value();
  const bool have = started || updateSlots_.Have();
  int paired = 0, off = 0, outdated = 0, offOld = 0, offUnknown = 0;
  for (const auto& s : slots) {
    paired += s.paired;
    off += s.paired && !s.answered;
    outdated += RadioNeedsUpdate(s);
    offOld += StoredRadioNeedsUpdate(s);
    offUnknown += s.paired && !s.answered && !s.storedRadio;   // older dongles don't remember radios
  }
  if (!started) {
    ImGui::TextUnformatted(TR("Turn on every device paired to this dongle"));
    ImGui::TextColored(kMuted, TR("Updated devices are turned off. The dongle is updated last."));
  } else if (job_.Running()) {
    ImGui::TextUnformatted(job_.StatusText().c_str());
    ImGui::ProgressBar(job_.Progress(), ImVec2(-1, 0), "");
  }
  ImGui::Spacing();

  // The slots: a dot (green up to date, yellow needs an update, grey off or empty), the device, its state.
  const float fs = ImGui::GetFontSize();
  if (ImGui::BeginTable("slots", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_PadOuterX)) {
    // The first column fits its widest label (after the dot) in any language.
    float first = fs * 5;
    for (const std::string& l : {lh::i18n::Fmt(TR("Slot %d"), 10), std::string(TR("Dongle"))})
      first = std::max(first, ImGui::CalcTextSize(l.c_str()).x + fs * 1.6f);
    ImGui::TableSetupColumn(TR("Slot"), ImGuiTableColumnFlags_WidthFixed, first);
    ImGui::TableSetupColumn(TR("Device"), ImGuiTableColumnFlags_WidthStretch, 1.f);
    ImGui::TableSetupColumn(TR("State"), ImGuiTableColumnFlags_WidthStretch, 1.4f);
    auto row = [&](const std::string& label, const ImVec4& dot, const std::string& device, const ImVec4& stateColor, const std::string& state) {
      ImGui::TableNextRow(0, fs * 2.1f);
      ImGui::TableNextColumn();
      const ImVec2 p = ImGui::GetCursorScreenPos();
      ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + fs * 0.45f, p.y + fs * 0.95f), fs * 0.32f, ImGui::GetColorU32(dot), 20);
      ImGui::SetCursorScreenPos(ImVec2(p.x + fs * 1.2f, p.y + fs * 0.35f));
      ImGui::TextUnformatted(label.c_str());
      ImGui::TableNextColumn();
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + fs * 0.35f);
      ImGui::TextUnformatted(device.c_str());
      ImGui::TableNextColumn();
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + fs * 0.35f);
      ImGui::PushTextWrapPos(0);
      ImGui::TextColored(stateColor, "%s", state.c_str());
      ImGui::PopTextWrapPos();
    };
    const ImVec4 grey = kMuted;
    for (int i = 0; i < updateDongle_.slots; ++i) {
      const DongleSlot* s = i < int(slots.size()) ? &slots[size_t(i)] : nullptr;
      const std::string label = lh::i18n::Fmt(TR("Slot %d"), i + 1);
      if (!have || !s) { row(label, grey, "", grey, "..."); continue; }
      if (!s->paired) { row(label, grey, TR("Empty"), grey, ""); continue; }
      const std::string name = s->answered ? s->device.model.name : TR("Paired device");
      const bool needs = RadioNeedsUpdate(*s);
      const auto r = results.find(i);
      if (r != results.end()) {
        const ImVec4 c = r->second.state == 2 ? kGood : r->second.state == 3 ? kBad : kWarn;
        row(label, c, name, c, r->second.text);
      } else if (!s->answered) {
        std::string text;
        if (started) text = TR("Was off, not updated");
        else if (StoredRadioNeedsUpdate(*s)) text = lh::i18n::Fmt(TR("Off, turn it on to update it (radio %08X)"), s->storedRadio);
        else if (s->storedRadio) text = TR("Off, up to date");
        else text = TR("Off, turn it on");
        row(label, StoredRadioNeedsUpdate(*s) && !started ? kWarn : grey, name, StoredRadioNeedsUpdate(*s) && !started ? kWarn : grey, text);
      } else if (!OurRadioVersion(s->device.model.family) && IsDoormanRadio(s->device.radioVersion)) {
        row(label, kBad, name, kBad, TR("Its firmware isn't in this installer's firmwares folder"));
      } else if (needs) {
        const auto text = lh::i18n::Fmt(TR("Needs an update (radio %08X)"), s->device.radioVersion);
        row(label, kWarn, name, kWarn, started ? std::string(TR("Waiting")) : text);
      } else {
        row(label, kGood, name, kGood, TR("Up to date"));
      }
    }
    {
      const auto r = results.find(-1);
      const uint16_t packagedFw = PackagedDongleVersion();
      const auto fw = lh::i18n::Fmt(TR("Firmware %04X, updates to %04X"), updateDongle_.firmware, packagedFw);
      const bool current = updateDongle_.firmware == packagedFw;
      const ImVec4 c = r == results.end() ? (!packagedFw ? kBad : current ? kGood : kWarn) : r->second.state == 2 ? kGood : r->second.state == 3 ? kBad : kWarn;
      // No version file: this installer was started without its package's firmwares folder.
      const auto version = lh::i18n::Fmt("%04X", updateDongle_.firmware);
      const std::string text = r != results.end() ? r->second.text
                               : !packagedFw ? lh::i18n::Fmt(TR("Firmware %s, no update in this installer"), version.c_str())
                               : current ? std::string(TR("Up to date")) : fw;
      row(TR("Dongle"), c, TR("Doorman Dongle"), c, text);
    }
    ImGui::EndTable();
  }
  ImGui::Spacing();

  if (job_.Finished()) {
    ImGui::PushFont(nullptr, lh::ui::kTitleSize);
    if (job_.Ok()) ImGui::TextColored(kGood, TR("Update finished"));
    else ImGui::TextColored(kBad, TR("Update failed"));
    ImGui::PopFont();
    if (!job_.Ok()) ImGui::TextUnformatted(job_.Error().c_str());
    Back(Page::Home);
    return;
  }
  if (job_.Running()) return;

  if (!RuntimesClosed()) { Back(Page::DongleUpdatePick); return; }
  if (!updateDongle_.Banked() && !updateDongle_.SingleImageRadio()) {
    ImGui::TextColored(kWarn, TR("This dongle's firmware is too old to update here. Flash it again from Flash Firmware > Doorman"));
    Back(Page::DongleUpdatePick);
    return;
  }
  const uint16_t packaged = PackagedDongleVersion();
  const bool dongleOld = packaged && (updateDongle_.firmware != packaged || updateDongle_.ValveSingleImage());
  const bool something = dongleOld || outdated > 0 || offOld > 0;   // the Update button needs something to update
  if (have && !something && off == 0) ImGui::TextColored(kGood, TR("Everything on this dongle is up to date"));
  const float w = std::min(fs * 34, ImGui::GetContentRegionAvail().x);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (ImGui::GetContentRegionAvail().x - w) / 2));
  char sub[256];
  if (!have) std::snprintf(sub, sizeof sub, TR("Looking for devices..."));
  else if (!something) std::snprintf(sub, sizeof sub, off ? TR("Nothing to update (%d of %d devices are off)") : TR("Nothing to update"), off, paired);
  else if (offOld) std::snprintf(sub, sizeof sub, TRN("%d device to update is off", "%d devices to update are off", offOld), offOld);
  else if (off) std::snprintf(sub, sizeof sub, TR("%d of %d devices are off"), off, paired);
  else if (!outdated) std::snprintf(sub, sizeof sub, TR("The dongle"));
  else std::snprintf(sub, sizeof sub, dongleOld ? TRN("%d device, then the dongle", "%d devices, then the dongle", outdated) : TRN("%d device", "%d devices", outdated), outdated);
  ImGui::BeginDisabled(!have || !something);
  const bool go = Tile({Icon::Download, TR("Update"), sub, off ? Tint::Yellow : Tint::Green}, w, fs * 5, true);
  ImGui::EndDisabled();
  if (off && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip(TR("Turn all devices on first. One that doesn't reconnect can be updated by cable from the flashing menu"));
  // Devices that need the update (or might: not remembered) are off: they'd be left behind.
  if (go && (offOld || offUnknown)) ImGui::OpenPopup(TR("Devices off"));
  else if (go) StartDongleUpdate(slots);
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  if (ImGui::BeginPopupModal(TR("Devices off"), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
    ImGui::PushTextWrapPos(fs * 30);
    ImGui::TextColored(kWarn, "%s", offOld ? TR("Devices that need to be updated are not turned on.")
                                           : TR("Some devices are off and their radio versions are unknown."));
    ImGui::TextUnformatted(TR("Turn those devices on to update everything together. Continue?"));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    if (BigButton(TR("Continue"), fs * 9)) { ImGui::CloseCurrentPopup(); StartDongleUpdate(slots); }
    ImGui::SameLine();
    if (BigButton(TR("Cancel"), fs * 9)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
  Back(Page::DongleUpdatePick);
}

}  // namespace openhouse::installer
