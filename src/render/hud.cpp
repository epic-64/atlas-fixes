#include "render/hud.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>  // ImTextCharFromUtf8

#include "game/state.h"
#include "render/fonts.h"
#include "render/game_textures.h"
#include "render/icons.h"
#include "render/ui_kit.h"

namespace af::hud {
namespace {

using namespace af::ui;

// The HUD's fonts and scale, under the usual names: text, label and scale are the HUD's own.
fonts::Set HudFonts() {
    fonts::Set f = fonts::Get();
    if (f.hudText) f.text = f.hudText;
    if (f.hudLabel) f.label = f.hudLabel;
    f.scale = f.hudScale;
    return f;
}

// Status indices (EPrimalCharacterStatusValue::Type).
enum Stat { Health = 0, Stamina = 1, Torpidity = 2, Oxygen = 3, Food = 4, Water = 5, Weight = 7, VitaminA = 12 };

// ---------------------------------------------------------------------------------------
// Palette

constexpr const char* kVitaminGlyphs[4] = {icons::kCarrot, icons::kBeef, icons::kCherry, icons::kFish};


// ---------------------------------------------------------------------------------------
// Animation state (render thread only)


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
    IdleFade healthFade, staminaFade;
    Presence food, water, weight, oxygen, torpor;  // need rings show only when actionable
    Presence cold, freezing, hot, overheating, levelUp, wet, combat, indoors, injured;
    Presence hotbar;
    Presence crafting;
    state::CraftJob craftJob;  // the job shown; kept while it fades out
    int craftCount = 0;        // items left to make, over all jobs
    std::array<Presence, state::kHotbarSlots> equipped;
    std::unordered_map<std::string, float> buffAge;  // seconds each shown buff has been up
    std::unordered_map<double, float> noticeAge;     // per item-log entry (keyed by its start time)
    std::array<Presence, 4> vitaminFlag;             // single-row layout: flagged vitamins
} g;

// One of our message rows, made from the game's messages (several, when merged).
struct NoticeRow {
    std::string text;            // the game's text, to spot it coming again
    std::string title, detail;   // "Learned 3 skills", "Advanced Tools · Handyman · ..."
    std::vector<std::string> skills;
    const char* glyph = nullptr;
    const void* icon = nullptr;  // the game's picture, if it gave one
    Rgb accent{};
    bool danger = false;
    float age = 0;
};
std::vector<NoticeRow> g_notices;
std::unordered_set<std::string> g_noticeSeen;  // the game's entries already taken in

Layout g_layout = Layout::Classic;

float Frac(const state::Player& p, int i) {
    float max = p.max[i];
    return max > 0 ? std::clamp(p.current[i] / max, 0.0f, 1.0f) : 0.0f;
}


// ---------------------------------------------------------------------------------------
// Drawing primitives


// The part of a bar or row a condition takes away (survival): grey, striped, and out of reach.
void Locked(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, float alpha, float S) {
    if (b.x - a.x < 1) return;
    dl->AddRectFilled(a, b, Col({0.42f, 0.44f, 0.48f}, 0.55f * alpha), rounding);
    dl->PushClipRect(a, b, true);
    const float step = 5 * S, h = b.y - a.y;
    for (float x = a.x - h; x < b.x; x += step)
        dl->AddLine(ImVec2(x, b.y), ImVec2(x + h, a.y), Col({0.1f, 0.1f, 0.12f}, 0.45f * alpha), 1.5f * S);
    dl->PopClipRect();
}

void Bar(ImDrawList* dl, ImVec2 pos, ImVec2 size, const BarAnim& anim, Rgb color, float alpha, float usable = 1, float S = 1) {
    float r = size.y / 2;
    ImVec2 end(pos.x + size.x, pos.y + size.y);
    dl->AddRectFilled(pos, end, Col({0, 0, 0}, 0.45f * alpha), r);
    dl->AddRectFilled(pos, end, Col(kWhite, 0.07f * alpha), r);
    if (usable < 0.999f) Locked(dl, ImVec2(pos.x + size.x * std::max(usable, 0.0f), pos.y), end, r, alpha, S);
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

constexpr float kPillH = 26;

// A pill with an empty label is a round icon-only chip.
float PillWidth(const char* label, float scale) {
    if (!*label) return kPillH * scale;
    ImFont* font = HudFonts().label;
    float tw = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, label).x;
    return (kPillPadL + kPillIcon + kPillGap + kPillPadR) * scale + tw;
}

// Rounded status pill: [icon Label]. Returns its width.
float Pill(ImDrawList* dl, ImVec2 pos, float h, const char* glyph, const char* label, Rgb color, Edge edge,
           float alpha, float scale) {
    const fonts::Set& f = HudFonts();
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
    if (!*label) {
        Icon(dl, glyph, ImVec2(pos.x + w / 2, pos.y + h / 2), iconW, Col(color, alpha));
        return w;
    }
    Icon(dl, glyph, ImVec2(pos.x + padL + iconW / 2, pos.y + h / 2), iconW, Col(color, alpha));
    ImVec2 tp(pos.x + padL + iconW + gapW, CentredTextY(font, pos.y + h / 2));
    dl->AddText(font, fs, tp, Col(kWhite, 0.92f * alpha), label);
    return w;
}

// A heart outline as a polygon, unit width, centred on (0, 0): the classic parametric
// heart, x = 16 sin^3 t, y = 13 cos t - 5 cos 2t - 2 cos 3t - cos 4t, normalized, with its
// notch and tip trimmed to clean points.
const std::vector<ImVec2>& HeartShape() {
    static const std::vector<ImVec2> shape = [] {
        // Near t = 0 the curve runs straight down into a thin slit at the notch, which
        // anti-aliasing turns into a stripe; skip that stretch so the notch is a clean V.
        auto at = [](float t) {
            return ImVec2(16 * std::pow(std::sin(t), 3.0f),
                          -(13 * std::cos(t) - 5 * std::cos(2 * t) - 2 * std::cos(3 * t) - std::cos(4 * t)));
        };
        // The bottom tip (t = pi) has the same kind of thin spike: cut it to a clean point too.
        const float skip = 0.42f, tipSkip = 0.80f;
        const int n = 22;  // points per side
        std::vector<ImVec2> pts;
        for (int i = 0; i <= n; ++i) pts.push_back(at(skip + (kPi - tipSkip - skip) * i / n));  // right side, down
        pts.push_back(ImVec2(0, at(kPi - tipSkip).y + 5.5f));                                  // the tip
        for (int i = 0; i <= n; ++i) pts.push_back(at(kPi + tipSkip + (kPi - tipSkip - skip) * i / n));  // left side, up
        pts.push_back(ImVec2(0, at(skip).y + 1.5f));                                           // the notch
        float minY = 1e9f, maxY = -1e9f;
        for (const ImVec2& v : pts) {
            minY = std::min(minY, v.y);
            maxY = std::max(maxY, v.y);
        }
        float midY = (minY + maxY) / 2;
        for (ImVec2& v : pts) v = ImVec2(v.x / 32.0f, (v.y - midY) / 32.0f);
        return pts;
    }();
    return shape;
}

// Health as a row of hearts, each worth an equal share of max health. Hearts fill left to
// right (partial hearts are clipped), with the damage trail draining across them in white.
void Hearts(ImDrawList* dl, float x, float cy, int count, float size, float spacing, const BarAnim& anim, float alpha,
            float S, float usable = 1) {
    const std::vector<ImVec2>& unit = HeartShape();
    std::vector<ImVec2> pts(unit.size());
    for (int i = 0; i < count; ++i) {
        float hx = x + i * (size + spacing);
        ImVec2 c(hx + size / 2, cy);
        for (size_t k = 0; k < unit.size(); ++k) pts[k] = ImVec2(c.x + unit[k].x * size, c.y + unit[k].y * size);
        dl->AddConcavePolyFilled(pts.data(), int(pts.size()), Col({0, 0, 0}, 0.45f * alpha));
        dl->AddPolyline(pts.data(), int(pts.size()), Col(kWhite, 0.14f * alpha), ImDrawFlags_Closed, 1.0f * S);
        auto fill = [&](float frac, ImU32 col) {
            float f = std::clamp(frac * count - i, 0.0f, 1.0f);
            if (f <= 0.01f) return;
            dl->PushClipRect(ImVec2(hx - 1, cy - size), ImVec2(hx + size * f, cy + size), true);
            dl->AddConcavePolyFilled(pts.data(), int(pts.size()), col);
            dl->PopClipRect();
        };
        // Hearts a condition takes away: grey, from where health tops out.
        if (float locked = std::clamp(i + 1 - usable * count, 0.0f, 1.0f); locked > 0.01f) {
            dl->PushClipRect(ImVec2(hx + size * (1 - locked), cy - size), ImVec2(hx + size + 1, cy + size), true);
            dl->AddConcavePolyFilled(pts.data(), int(pts.size()), Col({0.42f, 0.44f, 0.48f}, 0.6f * alpha));
            dl->PopClipRect();
        }
        fill(anim.trail, Col(kWhite, 0.55f * alpha));
        fill(anim.shown, Col(kHealth, alpha));
    }
}

// The mark for anything that can kill you: a pulsing red halo around the element (a circle
// of radius r at c) and a red "!" badge on its top-right.
void DangerMark(ImDrawList* dl, ImVec2 c, float r, float alpha, float S) {
    float pulse = Pulse(6);
    dl->AddCircle(c, r + (2.5f + 2.0f * pulse) * S, Col(kDanger, alpha * (0.45f + 0.55f * pulse)), 40, 2.0f * S);
    ImVec2 bc(c.x + r * 0.72f, c.y - r * 0.72f);
    float br = std::max(5.5f * S, r * 0.38f);
    dl->AddCircleFilled(bc, br, Col(kDanger, alpha), 20);
    ImFont* bf = HudFonts().label;
    float fs = bf->FontSize * std::min(1.0f, br / (7 * S));
    ImVec2 ts = bf->CalcTextSizeA(fs, FLT_MAX, 0, "!");
    dl->AddText(bf, fs, ImVec2(std::round(bc.x - ts.x / 2), CentredTextY(bf, fs, bc.y)), Col(kWhite, alpha), "!");
}

// ---------------------------------------------------------------------------------------
// Needs: urgency drives colour and emphasis.

struct Need {
    const char* glyph;
    float frac;      // ring fill
    Rgb color;
    float emphasis;  // 0 = calm (dimmed), 1 = needs attention
    float alpha;     // presence (conditional needs fade in/out)
    bool hurting = false;  // the game says it's doing damage (starvation, dehydration, suffocation)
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




// --- Hotbar: ten slots across the top-left corner ------------------------------------------
void DrawHotbar(ImDrawList* dl, const state::Player& p, float A, float S, float dt) {
    bool any = false;
    for (const state::HotbarSlot& slot : p.hotbar) any |= slot.used;
    g.hotbar.Update(any, dt);
    float HA = A * g.hotbar.alpha;
    if (HA < 0.01f) return;

    const fonts::Set& f = HudFonts();
    const float size = 50 * S, gap = 6 * S, r = 8 * S;
    const float x0 = std::round(24 * S), y0 = std::round(24 * S);  // top-left corner

    for (int i = 0; i < state::kHotbarSlots; ++i) {
        const state::HotbarSlot& slot = p.hotbar[i];
        g.equipped[i].Update(slot.used && slot.equipped, dt);
        float eq = g.equipped[i].alpha;
        float x = x0 + i * (size + gap), y = y0 + 4 * S * eq;  // the item in hand drops a little
        ImVec2 a(x, y), b(x + size, y + size);

        dl->AddRectFilled(a, b, Col(Mix(kPanel, kXp, 0.12f * eq), (slot.used ? 0.66f : 0.38f) * HA), r);
        dl->AddRect(a, b, Col(kWhite, 0.10f * HA * (1 - eq)), r, 0, 1.0f * S);
        if (eq > 0.01f) dl->AddRect(a, b, Col(kXp, 0.95f * HA * eq), r, 0, 2.0f * S);

        if (slot.used) {
            bool broken = slot.durability == 0;
            float pad = 6 * S;
            ImU32 tint = broken ? Col({1.0f, 0.45f, 0.45f}, 0.6f * HA) : Col(kWhite, HA);
            GameIcon(dl, slot.icon, slot.name, ImVec2(a.x + pad, a.y + pad), ImVec2(b.x - pad, b.y - pad), tint, HA);

            if (slot.maxQuantity > 1) {
                char q[16];
                snprintf(q, sizeof(q), "%d", slot.quantity);
                ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, q);
                ShadowText(dl, f.label, ImVec2(b.x - 5 * S - ts.x, b.y - 3 * S - ts.y), Col(kWhite, 0.95f * HA), HA, q);
            }
            if (slot.durability >= 0) {
                float bw = size - 14 * S, bh = 3 * S;
                ImVec2 ba(a.x + 7 * S, b.y - 6 * S - bh);
                dl->AddRectFilled(ba, ImVec2(ba.x + bw, ba.y + bh), Col({0, 0, 0}, 0.55f * HA), bh / 2);
                if (slot.durability > 0.005f)
                    dl->AddRectFilled(ba, ImVec2(ba.x + std::max(bh, bw * slot.durability), ba.y + bh),
                                      Col(DurabilityColor(slot.durability), 0.95f * HA), bh / 2);
            }
            // Can't be used yet: a veil that drains, and the seconds. Edged if it was asked for meanwhile.
            if (slot.wait > 0) {
                const float left = slot.waitTotal > 0 ? std::clamp(slot.wait / slot.waitTotal, 0.0f, 1.0f) : 1.0f;
                dl->PushClipRect(ImVec2(a.x, b.y - size * left), b, true);
                dl->AddRectFilled(a, b, Col({0, 0, 0}, 0.62f * HA), r);
                dl->PopClipRect();
                if (slot.wanted) dl->AddRect(a, b, Col(kXp, (0.5f + 0.4f * Pulse(4)) * HA), r, 0, 2.0f * S);
                char t[16];
                snprintf(t, sizeof(t), "%d", int(std::ceil(slot.wait)));
                const ImVec2 ts = f.text->CalcTextSizeA(f.text->FontSize, FLT_MAX, 0, t);
                ShadowText(dl, f.text, ImVec2((a.x + b.x - ts.x) / 2, (a.y + b.y - ts.y) / 2), Col(kWhite, HA), HA, t);
            }
        }

        char key[4];
        snprintf(key, sizeof(key), "%d", (i + 1) % 10);
        ShadowText(dl, f.label, ImVec2(a.x + 5 * S, a.y + 2 * S), Col(kWhite, (slot.used ? 0.55f : 0.35f) * HA), HA,
                   key);
    }
}


// --- Buffs and debuffs: tiles in the bottom-left corner, timers on top, rows stacking up -
void DrawBuffs(ImDrawList* dl, const state::Player& p, float A, float S, ImVec2 screen, float dt) {
    // Fade-in per buff, keyed by name and icon; forget the ones that ended.
    std::unordered_map<std::string, float> ages;
    auto key = [](const state::Buff& b) { return b.name + "#" + std::to_string(reinterpret_cast<uintptr_t>(b.icon)); };
    for (const state::Buff& b : p.buffs) {
        auto it = g.buffAge.find(key(b));
        ages[key(b)] = (it == g.buffAge.end() ? 0.0f : it->second) + dt;
    }
    g.buffAge.swap(ages);
    if (p.buffs.empty()) return;

    const fonts::Set& f = HudFonts();
    const float size = 40 * S, gap = 8 * S, r = 7 * S, rowH = size + 26 * S;
    const int perRow = 6;
    const float left = 28 * S, bottom = screen.y - 24 * S;  // same bottom edge as the vitals capsule

    for (size_t i = 0; i < p.buffs.size(); ++i) {
        const state::Buff& b = p.buffs[i];
        float appear = std::clamp(g.buffAge[key(b)] / 0.25f, 0.0f, 1.0f);
        float BA = A * appear;
        if (b.remaining >= 0 && b.remaining < 10) BA *= 0.55f + 0.45f * Pulse(6);  // about to run out
        int col = int(i) % perRow, row = int(i) / perRow;
        float x = left + col * (size + gap), y = bottom - size - row * rowH;  // timer sits above the tile
        ImVec2 a(x, y), c(x + size, y + size);

        Rgb tint = kWhite;
        if ((b.color >> 24) != 0)
            tint = {((b.color >> 16) & 0xFF) / 255.0f, ((b.color >> 8) & 0xFF) / 255.0f, (b.color & 0xFF) / 255.0f};
        dl->AddRectFilled(a, c, Col(Mix(kPanel, tint, 0.15f), 0.70f * BA), r);
        dl->AddRect(a, c, Col(tint, 0.55f * BA), r, 0, 1.0f * S);
        float pad = 5 * S;
        GameIcon(dl, b.icon, b.name, ImVec2(a.x + pad, a.y + pad), ImVec2(c.x - pad, c.y - pad), Col(kWhite, BA), BA);

        if (b.duration > 0 && b.remaining >= 0) {  // what's left, along the bottom edge
            float frac = std::clamp(b.remaining / b.duration, 0.0f, 1.0f), bh = 3 * S;
            ImVec2 ba(a.x + 5 * S, c.y - 4 * S - bh);
            float bw = size - 10 * S;
            dl->AddRectFilled(ba, ImVec2(ba.x + bw, ba.y + bh), Col({0, 0, 0}, 0.5f * BA), bh / 2);
            if (frac > 0.005f)
                dl->AddRectFilled(ba, ImVec2(ba.x + std::max(bh, bw * frac), ba.y + bh), Col(tint, 0.95f * BA), bh / 2);
        }
        if (b.stacks > 1) {
            char st[16];
            snprintf(st, sizeof(st), "\xC3\x97%d", b.stacks);
            ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, st);
            ShadowText(dl, f.label, ImVec2(c.x - ts.x - 2 * S, a.y), Col(kWhite, 0.95f * BA), BA, st);
        }
        if (b.remaining >= 0) {
            char t[16];
            FormatRemaining(t, sizeof(t), b.remaining);
            ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, t);
            ShadowText(dl, f.label, ImVec2(x + (size - ts.x) / 2, a.y - ts.y - 2 * S), Col(kWhite, 0.9f * BA), BA, t);
        }
    }
}

