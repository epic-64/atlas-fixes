#include "render/controls.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "render/icons.h"

namespace af::controls {

using namespace af::screen_kit;
using namespace af::ui;

bool Hit(const char* id, ImVec2 a, ImVec2 b, bool enabled, bool* hovered) {
    ImGui::SetCursorScreenPos(a);
    ImGui::BeginDisabled(!enabled);
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(std::max(1.0f, b.x - a.x), std::max(1.0f, b.y - a.y)));
    ImGui::EndDisabled();
    if (hovered) *hovered = enabled && ImGui::IsItemHovered();
    return clicked && enabled;
}

// A button filling its box, its label in the middle.
bool Button(const Look& fr, const char* icon, const std::string& label, ImVec2 a, ImVec2 b, bool enabled, Rgb iconColor) {
    bool hovered = false;
    const bool clicked = Hit(label.c_str(), a, b, enabled, &hovered);
    const float S = fr.S, cy = (a.y + b.y) / 2, alpha = enabled ? 1.0f : 0.5f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(Mix(kPanel, kWhite, hovered ? 0.19f : 0.10f), alpha), 8 * S);
    const float lead = icon ? 28 * S : 0, w = Width(fr.f.text, label), x = (a.x + b.x - w - lead) / 2;
    if (icon) Icon(dl, icon, ImVec2(x + 9 * S, cy), 19 * S, Col(iconColor, 0.95f * alpha));
    Text(dl, fr.f.text, x + lead, cy, Col(kWhite, alpha), label);
    return clicked;
}

float ButtonWidth(const Look& fr, const std::string& label) { return std::round(Width(fr.f.text, label) + 66 * fr.S); }

// The one thing to press.
bool MainButton(const Look& fr, const char* icon, const std::string& label, ImVec2 a, ImVec2 b, bool enabled, Rgb color) {
    bool hovered = false;
    const bool clicked = Hit(label.c_str(), a, b, enabled, &hovered);
    const float S = fr.S, cy = (a.y + b.y) / 2;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(hovered ? Mix(color, kWhite, 0.25f) : enabled ? color : Mix(kBack, color, 0.55f), 1), 12 * S);
    const float lead = icon ? 36 * S : 0, w = Width(fr.f.heading, label), x = (a.x + b.x - w - lead) / 2;
    if (icon) Icon(dl, icon, ImVec2(x + 11 * S, cy), 24 * S, Col(kDark, 1));
    Text(dl, fr.f.heading, x + lead, cy, Col(kDark, 1), label);
    return clicked;
}

bool IconButton(const char* id, const char* icon, ImVec2 centre, float size, Rgb color) {
    const float r = size * 0.8f;
    bool hovered = false;
    const bool clicked = Hit(id, ImVec2(centre.x - r, centre.y - r), ImVec2(centre.x + r, centre.y + r), true, &hovered);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hovered) dl->AddCircleFilled(centre, r, Col(kWhite, 0.12f), 32);
    Icon(dl, icon, centre, size, Col(color, hovered ? 1.0f : 0.85f));
    return clicked;
}

// `right`: its right edge.
bool Toggle(const Look& fr, const char* id, bool on, float right, float cy) {
    const float S = fr.S, w = 52 * S, h = 28 * S;
    const ImVec2 a(std::round(right - w), std::round(cy - h / 2)), b(a.x + w, a.y + h);
    bool hovered = false;
    const bool clicked = Hit(id, a, b, true, &hovered);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(on ? Mix(kPanel, kXp, hovered ? 0.68f : 0.55f) : Mix(kPanel, kWhite, hovered ? 0.26f : 0.18f), 1), h / 2);
    dl->AddCircleFilled(ImVec2(on ? b.x - h / 2 : a.x + h / 2, a.y + h / 2), 11 * S, Col(kWhite, on ? 1.0f : 0.85f), 32);
    return clicked;
}

