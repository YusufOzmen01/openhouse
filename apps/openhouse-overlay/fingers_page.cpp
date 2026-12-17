#include "ui.hpp"

#include "common/finger_calibration.hpp"
#include "common/i18n.hpp"
#include "common/ui_fonts.hpp"
#include "common/ui_theme.hpp"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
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

bool IsIndexController(const Device& d) {
  return d.role == "controller" && d.controllerType == "index";
}

std::string ControllerLabel(const Device& d) {
  if (!d.name.empty()) return d.name;
  if (d.hand == "left_hand") return TR("Left Index Controller");
  if (d.hand == "right_hand") return TR("Right Index Controller");
  return TR("Index Controller");
}

void Tip(const char* text) {
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", text);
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
  ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y));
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
void DrawTopControlsDiagram(const Device& d, float stickDeadzone) {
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
  if (stickDeadzone > 0.01f) {
    dl->AddCircle(sc, stickR * std::clamp(stickDeadzone, 0.0f, 0.95f), IM_COL32(110, 120, 142, 110), 28, 1.0f);
  }
  const ImU32 stickRing = touch(1) ? colTouch : rawTouch(1) ? colSuppressed : colFrame;
  dl->AddCircle(sc, stickR, stickRing, 36, (touch(1) || rawTouch(1)) ? 2.5f : 1.5f);
  dl->AddLine(ImVec2(sc.x - stickR * 0.8f, sc.y), ImVec2(sc.x + stickR * 0.8f, sc.y), IM_COL32(70, 76, 92, 110));
  dl->AddLine(ImVec2(sc.x, sc.y - stickR * 0.8f), ImVec2(sc.x, sc.y + stickR * 0.8f), IM_COL32(70, 76, 92, 110));
  const float sx = std::clamp(float(in.stick[0]), -1.f, 1.f);
  const float sy = std::clamp(float(in.stick[1]), -1.f, 1.f);
  const ImVec2 sp(sc.x + sx * stickR * 0.82f, sc.y - sy * stickR * 0.82f);
  dl->AddLine(sc, sp, colTouch, 1.8f);
  dl->AddCircleFilled(sp, fs * 0.34f, click(1) ? colClick : colTouch, 16);
  char stickLbl[48];
  std::snprintf(stickLbl, sizeof stickLbl, "%s", TR("Stick"));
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
  const Btn btns[3] = {{NOTR("B"), 4, -fs * 1.95f, fs * 0.80f},
                       {NOTR("A"), 3,  0.0f,       fs * 0.80f},
                       {NOTR("Sys"), 5, fs * 1.95f, fs * 0.68f}};
  for (const auto& b : btns) {
    const ImVec2 bc(btnX, midY + b.dy);
    const bool t = touch(b.bit), c = click(b.bit);
    dl->AddCircleFilled(bc, b.r, c ? colClick : t ? IM_COL32(45, 80, 118, 220) : IM_COL32(30, 34, 44, 240), 24);
    dl->AddCircle(bc, b.r, t ? colTouch : colFrame, 24, t ? 2.4f : 1.4f);
    const ImVec2 tsz = ImGui::CalcTextSize(b.label);
    dl->AddText(ImVec2(bc.x - tsz.x * 0.5f, bc.y - tsz.y * 0.5f), c ? IM_COL32(15, 25, 18, 255) : colText, b.label);
  }

  // Legend top-left
  dl->AddText(ImVec2(p0.x + fs * 0.6f, p0.y + fs * 0.35f), colMuted,
              right ? TR("Top surface (Right)") : TR("Top surface (Left)"));
  const char* leg = TR("Ring = Touch   Fill = Click");
  dl->AddText(ImVec2(p1.x - ImGui::CalcTextSize(leg).x - fs * 0.6f, p0.y + fs * 0.35f), colMuted, leg);
}

// Dual horizontal gauge showing raw [0..1] (with min/max markers) above calibrated [0..1].
void DrawFingerDualBar(const char* name, double raw, double cal, float minV, float maxV, bool calEnabled) {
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
  // Min / Max calibration window ticks on the raw strip
  if (calEnabled) {
    const float mx0 = b0.x + barW * std::clamp(minV, 0.0f, 1.0f);
    const float mx1 = b0.x + barW * std::clamp(maxV, 0.0f, 1.0f);
    dl->AddLine(ImVec2(mx0, b0.y), ImVec2(mx0, b1.y), IM_COL32(242, 196, 82, 220), 1.6f);
    dl->AddLine(ImVec2(mx1, b0.y), ImVec2(mx1, b1.y), IM_COL32(98, 206, 120, 220), 1.6f);
  }
  dl->AddRect(b0, b1, IM_COL32(65, 72, 88, 180), fs * 0.25f);

  ImGui::InvisibleButton(name, ImVec2(barW, barH + fs * 0.2f));
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(TR("%s\nRaw from controller: %.0f%%\nCalibrated output: %.0f%%\nWindow: %.0f%% .. %.0f%%"),
                      name, rClamped * 100.f, cClamped * 100.f, minV * 100.f, maxV * 100.f);
  }
  ImGui::SameLine(labelW + barW + fs * 0.5f);
  ImGui::Text(NOTR("%3.0f%% > %3.0f%%"), rClamped * 100.f, cClamped * 100.f);
}