// --- Item log: what went in and out of the inventory, next to the crosshair ---------------
void DrawItemLog(ImDrawList* dl, const state::Player& p, float A, float S, ImVec2 screen, float dt) {
    std::unordered_map<double, float> ages;
    for (const state::ItemNotice& n : p.itemLog) {
        auto it = g.noticeAge.find(n.started);
        ages[n.started] = (it == g.noticeAge.end() ? 0.0f : it->second) + dt;
    }
    g.noticeAge.swap(ages);
    if (p.itemLog.empty()) return;

    const fonts::Set& f = HudFonts();
    const float rowH = 32 * S, gap = 5 * S, icon = 24 * S, padX = 10 * S, r = rowH / 2;
    // Just above-right of the crosshair, newest nearest to it, so gathering reads at a glance
    // (the info hint card sits below the crosshair).
    const float left = std::round(screen.x / 2 + 48 * S);
    float bottom = std::round(screen.y / 2 - 14 * S);
    const size_t shown = std::min<size_t>(p.itemLog.size(), 5);

    for (size_t k = 0; k < shown; ++k) {
        const state::ItemNotice& n = p.itemLog[p.itemLog.size() - 1 - k];  // newest first, stacking up
        float age = g.noticeAge[n.started];
        float in = std::clamp(age / 0.2f, 0.0f, 1.0f);
        float out = std::clamp(n.remaining / 0.6f, 0.0f, 1.0f);
        float NA = A * std::min(in, out);
        if (NA < 0.01f) continue;

        // "+12 Stone" for additions, "-3 Stone" for removals.
        char amount[32];
        Rgb accent = n.quantity < 0 ? kWarn : kGood;
        snprintf(amount, sizeof(amount), "%+d", n.quantity);
        ImVec2 as = f.text->CalcTextSizeA(f.text->FontSize, FLT_MAX, 0, amount);
        ImVec2 ns = f.text->CalcTextSizeA(f.text->FontSize, FLT_MAX, 0, n.item.c_str());
        float w = padX + icon + 8 * S + as.x + 6 * S + ns.x + padX + 4 * S;
        float slide = (1 - in) * -16 * S;  // slides in from the crosshair side
        ImVec2 a(left + slide, bottom - rowH), b(left + w + slide, bottom);

        dl->AddRectFilled(a, b, Col(Mix(kPanel, accent, 0.10f), 0.70f * NA), r);
        dl->AddRect(a, b, Col(accent, 0.35f * NA), r, 0, 1.0f * S);
        float x = a.x + padX, cy = (a.y + b.y) / 2;
        GameIcon(dl, n.icon, n.item, ImVec2(x, cy - icon / 2), ImVec2(x + icon, cy + icon / 2), Col(kWhite, NA), NA);
        x += icon + 8 * S;
        ShadowText(dl, f.text, ImVec2(x, CentredTextY(f.text, cy)), Col(accent, NA), NA, amount);
        x += as.x + 6 * S;
        ShadowText(dl, f.text, ImVec2(x, CentredTextY(f.text, cy)), Col(kWhite, 0.92f * NA), NA, n.item.c_str());
        bottom -= (rowH + gap) * std::min(in, out);  // rows ease in and close up as they go
    }
}

