#include "crew_mock.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <vector>

#include <imgui.h>

#include "render/creature_tag_view.h"
#include "render/fonts.h"
#include "render/icons.h"
#include "render/screen_kit.h"
#include "render/ui_kit.h"

namespace af::preview {
namespace {

using namespace ui;
namespace ic = af::icons;

struct Item {
    const char *name, *icon;
    int count;
    float dur;  // < 0: none
    const void* key = nullptr;
};

std::vector<Item> g_mine = {
    {"Gold Coin", "Item_GoldCoin_Icon", 340, -1},      {"Cooked Meat", "Item_CookedMeat_Icon", 12, -1},
    {"Oak", "Oak_Icon", 212, -1},                      {"Granite", "Granite_Icon", 87, -1},
    {"Reeds", "Reed_Icon", 140, -1},                   {"Hemp", "Hemp_Icon", 300, -1},
    {"Sword", "Item_Sword_Icon", 1, 0.82f},            {"Flintlock", "Item_Pistol_Icon", 1, 0.55f},
    {"Metal Pick", "Item_ForgedPick_Icon", 1, 0.4f},   {"Waterskin", "Item_WaterskinFull_Icon", 1, 0.8f},
    {"Blackberry", "Blackberry_Icon", 31, -1},         {"Iron", "Iron_Icon", 64, -1},
    {"Leather", "Leather_Icon", 33, -1},               {"Basalt", "Basalt_Icon", 22, -1},
    {"Simple Bullet", "Item_Ammo1_Icon", 47, -1},      {"Ruby", "Ruby_Icon", 3, -1},
};
std::vector<Item> g_hers = {
    {"Oak", "Oak_Icon", 20, -1}, {"Hemp", "Hemp_Icon", 35, -1}, {"Limestone", "Limestone_Icon", 30, -1},
    {"Cooked Meat", "Item_CookedMeat_Icon", 5, -1}, {"Gold Coin", "Item_GoldCoin_Icon", 2, -1},
};
std::vector<Item> g_worn = {
    {"Cloth Hat", "Item_ClothArmorHat_Icon", 1, 0.7f},   {"Cloth Shirt", "Item_ClothArmorChest_Icon", 1, 0.9f},
    {"Cloth Pants", "Item_ClothArmorLegs_Icon", 1, 0.85f}, {"Cloth Boots", "Item_ClothArmorBoots_Icon", 1, 0.35f},
    {"Sword", "Item_Sword_Icon", 1, 0.6f},
};
const char* kWornLabels[] = {"Head", "Body", "Legs", "Feet", "In hand"};

struct Who {
    const char *name, *kind;
    int level;
    float health;                 // share
    const char *doing, *fights;   // "Following you", "fights your target"
    const char* warning;          // or null
};
const Who kMary{"Feared Mary the Wanderer", "Crew", 14, 1.0f, "Following you", "fights your target", nullptr};
const Who kCow{"Bessie", "Cow", 8, 0.82f, "Staying here", "peaceful", "Hungry"};

float S() { return fonts::Get().scale; }
float TW(ImFont* f, const std::string& s) { return f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, s.c_str()).x; }
void Txt(ImDrawList* dl, ImFont* f, float x, float cy, ImU32 c, const std::string& s) { screen_kit::Text(dl, f, x, cy, c, s); }
void ShadowTxt(ImDrawList* dl, ImFont* f, float x, float cy, ImU32 c, const std::string& s) {
    ShadowText(dl, f, ImVec2(x, CentredTextY(f, cy)), c, 1.0f, s.c_str());
}

void Bar(ImDrawList* dl, float x, float y, float w, float h, float frac, Rgb c) {
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), Col(kWhite, 0.10f), h / 2);
    if (frac > 0) dl->AddRectFilled(ImVec2(x, y), ImVec2(x + std::max(h, w * frac), y + h), Col(c, 0.95f), h / 2);
}

