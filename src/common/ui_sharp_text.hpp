#pragma once

// The UI's pixel font stays sharp only drawn pixel for pixel: the atlas is sampled nearest, not smoothed, so a
// glyph at a half-pixel position (centred text, a scaled window) keeps its edges. Lines aren't baked into the
// atlas (they'd turn jagged sampled that way): ImGui draws them as geometry instead.

#include <cstdint>

#include <GLFW/glfw3.h>
#include <imgui.h>

namespace lh::ui {

// Before the atlas is built (once, after the ImGui context is made).
inline void SharpTextSetUp() { ImGui::GetIO().Fonts->Flags |= ImFontAtlasFlags_NoBakedLines; }

// After each ImGui_ImplOpenGL2_RenderDrawData: the backend makes a new atlas texture smoothed, as it grows.
inline void SharpText() {
  const ImTextureID id = ImGui::GetIO().Fonts->TexRef.GetTexID();
  if (id == ImTextureID_Invalid) return;
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(static_cast<std::intptr_t>(id)));
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

}  // namespace lh::ui
