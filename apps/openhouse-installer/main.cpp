// openhouse-installer: installs and uninstalls the openhouse driver, and flashes openhouse's
// firmware (1.0 base stations, doorman dongles, trackers' and controllers' radios), with a guided
// window for each. Windows and Linux; everything it needs is linked in, and the firmware files
// come from the package's firmwares/ folder.
#include <cctype>
#include <string>
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <backends/imgui_impl_glfw.h>
#include <backends/imgui_impl_opengl2.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <iterator>
#include <vector>

#include "common/crash_log.hpp"
#include "common/desktop_identity.hpp"
#include "single_instance.hpp"
#include "common/ui_fonts.hpp"
#include "common/ui_sharp_text.hpp"
#include "common/ui_scale.hpp"
#include "logo_rgba.h"
#include "system.hpp"
#include "ui.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {
using namespace openhouse::installer;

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

int Run(const std::string& mode) {
  SingleInstance single;
  if (!std::getenv("OPENHOUSE_INSTALLER_SNAPSHOT") && !single.Claim(mode.empty())) return 0;
  if (!glfwInit()) {
#ifdef _WIN32
    MessageBoxW(nullptr, L"openhouse-installer couldn't open its window.", L"openhouse", MB_ICONERROR);
#else
    std::fprintf(stderr, "openhouse-installer: no display\n");
#endif
    return 1;
  }
  constexpr int kBaseW = 1000, kBaseH = 720;
  const char* snapshot = std::getenv("OPENHOUSE_INSTALLER_SNAPSHOT");
  lh::ui::ScaleChoice scaleChoice = lh::ui::LoadScaleChoice();
  float activeScale = lh::ui::ResolveScale(scaleChoice, kBaseW, kBaseH, "OPENHOUSE_INSTALLER_SCALE", snapshot != nullptr);
  lh::ui::DesktopIdentity("openhouse-installer", "openhouse.png", "openhouse installer");   // Wayland: the icon comes from the menu entry of that name
  GLFWwindow* window = lh::ui::CreateFixedAspectWindow(kBaseW, kBaseH, activeScale, "openhouse installer");
  if (!window) { glfwTerminate(); return 1; }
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
          const bool arrow = (std::abs(dx) <= r * 0.16f && dy >= -r * 0.45f && dy <= r * 0.22f) ||
                             (dy >= r * 0.05f && dy <= r * 0.48f && std::abs(dx) <= (r * 0.48f - dy) * 1.1f);
          if (arrow) { p[0] = 245; p[1] = 250; p[2] = 245; p[3] = 255; }
          else if (d2 >= (r - 1.5f) * (r - 1.5f)) { p[0] = 20; p[1] = 80; p[2] = 35; p[3] = 255; }
          else { p[0] = 56; p[1] = 178; p[2] = 86; p[3] = 255; }
        }
      }
    }
  }
  GLFWimage icon{openhouse::overlay::kLogoSize, openhouse::overlay::kLogoSize, iconPixels.data()};
  glfwSetWindowIcon(window, 1, &icon);
  ImGui::CreateContext();
  lh::ui::SharpTextSetUp();
  lh::ui::AppFonts fonts;
  Ui::SetUpImGui(activeScale);
  ImGui_ImplGlfw_InitForOpenGL(window, true);
  ImGui_ImplOpenGL2_Init();
  {
    Ui ui;
    ui.SetLogo(UploadRgba(openhouse::overlay::kLogoRgba, openhouse::overlay::kLogoSize, openhouse::overlay::kLogoSize));
    if (!snapshot) {
      ui.SetScaleDrawer([&] {
        if (lh::ui::DrawScaleCombo("##scale", scaleChoice, activeScale, kBaseW, kBaseH, window)) {
          scaleDirty = true;
          scaleSave = true;
        }
      });
    }
    // Testing without a screen: OPENHOUSE_INSTALLER_PAGE picks the page, OPENHOUSE_INSTALLER_SNAPSHOT=FILE.ppm
    // writes the frame drawn after ~2 s and exits.
    if (const char* page = std::getenv("OPENHOUSE_INSTALLER_PAGE")) ui.ShowForTest(page);
    if (mode == "--update") ui.StartSelfUpdate();
    else if (mode == "--install" || mode == "--repair") ui.StartAutoInstall();
    else if (mode == "--uninstall") ui.StartAutoUninstall();
    else if (mode == "--dongles") ui.StartDongleUpdate();
    int frame = 0;
    while (!glfwWindowShouldClose(window) && !ui.QuitRequested()) {
      glfwWaitEventsTimeout(1.0 / 30);  // keeps redrawing for progress bars and device lists
      if (single.TakeShowRequest()) {   // started again: this window, to the front
        glfwRestoreWindow(window);
        glfwShowWindow(window);
        glfwFocusWindow(window);
        glfwRequestWindowAttention(window);   // Wayland doesn't let a program take the focus: it flashes instead
      }
      if (scaleDirty && !snapshot) {
        scaleDirty = false;
        const float nextScale = lh::ui::ResolveScale(scaleChoice, kBaseW, kBaseH, nullptr, false, window);
        if (std::fabs(nextScale - activeScale) > 0.001f) {
          activeScale = nextScale;
          lh::ui::ApplyWindowScale(window, kBaseW, kBaseH, activeScale);
          Ui::SetUpImGui(activeScale);
        }
        if (scaleSave) {
          lh::ui::SaveScaleChoice(scaleChoice);
          scaleSave = false;
        }
      }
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
      static const int kSnapFrame = std::getenv("OPENHOUSE_INSTALLER_SNAPSHOT_FRAMES") ? std::atoi(std::getenv("OPENHOUSE_INSTALLER_SNAPSHOT_FRAMES")) : 60;
      if (snapshot && ++frame == kSnapFrame) {
        std::vector<unsigned char> rgb(size_t(w) * h * 3);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
        if (FILE* f = std::fopen(snapshot, "wb")) {
          std::fprintf(f, "P6\n%d %d\n255\n", w, h);
          for (int y = h - 1; y >= 0; --y) std::fwrite(rgb.data() + size_t(y) * w * 3, 1, size_t(w) * 3, f);   // GL rows are bottom-up
          std::fclose(f);
        }
        break;
      }
      glfwSwapBuffers(window);
    }
  }
  // Gone from the screen at once: what's left below can take a moment (on Windows a USB call can).
  glfwHideWindow(window);
  // Scans finish on their own threads: let the last one end before the process does (bounded: a scan
  // checks g_closing between requests, so it stops within one).
  openhouse::installer::g_closing = true;
  std::unique_lock devices(openhouse::installer::g_deviceMutex, std::defer_lock);
  for (int i = 0; i < 30 && !devices.try_lock(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  ImGui_ImplOpenGL2_Shutdown();
  ImGui_ImplGlfw_Shutdown();
  ImGui::DestroyContext();
  glfwDestroyWindow(window);
  glfwTerminate();
  return 0;
}
}  // namespace