// A key cap and what it does, as world_text draws the game's prompts.
float Prompt(ImDrawList* dl, float x, float cy, const char* key, const char* action, bool measure = false) {
    const fonts::Set& f = fonts::Get();
    const float s = S(), kh = 25 * s, kp = 7 * s, gap = 9 * s;
    const float kw = std::max(kh, TW(f.promptKey, key) + 2 * kp);
    const float w = kw + gap + TW(f.prompt, action);
    if (measure) return w;
    const float y = cy - kh / 2;
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + kw, y + kh), Col({0.93f, 0.94f, 0.96f}, 0.95f), 5 * s);
    dl->AddRectFilled(ImVec2(x, y + kh - 2.5f * s), ImVec2(x + kw, y + kh), Col({0.60f, 0.62f, 0.68f}, 0.95f), 5 * s,
                      ImDrawFlags_RoundCornersBottom);
    Txt(dl, f.promptKey, std::round(x + (kw - TW(f.promptKey, key)) / 2), cy - 1.25f * s, Col({0.08f, 0.09f, 0.11f}, 1), key);
    ShadowTxt(dl, f.prompt, x + kw + gap, cy, Col(kWhite, 0.95f), action);
    return w;
}

float LevelChip(ImDrawList* dl, ImFont* f, float x, float cy, const std::string& text, bool measure = false) {
    const float pad = 7 * S(), h = f->FontSize + 4 * S(), w = TW(f, text) + 2 * pad;
    if (measure) return w;
    dl->AddRectFilled(ImVec2(x, cy - h / 2), ImVec2(x + w, cy + h / 2), Col(kXp, 0.18f), h / 2);
    Txt(dl, f, x + pad, cy, Col(kXp, 1), text);
    return w;
}

// A button-like chip; `on` is the chosen one.
float Chip(ImDrawList* dl, ImFont* f, float x, float y, const std::string& label, bool on, const char* icon = nullptr, bool measure = false) {
    const float s = S(), h = std::round(f->FontSize + 14 * s), pad = std::round(f->FontSize * 0.8f), iw = icon ? f->FontSize + 6 * s : 0;
    const float w = TW(f, label) + 2 * pad + iw;
    if (measure) return w;
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), on ? Col(kXp, 0.22f) : Col(kWhite, 0.06f), h / 2);
    if (on) dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), Col(kXp, 0.7f), h / 2, 0, 1.2f * s);
    if (icon) Icon(dl, icon, ImVec2(x + pad + f->FontSize / 2, y + h / 2), f->FontSize, Col(on ? kXp : kWhite, on ? 1 : 0.75f));
    Txt(dl, f, x + pad + iw, y + h / 2, Col(kWhite, on ? 1 : 0.85f), label);
    return w;
}
float ChipH(ImFont* f) { return std::round(f->FontSize + 14 * S()); }

void Slot(ImDrawList* dl, ImVec2 a, ImVec2 b, const Item* it) {
    const float s = S();
    dl->AddRectFilled(a, b, Col(kWhite, it ? 0.07f : 0.035f), 8 * s);
    if (!it) return;
    const float in = (b.x - a.x) * 0.12f;
    GameIcon(dl, it->key, it->name, ImVec2(a.x + in, a.y + in), ImVec2(b.x - in, b.y - in), Col(kWhite, 1), 1);
    const fonts::Set& f = fonts::Get();
    if (it->count > 1) {
        const std::string n = std::to_string(it->count);
        ShadowText(dl, f.label, ImVec2(b.x - 6 * s - TW(f.label, n), b.y - 4 * s - f.label->FontSize), Col(kWhite, 0.95f), 1, n.c_str());
    }
    if (it->dur >= 0) {
        const float y = b.y - 5 * s, x0 = a.x + 6 * s, x1 = b.x - 6 * s;
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(x1, y + 2.5f * s), Col(kWhite, 0.12f), 2 * s);
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(x0 + (x1 - x0) * it->dur, y + 2.5f * s), Col(DurabilityColor(it->dur), 0.95f), 2 * s);
    }
}

