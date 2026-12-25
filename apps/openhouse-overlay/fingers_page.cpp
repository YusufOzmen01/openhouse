#include "ui.hpp"

#include "common/index_workarounds.hpp"
#include "common/i18n.hpp"
#include "common/ui_fonts.hpp"
#include "common/ui_theme.hpp"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace openhouse::overlay {
namespace {
using json = nlohmann::json;
using viewer::Device;
using viewer::State;

const ImVec4 kGood{0.36f, 0.80f, 0.45f, 1}, kWarn{1.00f, 0.78f, 0.30f, 1}, kBad{1.00f, 0.42f, 0.40f, 1},
    kInfo{0.45f, 0.70f, 1.00f, 1}, kOff{0.55f, 0.58f, 0.62f, 1}, kAccent{1.00f, 0.86f, 0.55f, 1};

// Select the nearest handle and keep it through a crossing.
bool DrawRange(int& open, int& closed, int live, bool stick = false, bool disabled = false) {
  const float fs = ImGui::GetFontSize(), radius = fs * .65f;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float width = std::max(4 * fs, ImGui::GetContentRegionAvail().x);
  const float left = p.x + fs, right = p.x + width - fs, y = p.y + fs * 1.1f;
  auto x = [&](int pct) { return left + (right - left) * pct / 100.f; };
  ImGui::InvisibleButton("##range", ImVec2(width, fs * 2.2f));
  const ImVec2 mouse = ImGui::GetMousePos();
  auto* state = ImGui::GetStateStorage();
  const auto id = ImGui::GetID("##closedHandle");
  const auto grab = ImGui::GetID("##grabOffset");
  const float dOpen = std::abs(mouse.x - x(open)), dClosed = std::abs(mouse.x - x(closed));
  const bool overClosed = dClosed < dOpen;
  if (ImGui::IsItemActivated()) {
    state->SetBool(id, overClosed);
    // Keep an off-center grab stable. A click farther along the rail jumps there.
    const float dx = mouse.x - x(overClosed ? closed : open);
    state->SetFloat(grab, std::abs(dx) <= fs ? dx : 0.f);
  }
  const bool active = ImGui::IsItemActive();
  const bool movingClosed = active ? state->GetBool(id) : overClosed;
  bool changed = false;
  if (active) {
    int& moving = movingClosed ? closed : open;
    const int other = movingClosed ? open : closed;
    const float pos = (mouse.x - state->GetFloat(grab) - left) / (right - left);
    int target = int(std::round(100 * std::clamp(pos, 0.f, 1.f)));
    if (stick) target = movingClosed ? std::max({10, open + 1, target}) : std::min(target, closed - 1);
    if (target != other && target != moving) {
      moving = target;
      changed = true;
    }
  }
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddLine({left, y}, {right, y}, ImGui::GetColorU32(ImGuiCol_FrameBgHovered), fs * .35f);
  dl->AddLine({x(open), y}, {x(closed), y}, ImGui::GetColorU32(disabled ? kOff : ImVec4(kInfo.x, kInfo.y, kInfo.z, .65f)), fs * .35f);
  if (live >= 0)
    dl->AddLine({x(live), y - fs * .78f}, {x(live), y + fs * .78f}, ImGui::GetColorU32(ImGuiCol_Text), fs * .15f);
  // Split overlapping dots where the hit target changes, keeping both colors visible.
  const float middle = (x(open) + x(closed)) * .5f;
  const bool overlap = std::abs(x(open) - x(closed)) < 2 * fs;
  auto handle = [&](bool isClosed, int pct, const ImVec4& color) {
    const ImVec2 center(x(pct), y + .5f);  // AddLine offsets its path by half a pixel.
    const bool highlight = (active || ImGui::IsItemHovered()) && movingClosed == isClosed;
    if (overlap) {
      const bool lower = center.x < middle;
      dl->PushClipRect({lower ? p.x : middle, p.y}, {lower ? middle : p.x + width, y + fs}, true);
    }
    dl->AddCircleFilled(center, radius + fs * .12f, highlight ? IM_COL32_WHITE : ImGui::GetColorU32(ImGuiCol_ChildBg));
    dl->AddCircleFilled(center, radius, ImGui::GetColorU32(color));
    if (overlap) dl->PopClipRect();
  };
  handle(false, open, disabled ? kOff : kInfo);
  handle(true, closed, disabled ? kOff : kGood);
  return changed;
}
bool IsIndexController(const Device& d) {
  return d.role == "controller" && d.indexController;
}

std::string ControllerLabel(const Device& d) {
  if (!d.name.empty()) return d.name;
  if (d.hand == "left_hand") return TR("Left Index Controller");
  if (d.hand == "right_hand") return TR("Right Index Controller");
  return TR("Index Controller");
}

void Tip(const char* text) {
  if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) return;
  if (ImGui::BeginTooltip()) {
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 25);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
  }
}

void Help(const char* text) {
  Tip(text);
  ImGui::SameLine();
  ImGui::TextDisabled("(?)");
  Tip(text);
}

bool BigButton(const char* label, float width = 0) {
  return ImGui::Button(label, ImVec2(width, ImGui::GetFrameHeight() * 1.25f));
}

void Title(const char* text, lh::ui::Icon icon) {
  ImGui::PushFont(nullptr, lh::ui::kTitleSize);
  const float s = ImGui::GetTextLineHeight();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  lh::ui::DrawIcon(ImGui::GetWindowDrawList(), icon, ImVec2(p.x + s / 2, p.y + s / 2), s * 0.85f, lh::ui::kAccent);
  ImGui::Dummy(ImVec2(s, s));
  ImGui::SameLine(0, s * 0.45f);
  ImGui::TextUnformatted(text);
  ImGui::PopFont();
}

