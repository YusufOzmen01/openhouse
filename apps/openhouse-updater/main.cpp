// openhouse-updater: Doorman firmware updates. Each Doorman Dongle plugged in, its firmware, the
// devices paired to it with their radio firmware, and its repeaters; Update brings all of it to this
// package's firmware. A narrow desktop window (Windows, Linux), in the look of the other apps; it works
// with or without the openhouse driver running (with it, the driver updates the device radios).
//
//   openhouse-updater [--auto] [--dongle OHDG-...]
//     --auto: update everything that needs it without asking (the driver starts it this way for a dongle
//     not on its firmware, or a connected device's radio); devices that are off update once they connect.
//   OPENHOUSE_UPDATER_SNAPSHOT=FILE.ppm  (testing) the frame after ~3 s goes to FILE, then exit
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <backends/imgui_impl_glfw.h>
#include <backends/imgui_impl_opengl2.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "common/crash_log.hpp"
#include "common/desktop_identity.hpp"
#include "common/ui_fonts.hpp"
#include "common/ui_sharp_text.hpp"
#include "common/ui_scale.hpp"
#include "logo_rgba.h"
#include "platform/platform.hpp"
#include "ui.hpp"

namespace {
// One window at a time: a second launch (the driver's for a new device with an old radio, or the user's)
// leaves a request for the open one (its --auto) and exits; the open one takes it within a second and comes
// to the front. Windows: a named mutex; Linux: a lock on a file (released when the process ends).
std::filesystem::path RequestFile() { return std::filesystem::u8path(lh::platform::DataDirectory() + "/updater-request"); }
bool OnlyInstance() {
#ifdef _WIN32
  CreateMutexW(nullptr, TRUE, L"Local\\openhouse-updater");
  return GetLastError() != ERROR_ALREADY_EXISTS;
#else
  std::error_code ec;
  std::filesystem::create_directories(lh::platform::DataDirectory(), ec);
  const int fd = open((lh::platform::DataDirectory() + "/updater.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
  return fd < 0 || flock(fd, LOCK_EX | LOCK_NB) == 0;   // (kept open: the lock lasts as long as this process)
#endif
}
void HandOver(const std::string& what) {
  std::ofstream(RequestFile(), std::ios::trunc) << what << "\n";
}
// The open window's side: "" none, else what was asked.
std::string TakeRequest() {
  std::error_code ec;
  if (!std::filesystem::exists(RequestFile(), ec)) return {};
  std::string what;
  std::ifstream(RequestFile()) >> what;
  std::filesystem::remove(RequestFile(), ec);
  return what.empty() ? "show" : what;
}
using openhouse::overlay::kLogoRgba;
using openhouse::overlay::kLogoSize;

bool SnapshotDue(int frame, int w, int h) {
  const char* path = std::getenv("OPENHOUSE_UPDATER_SNAPSHOT");
  // OPENHOUSE_UPDATER_SNAPSHOT_FRAMES: frames to wait (180 by default), for the radio stats to settle.
  static const int wait = std::getenv("OPENHOUSE_UPDATER_SNAPSHOT_FRAMES") ? std::atoi(std::getenv("OPENHOUSE_UPDATER_SNAPSHOT_FRAMES")) : 180;
  if (!path || frame < wait) return false;
  std::vector<unsigned char> rgb(size_t(w) * h * 3);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
  if (FILE* f = std::fopen(path, "wb")) {
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; --y) std::fwrite(rgb.data() + size_t(y) * w * 3, 1, size_t(w) * 3, f);
    std::fclose(f);
  }
  return true;
}

GLuint UploadRgba(const uint8_t* rgba, int w, int h) {
  GLuint texture = 0;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
  return texture;
}
}  // namespace

int main(int argc, char** argv) {
  lh::crash::Install("openhouse-updater");
  openhouse::updater::Options options;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--auto")) options.automatic = true;
    else if (!std::strcmp(argv[i], "--dongle") && i + 1 < argc) options.dongle = argv[++i];
    else if (!std::strcmp(argv[i], "--device") && i + 1 < argc) options.device = argv[++i];
  }
  if (!OnlyInstance()) { HandOver(options.automatic ? "auto" : !options.device.empty() ? "device:" + options.device : "show"); return 0; }
  { std::error_code ec; std::filesystem::remove(RequestFile(), ec); }   // (a stale one, from before)
  if (!glfwInit()) { std::fprintf(stderr, "openhouse-updater: no display\n"); return 1; }
  constexpr int kBaseW = 460, kBaseH = 720;   // narrow and tall
  const bool snapshot = std::getenv("OPENHOUSE_UPDATER_SNAPSHOT") != nullptr;
  lh::ui::ScaleChoice scaleChoice = lh::ui::LoadScaleChoice();
  float activeScale = lh::ui::ResolveScale(scaleChoice, kBaseW, kBaseH, "OPENHOUSE_UPDATER_SCALE", snapshot);
  lh::ui::DesktopIdentity("openhouse-updater", "dongle-manager.png", "Doorman Firmware Updater");
  GLFWwindow* window = lh::ui::CreateFixedAspectWindow(kBaseW, kBaseH, activeScale, "Doorman Firmware Updater");
  if (!window) { std::fprintf(stderr, "openhouse-updater: can't open a window\n"); glfwTerminate(); return 1; }
  bool scaleDirty = false, scaleSave = false;
  glfwSetWindowUserPointer(window, &scaleDirty);
  glfwSetWindowContentScaleCallback(window, [](GLFWwindow* w, float, float) {
    if (auto* dirty = static_cast<bool*>(glfwGetWindowUserPointer(w))) *dirty = true;
  });
  glfwMakeContextCurrent(window);
  glfwSwapInterval(1);
  std::vector<unsigned char> iconPixels(openhouse::overlay::kLogoRgba,
                                        openhouse::overlay::kLogoRgba + size_t(openhouse::overlay::kLogoSize) * openhouse::overlay::kLogoSize * 4);
  {
    const int n = openhouse::overlay::kLogoSize;
    const float cx = n * 0.74f, cy = n * 0.74f, r = n * 0.22f;
    for (int y = 0; y < n; ++y) {
      for (int x = 0; x < n; ++x) {
        const float dx = float(x) - cx, dy = float(y) - cy;
        const float d2 = dx * dx + dy * dy;
        if (d2 <= r * r) {
          unsigned char* p = iconPixels.data() + (size_t(y) * n + x) * 4;
          const bool arrow = (std::abs(dx) <= r * 0.16f && dy >= -r * 0.22f && dy <= r * 0.45f) ||
                             (dy <= -r * 0.05f && dy >= -r * 0.48f && std::abs(dx) <= (dy + r * 0.48f) * 1.1f);
          if (arrow) { p[0] = 252; p[1] = 248; p[2] = 235; p[3] = 255; }
          else if (d2 >= (r - 1.5f) * (r - 1.5f)) { p[0] = 120; p[1] = 85; p[2] = 15; p[3] = 255; }
          else { p[0] = 232; p[1] = 172; p[2] = 48; p[3] = 255; }
        }
      }
    }
  }
  GLFWimage icon{openhouse::overlay::kLogoSize, openhouse::overlay::kLogoSize, iconPixels.data()};
  glfwSetWindowIcon(window, 1, &icon);
  ImGui::CreateContext();
  lh::ui::SharpTextSetUp();
  lh::ui::AppFonts fonts;
  openhouse::updater::Ui::SetUpImGui(activeScale);
  ImGui_ImplGlfw_InitForOpenGL(window, true);
  ImGui_ImplOpenGL2_Init();
  int rc = 0;
  {
    openhouse::updater::Ui ui(options);
    ui.SetLogo(UploadRgba(kLogoRgba, kLogoSize, kLogoSize));
    double next = glfwGetTime();
    int frame = 0;
    while (true) {
      // Closing mid-update would cut a firmware off halfway: the window stays until it's done.
      if (glfwWindowShouldClose(window)) {
        if (!ui.Busy()) break;
        glfwSetWindowShouldClose(window, GLFW_FALSE);
      }
      if (static double askT = 0; glfwGetTime() - askT >= 1.0) {   // another launch's request
        askT = glfwGetTime();
        if (const std::string asked = TakeRequest(); !asked.empty()) {
          if (asked == "auto") ui.SetAutomatic();
          else if (asked.rfind("device:", 0) == 0) ui.SetDevice(asked.substr(7));
          if (glfwGetWindowAttrib(window, GLFW_ICONIFIED)) glfwRestoreWindow(window);
          glfwShowWindow(window);
          glfwFocusWindow(window);
          glfwRequestWindowAttention(window);
        }
      }
      // 60 frames a second at most, 20 unfocused, none minimized (as openhouse-overlay)
      if (glfwGetWindowAttrib(window, GLFW_ICONIFIED)) {
        glfwWaitEventsTimeout(0.25);
        ui.Poll(glfwGetTime());
        continue;
      }
      const double interval = glfwGetWindowAttrib(window, GLFW_FOCUSED) ? 1.0 / 60 : 1.0 / 20;
      const double wait = next + interval - glfwGetTime();
      // Wait on the window's events, not a sleep: Windows hears a click (a drag starting) at once.
      if (wait > 0) glfwWaitEventsTimeout(wait);
      else glfwPollEvents();
      next = glfwGetTime();
      if (scaleDirty && !snapshot) {
        scaleDirty = false;
        const float nextScale = lh::ui::ResolveScale(scaleChoice, kBaseW, kBaseH, "OPENHOUSE_UPDATER_SCALE", false, window);
        if (std::fabs(nextScale - activeScale) > 0.001f) {
          activeScale = nextScale;
          lh::ui::ApplyWindowScale(window, kBaseW, kBaseH, activeScale);
          openhouse::updater::Ui::SetUpImGui(activeScale);
        }
        if (scaleSave) {
          lh::ui::SaveScaleChoice(scaleChoice);
          scaleSave = false;
        }
      }
      ui.Poll(glfwGetTime());
      ImGui_ImplOpenGL2_NewFrame();
      ImGui_ImplGlfw_NewFrame();
      fonts.Apply();
      ImGui::NewFrame();
      if (!snapshot && lh::ui::HandleScaleShortcuts(scaleChoice, activeScale, kBaseW, kBaseH, window)) {
        scaleDirty = true;
        scaleSave = true;
      }
      ui.Draw(ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y);
      ImGui::Render();
      int w, h;
      glfwGetFramebufferSize(window, &w, &h);
      glViewport(0, 0, w, h);
      glClearColor(0.067f, 0.075f, 0.098f, 1);
      glClear(GL_COLOR_BUFFER_BIT);
      ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
      lh::ui::SharpText();
      if (SnapshotDue(++frame, w, h)) break;
      glfwSwapBuffers(window);
    }
    glfwHideWindow(window);   // gone at once: closing the dongles can take a moment (USB on Windows)
  }
  ImGui_ImplOpenGL2_Shutdown();
  ImGui_ImplGlfw_Shutdown();
  ImGui::DestroyContext();
  glfwDestroyWindow(window);
  glfwTerminate();
  return rc;
}