void Grid(ImDrawList* dl, float x0, float y0, float x1, float y1, const std::vector<Item>& items) {
    const float s = S(), gap = 6 * s;
    const int cols = std::max(1, int((x1 - x0 + gap) / (62 * s + gap)));
    const float cell = std::floor((x1 - x0 - gap * (cols - 1)) / cols);
    for (int i = 0;; ++i) {
        const float x = x0 + (i % cols) * (cell + gap), y = y0 + (i / cols) * (cell + gap);
        if (y + cell > y1) break;
        Slot(dl, ImVec2(x, y), ImVec2(x + cell, y + cell), i < int(items.size()) ? &items[i] : nullptr);
    }
}

// --- HUD ----------------------------------------------------------------------------------------

void Prompts(ImDrawList* dl, float cx, float cy) {
    const float gap = 26 * S();
    const float w = Prompt(dl, 0, 0, "E", "Open", true) + gap + Prompt(dl, 0, 0, "Hold E", "Orders", true);
    float x = std::round(cx - w / 2);
    x += Prompt(dl, x, cy, "E", "Open") + gap;
    Prompt(dl, x, cy, "Hold E", "Orders");
}

// A: one small card under the crosshair, the prompts under it.
void HudCard(ImDrawList* dl, ImVec2 screen, const Who& w) {
    const screen_kit::Fonts f = screen_kit::ScreenFonts();  // read at a glance, but read: the screens' sizes
    const float s = S(), pad = 16 * s, rowGap = 10 * s;
    ImFont *nameF = f.heading, *lineF = f.label;
    const std::string level = "Lv " + std::to_string(w.level);
    const std::string doing = std::string(w.doing) + " · " + w.fights;
    const float nameW = TW(nameF, w.name) + 10 * s + LevelChip(dl, lineF, 0, 0, level, true) + 24 * s + TW(lineF, w.kind);
    const float lineW = lineF->FontSize + 8 * s + TW(lineF, doing);
    const float warnW = w.warning ? lineF->FontSize + 8 * s + TW(lineF, w.warning) : 0;
    const float cw = std::round(std::max({nameW, lineW, warnW, 240 * s}) + 2 * pad);
    const float nameH = nameF->FontSize, barH = 6 * s, lineH = lineF->FontSize;
    const float ch = std::round(pad + nameH + rowGap + barH + rowGap + lineH + (w.warning ? rowGap + lineH : 0) + pad);
    const float x0 = std::round(screen.x / 2 - cw / 2), y0 = std::round(screen.y / 2 + 56 * s);
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + cw, y0 + ch), Col(kPanel, 0.78f), 12 * s);
    dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + cw, y0 + ch), Col(kWhite, 0.08f), 12 * s, 0, 1 * s);
    float y = y0 + pad, x = x0 + pad;
    Txt(dl, nameF, x, y + nameH / 2, Col(kWhite, 1), w.name);
    LevelChip(dl, lineF, x + TW(nameF, w.name) + 10 * s, y + nameH / 2, level);
    Txt(dl, lineF, x0 + cw - pad - TW(lineF, w.kind), y + nameH / 2, Col(kWhite, 0.55f), w.kind);
    y += nameH + rowGap;
    Bar(dl, x, y, cw - 2 * pad, barH, w.health, kHealth);
    y += barH + rowGap;
    Icon(dl, ic::kFootprints, ImVec2(x + lineH / 2, y + lineH / 2), lineH, Col(kWhite, 0.6f));
    Txt(dl, lineF, x + lineH + 8 * s, y + lineH / 2, Col(kWhite, 0.78f), doing);
    if (w.warning) {
        y += lineH + rowGap;
        Icon(dl, ic::kDrumstick, ImVec2(x + lineH / 2, y + lineH / 2), lineH, Col(kWarn, 1));
        Txt(dl, lineF, x + lineH + 8 * s, y + lineH / 2, Col(kWarn, 1), w.warning);
    }
    Prompts(dl, screen.x / 2, y0 + ch + 24 * s);
}