void Dot(const ImVec4& color, float radius = 5) {
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float h = ImGui::GetTextLineHeight();
  ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + radius, p.y + h / 2), radius, ImGui::ColorConvertFloat4ToU32(color));
  ImGui::Dummy(ImVec2(radius * 2 + 4, h));
  ImGui::SameLine();
}

json ParseSettings(const State& s) {
  json j = json::parse(s.settingsJson, nullptr, false);
  return j.is_object() ? j : json::object();
}

// Smooth heatmap colour for a normalized [0..1] pad intensity.
ImU32 HeatColor(float t, bool fault = false) {
  if (fault) return IM_COL32(215, 48, 60, 235);
  t = std::clamp(std::isfinite(t) ? t : 0.f, 0.f, 1.f);
  float r = 0, g = 0, b = 0;
  if (t < 0.25f) {
    const float u = t / 0.25f;
    r = 0.13f + 0.04f * u;
    g = 0.15f + 0.30f * u;
    b = 0.20f + 0.48f * u;
  } else if (t < 0.55f) {
    const float u = (t - 0.25f) / 0.30f;
    r = 0.17f + 0.15f * u;
    g = 0.45f + 0.36f * u;
    b = 0.68f - 0.26f * u;
  } else if (t < 0.85f) {
    const float u = (t - 0.55f) / 0.30f;
    r = 0.32f + 0.63f * u;
    g = 0.81f - 0.10f * u;
    b = 0.42f - 0.26f * u;
  } else {
    const float u = (t - 0.85f) / 0.15f;
    r = 0.95f + 0.05f * u;
    g = 0.71f - 0.42f * u;
    b = 0.16f + 0.04f * u;
  }
  return IM_COL32(int(r * 255), int(g * 255), int(b * 255), 240);
}

