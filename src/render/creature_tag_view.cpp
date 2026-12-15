#include "render/creature_tag_view.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <string>

#include <imgui.h>

#include "render/fonts.h"
#include "render/icons.h"
#include "render/screen_kit.h"
#include "render/ui_kit.h"

namespace af::creature_tag_view {
namespace {

using namespace ui;

float TW(ImFont* f, const std::string& s) { return f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, s.c_str()).x; }

void Shadowed(ImDrawList* dl, ImFont* f, float x, float cy, ImU32 c, const std::string& s) {
    ShadowText(dl, f, ImVec2(std::round(x), CentredTextY(f, cy)), c, 1.0f, s.c_str());
}

const char* WarningIcon(creature_tag::Warning w) {
    switch (w) {
        case creature_tag::Warning::Unpaid: return icons::kGem;
        case creature_tag::Warning::Hurt: return icons::kHeartPulse;
        default: return icons::kDrumstick;
    }
}

}  // namespace

void Draw(const creature_tag::Tag& tag) {
    if (!tag.valid || tag.viewW <= 0 || tag.viewH <= 0 || !fonts::Get().text) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const screen_kit::Fonts f = screen_kit::ScreenFonts();  // read at a glance, but read: the screens' sizes
    const float s = fonts::Get().scale;
    ImFont *nameF = f.heading, *lineF = f.label;
    const float headX = tag.x * display.x / tag.viewW, headY = tag.y * display.y / tag.viewH;

    // Bottom up from over the head: what they're doing (and the warning), health, name.
    const float lineH = lineF->FontSize, barH = 6 * s, gap = 7 * s;
    const float warnW = tag.warning.empty() ? 0 : TW(lineF, "  \xC2\xB7  ") + lineH + 6 * s + TW(lineF, tag.warning);
    const float lineW = TW(lineF, tag.doing) + warnW;
    const float nameW = TW(nameF, tag.name);
    const float height = nameF->FontSize + gap + barH + gap + lineH;
    const float width = std::max(lineW, nameW);
    // On screen even when the head isn't (close up, looking down at them).
    const float margin = 12 * s;
    const float cx = std::clamp(headX, margin + width / 2, display.x - margin - width / 2);
    float y = std::clamp(headY - 10 * s, margin + height, display.y - margin);

    const float lineCy = y - lineH / 2;
    float x = cx - lineW / 2;
    Shadowed(dl, lineF, x, lineCy, Col(kWhite, 0.85f), tag.doing);
    if (!tag.warning.empty()) {
        x += TW(lineF, tag.doing);
        Shadowed(dl, lineF, x, lineCy, Col(kWhite, 0.85f), "  \xC2\xB7  ");
        x += TW(lineF, "  \xC2\xB7  ");
        Icon(dl, WarningIcon(tag.warningKind), ImVec2(x + lineH / 2, lineCy), lineH, Col(kWarn, 1));
        Shadowed(dl, lineF, x + lineH + 6 * s, lineCy, Col(kWarn, 1), tag.warning);
    }
    y -= lineH + gap + barH;
    if (tag.health >= 0) {
        const float barW = std::round(std::clamp(nameW, 90 * s, 180 * s));
        const float bx = std::round(cx - barW / 2);
        dl->AddRectFilled(ImVec2(bx - 1.5f * s, y - 1.5f * s), ImVec2(bx + barW + 1.5f * s, y + barH + 1.5f * s), Col(kPanel, 0.55f), barH);
        dl->AddRectFilled(ImVec2(bx, y), ImVec2(bx + barW, y + barH), Col(kWhite, 0.10f), barH / 2);
        const Rgb c = tag.health < 0.35f ? kDanger : kHealth;
        if (tag.health > 0)
            dl->AddRectFilled(ImVec2(bx, y), ImVec2(bx + std::max(barH, barW * tag.health), y + barH), Col(c, 0.95f), barH / 2);
    }
    y -= gap;
    Shadowed(dl, nameF, cx - nameW / 2, y - nameF->FontSize / 2, Col(kWhite, 1), tag.name);
}

}  // namespace af::creature_tag_view