// B: no box: name, health and what they do over their head, the prompts by the crosshair.
void HudTag(ImDrawList* dl, ImVec2 screen, const Who& w, ImVec2 head) {
    const screen_kit::Fonts f = screen_kit::ScreenFonts();
    const float s = S();
    ImFont *nameF = f.heading, *lineF = f.label;
    const std::string level = "Lv " + std::to_string(w.level);
    const float nameW = TW(nameF, w.name) + 8 * s + LevelChip(dl, lineF, 0, 0, level, true);
    const std::string doing = std::string(w.doing) + " · " + w.fights;
    const float barW = std::round(std::min(nameW, 180 * s)), barH = 6 * s;
    float y = head.y;  // bottom of the tag
    const float lineCy = y - lineF->FontSize / 2;
    if (w.warning) {
        const std::string t = doing + "  ·  ";
        const float tw = TW(lineF, t) + lineF->FontSize + 6 * s + TW(lineF, w.warning);
        float x = std::round(head.x - tw / 2);
        ShadowTxt(dl, lineF, x, lineCy, Col(kWhite, 0.8f), t);
        x += TW(lineF, t);
        Icon(dl, ic::kDrumstick, ImVec2(x + lineF->FontSize / 2, lineCy), lineF->FontSize, Col(kWarn, 1));
        ShadowTxt(dl, lineF, x + lineF->FontSize + 6 * s, lineCy, Col(kWarn, 1), w.warning);
    } else {
        ShadowTxt(dl, lineF, std::round(head.x - TW(lineF, doing) / 2), lineCy, Col(kWhite, 0.8f), doing);
    }
    y -= lineF->FontSize + 7 * s + barH;
    dl->AddRectFilled(ImVec2(head.x - barW / 2 - 1.5f * s, y - 1.5f * s), ImVec2(head.x + barW / 2 + 1.5f * s, y + barH + 1.5f * s),
                      Col(kPanel, 0.55f), barH);
    Bar(dl, std::round(head.x - barW / 2), y, barW, barH, w.health, kHealth);
    y -= 7 * s;
    const float nameCy = y - nameF->FontSize / 2;
    float x = std::round(head.x - nameW / 2);
    ShadowTxt(dl, nameF, x, nameCy, Col(kWhite, 1), w.name);
    LevelChip(dl, lineF, x + TW(nameF, w.name) + 8 * s, nameCy, level);
    Prompts(dl, screen.x / 2, screen.y / 2 + 48 * s);
}

// --- Page ---------------------------------------------------------------------------------------

struct Frame {
    ImVec2 p0, p1;
    float x0, right, y;
};

Frame Panel(ImDrawList* dl, ImVec2 screen, float width, float height) {
    const float s = S(), pad = 22 * s;
    ImVec2 size(std::min(screen.x - 120 * s, width * s), height * s);
    ImVec2 p0(std::round((screen.x - size.x) / 2), std::round(std::max(110 * s, (screen.y - size.y) / 2 + 40 * s)));
    ImVec2 p1(p0.x + size.x, p0.y + size.y);
    dl->AddRectFilled(p0, p1, Col(kPanel, 0.9f), 16 * s);
    dl->AddRect(p0, p1, Col(kWhite, 0.08f), 16 * s, 0, 1 * s);
    return {p0, p1, p0.x + pad, p1.x - pad, p0.y + pad};
}