// --- The game's messages: a quiet list under the hotbar; real danger as a banner ----------
bool HasFold(const std::string& s, const char* needle) {
    const size_t n = strlen(needle);
    for (size_t i = 0; i + n <= s.size(); ++i) {
        size_t k = 0;
        while (k < n && std::tolower(static_cast<unsigned char>(s[i + k])) == needle[k]) ++k;
        if (k == n) return true;
    }
    return false;
}

// "You're cold", "You are now Freezing" and so on: the status pills and rings already show them.
bool IsCondition(const std::string& s) {
    for (const char* w : {"you're cold", "you're hot", "you are cold", "you are hot", "freezing", "hungry",
                          "thirsty", "starving", "dehydrat", "injured", "overheat", "encumbered", "too heavy", "hypotherm",
                          "hypertherm", "vitamin", "you're wet", "you are wet"})
        if (HasFold(s, w)) return true;
    return false;
}

bool IsDanger(const std::string& s) {
    for (const char* w : {"attack", "sinking", "sunk", "destroyed", "was killed", "were killed", "has died", "under fire",
                          "raided", "taking damage", "boarded"})
        if (HasFold(s, w)) return true;
    return false;
}

std::string OneLine(std::string s) {
    for (char& ch : s)
        if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

// Cut to fit `maxW`, with an ellipsis.
std::string Fit(ImFont* font, std::string s, float maxW) {
    auto w = [&](const std::string& t) { return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, t.c_str()).x; };
    if (w(s) <= maxW) return s;
    while (!s.empty() && w(s + "\xE2\x80\xA6") > maxW) {
        s.pop_back();
        while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();  // whole UTF-8 characters
    }
    return s + "\xE2\x80\xA6";
}