// Vector diagram of the controller's top face: thumbstick, trackpad pill, A/B/System touch+click.
void DrawTopControlsDiagram(const Device& d, float stickDeadzone, int stickMaxPct) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float fs = ImGui::GetFontSize();
  const float availW = ImGui::GetContentRegionAvail().x;
  const float boxH = fs * 8.6f;
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  const ImVec2 p1(p0.x + availW, p0.y + boxH);
  dl->AddRectFilled(p0, p1, IM_COL32(20, 23, 30, 220), fs * 0.45f);
  dl->AddRect(p0, p1, IM_COL32(64, 70, 86, 180), fs * 0.45f);
  ImGui::InvisibleButton("##top-diagram", ImVec2(availW, boxH));

  const bool right = d.hand == "right_hand";
  const auto& in = d.input;
  const auto touch = [&](int bit) { return (in.touches & (1 << bit)) != 0; };
  const auto rawTouch = [&](int bit) { return (in.rawTouches & (1 << bit)) != 0; };
  const auto click = [&](int bit) { return (in.clicks & (1 << bit)) != 0; };

  const ImU32 colFrame = IM_COL32(90, 98, 118, 220);
  const ImU32 colTouch = IM_COL32(95, 200, 255, 255);
  const ImU32 colSuppressed = IM_COL32(245, 185, 70, 220);
  const ImU32 colClick = IM_COL32(98, 214, 125, 240);
  const ImU32 colText = IM_COL32(220, 226, 236, 255);
  const ImU32 colMuted = IM_COL32(148, 155, 168, 255);

  const float midY = p0.y + boxH * 0.48f;
  // Layout mirrored for left vs right hand around the centre trackpad.
  const float cx = p0.x + availW * 0.50f;
  const float sideSign = right ? -1.0f : 1.0f;  // Left hand: stick left of pad, buttons right of pad; Right hand: opposite
  const float stickX = cx - sideSign * std::min(availW * 0.28f, fs * 5.2f);
  const float btnX = cx + sideSign * std::min(availW * 0.28f, fs * 5.2f);

  // 1) Thumbstick
  const float stickR = fs * 2.25f;
  const ImVec2 sc(stickX, midY);
  dl->AddCircleFilled(sc, stickR, click(1) ? IM_COL32(42, 85, 58, 220) : IM_COL32(30, 34, 44, 240), 36);
  if (stickDeadzone > 0.f) {
    dl->AddCircle(sc, stickR * .82f * stickDeadzone, ImGui::GetColorU32(kInfo), 28, fs * .1f);
  }
  const ImU32 stickRing = touch(1) ? colTouch : rawTouch(1) ? colSuppressed : colFrame;
  dl->AddCircle(sc, stickR, stickRing, 36, (touch(1) || rawTouch(1)) ? 2.5f : 1.5f);
  dl->AddLine(ImVec2(sc.x - stickR * 0.8f, sc.y), ImVec2(sc.x + stickR * 0.8f, sc.y), IM_COL32(70, 76, 92, 110));
  dl->AddLine(ImVec2(sc.x, sc.y - stickR * 0.8f), ImVec2(sc.x, sc.y + stickR * 0.8f), IM_COL32(70, 76, 92, 110));
  const double output = std::hypot(in.stick[0], in.stick[1]);
  const double scale = output > 0 ? std::min(1., in.stickTravel) / output : 0.;
  const float sx = float(in.stick[0] * scale);
  const float sy = float(in.stick[1] * scale);
  const ImVec2 sp(sc.x + sx * stickR * 0.82f, sc.y - sy * stickR * 0.82f);
  dl->AddLine(sc, sp, colTouch, 1.8f);
  dl->AddCircleFilled(sp, fs * 0.34f, click(1) ? colClick : colTouch, 16);
  if (stickMaxPct < 100)
    dl->AddCircle(sc, stickR * .82f * stickMaxPct / 100.f, IM_COL32(105, 219, 148, 225), 36, fs * .1f);
  char stickLbl[48];
  std::snprintf(stickLbl, sizeof stickLbl, TR("Stick %.0f%%"), std::min(1., output) * 100);
  const ImVec2 slSz = ImGui::CalcTextSize(stickLbl);
  dl->AddText(ImVec2(sc.x - slSz.x * 0.5f, sc.y + stickR + fs * 0.35f), colMuted, stickLbl);

  // 2) Trackpad pill
  const float padW = fs * 2.5f, padH = fs * 5.2f;
  const ImVec2 pa(cx - padW * 0.5f, midY - padH * 0.5f), pb(cx + padW * 0.5f, midY + padH * 0.5f);
  dl->AddRectFilled(pa, pb, click(2) ? IM_COL32(42, 85, 58, 220) : IM_COL32(30, 34, 44, 240), padW * 0.5f);
  if (in.padForce > 0.01) {
    const float fh = padH * float(std::clamp(in.padForce, 0.0, 1.0));
    dl->AddRectFilled(ImVec2(pa.x + 2, pb.y - fh), ImVec2(pb.x - 2, pb.y - 2), IM_COL32(90, 155, 245, 75), padW * 0.45f);
  }
  const ImU32 padRing = touch(2) ? colTouch : rawTouch(2) ? colSuppressed : colFrame;
  dl->AddRect(pa, pb, padRing, padW * 0.5f, 0, (touch(2) || rawTouch(2)) ? 2.5f : 1.5f);
  if (touch(2) || rawTouch(2)) {
    const float px = std::clamp(float(in.pad[0]), -1.f, 1.f);
    const float py = std::clamp(float(in.pad[1]), -1.f, 1.f);
    const ImVec2 tp(cx + px * (padW * 0.34f), midY - py * (padH * 0.38f));
    dl->AddCircleFilled(tp, fs * (0.32f + 0.25f * float(in.padForce)), touch(2) ? colTouch : colSuppressed, 16);
  }
  const char* padTitle = TR("Trackpad");
  const ImVec2 ptSz = ImGui::CalcTextSize(padTitle);
  dl->AddText(ImVec2(cx - ptSz.x * 0.5f, pb.y + fs * 0.22f), colMuted, padTitle);

  // 3) B (top), A (middle), System (bottom) buttons
  struct Btn { const char* label; int bit; float dy; float r; };
  const Btn btns[3] = {{NOTR("B"), 4, -fs * 1.95f, fs * 0.88f},
                       {NOTR("A"), 3,  0.0f,       fs * 0.88f},
                       {NOTR("Sys"), 5, fs * 2.15f, fs * 1.12f}};
  for (const auto& b : btns) {
    const ImVec2 bc(btnX, midY + b.dy);
    const bool t = touch(b.bit), c = click(b.bit);
    dl->AddCircleFilled(bc, b.r, c ? colClick : t ? IM_COL32(45, 80, 118, 220) : IM_COL32(30, 34, 44, 240), 24);
    dl->AddCircle(bc, b.r, t ? colTouch : colFrame, 24, t ? 2.4f : 1.4f);
    // Center visible glyphs without the pixel font's side bearings or line spacing.
    float pen = 0, x0 = fs, y0 = fs, x1 = 0, y1 = 0;
    for (const char* ch = b.label; *ch; ++ch) {
      const auto* glyph = ImGui::GetFontBaked()->FindGlyph(*ch);
      x0 = std::min(x0, pen + glyph->X0);
      x1 = std::max(x1, pen + glyph->X1);
      y0 = std::min(y0, glyph->Y0);
      y1 = std::max(y1, glyph->Y1);
      pen += glyph->AdvanceX;
    }
    const ImVec2 origin(std::round(bc.x - (x0 + x1) * .5f), std::round(bc.y - (y0 + y1) * .5f));
    dl->AddText(origin, c ? IM_COL32(15, 25, 18, 255) : colText, b.label);
  }

  // Legend top-left
  dl->AddText(ImVec2(p0.x + fs * 0.6f, p0.y + fs * 0.35f), colMuted,
              right ? TR("Top surface (Right)") : TR("Top surface (Left)"));
  const char* leg = TR("Ring = Touch   Fill = Click");
  dl->AddText(ImVec2(p1.x - ImGui::CalcTextSize(leg).x - fs * 0.6f, p0.y + fs * 0.35f), colMuted, leg);
}

// Dual horizontal gauge showing raw [0..1] (with min/max markers) above calibrated [0..1].
void DrawFingerDualBar(const char* name, double raw, double cal) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float fs = ImGui::GetFontSize();
  const float labelW = fs * 5.2f;
  const float valW = fs * 8.5f;
  const float barH = fs * 1.25f;
  const ImVec2 rowPos = ImGui::GetCursorScreenPos();
  const float availW = ImGui::GetContentRegionAvail().x;
  const float barW = std::max(fs * 6.0f, availW - labelW - valW - fs * 1.0f);

  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(name);
  ImGui::SameLine(labelW);

  const ImVec2 b0(rowPos.x + labelW, rowPos.y + fs * 0.12f);
  const ImVec2 b1(b0.x + barW, b0.y + barH);
  dl->AddRectFilled(b0, b1, IM_COL32(24, 28, 36, 240), fs * 0.25f);

  const float rClamped = float(std::clamp(std::isfinite(raw) ? raw : 0.0, 0.0, 1.0));
  const float cClamped = float(std::clamp(std::isfinite(cal) ? cal : 0.0, 0.0, 1.0));
  const float splitY = b0.y + barH * 0.36f;

  // Top thin strip: raw sensor output
  if (rClamped > 0.002f) {
    dl->AddRectFilled(b0, ImVec2(b0.x + barW * rClamped, splitY), IM_COL32(130, 145, 175, 210), fs * 0.20f);
  }
  // Bottom main strip: calibrated output
  if (cClamped > 0.002f) {
    dl->AddRectFilled(ImVec2(b0.x, splitY + 1.0f), ImVec2(b0.x + barW * cClamped, b1.y),
                      IM_COL32(86, 168, 255, 235), fs * 0.20f);
  }
  dl->AddRect(b0, b1, IM_COL32(65, 72, 88, 180), fs * 0.25f);

  ImGui::InvisibleButton(name, ImVec2(barW, barH + fs * 0.2f));
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(TR("%s\nRaw from controller: %.0f%%\nAfter workarounds: %.0f%%"),
                      name, rClamped * 100.f, cClamped * 100.f);
  }
  ImGui::SameLine(labelW + barW + fs * 0.5f);
  ImGui::Text(NOTR("%3.0f%% > %3.0f%%"), rClamped * 100.f, cClamped * 100.f);
}

}  // namespace