// Title row: her initial, name, level, what she is; XP on the right. Returns the body's top.
float Header(ImDrawList* dl, const Frame& fr, const std::vector<std::string>& tabs = {}) {
    const screen_kit::Fonts f = screen_kit::ScreenFonts();
    const float s = S(), headH = 56 * s, cy = fr.y + headH / 2;
    const float r = 26 * s;
    dl->AddCircleFilled(ImVec2(fr.x0 + r, cy), r, Col(kXp, 0.16f), 40);
    Txt(dl, f.heading, fr.x0 + r - TW(f.heading, "M") / 2, cy, Col(kXp, 1), "M");
    float x = fr.x0 + 2 * r + 16 * s;
    Txt(dl, f.title, x, cy - 10 * s, Col(kWhite, 1), kMary.name);
    Txt(dl, f.label, x, cy + 17 * s, Col(kWhite, 0.6f), "Crew member · level 14 · following you");
    x += TW(f.title, kMary.name) + 28 * s;
    for (size_t i = 0; i < tabs.size(); ++i) x += Chip(dl, f.text, x, cy - ChipH(f.text) / 2 - 10 * s, tabs[i], i == 0) + 8 * s;
    // XP, and a point to spend
    const float bw = 300 * s, bx = fr.right - bw;
    Txt(dl, f.heading, bx, cy - 12 * s, Col(kWhite, 1), "Level 14");
    const std::string xp = "0.6 / 10 XP";
    Txt(dl, f.label, fr.right - TW(f.label, xp), cy - 12 * s, Col(kWhite, 0.6f), xp);
    Bar(dl, bx, cy + 10 * s, bw, 5 * s, 0.06f, kXp);
    const std::string pts = "1 point to spend";
    const float pw = TW(f.label, pts) + f.label->FontSize + 8 * s;
    Icon(dl, ic::kStar, ImVec2(bx - 24 * s - pw + f.label->FontSize / 2, cy - 12 * s), f.label->FontSize, Col(kGold, 1));
    Txt(dl, f.label, bx - 24 * s - pw + f.label->FontSize + 8 * s, cy - 12 * s, Col(kGold, 1), pts);
    const float y = fr.y + headH + 14 * s;
    dl->AddLine(ImVec2(fr.x0, y), ImVec2(fr.right, y), Col(kWhite, 0.07f), 1 * s);
    return y + 18 * s;
}

void Section(ImDrawList* dl, float x, float y, const char* label) {
    const screen_kit::Fonts f = screen_kit::ScreenFonts();
    Txt(dl, f.label, x, y + f.label->FontSize / 2, Col(kWhite, 0.55f), label);
}

// Label, value right, bar under: returns the height used.
float Meter(ImDrawList* dl, float x, float y, float w, const char* icon, const char* label, const std::string& value, float frac, Rgb c) {
    const screen_kit::Fonts f = screen_kit::ScreenFonts();
    const float s = S(), cy = y + f.text->FontSize / 2;
    Icon(dl, icon, ImVec2(x + f.text->FontSize / 2, cy), f.text->FontSize, Col(c, 1));
    Txt(dl, f.text, x + f.text->FontSize + 10 * s, cy, Col(kWhite, 0.9f), label);
    Txt(dl, f.text, x + w - TW(f.text, value), cy, Col(kWhite, 0.9f), value);
    Bar(dl, x, y + f.text->FontSize + 8 * s, w, 5 * s, frac, c);
    return f.text->FontSize + 8 * s + 5 * s;
}

float Wrapped(ImDrawList* dl, ImFont* font, float x, float y, float w, ImU32 c, const std::string& text) {
    float h = 0;
    for (const std::string& line : screen_kit::Wrap(font, text, w)) {
        Txt(dl, font, x, y + h + font->FontSize / 2, c, line);
        h += font->FontSize + 3 * S();
    }
    return h;
}