void TakeNotices(const state::Player& p, float dt) {
    for (NoticeRow& r : g_notices) r.age += dt;
    std::unordered_set<std::string> present;
    for (const state::HudNotice& n : p.notices) {
        const std::string key = std::to_string(n.started) + "|" + n.text;
        present.insert(key);
        if (!g_noticeSeen.insert(key).second) continue;
        const std::string text = OneLine(n.text);
        if (text.empty() || IsCondition(text)) continue;

        // The same message again while it's still up: keep the one row, and keep it up.
        auto same = std::find_if(g_notices.begin(), g_notices.end(), [&](const NoticeRow& r) { return r.text == text; });
        if (same != g_notices.end()) {
            same->age = std::min(same->age, 0.3f);
            continue;
        }

        // Skills learned in a row go on one line.
        const char* kSkill = "Learned Skill:";
        if (text.rfind(kSkill, 0) == 0) {
            std::string name = OneLine(text.substr(strlen(kSkill)));
            name.erase(0, name.find_first_not_of(' '));
            auto open = std::find_if(g_notices.begin(), g_notices.end(), [](const NoticeRow& r) { return !r.skills.empty() && r.age < 5; });
            if (open == g_notices.end()) {
                NoticeRow r;
                r.text = text;
                r.glyph = icons::kSparkles;
                r.icon = n.icon;
                r.accent = kGold;
                g_notices.push_back(std::move(r));
                open = g_notices.end() - 1;
            }
            open->skills.push_back(name);
            open->age = std::min(open->age, 0.3f);
            if (open->skills.size() == 1) {
                open->title = "Learned a skill";
                open->detail = name;
            } else {
                open->title = "Learned " + std::to_string(open->skills.size()) + " skills";
                open->detail.clear();
                for (const std::string& k : open->skills) open->detail += (open->detail.empty() ? "" : " \xC2\xB7 ") + k;
            }
            continue;
        }

        NoticeRow r;
        r.text = text;
        r.icon = n.icon;
        r.danger = IsDanger(text);
        // "Title: detail" when the game writes it so; otherwise one line.
        const size_t colon = text.find(": ");
        if (colon != std::string::npos && colon < 32) {
            r.title = text.substr(0, colon);
            r.detail = text.substr(colon + 2);
        } else {
            r.title = text;
        }
        if (r.danger) {
            r.glyph = icons::kShip;
            r.accent = kDanger;
        } else if (HasFold(text, "level")) {
            r.glyph = icons::kTrendingUp;
            r.accent = kXp;
        } else if (HasFold(text, "crew") || HasFold(text, "hired") || HasFold(text, "joined")) {
            r.glyph = icons::kUsers;
            r.accent = kGood;
        } else if (HasFold(text, "discover")) {
            r.glyph = icons::kMapPin;
            r.accent = kGold;
        } else {
            r.glyph = icons::kMessage;
            r.accent = (n.color >> 24) ? Mix(FromArgb(n.color), kWhite, 0.35f) : kWhite;
        }
        g_notices.push_back(std::move(r));
    }
    // Forget the game's entries it has dropped, and our rows that have run their time.
    for (auto it = g_noticeSeen.begin(); it != g_noticeSeen.end();) it = present.count(*it) ? std::next(it) : g_noticeSeen.erase(it);
    constexpr float kShown = 7.0f;
    std::erase_if(g_notices, [](const NoticeRow& r) { return r.age > kShown; });
    while (g_notices.size() > 12) g_notices.erase(g_notices.begin());
}

void DrawNotices(ImDrawList* dl, const state::Player& p, float A, float S, ImVec2 screen, float dt) {
    TakeNotices(p, dt);
    if (g_notices.empty()) return;
    const fonts::Set& f = HudFonts();
    constexpr float kShown = 7.0f;
    auto alpha = [&](const NoticeRow& r) {
        return A * std::min(std::clamp(r.age / 0.2f, 0.0f, 1.0f), std::clamp((kShown - r.age) / 0.6f, 0.0f, 1.0f));
    };
    auto width = [](ImFont* font, const std::string& t) { return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, t.c_str()).x; };

    // The list: newest on top, under the hotbar, at most five.
    const float rowH = 34 * S, icon = 20 * S, padX = 11 * S, gap = 6 * S, maxW = std::max(320 * S, screen.x * 0.42f);
    float y = std::round(92 * S);
    int shown = 0;
    for (auto it = g_notices.rbegin(); it != g_notices.rend() && shown < 5; ++it) {
        const NoticeRow& r = *it;
        if (r.danger) continue;
        const float NA = alpha(r) * (1.0f - 0.12f * float(shown));  // older ones a little dimmer
        if (NA < 0.01f) continue;
        ++shown;
        const float in = std::clamp(r.age / 0.2f, 0.0f, 1.0f);
        const std::string title = Fit(f.text, r.title + (r.detail.empty() ? "" : ":"), maxW * 0.6f);
        const float titleW = width(f.text, title);
        const float room = maxW - (padX + icon + 9 * S + titleW + 8 * S + padX);
        const std::string detail = r.detail.empty() ? std::string() : Fit(f.label, r.detail, std::max(room, 40 * S));
        const float w = padX + icon + 9 * S + titleW + (detail.empty() ? 0 : 8 * S + width(f.label, detail)) + padX;
        const float slide = (1 - in) * -16 * S;
        const ImVec2 a(std::round(28 * S + slide), y), b(a.x + w, y + rowH);
        dl->AddRectFilled(a, b, Col(kPanel, 0.62f * NA), rowH / 2);
        float x = a.x + padX, cy = (a.y + b.y) / 2;
        if (r.icon)
            GameIcon(dl, r.icon, r.title, ImVec2(x - 2 * S, cy - icon / 2 - 2 * S), ImVec2(x + icon + 2 * S, cy + icon / 2 + 2 * S),
                     Col(kWhite, NA), NA);
        else
            Icon(dl, r.glyph, ImVec2(x + icon / 2, cy), icon, Col(r.accent, NA));
        x += icon + 9 * S;
        ShadowText(dl, f.text, ImVec2(x, CentredTextY(f.text, cy)), Col(kWhite, 0.95f * NA), NA, title.c_str());
        x += titleW + 8 * S;
        if (!detail.empty()) ShadowText(dl, f.label, ImVec2(x, CentredTextY(f.label, cy)), Col(kWhite, 0.62f * NA), NA, detail.c_str());
        y += (rowH + gap) * in;  // rows ease in
    }

    // Danger: the newest one as a banner above the crosshair.
    for (auto it = g_notices.rbegin(); it != g_notices.rend(); ++it) {
        const NoticeRow& r = *it;
        if (!r.danger) continue;
        const float NA = alpha(r);
        if (NA < 0.01f) break;
        const std::string title = Fit(f.text, r.title, screen.x * 0.5f), detail = Fit(f.label, r.detail, screen.x * 0.5f);
        const float h = (detail.empty() ? 44 : 56) * S, glyph = 26 * S;
        const float w = 20 * S + glyph + 12 * S + std::max(width(f.text, title), width(f.label, detail)) + 26 * S;
        const ImVec2 a(std::round(screen.x / 2 - w / 2), std::round(screen.y * 0.26f)), b(a.x + w, a.y + h);
        dl->AddRectFilled(a, b, Col(Mix(kPanel, kDanger, 0.25f), 0.80f * NA), h / 2);
        dl->AddRect(a, b, Col(kDanger, (0.55f + 0.35f * Pulse(4)) * NA), h / 2, 0, 1.5f * S);
        Icon(dl, r.glyph, ImVec2(a.x + 20 * S + glyph / 2, (a.y + b.y) / 2), glyph, Col(kDanger, NA));
        const float x = a.x + 20 * S + glyph + 12 * S;
        if (detail.empty()) {
            ShadowText(dl, f.text, ImVec2(x, CentredTextY(f.text, (a.y + b.y) / 2)), Col(kWhite, NA), NA, title.c_str());
        } else {
            ShadowText(dl, f.text, ImVec2(x, CentredTextY(f.text, a.y + h * 0.36f)), Col(kWhite, NA), NA, title.c_str());
            ShadowText(dl, f.label, ImVec2(x, CentredTextY(f.label, a.y + h * 0.68f)), Col(kWhite, 0.7f * NA), NA, detail.c_str());
        }
        break;
    }
}