// Mini response curve preview showing how raw [0..1] maps to calibrated [0..1] for one finger.
void DrawMiniCurve(const lh::ControllerFingerCalibration& cal, size_t fingerIdx, double liveRaw, float side) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  const ImVec2 p1(p0.x + side, p0.y + side);
  dl->AddRectFilled(p0, p1, IM_COL32(20, 23, 30, 240), 4.0f);
  dl->AddLine(ImVec2(p0.x, p1.y), ImVec2(p1.x, p0.y), IM_COL32(60, 66, 80, 120), 1.0f);
  ImVec2 prev{};
  constexpr int kSteps = 24;
  for (int i = 0; i <= kSteps; ++i) {
    const double x = double(i) / double(kSteps);
    const double y = cal.RemapFinger(fingerIdx, x);
    const ImVec2 pt(p0.x + float(x) * side, p1.y - float(y) * side);
    if (i > 0) dl->AddLine(prev, pt, lh::ui::kAccent, 1.8f);
    prev = pt;
  }
  const double rx = std::clamp(std::isfinite(liveRaw) ? liveRaw : 0.0, 0.0, 1.0);
  const double ry = cal.RemapFinger(fingerIdx, rx);
  dl->AddCircleFilled(ImVec2(p0.x + float(rx) * side, p1.y - float(ry) * side), 3.6f, lh::ui::kGreen, 12);
  dl->AddRect(p0, p1, IM_COL32(70, 76, 92, 180), 4.0f);
  ImGui::Dummy(ImVec2(side, side));
}

}  // namespace