void Ui::PollFingerDiag(double now) {
  // A command reply can arrive before the first state containing the new profile.
  if (!repairSaves_.empty()) {
    const auto profiles = lh::IndexWorkarounds::ParseAll(ParseSettings(client_.Current()));
    for (auto it = repairSaves_.begin(); it != repairSaves_.end();) {
      const auto profile = profiles.find(it->first);
      const auto current = profile == profiles.end() ? lh::IndexWorkarounds{} : profile->second;
      const bool confirmed = it->second.accepted && current == it->second.profile;
      if (confirmed || now >= it->second.deadline || !client_.Connected()) {
        if (!confirmed) Toast(TR("Could not confirm sensor settings"), true);
        pending_.erase(it->second.id);
        it = repairSaves_.erase(it);
      } else ++it;
    }
  }
  if (!client_.Connected()) {
    fingerDiagLeasedSerial_.clear();
    fingerDiagLeasedMode_ = "off";
    return;
  }
  std::string wantSerial;
  std::string wantMode = "off";
  if (page_ == Page::IndexDiagnostics && fingerDiagEnabled_ && !selectedFingerDevice_.empty()) {
    for (const auto& d : client_.Current().devices) {
      if (d.serial == selectedFingerDevice_ && d.connected && IsIndexController(d)) {
        wantSerial = d.serial;
        wantMode = fingerDiagMode_;
        if (wantSerial != fingerDiagLeasedSerial_ || wantMode != fingerDiagLeasedMode_) {
          fingerMapFrames_ = d.fingerDiag.frames;
          fingerMapLastChange_ = now;
          fingerMapReceived_ = false;
        } else if (d.fingerDiag.active && d.fingerDiag.mode == wantMode &&
                   d.fingerDiag.frames && d.fingerDiag.frames != fingerMapFrames_) {
          fingerMapFrames_ = d.fingerDiag.frames;
          fingerMapLastChange_ = now;
          fingerMapReceived_ = true;
        }
        break;
      }
    }
  }
  if (!fingerDiagLeasedSerial_.empty() && fingerDiagLeasedMode_ != "off" &&
      (wantSerial != fingerDiagLeasedSerial_ || wantMode == "off")) {
    client_.SendCommand(json{{"cmd", "fingerDiag"}, {"serial", fingerDiagLeasedSerial_}, {"mode", "off"}}.dump());
    fingerDiagLeasedSerial_.clear();
    fingerDiagLeasedMode_ = "off";
  }
  if (!wantSerial.empty() && wantMode != "off") {
    if (wantSerial != fingerDiagLeasedSerial_ || wantMode != fingerDiagLeasedMode_ || now >= fingerDiagNextLease_) {
      client_.SendCommand(json{{"cmd", "fingerDiag"}, {"serial", wantSerial}, {"mode", wantMode}}.dump());
      fingerDiagLeasedSerial_ = wantSerial;
      fingerDiagLeasedMode_ = wantMode;
      fingerDiagNextLease_ = now + 1.2;
    }
  }
}