// --update (the overlay's Update / Reinstall): download the latest release and hand over to its
// installer; --install (that installer) and --repair (the overlay's Fix, from the package kept at
// install): install right away; --uninstall (its Uninstall openhouse): uninstall right away;
// --dongles (the overlay's firmware warning): the dongle update, closing SteamVR / Monado for it.
// --url LINK: an openhouse:// link (SteamVR's firmware Update button on a device): the dongle update.
int main(int argc, char** argv) {
  lh::crash::Install("openhouse-installer");
  std::string mode = argc > 1 ? argv[1] : "";
  // openhouse://update-dongles?device=SERIAL: the updater starts that device at once
  std::string device;
  if (mode == "--url" && argc > 2) {
    const std::string link = argv[2];
    const size_t k = link.find("device=");
    if (k != std::string::npos) device = link.substr(k + 7, link.find('&', k) - (k + 7));
    std::erase_if(device, [](char c) { return !std::isalnum(static_cast<unsigned char>(c)) && c != '-'; });
  }
  if (mode == "--dongles" && argc > 3 && std::string(argv[2]) == "--device") device = argv[3];
  if (mode == "--url") {
#ifdef _WIN32
    // Started by SteamVR: out of its job first, or closing SteamVR for the update closes this too.
    wchar_t self[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, self, DWORD(std::size(self)));
    std::wstring command = L"\"" + std::wstring(self) + L"\" --dongles";
    if (!device.empty()) command += L" --device " + std::wstring(device.begin(), device.end());
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_BREAKAWAY_FROM_JOB, nullptr, nullptr, &si, &pi)) {
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
      return 0;
    }
#endif
    mode = "--dongles";   // not in a job (or no breakaway allowed): run here
  }
  // The dongle update (SteamVR's Update button, the overlay's firmware warning): openhouse-updater's,
  // which works with VR running. This installer's own pages only for a package without it.
  if (mode == "--dongles") {
    if (const auto updater = openhouse::installer::UpdaterApp(); !updater.empty()) {
      if (device.empty()) openhouse::installer::StartApp(updater);
      else openhouse::installer::StartApp(updater, {"--device", device});
      std::this_thread::sleep_for(std::chrono::milliseconds(500));   // StartApp's thread starts it
      return 0;
    }
  }
  return Run(mode);
}