// Orders: follow or stay, and how to fight. Returns the height used.
float Orders(ImDrawList* dl, float x, float y, float w, bool explained) {
    const screen_kit::Fonts f = screen_kit::ScreenFonts();
    const float s = S(), y0 = y;
    Section(dl, x, y, "Orders");
    y += f.label->FontSize + 10 * s;
    float cx = x;
    cx += Chip(dl, f.text, cx, y, "Follow me", true, ic::kFootprints) + 8 * s;
    Chip(dl, f.text, cx, y, "Stay here", false, ic::kMapPin);
    y += ChipH(f.text) + 16 * s;
    Section(dl, x, y, "In a fight");
    y += f.label->FontSize + 10 * s;
    struct Stance {
        const char *name, *about;
    };
    const Stance stances[] = {{"Peaceful", "Never fights, not even back"},
                              {"Defends", "Fights back when attacked"},
                              {"Your target", "Fights what you fight"},
                              {"Attacks all", "Attacks any enemy in sight"}};
    if (!explained) {
        cx = x;
        for (int i = 0; i < 4; ++i) {
            const float cw = Chip(dl, f.text, 0, 0, stances[i].name, false, nullptr, true);
            if (cx > x && cx + cw > x + w) cx = x, y += ChipH(f.text) + 8 * s;
            cx += Chip(dl, f.text, cx, y, stances[i].name, i == 2) + 8 * s;
        }
        y += ChipH(f.text);
    } else {
        for (int i = 0; i < 4; ++i) {
            const float rh = f.text->FontSize + f.label->FontSize + 22 * s;
            const bool on = i == 2;
            dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + rh), on ? Col(kXp, 0.14f) : Col(kWhite, 0.04f), 10 * s);
            if (on) dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + rh), Col(kXp, 0.6f), 10 * s, 0, 1.2f * s);
            const float rcx = x + 22 * s, rcy = y + rh / 2;
            dl->AddCircle(ImVec2(rcx, rcy), 8 * s, Col(on ? kXp : kWhite, on ? 1 : 0.4f), 24, 1.6f * s);
            if (on) dl->AddCircleFilled(ImVec2(rcx, rcy), 4.5f * s, Col(kXp, 1), 24);
            Txt(dl, f.text, x + 44 * s, y + 9 * s + f.text->FontSize / 2, Col(kWhite, on ? 1 : 0.88f), stances[i].name);
            Txt(dl, f.label, x + 44 * s, y + rh - 9 * s - f.label->FontSize / 2, Col(kWhite, 0.55f), stances[i].about);
            y += rh + 6 * s;
        }
    }
    return y - y0;
}

float Wages(ImDrawList* dl, float x, float y, float w) {
    const screen_kit::Fonts f = screen_kit::ScreenFonts();
    const float s = S(), h = 86 * s;
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), Col(kWhite, 0.045f), 10 * s);
    const float cy1 = y + 24 * s, cy2 = y + h - 24 * s;
    dl->AddCircleFilled(ImVec2(x + 24 * s, cy1), 9 * s, Col(kGold, 1), 24);
    Txt(dl, f.text, x + 42 * s, cy1, Col(kWhite, 0.95f), "Wages: 1 Gold Coin a day");
    Txt(dl, f.label, x + 42 * s, cy2, Col(kWhite, 0.6f), "Paid for 9 more hours");
    const std::string btn = "Pay a week";
    const float bw = TW(f.text, btn) + 32 * s, bh = ChipH(f.text);
    const float bx = x + w - 14 * s - bw, by = y + (h - bh) / 2;
    dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), Col(kGold, 0.9f), 8 * s);
    Txt(dl, f.text, bx + 16 * s, by + bh / 2, Col({0.1f, 0.08f, 0.02f}, 1), btn);
    return h;
}

float WornRow(ImDrawList* dl, float x, float y, float w) {
    const screen_kit::Fonts f = screen_kit::ScreenFonts();
    const float s = S(), gap = 8 * s;
    Section(dl, x, y, "Worn and held");
    y += f.label->FontSize + 10 * s;
    const float cell = std::floor((w - gap * 4) / 5);
    for (int i = 0; i < 5; ++i) {
        const float cx = x + i * (cell + gap);
        Slot(dl, ImVec2(cx, y), ImVec2(cx + cell, y + cell), &g_worn[i]);
    }
    return f.label->FontSize + 10 * s + cell;
}

void SideHeader(ImDrawList* dl, float x, float right, float y, const char* who, const std::string& weight, float frac) {
    const screen_kit::Fonts f = screen_kit::ScreenFonts();
    const float s = S(), cy = y + 14 * s;
    Txt(dl, f.heading, x, cy, Col(kWhite, 1), who);
    const float bw = 120 * s;
    Txt(dl, f.label, right - TW(f.label, weight), cy, Col(kWhite, 0.75f), weight);
    Bar(dl, right - TW(f.label, weight) - 12 * s - bw, cy - 2.5f * s, bw, 5 * s, frac, kWeight);
}