void Ui::IndexDiagnostics() {
  Title(TR("Index sensor diagnostics"), lh::ui::Icon::Wrench);
  if (ImGui::GetItemRectMax().x + ImGui::CalcTextSize(TR("Back to Settings")).x + 4 * ImGui::GetFrameHeight() < ImGui::GetWindowPos().x + ImGui::GetWindowWidth())
    ImGui::SameLine();
  if (ImGui::Button(TR("Back to Settings"))) { page_ = Page::Settings; return; }
  if (!client_.Connected() || !client_.HaveState()) {
    ImGui::TextColored(kBad, TR("Not connected to the driver"));
    return;
  }
  const State& s = client_.Current();
  const json st = ParseSettings(s);
  const auto savedMap = lh::IndexWorkarounds::ParseAll(st);

  std::vector<const Device*> controllers;
  for (const auto& d : s.devices) {
    if (IsIndexController(d)) controllers.push_back(&d);
  }
  std::stable_sort(controllers.begin(), controllers.end(), [](const Device* a, const Device* b) {
    if (a->connected != b->connected) return a->connected > b->connected;
    return (a->hand == "left_hand") > (b->hand == "left_hand");
  });

  if (controllers.empty()) {
    ImGui::Spacing();
    ImGui::SeparatorText(TR("No Index controllers detected"));
    ImGui::TextWrapped(TR("Turn on a paired Index controller or connect one with a USB data cable."));
    ImGui::TextWrapped(TR("For wireless use, pair the controller with a receiver first. This page updates automatically."));
    return;
  }

  bool foundSelected = false;
  for (const Device* c : controllers)
    if (c->serial == selectedFingerDevice_) foundSelected = true;
  if (!foundSelected) selectedFingerDevice_ = controllers.front()->serial;

  // Controller picker bar
  const Device* dev = nullptr;
  for (size_t i = 0; i < controllers.size(); ++i) {
    const Device* c = controllers[i];
    if (i > 0) ImGui::SameLine();
    ImGui::PushID(c->serial.c_str());
    const bool sel = c->serial == selectedFingerDevice_;
    if (sel) {
      ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.42f, 0.70f, 1.0f));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.28f, 0.48f, 0.78f, 1.0f));
    }
    std::string btn = ControllerLabel(*c);
    if (c->connected && c->battery) btn += "  " + std::to_string(*c->battery) + "%";
    if (!c->connected) btn += std::string(" — ") + TR("Off");
    if (BigButton(btn.c_str())) selectedFingerDevice_ = c->serial;
    if (sel) ImGui::PopStyleColor(2);
    ImGui::PopID();
    if (c->serial == selectedFingerDevice_) dev = c;
  }
  if (!dev) return;

  ImGui::Spacing();
  const float fs = ImGui::GetFontSize();
  const auto it = savedMap.find(dev->serial);
  const auto saving = repairSaves_.find(dev->serial);
  if (repairSerial_ != dev->serial) {
    if (saving != repairSaves_.end()) repairDraft_ = saving->second.profile;
    else repairDraft_ = it == savedMap.end() ? lh::IndexWorkarounds{} : it->second;
  }
  auto& cal = repairDraft_;
  auto save = [&] {
    repairSerial_.clear();
    const auto id = client_.SendCommand(json{{"cmd", "setIndexWorkarounds"}, {"serial", dev->serial},
                                             {"profile", cal.ToJson()}}.dump());
    if (!id) { Toast(TR("Not connected"), true); return; }
    pending_[id] = TR("Sensor settings");
    repairSaves_[dev->serial] = {cal, id, now_ + 5.};
  };
  const float totalW = ImGui::GetContentRegionAvail().x;
  const float leftW = std::floor(totalW * 0.52f);

  // ==================== LEFT COLUMN: VISUALIZER & DIAGNOSTICS ====================
  ImGui::BeginChild("finger-viz", ImVec2(leftW, 0), ImGuiChildFlags_Borders);
  const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
  const bool fresh = client_.FreshState(std::chrono::duration<double>(elapsed).count());
  const bool receiving = dev->connected && fresh && dev->input.present;
  Dot(receiving ? kGood : kOff);
  ImGui::TextWrapped("%s (%s) — %s", ControllerLabel(*dev).c_str(), dev->serial.c_str(),
                     receiving ? TR("Live") : dev->connected ? TR("Waiting for input") : TR("Offline"));
  if (!receiving) {
    ImGui::Spacing();
    ImGui::TextWrapped(TR("Turn on the controller or connect it by USB to see live readings."));
    ImGui::TextWrapped(TR("You can still adjust settings for this controller."));
  } else {
    DrawTopControlsDiagram(*dev, cal.stickMinPct / 100.f, cal.stickMaxPct);

    // Trigger & Grip Squeeze bars
    {
      const auto& in = dev->input;
      char trigText[96];
      std::snprintf(trigText, sizeof trigText, TR("Trigger: %.0f%%%s%s"), in.trigger * 100.0,
                      (in.touches & 1) ? TR(" [Touch]") : "", (in.clicks & 1) ? TR(" [Click]") : "");
      ImGui::ProgressBar(float(std::clamp(in.trigger, 0.0, 1.0)), ImVec2(-1, 0), trigText);

      char gripText[128];
      std::snprintf(gripText, sizeof gripText, TR("Grip pressure: %.0f%%%s"),
                      in.gripForce * 100.0,
                      in.gripTouch ? TR(" [Held]") : "");
      ImGui::PushStyleColor(ImGuiCol_PlotHistogram, in.gripTouch ? kGood : ImVec4(0.36f, 0.62f, 1.0f, 1.0f));
      ImGui::ProgressBar(float(std::clamp(in.gripForce, 0.0, 1.0)), ImVec2(-1, 0), gripText);
      ImGui::PopStyleColor();
    }

    ImGui::SeparatorText(TR("Finger curl"));
    ImGui::TextWrapped(TR("Gray is Valve's reading. Blue shows input after workarounds."));
    {
      const char* fNames[4] = {TR("Index"), TR("Middle"), TR("Ring"), TR("Pinky")};
      for (size_t f = 0; f < 4; ++f) {
        DrawFingerDualBar(fNames[f], dev->input.rawFingers[f], dev->input.fingers[f]);
      }
    }

    // 42-Pad Hardware Capacitive Matrix
    ImGui::SeparatorText(TR("Where am I touching?"));
    if (ImGui::Checkbox(TR("Show live touch map"), &fingerDiagEnabled_)) {
      fingerMapReceived_ = false;
      fingerMapLastChange_ = now_;
      fingerDiagNextLease_ = 0;  // apply immediately on next Poll
    }
    Tip(TR("Streams all 42 Cirque capacitive electrodes over feature 0x21 while this page is open (auto-stops when you leave)"));
    const bool mapLive = fingerDiagEnabled_ && dev->connected && fingerMapReceived_ &&
        dev->serial == fingerDiagLeasedSerial_ && dev->fingerDiag.active &&
        dev->fingerDiag.mode == fingerDiagMode_ && now_ - fingerMapLastChange_ < 3.5;
    if (fingerDiagEnabled_) {
      auto modeBtn = [&](const char* id, const char* label, const char* help) {
        const bool active = fingerDiagMode_ == id;
        if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.42f, 0.70f, 1.0f));
        if (ImGui::Button(label)) {
          fingerDiagMode_ = id;
          fingerDiagNextLease_ = 0;
        }
        if (active) ImGui::PopStyleColor();
        Tip(help);
      };
      modeBtn("norm", TR("Touch"), TR("Normalized per-pad touch activation (0 = none, 255 = full contact)"));
      ImGui::SameLine();
      modeBtn("cal", TR("Calibrated"), TR("Baseline-subtracted capacitive delta counts"));
      ImGui::SameLine();
      modeBtn("raw", TR("Raw"), TR("Uncalibrated raw Cirque ADC measurements (detects broken/open traces)"));
      ImGui::Checkbox(TR("Flip grip map"), &fingerFlipGrip_);
      Tip(TR("Mirror the grip layout. Brighter squares mean stronger contact."));

      const auto& fd = dev->fingerDiag;
      if (!mapLive || fd.mode != fingerDiagMode_) {
        if (now_ - fingerMapLastChange_ < 3.5) {
          ImGui::TextColored(kInfo, TR("Waiting for touch readings..."));
        } else {
          ImGui::TextColored(kWarn, TR("No live touch readings"));
          ImGui::TextWrapped(TR("Try connecting the controller by USB, then turn the touch map off and on again."));
        }
      } else {
        ImGui::TextColored(kGood, TR("Live touch map  |  %llu samples"), static_cast<unsigned long long>(fd.frames));
        const bool rightHand = (dev->hand == "right_hand") ^ fingerFlipGrip_;
        const std::string& mode = fd.mode;
        auto padIntensity = [&](int ch, bool* fault) -> float {
          *fault = false;
          const int v = fd.pads[size_t(ch)];
          if (mode == "raw") {
            if (ch < lh::CapsensePadLayout::kActiveChannels && v <= -32500) *fault = true;
            return std::clamp((float(v) + 28000.f) / 26000.f, 0.f, 1.f);
          }
          if (mode == "cal") {
            return std::clamp(float(v) / 2500.f, 0.f, 1.f);
          }
          return std::clamp(float(v) / 255.f, 0.f, 1.f);
        };

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float labelCol = fs * 4.4f;
        const float gridW = std::max(fs * 12.f, ImGui::GetContentRegionAvail().x - labelCol - fs * 0.5f);
        const float gap = 3.0f * lh::ui::Scale();

        // Trigger / Index 6-pad strip (channels 32..37)
        {
          const float cellW = (gridW - gap * 5.0f) / 6.0f;
          const float cellH = fs * 1.55f;
          const ImVec2 row0 = ImGui::GetCursorScreenPos();
          dl->AddText(ImVec2(row0.x, row0.y + (cellH - fs) * 0.5f), lh::ui::kMutedText, TR("Trigger"));
          for (int k = 0; k < 6; ++k) {
            const int ch = 32 + k;
            bool fault = false;
            const float t = padIntensity(ch, &fault);
            const ImVec2 a(row0.x + labelCol + float(k) * (cellW + gap), row0.y);
            const ImVec2 b(a.x + cellW, a.y + cellH);
            dl->AddRectFilled(a, b, HeatColor(t, fault), 3.0f);
            dl->AddRect(a, b, IM_COL32(70, 78, 96, 150), 3.0f);
            char val[16];
            std::snprintf(val, sizeof val, "%d", fd.pads[size_t(ch)]);
            const ImVec2 vsz = ImGui::CalcTextSize(val);
            if (vsz.x < cellW - 2)
              dl->AddText(ImVec2(a.x + (cellW - vsz.x) * 0.5f, a.y + (cellH - vsz.y) * 0.5f),
                          t > 0.6f ? IM_COL32(15, 18, 22, 255) : IM_COL32(232, 236, 244, 255), val);
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(ch);
            ImGui::InvisibleButton("##pad", ImVec2(cellW, cellH));
            if (ImGui::IsItemHovered()) {
              ImGui::SetTooltip(TR("Trigger / Index Pad #%d\nValue (%s): %d%s"), ch, mode.c_str(), fd.pads[size_t(ch)],
                                fault ? TR("\nWARNING: Open / disconnected sensor rail!") : "");
            }
            ImGui::PopID();
          }
          ImGui::SetCursorScreenPos(ImVec2(row0.x, row0.y + cellH + gap * 2.0f));
        }

        // Column header above the 8x4 Grip Matrix
        {
          const ImVec2 hPos = ImGui::GetCursorScreenPos();
          dl->AddText(ImVec2(hPos.x + labelCol, hPos.y), lh::ui::kMutedText,
                      rightHand ? TR("Grip wrap (Outer  <--->  Inner)") : TR("Grip wrap (Inner  <--->  Outer)"));
          ImGui::Dummy(ImVec2(gridW, fs * 1.15f));
        }

        // 8 rows x 4 cols Grip Matrix (channels 0..31)
        const char* rowLabels[8] = {TR("Middle"), "", "", TR("Ring"), "", "", TR("Pinky"), ""};
        const float cellW = (gridW - gap * 3.0f) / 4.0f;
        const float cellH = fs * 1.50f;
        for (int r = 0; r < lh::CapsensePadLayout::kGripRows; ++r) {
          const ImVec2 rPos = ImGui::GetCursorScreenPos();
          if (rowLabels[r][0] != '\0')
            dl->AddText(ImVec2(rPos.x, rPos.y + (cellH - fs) * 0.5f), lh::ui::kMutedText, rowLabels[r]);
          for (int c = 0; c < lh::CapsensePadLayout::kGripCols; ++c) {
            const int ch = lh::CapsensePadLayout::GripChannel(rightHand, r, c);
            bool fault = false;
            const float t = padIntensity(ch, &fault);
            const ImVec2 a(rPos.x + labelCol + float(c) * (cellW + gap), rPos.y);
            const ImVec2 b(a.x + cellW, a.y + cellH);
            dl->AddRectFilled(a, b, HeatColor(t, fault), 3.0f);
            dl->AddRect(a, b, IM_COL32(70, 78, 96, 150), 3.0f);
            char val[16];
            std::snprintf(val, sizeof val, "%d", fd.pads[size_t(ch)]);
            const ImVec2 vsz = ImGui::CalcTextSize(val);
            if (vsz.x < cellW - 2)
              dl->AddText(ImVec2(a.x + (cellW - vsz.x) * 0.5f, a.y + (cellH - vsz.y) * 0.5f),
                          t > 0.6f ? IM_COL32(15, 18, 22, 255) : IM_COL32(232, 236, 244, 255), val);
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(100 + r * 4 + c);
            ImGui::InvisibleButton("##gpad", ImVec2(cellW, cellH));
            if (ImGui::IsItemHovered()) {
              const char* zone = r <= 2 ? TR("Middle zone") : r <= 5 ? TR("Ring zone") : TR("Pinky zone");
              ImGui::SetTooltip(TR("Grip Pad #%d (%s, row %d col %d)\nValue (%s): %d%s"),
                                ch, zone, r + 1, c + 1, mode.c_str(), fd.pads[size_t(ch)],
                                fault ? TR("\nWARNING: Open / disconnected sensor rail!") : "");
            }
            ImGui::PopID();
          }
          ImGui::SetCursorScreenPos(ImVec2(rPos.x, rPos.y + cellH + gap));
        }
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextDisabled(TR("Other channels   #38 %d   #39 %d   #40 %d   #41 %d"),
                            fd.pads[38], fd.pads[39], fd.pads[40], fd.pads[41]);
        ImGui::TextDisabled(TR("Finger zones are approximate. Hover for channel numbers."));
        ImGui::PopTextWrapPos();
      }
    }

    // Automatic Controller Health Check
    ImGui::SeparatorText(TR("Diagnostics"));
    ImGui::PushTextWrapPos(0.f);
    {
      int warnings = 0;
      const auto& in = dev->input;
      const auto& fd = dev->fingerDiag;
      if (mapLive && fd.mode == fingerDiagMode_) {
        if (fd.mode == "raw") {
          std::vector<int> dead;
          for (int ch = 0; ch < lh::CapsensePadLayout::kActiveChannels; ++ch)
            if (fd.pads[size_t(ch)] <= -32500) dead.push_back(ch);
          if (!dead.empty()) {
            ++warnings;
            ImGui::TextColored(kBad, TR("Possible sensor disconnection on %d pad(s). Check pad #%d first."),
                               int(dead.size()), dead.front());
          }
        } else if (fd.mode == "norm") {
          std::vector<int> hot;
          int activeCount = 0;
          for (int ch = 0; ch < lh::CapsensePadLayout::kActiveChannels; ++ch) {
            if (fd.pads[size_t(ch)] > 25) ++activeCount;
            if (fd.pads[size_t(ch)] >= 250) hot.push_back(ch);
          }
          if (!hot.empty() && activeCount <= 3 && in.rawGripForce < 0.02) {
            ++warnings;
            ImGui::TextColored(kWarn, TR("Pad #%d is near maximum. Lift the controller off the surface and check for moisture."),
                               hot.front());
          }
        }
      }
      const double stickMag = in.stickTravel;
      if (in.present && stickMag > 0.08 && !(in.rawTouches & 2)) {
        ++warnings;
        ImGui::TextColored(kWarn, TR("Thumbstick moved %.0f%% without detecting touch. Check for stick drift or a faulty touch sensor."),
                           stickMag * 100.0);
      }
      if (warnings == 0 && mapLive && fd.mode == fingerDiagMode_) {
        ImGui::TextColored(kGood, TR("No warnings in this sample."));
      } else if (!warnings) {
        ImGui::TextDisabled("%s", fingerDiagEnabled_ ? TR("Waiting for pad readings.") : TR("Show the live touch map to check individual pads."));
      }
    }
    ImGui::PopTextWrapPos();
  }
  ImGui::EndChild();

  ImGui::SameLine();
  ImGui::BeginChild("index-repairs", ImVec2(0, 0), ImGuiChildFlags_Borders);
  ImGui::AlignTextToFramePadding();
  if (repairSerial_ == dev->serial) ImGui::TextColored(kWarn, TR("Modified"));
  else if (saving != repairSaves_.end()) ImGui::TextColored(kInfo, TR("Saving..."));
  else if (it != savedMap.end()) ImGui::TextColored(kGood, TR("Saved"));
  else ImGui::TextDisabled(TR("Defaults"));
  Tip(TR("Settings save automatically for this controller when you release a slider."));
  if (it != savedMap.end()) {
    ImGui::SameLine();
    if (ImGui::Button(TR("Reset to defaults"))) {
      cal = {};
      save();
    }
  }
  ImGui::SeparatorText(TR("Trigger"));
  if (ImGui::Checkbox(TR("Ignore trigger touch"), &cal.ignoreTriggerTouch)) save();
  Help(TR("For a stuck touch sensor, require a pull or click to register touch. Also ignore index proximity to close only on a pull."));
  auto slider = [&](const char* label, float& value, float low, float high) {
    float pct = value * 100;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * .52f);
    if (ImGui::SliderFloat(label, &pct, low, high, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
      value = pct / 100;
      repairSerial_ = dev->serial;
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) save();
  };
  ImGui::SeparatorText(TR("Grip"));
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * .52f);
  if (ImGui::SliderInt(TR("Grip touch"), &cal.gripTouchPct, 0, 99, "%d%%", ImGuiSliderFlags_AlwaysClamp))
    repairSerial_ = dev->serial;
  if (ImGui::IsItemDeactivatedAfterEdit()) save();
  Help(TR("Grip touch turns on when the average curl of your middle, ring and pinky fingers exceeds this value."));
  slider(TR("Minimum squeeze"), cal.gripForceMin, 0, std::min(90.f, cal.gripForceMax * 100 - 5));
  slider(TR("Full squeeze"), cal.gripForceMax, cal.gripForceMin * 100 + 5, 100);
  ImGui::SeparatorText(TR("Thumb controls"));
  if (ImGui::Checkbox(TR("Ignore thumbstick touch"), &cal.ignoreStickTouch)) save();
  Help(TR("Only a thumbstick click will register as touch."));
  if (ImGui::Checkbox(TR("Ignore trackpad touch"), &cal.ignorePadTouch)) save();
  Help(TR("Ignore light contact without pressure. Pressing the trackpad still sends its position and force for clicks."));
  ImGui::TextColored(kInfo, TR("Deadzone %d%%"), cal.stickMinPct);
  ImGui::SameLine();
  ImGui::TextColored(kGood, TR("Full movement %d%%"), cal.stickMaxPct);
  Help(TR("Blue sets how far the stick can drift without moving. Green sets where movement reaches 100%."));
  ImGui::PushID("stick-range");
  const int travel = receiving ? int(std::round(100 * std::clamp(dev->input.stickTravel, 0., 1.))) : -1;
  if (DrawRange(cal.stickMinPct, cal.stickMaxPct, travel, true)) {
    cal.stickDeadzone = -1;  // Retire the older pose-only override when editing the movement range.
    repairSerial_ = dev->serial;
  }
  if (ImGui::IsItemDeactivated() && repairSerial_ == dev->serial) save();
  ImGui::PopID();
  if (receiving) {
    const auto& input = dev->input;
    ImGui::TextDisabled(TR("Travel %.0f%%   Output %.0f%%"), std::min(1., input.stickTravel) * 100,
                        std::min(1., std::hypot(input.stick[0], input.stick[1])) * 100);
  }
  ImGui::SeparatorText(TR("Finger detection"));
  if (ImGui::Checkbox(TR("Optimize for VRChat gestures"), &cal.vrchatGestures)) save();
  Help(TR("Snap recognized Index poses to 0% or 100% curl. Use Gesture Toggle in VRChat. Thumb contact and trigger touch distinguish poses. Applies to all apps while enabled."));
  if (cal.vrchatGestures && receiving) {
    const char* poses[] = {TR("No match"), TR("Open hand"), TR("Fist"), TR("Point"), TR("Thumbs up"),
                           TR("Victory"), TR("Hand gun"), TR("Rock n roll")};
    const int pose = dev->input.gesture;
    ImGui::TextColored(pose ? kGood : kOff, TR("Pose: %s"), poses[pose >= 0 && pose < 8 ? pose : 0]);
  }
  if (ImGui::Checkbox(TR("Disable curl scaling"), &cal.preserveCurl)) save();
  Help(TR("Keep the original percentage between the dots. For example, with limits of 20% and 80%, a 30% reading stays at 30%. Outside the range, output is fully open or closed. Cross the dots to reverse it."));
  ImGui::TextUnformatted(TR("Ignore proximity"));
  Help(TR("Bypass the selected sliders. Index closes on trigger touch or pull. Middle, ring and pinky switch from open to closed at 50% of the raw reading."));
  const char* snapNames[] = {TR("Index"), TR("Middle"), TR("Ring"), TR("Pinky")};
  for (int i = 0; i < 4; ++i) {
    if (i > 0 && ImGui::GetContentRegionAvail().x > 0 &&
        ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + ImGui::GetFrameHeight() +
        ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(snapNames[i]).x <
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x) ImGui::SameLine();
    bool ignore = cal.IgnoreProximity(i);
    if (ImGui::Checkbox(snapNames[i], &ignore)) {
      cal.snap[i] = ignore;
      if (i == 0) cal.triggerTouchOnly = false;  // Also clear the legacy trigger checkbox.
      save();
    }
  }
  ImGui::PushID(dev->serial.c_str());
  for (int i = 0; i < 4; ++i) {
    ImGui::PushID(i);
    ImGui::TextUnformatted(snapNames[i]);
    ImGui::SameLine();
    const bool disabled = cal.IgnoreProximity(i);
    ImGui::BeginDisabled(disabled);
    int& open = cal.startPct[i];
    int& closed = cal.fullPct[i];
    const double raw = dev->input.rawFingers[i];
    const bool live = receiving && std::isfinite(raw);
    const int reading = live ? int(std::round(std::clamp(raw, 0., 1.) * 100)) : 0;
    if (live) ImGui::TextDisabled(TR("Live %d%%"), reading);
    else ImGui::TextDisabled(TR("No signal"));
    ImGui::SameLine();
    ImGui::TextColored(kInfo, TR("Open %d%%"), open);
    ImGui::SameLine();
    ImGui::TextColored(kGood, TR("Closed %d%%"), closed);
    if (open > closed) {
      if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + ImGui::CalcTextSize(TR("Inverted")).x <
          ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - ImGui::GetStyle().ScrollbarSize) ImGui::SameLine();
      ImGui::TextColored(kWarn, TR("Inverted"));
    }
    if (DrawRange(open, closed, live ? reading : -1, false, disabled)) repairSerial_ = dev->serial;
    if (ImGui::IsItemDeactivated() && repairSerial_ == dev->serial) save();
    ImGui::EndDisabled();
    ImGui::PopID();
  }
  ImGui::PopID();
  ImGui::EndChild();
}

}  // namespace openhouse::overlay
