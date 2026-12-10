#include "render/hud.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>

#include <imgui.h>
#include <imgui_internal.h>  // ImTextCharFromUtf8

#include "game/state.h"
#include "render/fonts.h"
#include "render/icons.h"

namespace af::hud {
namespace {

constexpr float kPi = 3.14159265f;

// Status indices (EPrimalCharacterStatusValue::Type).
enum Stat { Health = 0, Stamina = 1, Torpidity = 2, Oxygen = 3, Food = 4, Water = 5, Weight = 7 };

// ---------------------------------------------------------------------------------------
// Palette

struct Rgb {
    float r, g, b;
};
constexpr Rgb kHealth{0.90f, 0.29f, 0.31f};
constexpr Rgb kStamina{0.95f, 0.72f, 0.24f};
constexpr Rgb kFood{0.93f, 0.56f, 0.30f};
constexpr Rgb kWater{0.33f, 0.66f, 0.96f};
constexpr Rgb kWeight{0.82f, 0.84f, 0.88f};
constexpr Rgb kOxygen{0.45f, 0.85f, 0.90f};
constexpr Rgb kTorpor{0.66f, 0.50f, 0.95f};
constexpr Rgb kDanger{0.96f, 0.30f, 0.30f};
constexpr Rgb kWarn{0.98f, 0.70f, 0.22f};
constexpr Rgb kWhite{1, 1, 1};

ImU32 Col(Rgb c, float a) { return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, std::clamp(a, 0.0f, 1.0f))); }
Rgb Mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }

// ---------------------------------------------------------------------------------------
// Animation state (render thread only)

float Approach(float cur, float target, float rate, float dt) {
    return cur + (target - cur) * (1.0f - std::exp(-rate * dt));
}

// A bar's displayed fill: eases toward the real value, with a lingering "damage trail".
struct BarAnim {
    float shown = -1, trail = -1, hold = 0;
    void Update(float target, float dt) {
        if (shown < 0) shown = trail = target;
        shown = Approach(shown, target, 14.0f, dt);
        if (target >= trail) {
            trail = target;
            hold = 0;
        } else if ((hold += dt) > 0.45f) {
            trail = std::max(target, trail - 0.55f * dt);
        }
    }
};

// Fades an element out after its value has been steady (e.g. full stamina) for a while.
struct IdleFade {
    float last = -1, idle = 0, alpha = 1;
    void Update(float value, bool wantHidden, float dt) {
        if (std::fabs(value - last) > 0.0005f) idle = 0;
        else idle += dt;
        last = value;
        float target = (wantHidden && idle > 2.5f) ? 0.0f : 1.0f;
        alpha = Approach(alpha, target, target > alpha ? 10.0f : 2.5f, dt);
    }
};

// Per-chip visibility for conditional needs (oxygen, torpor).
struct Presence {
    float alpha = 0;
    void Update(bool visible, float dt) { alpha = Approach(alpha, visible ? 1.0f : 0.0f, 8.0f, dt); }
};

struct {
    float hudAlpha = 0;
    BarAnim health, stamina;
    IdleFade staminaFade;
    Presence oxygen, torpor;
} g;

float Frac(const state::Player& p, int i) {
    float max = p.max[i];
    return max > 0 ? std::clamp(p.current[i] / max, 0.0f, 1.0f) : 0.0f;
}

// 0..1 pulse used for warnings; faster when more urgent.
float Pulse(float speed) { return 0.5f + 0.5f * std::sin(float(ImGui::GetTime()) * speed); }

// ---------------------------------------------------------------------------------------
// Drawing primitives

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

void Bar(ImDrawList* dl, ImVec2 pos, ImVec2 size, const BarAnim& anim, Rgb color, float alpha) {
    float r = size.y / 2;
    ImVec2 end(pos.x + size.x, pos.y + size.y);
    dl->AddRectFilled(pos, end, Col({0, 0, 0}, 0.45f * alpha), r);
    dl->AddRectFilled(pos, end, Col(kWhite, 0.07f * alpha), r);
    auto fill = [&](float frac, ImU32 c) {
        if (frac <= 0.002f) return;
        float w = std::max(size.y, size.x * frac);  // never thinner than a round cap
        dl->AddRectFilled(pos, ImVec2(pos.x + w, end.y), c, r);
    };
    fill(anim.trail, Col(kWhite, 0.55f * alpha));
    fill(anim.shown, Col(color, alpha));
    // Top highlight for a little depth.
    if (anim.shown > 0.01f)
        dl->AddLine(ImVec2(pos.x + r, pos.y + 1), ImVec2(pos.x + std::max(r, size.x * anim.shown - r), pos.y + 1),
                    Col(kWhite, 0.18f * alpha));
}

