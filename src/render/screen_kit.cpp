#include "render/screen_kit.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <utility>

#include "render/fonts.h"
#include "render/icons.h"
#include "render/ui_kit.h"

namespace af::screen_kit {

using ui::CentredTextY;

Fonts ScreenFonts() {
    const fonts::Set& f = fonts::Get();
    if (!f.screenText) return {f.text, f.label, f.title, f.heading};
    return {f.screenText, f.screenLabel, f.screenTitle, f.screenHeading};
}

float Width(ImFont* font, const std::string& text) { return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, text.c_str()).x; }

void Text(ImDrawList* dl, ImFont* font, float x, float cy, ImU32 color, const std::string& text) {
    dl->AddText(font, font->FontSize, ImVec2(std::round(x), CentredTextY(font, cy)), color, text.c_str());
}

void BeforeClear(const char* text) {
    if (text[0]) ImGui::SetNextItemAllowOverlap();
}

bool ClearButton(const char* id, char* text, ImVec2 a, ImVec2 b, float S, float alpha) {
    if (!text[0]) return false;
    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    const float h = b.y - a.y, r = std::min(h / 2 - 3 * S, 13 * S);
    const ImVec2 c(std::round(b.x - h / 2), std::round((a.y + b.y) / 2));
    ImGui::SetCursorScreenPos(ImVec2(b.x - h, a.y));
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(h, h));
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddCircleFilled(c, r, ui::Col(hovered ? ui::Rgb{0.30f, 0.33f, 0.38f} : ui::Rgb{0.13f, 0.15f, 0.18f}, 0.95f * alpha));  // over long text
    ui::Icon(dl, icons::kX, c, 15 * S, ui::Col(ui::kWhite, (hovered ? 1.0f : 0.75f) * alpha));
    ImGui::SetCursorScreenPos(cursor);
    if (clicked) text[0] = 0;
    return clicked;
}

std::string Shorten(ImFont* font, std::string text, float maxW) {
    if (Width(font, text) <= maxW) return text;
    while (text.size() > 1 && Width(font, text + "...") > maxW) {
        while (text.size() > 1 && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) text.pop_back();  // whole
        text.pop_back();                                                                                      // characters
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == ',')) text.pop_back();
    return text + "...";
}

std::vector<std::string> Wrap(ImFont* font, const std::string& text, float maxW) {
    std::vector<std::string> lines;
    std::string line;
    auto add = [&](std::string l) {
        while (!l.empty() && l.back() == ' ') l.pop_back();
        if (!l.empty()) lines.push_back(std::move(l));
    };
    for (size_t i = 0; i < text.size();) {
        size_t end = i + 1;
        for (; end < text.size(); ++end) {
            const bool digit = std::isdigit(static_cast<unsigned char>(text[end])) && (end + 1 == text.size() || text[end + 1] == ' ');
            if ((text[end - 1] == ' ' && !digit) || text[end - 1] == '-') break;
        }
        const std::string word = text.substr(i, end - i);
        const size_t ink = word.find_last_not_of(' ') + 1;  // a space at the end may stick out
        if (!line.empty() && Width(font, line + word.substr(0, ink)) > maxW) {
            add(std::move(line));
            line.clear();
        }
        line += word;
        i = end;
    }
    add(std::move(line));
    return lines;
}

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace af::screen_kit
