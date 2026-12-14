#pragma once

// The controls of our full screens over the game's menus (start screen, options): buttons,
// switches, text fields, lists and the "are you sure" dialog. Boxes are in screen pixels; they
// draw into the current ImGui window.

#include <functional>
#include <string>

#include <imgui.h>

#include "render/screen_kit.h"
#include "render/ui_kit.h"

namespace af::controls {

inline constexpr ui::Rgb kBack{0.028f, 0.043f, 0.067f};
inline constexpr ui::Rgb kDark{0.027f, 0.067f, 0.059f};  // text on the main button
inline constexpr ui::Rgb kRed{0.90f, 0.54f, 0.50f};

struct Look {
    screen_kit::Fonts f;
    float S;  // pixels per pixel at 1080p
    ImVec2 screen;
};

bool Hit(const char* id, ImVec2 a, ImVec2 b, bool enabled, bool* hovered = nullptr);
// A button filling its box, its label in the middle.
bool Button(const Look& fr, const char* icon, const std::string& label, ImVec2 a, ImVec2 b, bool enabled, ui::Rgb iconColor = ui::kWhite);
float ButtonWidth(const Look& fr, const std::string& label);
// The one thing to press.
bool MainButton(const Look& fr, const char* icon, const std::string& label, ImVec2 a, ImVec2 b, bool enabled, ui::Rgb color = ui::kXp);
bool IconButton(const char* id, const char* icon, ImVec2 centre, float size, ui::Rgb color);
bool Toggle(const Look& fr, const char* id, bool on, float right, float cy);  // `right`: its right edge
void Badge(const Look& fr, ImVec2 centre, int count);

// A text field, `h` high; with a magnifying glass if it's for searching.
bool Input(const Look& fr, const char* id, const char* hint, bool search, char* buf, size_t size, float x, float cy, float w, float h,
           ImGuiInputTextFlags flags = 0, ImGuiInputTextCallback filter = nullptr);

bool BeginList(const char* id, const Look& fr, ImVec2 a, ImVec2 b);
void EndList();
void ListEnd(float y);  // ends a list's contents at screen height `y`, so it scrolls that far

struct Question {
    bool open = false;
    std::string title, text, no, yes;
    const char* icon = nullptr;
    ui::Rgb color = ui::kXp;
    std::function<void()> action;  // on yes
};
void AskDialog(const Look& fr, Question& ask);  // over the whole window

bool Contains(const std::string& text, const std::string& word);

}  // namespace af::controls