// --- Single-row layout: everything about you in one capsule along the bottom centre -----
//
//   B ━ | (🍗) (💧) |  ♥♥♥♥♥♥♥♡♡♡  ━━━━  | ❄ 💧64% ⚔      (hearts at the screen centre)
//
// Groups appear only when they have something in them; every item's width follows its
// fade so the row re-centres smoothly. Full health and full stamina fold away too, so with
// nothing to report the whole capsule fades out.
void DrawSingleRow(ImDrawList* dl, const state::Player& p, float A, float S, ImVec2 screen, float dt) {
    const fonts::Set& f = HudFonts();
    using SS = state::StatusState;
    struct Item {
        int group;
        float w, alpha;
        std::function<void(float x, float cy, float a)> draw;
    };
    std::vector<Item> items;
    const float iconS = 18 * S;

    // Group 0: vitals.
    // Health as a row of hearts, stamina as a bare bar. Low health pulses the hearts.
    float health = Frac(p, Health), stamina = Frac(p, Stamina);
    const float usableH = p.usable[0], usableS = p.usable[1];
    {
        const int count = 10;
        const float hs = 15 * S, hg = 3 * S;
        float pulse = health < 0.3f ? 0.6f + 0.4f * Pulse(health < 0.15f ? 9.0f : 5.0f) : 1.0f;
        items.push_back({0, count * hs + (count - 1) * hg, std::max(g.healthFade.alpha, 0.0f), [=](float x, float cy, float a) {
                             Hearts(dl, x, cy, count, hs, hg, g.health, a * pulse, S, usableH);
                         }});
    }
    {
        const float bw = 100 * S, bh = 8 * S;  // same height as health
        Rgb c = stamina < 0.2f ? Mix(kStamina, kDanger, Pulse(6)) : kStamina;
        items.push_back({0, bw, std::max(g.staminaFade.alpha, 0.0f), [=](float x, float cy, float a) {
                             Bar(dl, ImVec2(x, cy - bh / 2), ImVec2(bw, bh), g.stamina, c, a, usableS, S);
                         }});
    }

    // Group 1: needs, as small rings, only when actionable.
    {
        Need needs[] = {
            DepletingNeed(icons::kDrumstick, Frac(p, Food), kFood),
            DepletingNeed(icons::kDroplet, Frac(p, Water), kWater),
            WeightNeed(Frac(p, Weight)),
            DepletingNeed(icons::kWind, Frac(p, Oxygen), kOxygen),
            {icons::kMoon, Frac(p, Torpidity), kTorpor, 1, 1},
        };
        const Presence* pres[] = {&g.food, &g.water, &g.weight, &g.oxygen, &g.torpor};
        bool hurting[] = {p.In(SS::Starvation), p.In(SS::Dehydration), false, p.In(SS::Suffocation), false};
        const float r = 13 * S;
        for (int i = 0; i < 5; ++i) {
            Need n = needs[i];
            bool hurt = hurting[i];
            items.push_back({1, 2 * r, pres[i]->alpha, [=](float x, float cy, float a) {
                                 float na = a * (0.6f + 0.4f * n.emphasis);
                                 Ring(dl, ImVec2(x + r, cy), r, n.frac, n.glyph, n.color, na, S * 0.7f);
                                 if (hurt) DangerMark(dl, ImVec2(x + r, cy), r, a, S);
                             }});
        }
    }

    // Group 2: vitamins, only the flagged ones: their food group's icon and a short bar.
    for (int v = 0; v < 4; ++v) {
        bool lowest = p.In(state::VitaminState(v, 0)), low = p.In(state::VitaminState(v, 1));
        bool high = p.In(state::VitaminState(v, 2)), highest = p.In(state::VitaminState(v, 3));
        g.vitaminFlag[v].Update(lowest || low || high || highest, dt);
        Rgb c = lowest || highest ? kDanger : Mix(kVitamin[v], kWarn, 0.7f);
        float frac = Frac(p, VitaminA + v);
        const char* glyph = kVitaminGlyphs[v];
        const float bw = 34 * S, bh = 5 * S, lw = iconS + 6 * S;
        bool deadly = lowest || highest;
        // A bare icon, like the statuses beside it; the state is the bar's outline.
        items.push_back({2, lw + bw, g.vitaminFlag[v].alpha, [=](float x, float cy, float a) {
                             ImVec2 ic(x + iconS / 2, cy);
                             Icon(dl, glyph, ic, iconS, Col(kVitamin[v], a));
                             if (deadly) DangerMark(dl, ic, iconS / 2 + 2 * S, a, S);
                             ImVec2 b0(x + lw, std::round(cy - bh / 2)), b1(x + lw + bw, b0.y + bh);
                             dl->AddRectFilled(b0, b1, Col({0, 0, 0}, 0.45f * a), bh / 2);
                             if (frac > 0.002f)
                                 dl->AddRectFilled(b0, ImVec2(b0.x + std::max(bh, bw * frac), b1.y), Col(kVitamin[v], a),
                                                   bh / 2);
                             dl->AddRect(ImVec2(b0.x - 2 * S, b0.y - 2 * S), ImVec2(b1.x + 2 * S, b1.y + 2 * S), Col(c, a),
                                         bh / 2 + 2 * S, 0, 1.5f * S);
                         }});
    }

    // Group 3: statuses, as bare icons (with a short label for wet and level-ups).
    {
        bool freezing = p.In(SS::Hypothermia), overheating = p.In(SS::Hyperthermia);
        char levelLabel[16] = "", wetLabel[16];
        if (p.levelUpsAvailable > 1) snprintf(levelLabel, sizeof(levelLabel), "\xC3\x97%d", p.levelUpsAvailable);
        snprintf(wetLabel, sizeof(wetLabel), "%.0f%%", std::clamp(p.wetness, 0.0f, 1.0f) * 100);
        struct St {
            Presence& anim;
            bool active;
            const char* glyph;
            std::string label;
            Rgb color;
            bool severe;
        } sts[] = {
            {g.levelUp, p.levelUpsAvailable > 0, icons::kSparkles, levelLabel, kGold, false},
            {g.freezing, freezing, icons::kSnowflake, "", kCold, true},
            {g.cold, p.In(SS::Cold) && !freezing, icons::kThermoCold, "", kCold, false},
            {g.overheating, overheating, icons::kFlame, "", kHot, true},
            {g.hot, p.In(SS::Hot) && !overheating, icons::kThermoHot, "", kHot, false},
            {g.wet, p.wetness > 0.02f, icons::kDroplets, wetLabel, kWater, false},
            {g.injured, p.In(SS::Injured), icons::kBone, "", kWarn, false},  // broken bone: can't run
            {g.combat, p.In(SS::CombatState), icons::kSwords, "", kCombat, false},
            {g.indoors, p.indoors, icons::kHouse, "", kWeight, false},
        };
        for (St& st : sts) {
            st.anim.Update(st.active, dt);
            ImVec2 ts = st.label.empty() ? ImVec2(0, 0) : f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, st.label.c_str());
            const float sr = 13 * S;  // deadly statuses are drawn as a ring, like the needs
            float w = st.severe ? 2 * sr : iconS + (st.label.empty() ? 0 : 4 * S + ts.x);
            const char* glyph = st.glyph;
            std::string label = st.label;
            Rgb c = st.color;
            bool severe = st.severe;
            items.push_back({3, w, st.anim.alpha, [=, &f](float x, float cy, float a) {
                                 if (severe) {
                                     ImVec2 rc(x + sr, cy);
                                     dl->AddCircleFilled(rc, sr, Col({0.04f, 0.05f, 0.07f}, 0.55f * a), 32);
                                     Icon(dl, glyph, rc, 14 * S, Col(Mix(c, kWhite, 0.3f), a));
                                     DangerMark(dl, rc, sr, a, S);
                                     return;
                                 }
                                 Icon(dl, glyph, ImVec2(x + iconS / 2, cy), iconS, Col(c, a));
                                 if (!label.empty())
                                     ShadowText(dl, f.label, ImVec2(x + iconS + 4 * S, CentredTextY(f.label, cy)),
                                                Col(kWhite, 0.9f * a), a, label.c_str());
                             }});
        }
    }

    // Group 4: what's being crafted or repaired: its icon, a progress bar, how many are left.
    {
        const state::CraftJob job = g.craftJob;
        char left[16] = "";
        if (g.craftCount > 1) snprintf(left, sizeof(left), "\xC3\x97%d", g.craftCount);
        std::string label = left;
        const float is = 26 * S, bw = 40 * S, bh = 5 * S, gapW = 6 * S;
        float w = is + gapW + bw;
        if (job.repair) w += gapW + iconS;
        if (!label.empty()) w += gapW + f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, label.c_str()).x;
        items.push_back({4, w, g.crafting.alpha, [=, &f](float x, float cy, float a) {
                             GameIcon(dl, job.icon, job.name, ImVec2(x, cy - is / 2), ImVec2(x + is, cy + is / 2), Col(kWhite, a), a);
                             x += is + gapW;
                             ImVec2 b0(x, std::round(cy - bh / 2)), b1(x + bw, b0.y + bh);
                             dl->AddRectFilled(b0, b1, Col({0, 0, 0}, 0.45f * a), bh / 2);
                             dl->AddRectFilled(b0, b1, Col(kWhite, 0.10f * a), bh / 2);
                             if (job.progress > 0.002f)
                                 dl->AddRectFilled(b0, ImVec2(b0.x + std::max(bh, bw * job.progress), b1.y), Col(kXp, a), bh / 2);
                             x += bw + gapW;
                             if (job.repair) {
                                 Icon(dl, icons::kHammer, ImVec2(x + iconS / 2, cy), iconS, Col(kGold, a));
                                 x += iconS + gapW;
                             }
                             if (!label.empty())
                                 ShadowText(dl, f.label, ImVec2(x, CentredTextY(f.label, cy)), Col(kWhite, 0.9f * a), a, label.c_str());
                         }});
    }

    // Three sections: needs and vitamins on the left, vitals in the middle with the health
    // bar pinned to the screen centre, statuses and crafting on the right. Sections and the sub-groups
    // inside them are split by hairlines; empty ones fold away.
    const float gap = 10 * S, sepW = 22 * S;
    std::vector<const Item*> left, centre, right;
    for (int grp : {2, 1})  // vitamins, then needs (nearest the bars)
        for (const Item& it : items)
            if (it.group == grp) left.push_back(&it);
    for (const Item& it : items) {
        if (it.group == 0) centre.push_back(&it);
        if (it.group >= 3) right.push_back(&it);
    }
    auto presence = [](const std::vector<const Item*>& seq) {
        float a = 0;
        for (const Item* it : seq) a = std::max(a, it->alpha);
        return a;
    };
    // Walks a section: calls `place(item, x)` for each shown item and `sep(x, w)` for each
    // hairline between sub-groups; returns the section's width.
    auto walk = [&](const std::vector<const Item*>& seq, float x0, auto&& place, auto&& sep) {
        float x = x0;
        int lastGroup = -1;
        for (const Item* it : seq) {
            if (it->alpha < 0.01f) continue;
            if (lastGroup >= 0 && it->group != lastGroup) {
                float sw = sepW * it->alpha;
                sep(x, sw);
                x += sw;
            } else if (lastGroup >= 0) {
                x += gap * it->alpha;
            }
            place(it, x);
            x += it->w * it->alpha;
            lastGroup = it->group;
        }
        return x - x0;
    };
    auto none = [](auto&&...) {};
    float leftW = walk(left, 0, none, none), centreW = walk(centre, 0, none, none), rightW = walk(right, 0, none, none);
    // One hairline between each pair of neighbouring sections that both show: left|middle and
    // middle|right, or left|right when the middle is empty. A lone section gets none.
    const float pl = presence(left), pc = presence(centre), pr = presence(right);
    const float leftSepA = std::min(pl, std::max(pc, pr)), rightSepA = std::min(pr, pc);
    float leftSep = sepW * leftSepA, rightSep = sepW * rightSepA;

    // The middle (hearts and stamina, whichever show) is centred on the screen; needs grow
    // to its left, statuses to its right. With the middle empty, the whole capsule is centred.
    const float centreX = pc > 0.01f
                              ? std::round(screen.x / 2 - centreW / 2)
                              : std::round(screen.x / 2 - (leftW + leftSep + rightSep + rightW) / 2 + leftW + leftSep);
    const float leftX = centreX - leftSep - leftW, rightX = centreX + centreW + rightSep;

    const float capH = 40 * S, padX = 16 * S;
    const float cy = std::round(screen.y - 24 * S - capH / 2);
    // The capsule itself is as present as its most present item: nothing to show, no capsule.
    float capA = A * std::max({presence(left), presence(centre), presence(right)});
    if (capA < 0.01f) return;
    ImVec2 c0(leftX - padX, cy - capH / 2), c1(rightX + rightW + padX, cy + capH / 2);
    dl->AddRectFilled(c0, c1, Col(kPanel, 0.55f * capA), capH / 2);
    dl->AddRect(c0, c1, Col(kWhite, 0.07f * capA), capH / 2, 0, 1.0f * S);

    auto hairline = [&](float x, float w, float alpha) {
        if (alpha < 0.01f) return;
        float sx = std::round(x + w / 2);
        dl->AddLine(ImVec2(sx, cy - 9 * S), ImVec2(sx, cy + 9 * S), Col(kWhite, 0.14f * A * alpha), 1.0f * S);
    };
    auto place = [&](const Item* it, float x) { it->draw(x, cy, A * it->alpha); };
    auto sep = [&](float x, float w) { hairline(x, w, 1); };
    walk(left, leftX, place, sep);
    hairline(centreX - leftSep, leftSep, leftSepA);
    walk(centre, centreX, place, sep);
    hairline(centreX + centreW, rightSep, rightSepA);
    walk(right, rightX, place, sep);
}

}  // namespace

