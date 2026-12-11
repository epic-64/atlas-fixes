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
enum Stat { Health = 0, Stamina = 1, Torpidity = 2, Oxygen = 3, Food = 4, Water = 5, Weight = 7, VitaminA = 12 };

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
constexpr Rgb kCold{0.55f, 0.80f, 1.00f};
constexpr Rgb kHot{1.00f, 0.60f, 0.25f};
constexpr Rgb kXp{0.45f, 0.86f, 0.76f};
constexpr Rgb kGold{1.00f, 0.82f, 0.35f};
constexpr Rgb kCombat{0.96f, 0.45f, 0.40f};
constexpr Rgb kVitamin[4] = {{0.98f, 0.78f, 0.36f}, {0.56f, 0.86f, 0.46f}, {0.42f, 0.78f, 0.98f}, {0.84f, 0.58f, 0.96f}};
constexpr const char* kVitaminLetters[4] = {"A", "B", "C", "D"};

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
    BarAnim health, stamina, xp;
    IdleFade staminaFade;
    Presence oxygen, torpor;
    Presence cold, freezing, hot, overheating, levelUp, wet, combat, indoors;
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

// Pill edge style: Severe pulses red (it's hurting you), Highlight pulses in the pill's own
// colour (good news, e.g. a level-up to spend).
enum class Edge { Normal, Severe, Highlight };

// Pill metrics, shared by Pill() and the layout's wrapping.
constexpr float kPillPadL = 9, kPillIcon = 16, kPillGap = 6, kPillPadR = 11;

float PillWidth(const char* label, float scale) {
    ImFont* font = fonts::Get().label;
    float tw = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, label).x;
    return (kPillPadL + kPillIcon + kPillGap + kPillPadR) * scale + tw;
}

// Small ring with a letter in the middle (vitamins).
void MiniRing(ImDrawList* dl, ImVec2 c, float radius, float frac, const char* letter, Rgb color, float alpha, float scale) {
    float thick = 2.5f * scale;
    dl->AddCircleFilled(c, radius, Col({0.04f, 0.05f, 0.07f}, 0.55f * alpha), 32);
    dl->AddCircle(c, radius - thick / 2, Col(kWhite, 0.10f * alpha), 32, thick);
    if (frac > 0.002f) {
        const float start = -kPi / 2;
        dl->PathArcTo(c, radius - thick / 2, start, start + frac * 2 * kPi, 32);
        dl->PathStroke(Col(color, alpha), ImDrawFlags_None, thick);
    }
    ImFont* font = fonts::Get().label;
    ImVec2 ts = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, letter);
    dl->AddText(font, font->FontSize, ImVec2(std::round(c.x - ts.x / 2), std::round(c.y - ts.y / 2)),
                Col(Mix(color, kWhite, 0.5f), alpha), letter);
}