// A: everything on one page: your things, her, her things.
void PageOne(ImDrawList* dl, ImVec2 screen) {
    const Frame fr = Panel(dl, screen, 1680, 900);
    const screen_kit::Fonts f = screen_kit::ScreenFonts();
    const float s = S();
    const float top = Header(dl, fr), bottom = fr.p1.y - 22 * s;
    const float midW = 420 * s, gap = 30 * s, sideW = std::floor((fr.right - fr.x0 - midW) / 2 - gap);
    // you
    SideHeader(dl, fr.x0, fr.x0 + sideW, top, "You", "293 / 300", 0.97f);
    Grid(dl, fr.x0, top + 44 * s, fr.x0 + sideW, bottom, g_mine);
    // her things
    const float rx = fr.right - sideW;
    SideHeader(dl, rx, fr.right, top, "Mary carries", "18 / 65", 0.28f);
    Grid(dl, rx, top + 44 * s, fr.right, bottom, g_hers);
    // her
    const float mx = fr.x0 + sideW + gap, mw = midW;
    float y = top;
    Section(dl, mx, y, "Condition");
    y += f.label->FontSize + 12 * s;
    y += Meter(dl, mx, y, mw, ic::kHeart, "Health", "115 / 115", 1.0f, kHealth) + 14 * s;
    y += Meter(dl, mx, y, mw, ic::kDrumstick, "Food", "214 / 220", 0.97f, kFood) + 14 * s;
    y += Meter(dl, mx, y, mw, ic::kWeight, "Carries", "18 / 65", 0.28f, kWeight) + 26 * s;
    y += Orders(dl, mx, y, mw, false) + 26 * s;
    y += Wages(dl, mx, y, mw) + 26 * s;
    WornRow(dl, mx, y, mw);
}

// B: a page about her; her things are on the Items tab, beside yours as at a chest.
void PageAbout(ImDrawList* dl, ImVec2 screen) {
    const Frame fr = Panel(dl, screen, 1500, 800);
    const screen_kit::Fonts f = screen_kit::ScreenFonts();
    const float s = S();
    const float top = Header(dl, fr, {"Mary", "Items"});
    const float gap = 40 * s, colW = std::floor((fr.right - fr.x0 - 2 * gap) / 3);
    // 1: condition and levels
    float x = fr.x0, y = top;
    Section(dl, x, y, "Condition");
    y += f.label->FontSize + 12 * s;
    y += Meter(dl, x, y, colW, ic::kHeart, "Health", "115 / 115", 1.0f, kHealth) + 14 * s;
    y += Meter(dl, x, y, colW, ic::kDrumstick, "Food", "214 / 220", 0.97f, kFood) + 14 * s;
    y += Meter(dl, x, y, colW, ic::kWeight, "Carries", "18 / 65", 0.28f, kWeight) + 28 * s;
    Section(dl, x, y, "Levels");
    const std::string pts = "1 point to spend";
    Txt(dl, f.label, x + colW - TW(f.label, pts), y + f.label->FontSize / 2, Col(kGold, 1), pts);
    y += f.label->FontSize + 10 * s;
    struct Stat {
        const char *icon, *name, *value, *gain;
        Rgb c;
    };
    const Stat stats[] = {{ic::kHeart, "Health", "115", "+11", kHealth}, {ic::kZap, "Stamina", "150", "+15", kStamina},
                          {ic::kWeight, "Weight", "65", "+6.5", kWeight}, {ic::kSwords, "Melee damage", "127%", "+5%", kCombat},
                          {ic::kDrumstick, "Food", "220", "+22", kFood}};
    for (const Stat& st : stats) {
        const float rh = 46 * s, cy = y + rh / 2;
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + colW, y + rh), Col(kWhite, 0.04f), 8 * s);
        Icon(dl, st.icon, ImVec2(x + 22 * s, cy), f.text->FontSize, Col(st.c, 1));
        Txt(dl, f.text, x + 44 * s, cy, Col(kWhite, 0.9f), st.name);
        const float pr = 13 * s, pcx = x + colW - 12 * s - pr;
        dl->AddCircleFilled(ImVec2(pcx, cy), pr, Col(kGold, 0.95f), 24);
        Icon(dl, ic::kPlus, ImVec2(pcx, cy), 16 * s, Col({0.1f, 0.08f, 0.02f}, 1));
        Txt(dl, f.label, pcx - pr - 10 * s - TW(f.label, st.gain), cy, Col(kGood, 1), st.gain);
        Txt(dl, f.text, pcx - pr - 10 * s - TW(f.label, st.gain) - 12 * s - TW(f.text, st.value), cy, Col(kWhite, 1), st.value);
        y += rh + 6 * s;
    }
    // 2: orders and wages
    x = fr.x0 + colW + gap, y = top;
    y += Orders(dl, x, y, colW, true) + 26 * s;
    Wages(dl, x, y, colW);
    // 3: worn and held, one row each, with names
    x = fr.x0 + 2 * (colW + gap), y = top;
    Section(dl, x, y, "Worn and held");
    y += f.label->FontSize + 12 * s;
    const float cell = 60 * s;
    for (int i = 0; i < 5; ++i) {
        Slot(dl, ImVec2(x, y), ImVec2(x + cell, y + cell), &g_worn[i]);
        Txt(dl, f.label, x + cell + 14 * s, y + 18 * s, Col(kWhite, 0.55f), kWornLabels[i]);
        Txt(dl, f.text, x + cell + 14 * s, y + cell - 18 * s, Col(kWhite, 0.92f), g_worn[i].name);
        y += cell + 10 * s;
    }
    y += 16 * s;
    Wrapped(dl, f.label, x, y, colW, Col(kWhite, 0.5f),
            "Drag clothes and weapons here from the Items tab, where her things are beside yours.");
}