// Circular gauge with an icon in the middle. `frac` is how full the ring is.
void Ring(ImDrawList* dl, ImVec2 c, float radius, float frac, const char* glyph, Rgb color, float alpha, float scale) {
    float thick = 3.0f * scale;
    dl->AddCircleFilled(c, radius, Col({0.04f, 0.05f, 0.07f}, 0.55f * alpha), 40);
    dl->AddCircle(c, radius - thick / 2, Col(kWhite, 0.10f * alpha), 40, thick);
    if (frac > 0.002f) {
        const float start = -kPi / 2;  // 12 o'clock, clockwise
        dl->PathArcTo(c, radius - thick / 2, start, start + frac * 2 * kPi, 40);
        dl->PathStroke(Col(color, alpha), ImDrawFlags_None, thick);
    }
    Icon(dl, glyph, c, 20.0f * scale, Col(Mix(color, kWhite, 0.55f), alpha));
}

// ---------------------------------------------------------------------------------------
// Needs: urgency drives colour and emphasis.

struct Need {
    const char* glyph;
    float frac;      // ring fill
    Rgb color;
    float emphasis;  // 0 = calm (dimmed), 1 = needs attention
    float alpha;     // presence (conditional needs fade in/out)
};

Need DepletingNeed(const char* glyph, float frac, Rgb base) {
    // Calm above 50%, warning colour toward 25%, danger + pulse below that.
    float warn = std::clamp((0.5f - frac) / 0.25f, 0.0f, 1.0f);
    float danger = std::clamp((0.25f - frac) / 0.25f, 0.0f, 1.0f);
    Rgb color = Mix(Mix(base, kWarn, warn * 0.6f), kDanger, danger);
    float emphasis = std::max(warn, danger > 0 ? 0.75f + 0.25f * Pulse(4 + 6 * danger) : 0.0f);
    return {glyph, frac, color, emphasis, 1};
}

Need WeightNeed(float frac) {
    // Weight is the other way round: filling up is the problem.
    float warn = std::clamp((frac - 0.75f) / 0.15f, 0.0f, 1.0f);
    bool over = frac >= 0.999f;
    Rgb color = over ? kDanger : Mix(kWeight, kWarn, warn);
    float emphasis = over ? 0.75f + 0.25f * Pulse(5) : warn;
    return {icons::kWeight, frac, color, emphasis, 1};
}

}  // namespace