void Badge(const Look& fr, ImVec2 centre, int count) {
    const std::string text = std::to_string(count);
    const float S = fr.S, h = 22 * S, w = std::max(h, Width(fr.f.label, text) + 12 * S);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(centre.x - w / 2, centre.y - h / 2), ImVec2(centre.x + w / 2, centre.y + h / 2), Col(kGold, 1), h / 2);
    Text(dl, fr.f.label, centre.x - Width(fr.f.label, text) / 2, centre.y, Col(kPanel, 1), text);
}

// A text field with the screen's looks, `h` high; with a magnifying glass if it's for searching.
bool Input(const Look& fr, const char* id, const char* hint, bool search, char* buf, size_t size, float x, float cy, float w, float h,
           ImGuiInputTextFlags flags, ImGuiInputTextCallback filter) {
    const float S = fr.S;
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, search ? h / 2 : 8 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2((search ? 42 : 14) * S, (h - fr.f.text->FontSize) / 2));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0.65f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1, 1, 1, search ? 0.10f : 0.18f));
    ImGui::SetCursorScreenPos(ImVec2(std::round(x), std::round(cy - h / 2)));
    ImGui::SetNextItemWidth(w);
    if (search) screen_kit::BeforeClear(buf);
    bool changed = ImGui::InputTextWithHint(id, hint, buf, size, flags, filter);
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(3);
    if (search) Icon(ImGui::GetWindowDrawList(), icons::kSearch, ImVec2(x + 23 * S, cy), 18 * S, Col(kWhite, 0.65f));
    if (search && screen_kit::ClearButton((std::string(id) + "clear").c_str(), buf, a, b, S)) changed = true;
    return changed;
}

bool BeginList(const char* id, const Look& fr, ImVec2 a, ImVec2 b) {
    ImGui::SetCursorScreenPos(a);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 10 * fr.S);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ImVec4(1, 1, 1, 0.22f));
    return ImGui::BeginChild(id, ImVec2(b.x - a.x, b.y - a.y), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
}

void EndList() {
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
}

// Ends a list's contents at screen height `y`, so it scrolls that far.
void ListEnd(float y) {
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetWindowPos().x, y));
    ImGui::Dummy(ImVec2(1, 1));
}

void AskDialog(const Look& fr, Question& ask) {
    const float S = fr.S, w = 560 * S, pad = 30 * S;
    const std::vector<std::string> title = Wrap(fr.f.title, ask.title, w - 2 * pad);
    const std::vector<std::string> lines = Wrap(fr.f.text, ask.text, w - 2 * pad);
    const float h = (146 + 38 * float(title.size()) + 27 * float(lines.size())) * S;
    const ImVec2 a(std::round((fr.screen.x - w) / 2), std::round((fr.screen.y - h) / 2)), b(a.x + w, a.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(0, 0), fr.screen, Col({0, 0, 0}, 0.6f));
    dl->AddRectFilled(a, b, Col(Mix(kPanel, kWhite, 0.03f), 1), 14 * S);
    dl->AddRect(a, b, Col(kWhite, 0.16f), 14 * S, 0, 1 * S);
    float y = a.y + 48 * S;
    for (const std::string& line : title) {
        Text(dl, fr.f.title, a.x + pad, y, Col(kWhite, 1), line);
        y += 38 * S;
    }
    for (const std::string& line : lines) {
        Text(dl, fr.f.text, a.x + pad, y + 6 * S, Col(kWhite, 0.78f), line);
        y += 27 * S;
    }
    const float half = (w - 2 * pad - 14 * S) / 2, top = b.y - pad - 52 * S;
    if (Button(fr, nullptr, ask.no, ImVec2(a.x + pad, top), ImVec2(a.x + pad + half, top + 52 * S), true)) ask.open = false;
    if (MainButton(fr, ask.icon, ask.yes, ImVec2(b.x - pad - half, top), ImVec2(b.x - pad, top + 52 * S), true, ask.color)) {
        if (ask.action) ask.action();
        ask.open = false;
    }
}

bool Contains(const std::string& text, const std::string& word) { return text.find(word) != std::string::npos; }

}  // namespace af::controls
