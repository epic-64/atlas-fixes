#include "render/ui_kit.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>

#include <imgui_internal.h>  // ImTextCharFromUtf8

#include "render/fonts.h"
#include "render/game_textures.h"

namespace af::ui {

ImU32 Col(Rgb c, float a) { return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, std::clamp(a, 0.0f, 1.0f))); }
Rgb Mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }

Rgb FromArgb(unsigned int argb) {
    return {((argb >> 16) & 0xFF) / 255.0f, ((argb >> 8) & 0xFF) / 255.0f, (argb & 0xFF) / 255.0f};
}

float Approach(float cur, float target, float rate, float dt) {
    return cur + (target - cur) * (1.0f - std::exp(-rate * dt));
}

float Pulse(float speed) { return 0.5f + 0.5f * std::sin(float(ImGui::GetTime()) * speed); }

void Icon(ImDrawList* dl, const char* glyph, ImVec2 center, float size, ImU32 color) {
    // Place the glyph so its optical centre (ink centroid, see fonts::IconCentre) lands on
    // `center`. The quad is drawn directly because AddText snaps to whole pixels, which
    // costs up to a pixel of accuracy; the icons are downscaled anyway, so sub-pixel
    // placement doesn't cost sharpness.
    ImFont* f = fonts::Get().icons;
    unsigned int cp = 0;
    ImTextCharFromUtf8(&cp, glyph, nullptr);
    const ImFontGlyph* gl = f->FindGlyph(static_cast<ImWchar>(cp));
    if (!gl) return;
    float k = size / f->FontSize;
    ImVec2 c = fonts::IconCentre(cp);
    ImVec2 origin(center.x - c.x * k, center.y - c.y * k);
    dl->PushTextureID(f->ContainerAtlas->TexID);
    dl->PrimReserve(6, 4);
    dl->PrimRectUV(ImVec2(origin.x + gl->X0 * k, origin.y + gl->Y0 * k),
                   ImVec2(origin.x + gl->X1 * k, origin.y + gl->Y1 * k), ImVec2(gl->U0, gl->V0),
                   ImVec2(gl->U1, gl->V1), color);
    dl->PopTextureID();
}

float CentredTextY(ImFont* font, float size, float cy) {
    float mid = size / 2;  // of the capitals, from the top of the line
    if (const ImFontGlyph* h = font->FindGlyph('H')) mid = (h->Y0 + h->Y1) / 2 * size / font->FontSize;
    return std::round(cy - mid);
}

void ShadowText(ImDrawList* dl, ImFont* font, ImVec2 pos, ImU32 color, float alpha, const char* text) {
    pos = ImVec2(std::round(pos.x), std::round(pos.y));
    dl->AddText(font, font->FontSize, ImVec2(pos.x + 1, pos.y + 1), Col({0, 0, 0}, 0.75f * alpha), text);
    dl->AddText(font, font->FontSize, pos, color, text);
}

void GameIcon(ImDrawList* dl, const void* utexture, const std::string& name, ImVec2 a, ImVec2 b, ImU32 tint,
              float alpha) {
    if (ImTextureID tex = game_textures::Get(utexture)) {
        dl->AddImage(tex, a, b, ImVec2(0, 0), ImVec2(1, 1), tint);
        return;
    }
    if (name.empty()) return;
    char letter[2] = {char(std::toupper(static_cast<unsigned char>(name[0]))), 0};
    ImFont* font = fonts::Get().text;
    ImVec2 ts = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, letter);
    ShadowText(dl, font, ImVec2((a.x + b.x - ts.x) / 2, CentredTextY(font, (a.y + b.y) / 2)), Col(kWhite, 0.8f * alpha), alpha,
               letter);
}

Rgb DurabilityColor(float d) {
    return d > 0.5f ? Mix(kWarn, kGood, (d - 0.5f) / 0.5f) : Mix(kDanger, kWarn, std::max(0.0f, d - 0.1f) / 0.4f);
}

void FormatRemaining(char* out, size_t n, float seconds) {
    int s = int(std::ceil(seconds));
    if (s < 60) snprintf(out, n, "%ds", s);
    else if (s < 3600) snprintf(out, n, "%dm", (s + 30) / 60);
    else snprintf(out, n, "%dh", (s + 1800) / 3600);
}

}  // namespace af::ui