void Draw(const state::Snapshot& s) {
    const fonts::Set& f = fonts::Get();
    if (!f.icons) return;
    ImGuiIO& io = ImGui::GetIO();
    float dt = std::clamp(io.DeltaTime, 0.0f, 0.1f);
    const state::Player& p = s.player;

    g.hudAlpha = Approach(g.hudAlpha, s.showHud ? 1.0f : 0.0f, 12.0f, dt);
    if (!p.valid) return;

    float health = Frac(p, Health), stamina = Frac(p, Stamina);
    g.health.Update(health, dt);
    g.stamina.Update(stamina, dt);
    g.staminaFade.Update(stamina, stamina >= 0.999f, dt);
    g.oxygen.Update(p.current[Oxygen] < p.max[Oxygen] - 0.5f, dt);
    g.torpor.Update(p.current[Torpidity] > 0.5f, dt);

    float A = g.hudAlpha;
    if (A < 0.01f) return;

    const float S = f.scale;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ImVec2 screen = io.DisplaySize;

    // Low health: pulsing red vignette at the screen edges.
    if (health < 0.3f) {
        float k = (0.3f - health) / 0.3f;  // 0 at 30%, 1 at 0%
        float a = A * (0.10f + 0.22f * k) * (0.7f + 0.3f * Pulse(3.0f + 4.0f * k));
        ImU32 edge = Col(kDanger, a), none = Col(kDanger, 0);
        float d = 180 * S;
        dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(screen.x, d), edge, edge, none, none);
        dl->AddRectFilledMultiColor(ImVec2(0, screen.y - d), screen, none, none, edge, edge);
        dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(d, screen.y), edge, none, none, edge);
        dl->AddRectFilledMultiColor(ImVec2(screen.x - d, 0), screen, none, edge, edge, none);
    }

    // Soft shade in the corner so the HUD reads on bright sand and snow.
    dl->AddRectFilledMultiColor(ImVec2(0, screen.y - 230 * S), ImVec2(520 * S, screen.y), Col({0, 0, 0}, 0),
                                Col({0, 0, 0}, 0), Col({0, 0, 0}, 0), Col({0, 0, 0}, 0.38f * A));

    const float left = 30 * S;
    float y = screen.y - 30 * S;  // we stack upward from the bottom edge

    // --- Needs row -----------------------------------------------------------------------
    const float radius = 19 * S, gap = 10 * S;
    Need needs[] = {
        DepletingNeed(icons::kDrumstick, Frac(p, Food), kFood),
        DepletingNeed(icons::kDroplet, Frac(p, Water), kWater),
        WeightNeed(Frac(p, Weight)),
        DepletingNeed(icons::kWind, Frac(p, Oxygen), kOxygen),
        {icons::kMoon, Frac(p, Torpidity), kTorpor, 1, 1},
    };
    needs[3].alpha = g.oxygen.alpha;
    needs[4].alpha = g.torpor.alpha;

    float cx = left + radius;
    float cy = y - radius;
    for (const Need& n : needs) {
        if (n.alpha < 0.01f) continue;
        float a = A * n.alpha * (0.55f + 0.45f * n.emphasis);
        Ring(dl, ImVec2(cx, cy), radius, n.frac, n.glyph, n.color, a, S);
        cx += (2 * radius + gap) * n.alpha;  // conditional chips slide in/out smoothly
    }
    y = cy - radius - 14 * S;

    // --- Stamina -------------------------------------------------------------------------
    const float iconCol = 26 * S;  // icon column width
    const float barX = left + iconCol + 8 * S;
    const float barW = 250 * S;
    float stA = A * std::max(g.staminaFade.alpha, 0.0f);
    if (stA > 0.01f) {
        float h = 7 * S;
        Rgb c = stamina < 0.2f ? Mix(kStamina, kDanger, Pulse(6)) : kStamina;
        Icon(dl, icons::kZap, ImVec2(left + iconCol / 2, y - h / 2), 20 * S, Col(Mix(c, kWhite, 0.3f), stA));
        Bar(dl, ImVec2(barX, y - h), ImVec2(barW, h), g.stamina, c, stA);
    }
    y -= 7 * S + 16 * S;

    // --- Health --------------------------------------------------------------------------
    {
        float h = 12 * S;
        Rgb c = kHealth;
        float iconA = A;
        if (health < 0.3f) iconA *= 0.6f + 0.4f * Pulse(health < 0.15f ? 9.0f : 5.0f);
        Icon(dl, icons::kHeart, ImVec2(left + iconCol / 2, y - h / 2), 25 * S, Col(Mix(c, kWhite, 0.25f), iconA));
        Bar(dl, ImVec2(barX, y - h), ImVec2(barW, h), g.health, c, A);

        char text[32];
        snprintf(text, sizeof(text), "%.0f", std::ceil(p.current[Health]));
        ImVec2 ts = f.text->CalcTextSizeA(f.text->FontSize, FLT_MAX, 0, text);
        ImVec2 tp(barX + barW + 10 * S, y - h / 2 - ts.y / 2);
        dl->AddText(f.text, f.text->FontSize, ImVec2(tp.x + 1, tp.y + 1), Col({0, 0, 0}, 0.6f * A), text);
        dl->AddText(f.text, f.text->FontSize, tp, Col(kWhite, 0.92f * A), text);
    }
}

}  // namespace af::hud