// The mod's own tag (render/creature_tag_view), with the game's prompts by the crosshair.
void RealTag(ImDrawList* dl, ImVec2 screen, const Who& w, ImVec2 head) {
    creature_tag::Tag t;
    t.valid = true;
    t.name = w.name;
    t.doing = std::string(w.doing) + " \xC2\xB7 " + w.fights;
    if (w.warning) t.warning = w.warning, t.warningKind = creature_tag::Warning::Hungry;
    t.health = w.health;
    t.x = head.x, t.y = head.y + 10 * S();
    t.viewW = screen.x, t.viewH = screen.y;
    creature_tag_view::Draw(t);
    Prompts(dl, screen.x / 2, screen.y / 2 + 48 * S());
}

std::string g_scenario;

}  // namespace

void LoadCrew(const std::string& scenario, state::Snapshot& out, std::map<const void*, std::string>& icons) {
    g_scenario = scenario;
    out.showHud = false;  // the screenshot has ours already
    if (scenario.find("page") != std::string::npos) {
        out.hub.open = out.hub.ours = true;
        out.hub.active = int(state::HubTab::Inventory);
    }
    wchar_t folder[MAX_PATH] = L"";
    if (GetEnvironmentVariableW(L"ATLAS_ICONS", folder, MAX_PATH) == 0) return;
    uintptr_t next = 0x5000;
    for (auto* list : {&g_mine, &g_hers, &g_worn})
        for (Item& it : *list) {
            const std::string file = (std::filesystem::path(folder) / (std::string(it.icon) + ".png")).string();
            if (!std::filesystem::exists(file)) continue;
            it.key = reinterpret_cast<const void*>(next += 16);
            icons[it.key] = file;
        }
}

void DrawCrew(const std::string& scenario) {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float s = S();
    if (scenario == "crew-hud-a") HudCard(dl, screen, kMary);
    if (scenario == "crew-hud-b") RealTag(dl, screen, kMary, ImVec2(screen.x / 2, 112 * s));
    if (scenario == "cow-hud-a") HudCard(dl, screen, kCow);
    if (scenario == "cow-hud-b") RealTag(dl, screen, kCow, ImVec2(860 * s, 380 * s));
    if (scenario == "crew-page-a") PageOne(dl, screen);
    if (scenario == "crew-page-b") PageAbout(dl, screen);
}

}  // namespace af::preview
