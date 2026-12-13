#pragma once

// Text helpers shared by the full-screen charts (skills, atlas).

#include <string>
#include <vector>

#include <imgui.h>

namespace af::screen_kit {

struct Fonts {
    ImFont *text, *label, *title, *heading;
};
Fonts ScreenFonts();  // the full screens' sizes

float Width(ImFont* font, const std::string& text);
// Text with its capitals centred on `cy`.
void Text(ImDrawList* dl, ImFont* font, float x, float cy, ImU32 color, const std::string& text);
std::string Shorten(ImFont* font, std::string text, float maxW);
// Breaks at spaces and after hyphens, but not before a lone digit ("Tier 2").
std::vector<std::string> Wrap(ImFont* font, const std::string& text, float maxW);
std::string Lower(std::string s);

}  // namespace af::screen_kit