void Ui::PollFingerDiag(double now) {
  if (!client_.Connected()) {
    fingerDiagLeasedSerial_.clear();
    fingerDiagLeasedMode_ = "off";
    return;
  }
  std::string wantSerial;
  std::string wantMode = "off";
  if (page_ == Page::Fingers && fingerDiagEnabled_ && !selectedFingerDevice_.empty()) {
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

void Ui::Fingers() {
  Title(TR("Finger tracking & calibration"), lh::ui::Icon::Hand);
  if (!client_.Connected() || !client_.HaveState()) {
    ImGui::TextColored(kBad, TR("Not connected to the driver"));
    return;
  }
  const State& s = client_.Current();
  const json st = ParseSettings(s);
  const auto savedMap = lh::ControllerFingerCalibration::ParseAll(st);
  const float hostThumbDz = st.value("thumbDeadzone", 0.05f);

  std::vector<const Device*> controllers;
  for (const auto& d : s.devices) {
    if (IsIndexController(d)) controllers.push_back(&d);
  }
  std::stable_sort(controllers.begin(), controllers.end(), [](const Device* a, const Device* b) {
    if (a->connected != b->connected) return a->connected > b->connected;
    return (a->hand == "left_hand") > (b->hand == "left_hand");
  });

  if (controllers.empty()) {
    ImGui::TextDisabled(TR("No Valve Index controllers detected yet. Turn on or plug in an Index controller."));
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
    if (c->battery) btn += "  " + std::to_string(*c->battery) + "%";
    if (!c->connected) btn += std::string(" — ") + TR("Off");
    if (BigButton(btn.c_str())) {
      selectedFingerDevice_ = c->serial;
      separationMessage_.clear();
      fingerWizardStep_ = 0;
    }
    if (sel) ImGui::PopStyleColor(2);
    ImGui::PopID();
    if (c->serial == selectedFingerDevice_) dev = c;
  }
  if (!dev) return;

  // Keep draft calibration synced with driver settings unless the user is mid-drag or running the wizard.
  const auto savedIt = savedMap.find(dev->serial);
  const lh::ControllerFingerCalibration savedCal =
      savedIt == savedMap.end() ? lh::ControllerFingerCalibration::Default() : savedIt->second;
  if (!fingerDrafts_.count(dev->serial) ||
      (fingerEditingSerial_ != dev->serial && fingerWizardStep_ == 0)) {
    fingerDrafts_[dev->serial] = savedCal;
  }
  lh::ControllerFingerCalibration& cal = fingerDrafts_[dev->serial];

  auto commitCal = [&](const std::string& what) {
    cal.Sanitize();
    Send(json{{"cmd", "setFingerCalibration"}, {"serial", dev->serial}, {"calibration", cal.ToJson()}}.dump(), what);
    fingerEditingSerial_.clear();
  };

  // Capture open, relaxed and closed poses.
  if (fingerWizardSerial_ != dev->serial || !dev->connected || !dev->input.present) fingerWizardStep_ = 0;
  if (fingerWizardStep_) {
    const double remaining = fingerWizardUntil_ - now_;
    if (remaining < 1.8 && remaining > 0) {
      ++fingerSamples_;
      for (size_t f = 0; f < 4; ++f) fingerWizardPeak_[f] += dev->input.rawFingers[f];
    }
    if (remaining <= 0) {
      if (fingerSamples_ >= 5) {
        for (auto& x : fingerWizardPeak_) x /= fingerSamples_;
        if (fingerWizardStep_ == 1) fingerOpen_ = fingerWizardPeak_;
        if (fingerWizardStep_ == 2) fingerRelaxed_ = fingerWizardPeak_;
        if (fingerWizardStep_ >= 4) {
          if (fingerWizardStep_ == 4) fingerOpen_ = fingerWizardPeak_;
          else fingerSingle_[fingerWizardStep_ - 5] = fingerWizardPeak_;
          if (++fingerWizardStep_ == 9) {
            fingerWizardStep_ = 0;
            auto candidate = cal;
            if (candidate.LearnSeparation(fingerOpen_, fingerSingle_) &&
                candidate.spill != lh::ControllerFingerCalibration::Poses{}) {
              cal = candidate;
              commitCal(TR("Saved finger separation"));
              separationMessage_ = TR("Saved. Try curling one finger and watch the blue bars.");
            } else {
              separationMessage_ = TR("No clear overlap detected. Settings unchanged. Try again with slower curls.");
            }
          }
        } else if (++fingerWizardStep_ == 4) {
          bool changed = false;
          for (size_t f = 0; f < 4; ++f) {
            const double lo = fingerOpen_[f] + 0.03, hi = fingerWizardPeak_[f] - 0.02;
            if (!(hi - lo >= 0.15)) continue;
            auto& ft = cal.fingers[f];
            ft.min = float(lo);
            ft.max = float(hi);
            // Invert Schlick bias to place relaxed fingers at half curl.
            ft.curve = float(std::clamp((hi - fingerRelaxed_[f]) / (hi - lo), 0.15, 0.85));
            changed = true;
          }
          fingerWizardStep_ = 0;
          if (changed) {
            cal.ClearLearning();
            cal.enabled = true;
            commitCal(TR("Saved calibration for fingers with sufficient movement"));
          }
        }
      }
      fingerWizardUntil_ = now_ + 3.2;
      fingerSamples_ = 0;
      fingerWizardPeak_ = {};
    }
  }

  ImGui::Spacing();
  const float fs = ImGui::GetFontSize();
  const float totalW = ImGui::GetContentRegionAvail().x;
  const float leftW = std::floor(totalW * 0.52f);

  // ==================== LEFT COLUMN: VISUALIZER & DIAGNOSTICS ====================
  ImGui::BeginChild("finger-viz", ImVec2(leftW, 0), ImGuiChildFlags_Borders);
  Dot(dev->connected ? kGood : kOff);
  ImGui::Text("%s — %s", ControllerLabel(*dev).c_str(), dev->connected ? TR("Live sensor view") : TR("Disconnected"));

  const float effectiveDz = (cal.enabled && cal.stickDeadzone >= 0.0f) ? cal.stickDeadzone : hostThumbDz;
  DrawTopControlsDiagram(*dev, effectiveDz);

  // Trigger & Grip Squeeze bars
  {
    const auto& in = dev->input;
    const auto& fd = dev->fingerDiag;
    char trigText[96];
    if (fingerAdvanced_ && fd.haveAdc)
      std::snprintf(trigText, sizeof trigText, TR("Trigger: %.0f%%%s%s  (ADC %d)"), in.trigger * 100.0,
                    (in.touches & 1) ? TR(" [Touch]") : "", (in.clicks & 1) ? TR(" [Click]") : "", fd.triggerAdc);
    else
      std::snprintf(trigText, sizeof trigText, TR("Trigger: %.0f%%%s%s"), in.trigger * 100.0,
                    (in.touches & 1) ? TR(" [Touch]") : "", (in.clicks & 1) ? TR(" [Click]") : "");
    ImGui::ProgressBar(float(std::clamp(in.trigger, 0.0, 1.0)), ImVec2(-1, 0), trigText);

    char gripText[128];
    if (fingerAdvanced_ && fd.haveAdc)
      std::snprintf(gripText, sizeof gripText, TR("Grip force: %.0f%% (raw %.0f%%)  |  FSR grip %d, top %d"),
                    in.gripForce * 100.0, in.rawGripForce * 100.0, fd.fsrGripAdc, fd.fsrTopAdc);
    else
      std::snprintf(gripText, sizeof gripText, TR("Grip pressure: %.0f%%%s"),
                    in.gripForce * 100.0,
                    in.gripTouch ? TR(" [Held]") : "");
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, in.gripTouch ? kGood : ImVec4(0.36f, 0.62f, 1.0f, 1.0f));
    ImGui::ProgressBar(float(std::clamp(in.gripForce, 0.0, 1.0)), ImVec2(-1, 0), gripText);
    ImGui::PopStyleColor();
    if (fingerAdvanced_ && fd.haveAdc) {
      ImGui::TextDisabled(TR("Raw thumbstick ADC: X %d, Y %d"), fd.stickRawX, fd.stickRawY);
    }
  }

  ImGui::SeparatorText(TR("Finger curl"));
  ImGui::TextWrapped(TR("Gray is Valve's reading. Blue is the openhouse output sent to games."));
  {
    const char* fNames[4] = {TR("Index"), TR("Middle"), TR("Ring"), TR("Pinky")};
    for (size_t f = 0; f < 4; ++f) {
      DrawFingerDualBar(fNames[f], dev->input.rawFingers[f], dev->input.fingers[f],
                        cal.fingers[f].min, cal.fingers[f].max, cal.enabled);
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
    if (fingerAdvanced_) {
    auto modeBtn = [&](const char* id, const char* label, const char* help) {
      const bool active = fingerDiagMode_ == id;
      if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.42f, 0.70f, 1.0f));
      if (ImGui::SmallButton(label)) {
        fingerDiagMode_ = id;
        fingerDiagNextLease_ = 0;
      }
      if (active) ImGui::PopStyleColor();
      Tip(help);
    };
    modeBtn("norm", TR("Touch 0-255"), TR("Normalized per-pad touch activation (0 = none, 255 = full contact)"));
    ImGui::SameLine();
    modeBtn("cal", TR("Calibrated Δ"), TR("Baseline-subtracted capacitive delta counts"));
    ImGui::SameLine();
    modeBtn("raw", TR("Raw 16-bit"), TR("Uncalibrated raw Cirque ADC measurements (detects broken/open traces)"));
    ImGui::SameLine();
    ImGui::Checkbox(TR("Flip"), &fingerFlipGrip_);
    } else {
      ImGui::TextWrapped(TR("Touch the grip or trigger. Brighter squares mean stronger contact."));
    }

    const auto& fd = dev->fingerDiag;
    if (!dev->connected) {
      ImGui::TextDisabled(TR("Controller is off."));
    } else if (!mapLive || fd.mode != fingerDiagMode_) {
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
      ImGui::TextDisabled(TR("Other channels   #38 %d   #39 %d   #40 %d   #41 %d"),
                          fd.pads[38], fd.pads[39], fd.pads[40], fd.pads[41]);
      ImGui::TextDisabled(TR("Finger zones are approximate. Hover for channel numbers."));
    }
  }

  // Automatic Controller Health Check
  ImGui::SeparatorText(TR("Diagnostics"));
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
          ImGui::TextColored(kBad, TR("%d capacitive pad(s) reading disconnected rail (-32573), first: #%d"),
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
          ImGui::TextColored(kWarn, TR("Isolated saturated pad #%d at 255 (resting on surface, moisture or drifted baseline)"),
                             hot.front());
        }
      }
    }
    const double stickMag = std::hypot(in.stick[0], in.stick[1]);
    if (in.present && stickMag > 0.08 && !(in.rawTouches & 2)) {
      ++warnings;
      ImGui::TextColored(kWarn, TR("Thumbstick deflected (%.0f%%) without capacitive touch: possible stick drift or dead stick touch"),
                         stickMag * 100.0);
    }
    if (warnings == 0 && mapLive && fd.mode == fingerDiagMode_) {
      ImGui::TextColored(kGood, TR("No warnings in this sample."));
    } else if (!dev->connected) {
      ImGui::TextDisabled(TR("Connect the controller to run live diagnostics."));
    }
  }
  ImGui::EndChild();

  ImGui::SameLine();

  // ==================== RIGHT COLUMN: CUSTOM CALIBRATION ====================
  ImGui::BeginChild("finger-cal", ImVec2(0, 0), ImGuiChildFlags_Borders);
  ImGui::PushFont(nullptr, lh::ui::kTitleSize);
  ImGui::TextUnformatted(TR("Custom calibration"));
  ImGui::PopFont();
  if (savedIt == savedMap.end())
    ImGui::TextDisabled(TR("Using defaults  |  %s"), dev->serial.c_str());
  else if (savedCal.enabled)
    ImGui::TextColored(kGood, TR("Custom settings saved and active  |  %s"), dev->serial.c_str());
  else
    ImGui::TextColored(kWarn, TR("Custom settings saved but off  |  %s"), dev->serial.c_str());
  ImGui::Spacing();

  if (ImGui::Checkbox(TR("Enable custom calibration"), &cal.enabled)) {
    commitCal(cal.enabled ? TR("Enabled custom finger calibration") : TR("Disabled custom finger calibration"));
  }
  ImGui::BeginDisabled(!cal.enabled || fingerWizardStep_ != 0);
  if (ImGui::Checkbox(TR("Adapt to my grip"), &cal.adaptive)) {
    cal.ClearLearning();
    commitCal(cal.adaptive ? TR("Adaptive calibration enabled") : TR("Using fixed calibration"));
  }
  if (cal.adaptive) {
    if (cal.enabled && cal.locked)
      ImGui::TextColored(kGood, TR("Locked for this controller"));
    else if (cal.enabled && dev->connected)
      ImGui::TextColored(kInfo, TR("Learning during play"));
    ImGui::TextWrapped(TR("Hold your hand open, then curl one finger at a time. Lock to keep the learned adjustments after restart."));
    if (cal.spill == lh::ControllerFingerCalibration::Poses{})
      ImGui::TextWrapped(TR("Run finger separation below to teach openhouse which fingers overlap."));
    ImGui::BeginDisabled(!dev->connected || !dev->input.present);
    if (ImGui::Button(cal.locked ? TR("Resume learning") : TR("Lock and save adjustments"))) {
      cal.locked = !cal.locked;
      commitCal(cal.locked ? TR("Saved learned adjustments") : TR("Resumed learning"));
    }
    ImGui::EndDisabled();
    ImGui::TextWrapped(TR("Running either guided calibration starts learning again."));
  }
  ImGui::EndDisabled();
  ImGui::Spacing();
  ImGui::SeparatorText(TR("Fit the controller to your hand"));
  ImGui::TextWrapped(TR("Wear the strap. Follow three poses for about 10 seconds. This turns on calibration."));
  ImGui::BeginDisabled(!dev->connected || !dev->input.present || fingerWizardStep_ != 0);
  if (BigButton(TR("Start guided calibration"), -1)) {
    fingerWizardSerial_ = dev->serial;
    fingerWizardStep_ = 1;
    fingerSamples_ = 0;
    fingerWizardUntil_ = now_ + 3.2;
    fingerWizardPeak_ = {0, 0, 0, 0};
  }
  Tip(TR("Capture open, relaxed and closed poses. Fingers with too little movement keep their settings."));
  ImGui::Spacing();
  ImGui::SeparatorText(TR("Do other fingers move too?"));
  ImGui::TextWrapped(TR("Start with an open hand, then curl one finger at a time. Keep the others open. Takes about 16 seconds."));
  if (BigButton(TR("Calibrate finger separation"), -1)) {
    fingerWizardSerial_ = dev->serial;
    fingerWizardStep_ = 4;
    fingerSamples_ = 0;
    fingerWizardUntil_ = now_ + 3.2;
    fingerWizardPeak_ = {};
    separationMessage_.clear();
  }
  ImGui::EndDisabled();
  if (!separationMessage_.empty()) ImGui::TextWrapped("%s", separationMessage_.c_str());
  if (cal.spill != lh::ControllerFingerCalibration::Poses{} && !fingerWizardStep_) {
    ImGui::BeginDisabled(!cal.enabled);
    float strength = cal.separation * 100.f;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderFloat("##separation", &strength, 0.f, 100.f, TR("Correction %.0f%%"))) {
      cal.separation = strength / 100.f;
      fingerEditingSerial_ = dev->serial;
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) commitCal(TR("Adjusted finger separation"));
    ImGui::TextWrapped(TR("Lower this if intentional curls feel weak. Set to 0% to turn correction off."));
    ImGui::EndDisabled();
  }

  if (fingerAdvanced_ && ImGui::Button(TR("Reset this controller to defaults"))) {
    separationMessage_.clear();
    fingerWizardStep_ = 0;
    cal = lh::ControllerFingerCalibration::Default();
    Send(json{{"cmd", "setFingerCalibration"}, {"serial", dev->serial}, {"reset", true}}.dump(),
         TR("Reset finger calibration to stock defaults"));
  }

  // Guided Wizard Banner
  if (fingerWizardStep_ != 0 && fingerWizardSerial_ == dev->serial) {
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.16f, 0.25f, 0.42f, 0.95f));
    ImGui::BeginChild("wizard-card", ImVec2(0, fs * 7.5f), ImGuiChildFlags_Borders);
    ImGui::PopStyleColor();
    const float left = float(std::max(0.0, fingerWizardUntil_ - now_));
    if (fingerWizardStep_ >= 4) {
      const char* poses[] = {TR("Open all fingers"), TR("Curl only your index finger"),
                             TR("Curl only your middle finger"), TR("Curl only your ring finger"),
                             TR("Curl only your pinky")};
      ImGui::TextColored(kAccent, "%d / 5   %s   %.1f s", fingerWizardStep_ - 3, poses[fingerWizardStep_ - 4], left);
      ImGui::TextDisabled("%s", left > 1.8f ? TR("Move into position") : TR("Hold still while measuring"));
    } else if (fingerWizardStep_ == 1) {
      ImGui::TextColored(kAccent, TR("Step 1 of 3: Hold all 4 fingers OPEN and relaxed (%.1f s)"), left);
      ImGui::TextDisabled(TR("Keep your hand in the strap without touching the grip or trigger..."));
    } else if (fingerWizardStep_ == 2) {
      ImGui::TextColored(kAccent, TR("Step 2 of 3: Relax halfway (%.1f s)"), left);
      ImGui::TextDisabled(TR("This pose sets the midpoint of each response curve."));
    } else {
      ImGui::TextColored(kGood, TR("Step 3 of 3: Close your hand naturally (%.1f s)"), left);
      ImGui::TextDisabled(TR("Wrap your fingers comfortably without squeezing hard..."));
    }
    ImGui::ProgressBar(1.0f - std::clamp(left / 3.2f, 0.0f, 1.0f), ImVec2(-fs * 7.0f, 0));
    ImGui::SameLine();
    if (ImGui::Button(TR("Cancel"), ImVec2(-1, 0))) fingerWizardStep_ = 0;
    ImGui::EndChild();
  }

  ImGui::Spacing();
  ImGui::SeparatorText(TR("Index finger"));
  ImGui::BeginDisabled(!cal.enabled || fingerWizardStep_ != 0);
  if (ImGui::Checkbox(TR("Ignore trigger proximity"), &cal.triggerTouchOnly))
    commitCal(TR("Updated index finger tracking"));
  ImGui::EndDisabled();
  if (!cal.enabled) ImGui::TextWrapped(TR("Enable custom calibration above to use this option."));
  ImGui::TextWrapped(TR("Use this if your index finger curls while hovering. It stays open until you touch the trigger, then closes fully. Trigger pressure still works."));
  if (cal.enabled && cal.triggerTouchOnly && cal.ignoreTriggerTouch)
    ImGui::TextWrapped(TR("Touch sensing is disabled in Advanced settings. Only a pull or click closes the finger."));
  if (dev->connected && dev->input.present) {
    ImGui::TextColored(kInfo, TR("Sensor %.0f%%    Game %.0f%%"),
                       dev->input.rawFingers[0] * 100.0, dev->input.fingers[0] * 100.0);
  }
  ImGui::Spacing();
  ImGui::Separator();
  if (ImGui::Checkbox(TR("Advanced settings"), &fingerAdvanced_) && !fingerAdvanced_) {
    fingerDiagMode_ = "norm";
    fingerDiagNextLease_ = 0;
  }
  if (!fingerAdvanced_) {
    ImGui::TextWrapped(TR("Show individual finger adjustments, grip sensitivity, sensor readings and hardware calibration."));
    ImGui::EndChild();
    return;
  }
  ImGui::BeginDisabled(!cal.enabled || fingerWizardStep_ != 0);
  ImGui::SeparatorText(TR("Per-finger range & response curve"));
  {
    const char* fNames[4] = {TR("Index finger"), TR("Middle finger"), TR("Ring finger"), TR("Pinky finger")};
    const float sliderW = fs * 11.5f;
    for (size_t f = 0; f < 4; ++f) {
      ImGui::PushID(int(f));
      auto& ft = cal.fingers[f];
      const double liveRaw = dev->input.rawFingers[f];
      ImGui::TextColored(kInfo, "%s", fNames[f]);
      ImGui::SameLine(fs * 11.0f);
      ImGui::TextDisabled(TR("Sensor %.0f%%   Game %.0f%%"), liveRaw * 100.0, dev->input.fingers[f] * 100.0);
      if (f == 0 && cal.triggerTouchOnly) {
        ImGui::TextWrapped(TR("Turn off Ignore trigger proximity to adjust index curl."));
        ImGui::PopID();
        continue;
      }

      DrawMiniCurve(cal, f, liveRaw, fs * 4.4f);
      ImGui::SameLine();
      ImGui::BeginGroup();

      // Min (open floor)
      float minPct = ft.min * 100.0f;
      ImGui::SetNextItemWidth(sliderW);
      if (ImGui::SliderFloat(TR("Open floor"), &minPct, 0.0f, 85.0f, "%.0f%%")) {
        fingerEditingSerial_ = dev->serial;
        ft.min = minPct / 100.0f;
        if (ft.max < ft.min + 0.05f) ft.max = std::min(1.0f, ft.min + 0.05f);
      }
      if (ImGui::IsItemDeactivatedAfterEdit()) commitCal(TR("Updated finger floor"));
      Tip(TR("Values below this count as fully open (eliminates ghost curling)"));
      ImGui::SameLine();
      if (ImGui::SmallButton(TR("Set open##min"))) {
        ft.min = std::clamp(float(liveRaw) + 0.02f, 0.0f, 0.85f);
        if (ft.max < ft.min + 0.05f) ft.max = std::min(1.0f, ft.min + 0.10f);
        commitCal(TR("Captured open floor"));
      }
      Tip(TR("Set open floor from current raw reading (+2% margin)"));

      // Max (closed ceiling)
      float maxPct = ft.max * 100.0f;
      ImGui::SetNextItemWidth(sliderW);
      if (ImGui::SliderFloat(TR("Full curl"), &maxPct, 15.0f, 100.0f, "%.0f%%")) {
        fingerEditingSerial_ = dev->serial;
        ft.max = maxPct / 100.0f;
        if (ft.min > ft.max - 0.05f) ft.min = std::max(0.0f, ft.max - 0.05f);
      }
      if (ImGui::IsItemDeactivatedAfterEdit()) commitCal(TR("Updated finger ceiling"));
      Tip(TR("Values at or above this reach 100% finger curl"));
      ImGui::SameLine();
      if (ImGui::SmallButton(TR("Set closed##max"))) {
        ft.max = std::clamp(float(liveRaw), ft.min + 0.10f, 1.0f);
        commitCal(TR("Captured full curl"));
      }
      Tip(TR("Set full-curl ceiling from current raw reading"));

      // Curve & Fist Bias
      ImGui::SetNextItemWidth(sliderW * 0.62f);
      if (ImGui::SliderFloat(TR("Curve"), &ft.curve, 0.15f, 0.85f, "%.2f")) fingerEditingSerial_ = dev->serial;
      if (ImGui::IsItemDeactivatedAfterEdit()) commitCal(TR("Updated response curve"));
      Tip(TR("0.50 = linear; above 0.50 curls sooner on light proximity; below 0.50 stays open longer"));
      ImGui::SameLine();
      ImGui::SetNextItemWidth(sliderW * 0.62f);
      if (ImGui::SliderFloat(TR("Fist bias"), &ft.fistBias, 0.10f, 0.90f, "%.2f")) fingerEditingSerial_ = dev->serial;
      if (ImGui::IsItemDeactivatedAfterEdit()) commitCal(TR("Updated skeleton fist bias"));
      Tip(TR("OpenXR / WithoutController hand-skeleton curl bias (stock: 0.50 / 0.25 / 0.30 / 0.30)"));

      ImGui::EndGroup();
      if (f < 3) ImGui::Separator();
      ImGui::PopID();
    }
  }

  ImGui::SeparatorText(TR("Grip, smoothing & sensor overrides"));
  {
    const float w = fs * 13.0f;
    ImGui::SetNextItemWidth(w);
    if (ImGui::SliderFloat(TR("Finger smoothing"), &cal.smoothing, 30.0f, 500.0f, "%.0f /s"))
      fingerEditingSerial_ = dev->serial;
    if (ImGui::IsItemDeactivatedAfterEdit()) commitCal(TR("Updated finger smoothing"));
    Tip(TR("Skeleton spring speed (stock = 250; lower = smoother, higher = snappier)"));

    float gripTouchPct = cal.gripTouchThreshold * 100.0f;
    ImGui::SetNextItemWidth(w);
    if (ImGui::SliderFloat(TR("Grip touch threshold"), &gripTouchPct, 10.0f, 98.0f, "%.0f%%")) {
      fingerEditingSerial_ = dev->serial;
      cal.gripTouchThreshold = gripTouchPct / 100.0f;
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) commitCal(TR("Updated grip touch threshold"));
    Tip(TR("Average middle/ring/pinky curl needed to trigger /input/grip/touch (stock = 70%)"));

    float gfMin = cal.gripForceMin * 100.0f, gfMax = cal.gripForceMax * 100.0f;
    ImGui::SetNextItemWidth(w * 0.5f);
    if (ImGui::SliderFloat(TR("Squeeze min"), &gfMin, 0.0f, 80.0f, "%.0f%%")) {
      fingerEditingSerial_ = dev->serial;
      cal.gripForceMin = gfMin / 100.0f;
      if (cal.gripForceMax < cal.gripForceMin + 0.05f) cal.gripForceMax = std::min(1.0f, cal.gripForceMin + 0.05f);
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) commitCal(TR("Updated squeeze deadzone"));
    Tip(TR("Deadzone before FSR grip force begins registering"));

    ImGui::SetNextItemWidth(w * 0.5f);
    if (ImGui::SliderFloat(TR("Squeeze max"), &gfMax, 15.0f, 100.0f, "%.0f%%")) {
      fingerEditingSerial_ = dev->serial;
      cal.gripForceMax = gfMax / 100.0f;
      if (cal.gripForceMin > cal.gripForceMax - 0.05f) cal.gripForceMin = std::max(0.0f, cal.gripForceMax - 0.05f);
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) commitCal(TR("Updated squeeze max"));
    Tip(TR("Squeeze force required for 100% /input/grip/force (lower = easier squeeze)"));

    bool customDz = cal.stickDeadzone >= 0.0f;
    if (ImGui::Checkbox(TR("Override thumbstick deadzone for thumb pose"), &customDz)) {
      cal.stickDeadzone = customDz ? std::clamp(hostThumbDz, 0.05f, 0.90f) : -1.0f;
      commitCal(TR("Updated thumb deadzone override"));
    }
    if (customDz) {
      float dzPct = cal.stickDeadzone * 100.0f;
      ImGui::SetNextItemWidth(w);
      if (ImGui::SliderFloat(TR("Thumb deadzone"), &dzPct, 0.0f, 90.0f, "%.0f%%")) {
        fingerEditingSerial_ = dev->serial;
        cal.stickDeadzone = dzPct / 100.0f;
      }
      if (ImGui::IsItemDeactivatedAfterEdit()) commitCal(TR("Updated thumb deadzone"));
    }

    if (ImGui::Checkbox(TR("Require a trigger pull instead of touch"), &cal.ignoreTriggerTouch))
      commitCal(TR("Updated trigger touch override"));
    if (ImGui::Checkbox(TR("Ignore capacitive thumbstick touch (rescue stuck thumb)"), &cal.ignoreStickTouch))
      commitCal(TR("Updated thumbstick touch override"));
    if (ImGui::Checkbox(TR("Ignore capacitive trackpad touch (rescue ghost trackpad)"), &cal.ignorePadTouch))
      commitCal(TR("Updated trackpad touch override"));
  }
  ImGui::EndDisabled();

  // Onboard Controller Firmware Calibration (official feature 0x21 commands)
  ImGui::Spacing();
  if (ImGui::CollapsingHeader(TR("Onboard controller hardware calibration (firmware)"))) {
    ImGui::TextWrapped(TR("Uses the Index controller's built-in calibration commands (no firmware modification). "
                          "If onboard finger baselines drifted: click Clear, leave the controller untouched on a flat "
                          "surface for 5 seconds, drum your fingers a few times, then click Save."));
    ImGui::Spacing();
    ImGui::BeginDisabled(!dev->connected);
    if (ImGui::Button(TR("Clear onboard finger cal"))) {
      pendingHwCalAction_ = "fingers_clear_cal";
      pendingHwCalLabel_ = TR("Erase stored onboard finger calibration on the controller?");
      ImGui::OpenPopup(TR("Hardware calibration"));
    }
    ImGui::SameLine();
    if (ImGui::Button(TR("Save onboard finger cal"))) {
      Send(json{{"cmd", "fingerDiag"}, {"serial", dev->serial}, {"action", "fingers_save_cal"}}.dump(),
           TR("Save onboard finger calibration"));
    }
    if (ImGui::Button(TR("Clear trackpad cal"))) {
      pendingHwCalAction_ = "trackpad_clear_cal";
      pendingHwCalLabel_ = TR("Erase stored onboard trackpad calibration on the controller?");
      ImGui::OpenPopup(TR("Hardware calibration"));
    }
    ImGui::SameLine();
    if (ImGui::Button(TR("Save trackpad cal"))) {
      Send(json{{"cmd", "fingerDiag"}, {"serial", dev->serial}, {"action", "trackpad_save_cal"}}.dump(),
           TR("Save onboard trackpad calibration"));
    }
    ImGui::EndDisabled();
    if (!dev->fingerDiag.lastAction.empty()) {
      ImGui::TextColored(kInfo, TR("Controller status: %s"), dev->fingerDiag.lastAction.c_str());
    }
    if (ImGui::BeginPopupModal(TR("Hardware calibration"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
      ImGui::TextWrapped("%s", pendingHwCalLabel_.c_str());
      ImGui::Spacing();
      const float bw = fs * 7.0f;
      if (BigButton(TR("Confirm"), bw)) {
        Send(json{{"cmd", "fingerDiag"}, {"serial", dev->serial}, {"action", pendingHwCalAction_}}.dump(),
             TR("Hardware calibration reset"));
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine();
      if (BigButton(TR("Cancel"), bw)) ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
    }
  }
  ImGui::EndChild();
}

}  // namespace openhouse::overlay
