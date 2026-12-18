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

// An X at the right end of a search box, while there's something in it, that empties it. Two calls:
// the first right before the box's InputText, the second once everything beside it is laid out,
// with the box's rectangle. True when it was emptied; the cursor stays where it was.
void BeforeClear(const char* text);
bool ClearButton(const char* id, char* text, ImVec2 a, ImVec2 b, float S, float alpha = 1);

}  // namespace af::screen_kit