void SetLayout(Layout layout) { g_layout = layout; }

void Draw(const state::Snapshot& s) {
    const fonts::Set& f = HudFonts();
    if (!f.icons) return;
    ImGuiIO& io = ImGui::GetIO();
    float dt = std::clamp(io.DeltaTime, 0.0f, 0.1f);
    const state::Player& p = s.player;

    g.hudAlpha = Approach(g.hudAlpha, s.showHud ? 1.0f : 0.0f, 12.0f, dt);
    if (!p.valid) return;

    float health = Frac(p, Health), stamina = Frac(p, Stamina);
    g.health.Update(health, dt);
    g.stamina.Update(stamina, dt);
    // Full is as full as conditions allow; while they lock a part, the bar stays to show it.
    g.healthFade.Update(health, health >= 0.999f && p.usable[0] >= 0.999f, dt);
    g.staminaFade.Update(stamina, stamina >= 0.999f && p.usable[1] >= 0.999f, dt);
    // Need rings appear only when there's something to do about them.
    using SS = state::StatusState;
    g.food.Update(Frac(p, Food) < 0.5f || p.In(SS::Starvation), dt);
    g.water.Update(Frac(p, Water) < 0.5f || p.In(SS::Dehydration), dt);
    g.weight.Update(Frac(p, Weight) >= 0.75f || p.In(SS::Encumbered), dt);
    g.oxygen.Update(p.current[Oxygen] < p.max[Oxygen] - 0.5f, dt);
    g.torpor.Update(p.current[Torpidity] > 0.5f, dt);

    g.crafting.Update(!p.craftQueue.empty(), dt);
    if (!p.craftQueue.empty()) {
        g.craftJob = p.craftQueue.front();
        g.craftCount = 0;
        for (const state::CraftJob& job : p.craftQueue) g.craftCount += job.count;
    }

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

    // Soft shade along the bottom edge so the HUD reads on bright sand and snow.
    {
        ImU32 clear = Col({0, 0, 0}, 0), dark = Col({0, 0, 0}, 0.34f * A);
        dl->AddRectFilledMultiColor(ImVec2(0, screen.y - 190 * S), screen, clear, clear, dark, dark);
    }

    if (g_layout == Layout::SingleRow) {
        DrawSingleRow(dl, p, A, S, screen, dt);
        DrawHotbar(dl, p, A, S, dt);
        DrawBuffs(dl, p, A, S, screen, dt);
        DrawItemLog(dl, p, A, S, screen, dt);
        DrawNotices(dl, p, A, S, screen, dt);
        return;
    }

    // Layout: hotbar top-left, vitals centred along the bottom, buffs bottom-left, item log
    // bottom-right. The vitals stack upward from the bottom edge.
    const float mid = std::round(screen.x / 2);
    const float barW = 300 * S;
    const float barX = std::round(mid - barW / 2);
    const float iconX = barX - 20 * S;   // centre of the icon column left of the bars
    const float barIcon = 22 * S;        // heart and zap share one size so the column reads evenly
    float y = screen.y - 26 * S;

    // --- Needs row, centred: food, water, weight, [oxygen], [torpor] ----------------------
    const float radius = 19 * S, gap = 10 * S;
    Need needs[] = {
        DepletingNeed(icons::kDrumstick, Frac(p, Food), kFood),
        DepletingNeed(icons::kDroplet, Frac(p, Water), kWater),
        WeightNeed(Frac(p, Weight)),
        DepletingNeed(icons::kWind, Frac(p, Oxygen), kOxygen),
        {icons::kMoon, Frac(p, Torpidity), kTorpor, 1, 1},
    };
    needs[0].alpha = g.food.alpha;
    needs[1].alpha = g.water.alpha;
    needs[2].alpha = g.weight.alpha;
    needs[3].alpha = g.oxygen.alpha;
    needs[4].alpha = g.torpor.alpha;
    needs[0].hurting = p.In(SS::Starvation);
    needs[1].hurting = p.In(SS::Dehydration);
    needs[3].hurting = p.In(SS::Suffocation);

    // Every chip takes its width times its fade, so the row re-centres smoothly.
    float rowW = 0, rowA = 0;
    for (const Need& n : needs) {
        rowW += (2 * radius + gap) * n.alpha;
        rowA = std::max(rowA, n.alpha);
    }
    rowW -= gap * std::min(rowA, 1.0f);
    float cx = std::round(mid - rowW / 2) + radius;
    float cy = y - radius;
    for (const Need& n : needs) {
        if (n.alpha < 0.01f) continue;
        float a = A * n.alpha * (0.55f + 0.45f * n.emphasis);
        Ring(dl, ImVec2(cx, cy), radius, n.frac, n.glyph, n.color, a, S);
        if (n.hurting) DangerMark(dl, ImVec2(cx, cy), radius, A * n.alpha, S);
        cx += (2 * radius + gap) * n.alpha;  // conditional chips slide in/out smoothly
    }

    // With nothing to show, the row folds away and the bars sit at the bottom.
    y -= (2 * radius + 14 * S) * rowA;

    // --- Stamina -------------------------------------------------------------------------
    float stA = A * std::max(g.staminaFade.alpha, 0.0f);
    if (stA > 0.01f) {
        float h = 8 * S;
        Rgb c = stamina < 0.2f ? Mix(kStamina, kDanger, Pulse(6)) : kStamina;
        Icon(dl, icons::kZap, ImVec2(iconX, y - h / 2), barIcon, Col(Mix(c, kWhite, 0.3f), stA));
        Bar(dl, ImVec2(barX, y - h), ImVec2(barW, h), g.stamina, c, stA, p.usable[1], S);
    }
    y -= 8 * S + 16 * S;

    // --- Health --------------------------------------------------------------------------
    {
        float h = 14 * S;
        Rgb c = kHealth;
        float iconA = A;
        if (health < 0.3f) iconA *= 0.6f + 0.4f * Pulse(health < 0.15f ? 9.0f : 5.0f);
        Icon(dl, icons::kHeart, ImVec2(iconX, y - h / 2), barIcon, Col(Mix(c, kWhite, 0.25f), iconA));
        Bar(dl, ImVec2(barX, y - h), ImVec2(barW, h), g.health, c, A, p.usable[0], S);

        char text[32];
        snprintf(text, sizeof(text), "%.0f", std::ceil(p.current[Health]));
        ImVec2 ts = f.text->CalcTextSizeA(f.text->FontSize, FLT_MAX, 0, text);
        ImVec2 tp(barX + barW + 10 * S, CentredTextY(f.text, y - h / 2));
        dl->AddText(f.text, f.text->FontSize, ImVec2(tp.x + 1, tp.y + 1), Col({0, 0, 0}, 0.6f * A), text);
        dl->AddText(f.text, f.text->FontSize, tp, Col(kWhite, 0.92f * A), text);
        y -= h;
    }

    // --- Vitamins: their own card right of the vitals, one bar each ----------------------
    {
        const float rowH = 19 * S, padX = 12 * S, padY = 9 * S, h = 6 * S, w = 130 * S, letterW = 22 * S;
        const float cardW = padX + letterW + w + padX, cardH = padY + 4 * rowH + padY - 4 * S;
        const float x0 = barX + barW + 64 * S, y1 = screen.y - 24 * S, y0 = y1 - cardH;
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + cardW, y1), Col(kPanel, 0.55f * A), 8 * S);
        dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + cardW, y1), Col(kWhite, 0.08f * A), 8 * S, 0, 1.0f * S);
        for (int v = 0; v < 4; ++v) {
            bool lowest = p.In(state::VitaminState(v, 0)), low = p.In(state::VitaminState(v, 1));
            bool high = p.In(state::VitaminState(v, 2)), highest = p.In(state::VitaminState(v, 3));
            Rgb c = lowest || highest ? kDanger : low || high ? Mix(kVitamin[v], kWarn, 0.7f) : kVitamin[v];
            // Quiet while fine; flagged ones light up, the worst ones pulse.
            float a = A * (lowest || highest ? 0.75f + 0.25f * Pulse(5) : low || high ? 1.0f : 0.7f);
            float rowY = y0 + padY + rowH * v + (rowH - 4 * S) / 2;
            Icon(dl, kVitaminGlyphs[v], ImVec2(x0 + padX + 8 * S, rowY), 16 * S, Col(kVitamin[v], a));
            float bx = x0 + padX + letterW;
            ImVec2 b0(bx, std::round(rowY - h / 2)), b1(bx + w, std::round(rowY - h / 2) + h);
            dl->AddRectFilled(b0, b1, Col({0, 0, 0}, 0.45f * a), h / 2);
            dl->AddRectFilled(b0, b1, Col(kWhite, 0.08f * a), h / 2);
            float frac = Frac(p, VitaminA + v);
            // The bar keeps the vitamin's colour; a low or high one gets a warning outline.
            if (frac > 0.002f) dl->AddRectFilled(b0, ImVec2(b0.x + std::max(h, w * frac), b1.y), Col(kVitamin[v], a), h / 2);
            if (low || high || lowest || highest)
                dl->AddRect(ImVec2(b0.x - 2 * S, b0.y - 2 * S), ImVec2(b1.x + 2 * S, b1.y + 2 * S), Col(c, a), h / 2 + 2 * S, 0,
                            1.5f * S);
            if (lowest || highest) DangerMark(dl, ImVec2(x0 + padX + 4 * S, rowY), 7 * S, A, S);
        }
    }

    DrawHotbar(dl, p, A, S, dt);
    DrawBuffs(dl, p, A, S, screen, dt);
    DrawItemLog(dl, p, A, S, screen, dt);
    DrawNotices(dl, p, A, S, screen, dt);

    // --- Status pills, centred above the health bar --------------------------------------
    // Severe temperature states replace the mild ones, so at most one pill per side shows.
    bool freezing = p.In(SS::Hypothermia), overheating = p.In(SS::Hyperthermia);
    char levelLabel[32], wetLabel[32];
    if (p.levelUpsAvailable > 1) snprintf(levelLabel, sizeof(levelLabel), "Level up \xC3\x97%d", p.levelUpsAvailable);
    else snprintf(levelLabel, sizeof(levelLabel), "Level up");
    snprintf(wetLabel, sizeof(wetLabel), "Wet %.0f%%", std::clamp(p.wetness, 0.0f, 1.0f) * 100);
    char craftLabel[96];
    snprintf(craftLabel, sizeof(craftLabel), "%s %.0f%%", g.craftJob.name.c_str(), g.craftJob.progress * 100);
    if (g.craftCount > 1) {
        size_t n = strlen(craftLabel);
        snprintf(craftLabel + n, sizeof(craftLabel) - n, "  \xC3\x97%d", g.craftCount);
    }
    struct PillDef {
        Presence& anim;
        bool active;
        const char* glyph;
        const char* label;
        Rgb color;
        Edge edge;
    } pills[] = {
        // Negative states are icon-only chips (empty label). Needs doing damage have no chip:
        // their ring carries the warning (red halo and "!").
        {g.levelUp, p.levelUpsAvailable > 0, icons::kSparkles, levelLabel, kGold, Edge::Highlight},
        {g.freezing, freezing, icons::kSnowflake, "", kCold, Edge::Severe},
        {g.cold, p.In(SS::Cold) && !freezing, icons::kThermoCold, "", kCold, Edge::Normal},
        {g.overheating, overheating, icons::kFlame, "", kHot, Edge::Severe},
        {g.hot, p.In(SS::Hot) && !overheating, icons::kThermoHot, "", kHot, Edge::Normal},
        {g.wet, p.wetness > 0.02f, icons::kDroplets, wetLabel, kWater, Edge::Normal},
        {g.injured, p.In(SS::Injured), icons::kBone, "", kWarn, Edge::Normal},
        {g.combat, p.In(SS::CombatState), icons::kSwords, "", kCombat, Edge::Normal},
        {g.indoors, p.indoors, icons::kHouse, "Indoors", kWeight, Edge::Normal},
        {g.crafting, !p.craftQueue.empty(), icons::kHammer, craftLabel, kXp, Edge::Normal},
    };
    // Lay the visible pills out in rows no wider than the bars (plus a little), each row
    // centred; widths scale with each pill's fade so neighbours slide smoothly.
    const float pillH = kPillH * S, pillGap = 8 * S, maxRowW = barW + 120 * S;
    struct Placed {
        PillDef* def;
        float w;
    };
    std::vector<std::vector<Placed>> rows(1);
    float rowWidth = 0;
    for (PillDef& d : pills) {
        if (&d.anim != &g.crafting) d.anim.Update(d.active, dt);  // that one: above, for both layouts
        if (d.anim.alpha < 0.01f) continue;
        float w = PillWidth(d.label, S);
        if (!rows.back().empty() && rowWidth + w > maxRowW) {
            rows.emplace_back();
            rowWidth = 0;
        }
        rows.back().push_back({&d, w});
        rowWidth += (w + pillGap) * d.anim.alpha;
    }
    float pillY = y - 14 * S - pillH;
    for (const auto& row : rows) {
        float total = -pillGap;
        for (const Placed& pl : row) total += (pl.w + pillGap) * pl.def->anim.alpha;
        float px = std::round(mid - total / 2);
        for (const Placed& pl : row) {
            Pill(dl, ImVec2(px, pillY), pillH, pl.def->glyph, pl.def->label, pl.def->color, pl.def->edge,
                 A * pl.def->anim.alpha, S);
            if (pl.def->edge == Edge::Severe && !*pl.def->label)
                DangerMark(dl, ImVec2(px + pillH / 2, pillY + pillH / 2), pillH / 2, A * pl.def->anim.alpha, S);
            px += (pl.w + pillGap) * pl.def->anim.alpha;
        }
        pillY -= pillH + 6 * S;
    }
}

}  // namespace af::hud