// Rounded status pill: [icon Label]. Returns its width.
float Pill(ImDrawList* dl, ImVec2 pos, float h, const char* glyph, const char* label, Rgb color, Edge edge,
           float alpha, float scale) {
    const fonts::Set& f = fonts::Get();
    ImFont* font = f.label;
    float fs = font->FontSize;
    ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, label);
    float padL = kPillPadL * scale, iconW = kPillIcon * scale, gapW = kPillGap * scale;
    float w = PillWidth(label, scale);
    ImVec2 end(pos.x + w, pos.y + h);
    float r = h / 2;

    dl->AddRectFilled(pos, end, Col(Mix({0.04f, 0.05f, 0.07f}, color, 0.22f), 0.78f * alpha), r);
    if (edge != Edge::Normal) {
        float pulse = 0.55f + 0.45f * Pulse(edge == Edge::Severe ? 5.0f : 3.0f);
        dl->AddRect(pos, end, Col(edge == Edge::Severe ? kDanger : color, alpha * pulse), r, 0, 1.5f * scale);
    } else {
        dl->AddRect(pos, end, Col(color, 0.45f * alpha), r, 0, 1.0f * scale);
    }
    Icon(dl, glyph, ImVec2(pos.x + padL + iconW / 2, pos.y + h / 2), iconW, Col(color, alpha));
    ImVec2 tp(pos.x + padL + iconW + gapW, pos.y + (h - ts.y) / 2);
    dl->AddText(font, fs, tp, Col(kWhite, 0.92f * alpha), label);
    return w;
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

    // --- Needs row: food, water, weight, [oxygen], [torpor], then vitamins A-D -----------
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

    // Vitamins: smaller lettered rings, quiet unless the game flags one as low.
    const float vr = 13 * S;
    cx += vr - radius + 2 * S;
    for (int v = 0; v < 4; ++v) {
        bool lowest = p.In(state::VitaminState(v, 0)), low = p.In(state::VitaminState(v, 1));
        Rgb c = lowest ? kDanger : low ? Mix(kVitamin[v], kWarn, 0.7f) : kVitamin[v];
        float emphasis = lowest ? 0.75f + 0.25f * Pulse(5) : low ? 0.85f : 0.0f;
        float a = A * (0.5f + 0.5f * emphasis);
        MiniRing(dl, ImVec2(cx, cy), vr, Frac(p, VitaminA + v), kVitaminLetters[v], c, a, S);
        cx += 2 * vr + 6 * S;
    }
    y = cy - radius - 13 * S;

    const float barIcon = 22 * S;  // heart and zap share one size so the column reads evenly
    const float iconCol = 26 * S;  // icon column width
    const float barX = left + iconCol + 8 * S;
    const float barW = 250 * S;

    // --- XP: level number in the icon column, thin progress bar ---------------------------
    {
        float h = 4 * S;
        g.xp.Update(std::clamp(p.xpFrac, 0.0f, 1.0f), dt);
        char lv[16];
        snprintf(lv, sizeof(lv), "%d", p.level);
        ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, lv);
        ImVec2 tp(std::round(left + iconCol / 2 - ts.x / 2), std::round(y - h / 2 - ts.y / 2));
        dl->AddText(f.label, f.label->FontSize, ImVec2(tp.x + 1, tp.y + 1), Col({0, 0, 0}, 0.6f * A), lv);
        dl->AddText(f.label, f.label->FontSize, tp, Col(kXp, 0.95f * A), lv);
        Bar(dl, ImVec2(barX, y - h), ImVec2(barW, h), g.xp, kXp, 0.85f * A);
        y -= h + 14 * S;
    }

    // --- Stamina -------------------------------------------------------------------------
    float stA = A * std::max(g.staminaFade.alpha, 0.0f);
    if (stA > 0.01f) {
        float h = 7 * S;
        Rgb c = stamina < 0.2f ? Mix(kStamina, kDanger, Pulse(6)) : kStamina;
        Icon(dl, icons::kZap, ImVec2(left + iconCol / 2, y - h / 2), barIcon, Col(Mix(c, kWhite, 0.3f), stA));
        Bar(dl, ImVec2(barX, y - h), ImVec2(barW, h), g.stamina, c, stA);
    }
    y -= 7 * S + 16 * S;

    // --- Health --------------------------------------------------------------------------
    {
        float h = 12 * S;
        Rgb c = kHealth;
        float iconA = A;
        if (health < 0.3f) iconA *= 0.6f + 0.4f * Pulse(health < 0.15f ? 9.0f : 5.0f);
        Icon(dl, icons::kHeart, ImVec2(left + iconCol / 2, y - h / 2), barIcon, Col(Mix(c, kWhite, 0.25f), iconA));
        Bar(dl, ImVec2(barX, y - h), ImVec2(barW, h), g.health, c, A);

        char text[32];
        snprintf(text, sizeof(text), "%.0f", std::ceil(p.current[Health]));
        ImVec2 ts = f.text->CalcTextSizeA(f.text->FontSize, FLT_MAX, 0, text);
        ImVec2 tp(barX + barW + 10 * S, y - h / 2 - ts.y / 2);
        dl->AddText(f.text, f.text->FontSize, ImVec2(tp.x + 1, tp.y + 1), Col({0, 0, 0}, 0.6f * A), text);
        dl->AddText(f.text, f.text->FontSize, tp, Col(kWhite, 0.92f * A), text);
        y -= h;
    }

    // --- Status pills ----------------------------------------------------------------------
    // Severe temperature states replace the mild ones, so at most one pill per side shows.
    using SS = state::StatusState;
    bool freezing = p.In(SS::Hypothermia), overheating = p.In(SS::Hyperthermia);
    char levelLabel[32], wetLabel[32];
    if (p.levelUpsAvailable > 1) snprintf(levelLabel, sizeof(levelLabel), "Level up \xC3\x97%d", p.levelUpsAvailable);
    else snprintf(levelLabel, sizeof(levelLabel), "Level up");
    snprintf(wetLabel, sizeof(wetLabel), "Wet %.0f%%", std::clamp(p.wetness, 0.0f, 1.0f) * 100);
    struct PillDef {
        Presence& anim;
        bool active;
        const char* glyph;
        const char* label;
        Rgb color;
        Edge edge;
    } pills[] = {
        {g.levelUp, p.levelUpsAvailable > 0, icons::kSparkles, levelLabel, kGold, Edge::Highlight},
        {g.freezing, freezing, icons::kSnowflake, "Freezing", kCold, Edge::Severe},
        {g.cold, p.In(SS::Cold) && !freezing, icons::kThermoCold, "Cold", kCold, Edge::Normal},
        {g.overheating, overheating, icons::kFlame, "Overheating", kHot, Edge::Severe},
        {g.hot, p.In(SS::Hot) && !overheating, icons::kThermoHot, "Hot", kHot, Edge::Normal},
        {g.wet, p.wetness > 0.02f, icons::kDroplets, wetLabel, kWater, Edge::Normal},
        {g.combat, p.In(SS::CombatState), icons::kSwords, "Combat", kCombat, Edge::Normal},
        {g.indoors, p.indoors, icons::kHouse, "Indoors", kWeight, Edge::Normal},
    };
    const float pillH = 26 * S, pillGap = 8 * S, maxRight = left + 420 * S;
    float px = left;
    float pillY = y - 14 * S - pillH;
    for (PillDef& d : pills) {
        d.anim.Update(d.active, dt);
        if (d.anim.alpha < 0.01f) continue;
        float w = PillWidth(d.label, S);
        if (px > left && px + w > maxRight) {  // wrap onto a new row above
            px = left;
            pillY -= pillH + 6 * S;
        }
        Pill(dl, ImVec2(px, pillY), pillH, d.glyph, d.label, d.color, d.edge, A * d.anim.alpha, S);
        px += (w + pillGap) * d.anim.alpha;
    }
}

}  // namespace af::hud
