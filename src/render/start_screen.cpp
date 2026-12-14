#include "render/start_screen.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <imgui.h>

#include "game/host.h"
#include "game/rules.h"
#include "game/world_map.h"
#include "render/fonts.h"
#include "render/icons.h"
#include "render/map_tiles.h"
#include "render/screen_kit.h"
#include "render/ui_kit.h"

namespace af::start_screen {
namespace {

using namespace af::screen_kit;
using namespace af::ui;
using rules::Category;
using rules::Kind;
using rules::Rule;

constexpr Rgb kBack{0.028f, 0.043f, 0.067f};
constexpr Rgb kDark{0.027f, 0.067f, 0.059f};  // text on the main button
constexpr Rgb kRed{0.90f, 0.54f, 0.50f};

enum class Drawer { None, Rules, Mods, Backups, Host };

struct {
    Drawer drawer = Drawer::None, shown = Drawer::None;  // shown: still sliding away
    float slide = 0;
    struct {  // "are you sure"
        bool open = false;
        std::string title, text, no, yes;
        const char* icon = nullptr;
        Rgb color = kXp;
        std::function<void()> action;
    } ask;

    int category = 0;
    bool changedOnly = false, toTop = false;
    char search[64] = "", modSearch[64] = "";
    double resetAsked = -10;

    int editing = -1;  // the rule whose box is being typed in
    bool editFocus = false;
    char edit[32] = "";
    int sliding = -1;
    struct Wish {
        float value;
        double at;
    };
    std::map<int, Wish> wishes;  // set by us, shown until the game has caught up

    uint64_t dragMod = 0;
    float dragFrom = 0;
    std::vector<uint64_t> order;  // the mods that are on, as dropped
    double orderAt = -10;

    char sessionName[33] = "", password[33] = "", players[6] = "";
    bool hostFilled = false;

    uint64_t tick = 0;
    double tickAt = 0;
} g;

std::atomic<bool> g_active{false};

struct Frame {
    const state::Start& s;
    const state::StartWorld* world;  // the chosen one, may be null
    Fonts f;
    ImFont* huge;
    float S;
    ImVec2 screen;
    bool enabled;  // nothing is in the way of the left column
};

// --- Parts ---------------------------------------------------------------------------------

bool Hit(const char* id, ImVec2 a, ImVec2 b, bool enabled, bool* hovered = nullptr) {
    ImGui::SetCursorScreenPos(a);
    ImGui::BeginDisabled(!enabled);
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(std::max(1.0f, b.x - a.x), std::max(1.0f, b.y - a.y)));
    ImGui::EndDisabled();
    if (hovered) *hovered = enabled && ImGui::IsItemHovered();
    return clicked && enabled;
}

// A button filling its box, its label in the middle.
bool Button(const Frame& fr, const char* icon, const std::string& label, ImVec2 a, ImVec2 b, bool enabled, Rgb iconColor = kWhite) {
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

float ButtonWidth(const Frame& fr, const std::string& label) { return std::round(Width(fr.f.text, label) + 66 * fr.S); }

// The one thing to press.
bool MainButton(const Frame& fr, const char* icon, const std::string& label, ImVec2 a, ImVec2 b, bool enabled, Rgb color = kXp) {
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
bool Toggle(const Frame& fr, const char* id, bool on, float right, float cy) {
    const float S = fr.S, w = 52 * S, h = 28 * S;
    const ImVec2 a(std::round(right - w), std::round(cy - h / 2)), b(a.x + w, a.y + h);
    bool hovered = false;
    const bool clicked = Hit(id, a, b, true, &hovered);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(on ? Mix(kPanel, kXp, hovered ? 0.68f : 0.55f) : Mix(kPanel, kWhite, hovered ? 0.26f : 0.18f), 1), h / 2);
    dl->AddCircleFilled(ImVec2(on ? b.x - h / 2 : a.x + h / 2, a.y + h / 2), 11 * S, Col(kWhite, on ? 1.0f : 0.85f), 32);
    return clicked;
}

void Badge(const Frame& fr, ImVec2 centre, int count) {
    const std::string text = std::to_string(count);
    const float S = fr.S, h = 22 * S, w = std::max(h, Width(fr.f.label, text) + 12 * S);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(centre.x - w / 2, centre.y - h / 2), ImVec2(centre.x + w / 2, centre.y + h / 2), Col(kGold, 1), h / 2);
    Text(dl, fr.f.label, centre.x - Width(fr.f.label, text) / 2, centre.y, Col(kPanel, 1), text);
}

// A text field with the screen's looks, `h` high; with a magnifying glass if it's for searching.
bool Input(const Frame& fr, const char* id, const char* hint, bool search, char* buf, size_t size, float x, float cy, float w, float h,
           ImGuiInputTextFlags flags = 0, ImGuiInputTextCallback filter = nullptr) {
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
    const bool changed = ImGui::InputTextWithHint(id, hint, buf, size, flags, filter);
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(3);
    if (search) Icon(ImGui::GetWindowDrawList(), icons::kSearch, ImVec2(x + 23 * S, cy), 18 * S, Col(kWhite, 0.65f));
    return changed;
}

bool BeginList(const char* id, const Frame& fr, ImVec2 a, ImVec2 b) {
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

bool Contains(const std::string& text, const std::string& word) { return text.find(word) != std::string::npos; }

// --- Words ---------------------------------------------------------------------------------

const world_map::Region* RegionOf(const state::StartWorld& w, const world_map::World* map) {
    if (!map || w.map != "Ocean" || !w.saved || w.x < 0 || w.y < 0) return nullptr;
    return map->At({float(w.x) + 0.5f, float(w.y) + 0.5f});
}

std::string Day(int64_t at) {  // "today at 18:04"
    const time_t then = time_t(at), now = std::time(nullptr);
    tm a{}, b{};
    if (localtime_s(&a, &then) || localtime_s(&b, &now)) return "some time ago";
    tm midnight = b;
    midnight.tm_hour = midnight.tm_min = midnight.tm_sec = 0;
    const double before = std::difftime(std::mktime(&midnight), then);  // seconds before today began
    char day[64];
    if (before <= 0) {
        snprintf(day, sizeof(day), "today");
    } else if (before <= 86400) {
        snprintf(day, sizeof(day), "yesterday");
    } else if (before <= 6 * 86400) {
        strftime(day, sizeof(day), "on %A", &a);
    } else {
        char month[24];
        strftime(month, sizeof(month), "%B", &a);
        if (a.tm_year == b.tm_year) snprintf(day, sizeof(day), "on %d %s", a.tm_mday, month);
        else snprintf(day, sizeof(day), "on %d %s %d", a.tm_mday, month, a.tm_year + 1900);
    }
    char out[96];
    snprintf(out, sizeof(out), "%s at %02d:%02d", day, a.tm_hour, a.tm_min);
    return out;
}

std::string About(const state::StartWorld& w) {
    if (w.map == "Ocean") return "A vast ocean with thousands of islands, large and small.";
    if (w.map == "Blackwood") return "A small group of mysterious swamplands.";
    return w.mod.empty() ? "A world of its own." : "From the mod " + w.mod + ".";
}

// --- Rules ---------------------------------------------------------------------------------

constexpr const char* kCategoryIcons[] = {icons::kStar, icons::kSwords, icons::kHeartPulse, icons::kSunMoon, icons::kPickaxe, icons::kPawPrint,
                                          icons::kEgg, icons::kTrendingUp, icons::kHammer, icons::kUsers, icons::kEye};

bool Has(const Frame& fr, int rule) { return rule < int(fr.s.rules.size()) && !std::isnan(fr.s.rules[size_t(rule)]); }

float ValueOf(const Frame& fr, int rule) {
    const auto it = g.wishes.find(rule);
    return it == g.wishes.end() ? fr.s.rules[size_t(rule)] : it->second.value;
}

void SetValue(int rule, float value) {
    g.wishes[rule] = {value, ImGui::GetTime()};
    host::SetRule(rule, value);
}

void ForgetWishes(const Frame& fr) {
    const double now = ImGui::GetTime();
    std::erase_if(g.wishes, [&](const auto& w) {
        const double age = now - w.second.at;
        return !Has(fr, w.first) || age > 1.5 || (age > 0.1 && std::fabs(fr.s.rules[size_t(w.first)] - w.second.value) < 0.0006f);
    });
}

int ChangedRules(const Frame& fr, int category = -1) {  // -1: all of them
    const auto& all = rules::All();
    int n = 0;
    for (int i = 0; i < int(all.size()); ++i) {
        const Rule& r = all[size_t(i)];
        const bool counts = category < 0 || (category == 0 ? r.essential : int(r.category) == category);
        if (counts && Has(fr, i) && rules::Changed(r, ValueOf(fr, i))) ++n;
    }
    return n;
}

// The steps a slider moves in.
float Step(const Rule& r) {
    if (r.unit == rules::Unit::Clock) return 900;
    const float range = r.high - r.low;
    return range <= 1.01f ? 0.01f : range <= 3.1f ? 0.05f : range <= 6.1f ? 0.1f : range <= 20 ? 0.5f : range <= 101 ? 1.0f : range <= 1001 ? 5.0f : 100.0f;
}

void Slider(const Frame& fr, int index, const Rule& r, float value, float x, float cy, float w) {
    const float S = fr.S, knob = 10 * S;
    auto at = [&](float v) { return x + std::clamp((v - r.low) / (r.high - r.low), 0.0f, 1.0f) * w; };
    bool hovered = false;
    Hit("##slider", ImVec2(x - knob, cy - 16 * S), ImVec2(x + w + knob, cy + 16 * S), true, &hovered);
    if (ImGui::IsItemActivated()) g.sliding = index;
    if (g.sliding == index) {
        if (ImGui::IsItemActive()) {
            const float mouse = ImGui::GetIO().MousePos.x, step = Step(r);
            float v = r.low + std::clamp((mouse - x) / w, 0.0f, 1.0f) * (r.high - r.low);
            v = std::clamp(std::round(v / step) * step, r.low, r.high);
            if (std::fabs(mouse - at(r.standard)) < 5 * S) v = r.standard;  // easy to find again
            if (std::fabs(v - value) > 0.0001f) {
                SetValue(index, v);
                value = v;
            }
        } else {
            g.sliding = -1;
        }
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pos = at(value), mark = std::round(at(r.standard));
    dl->AddRectFilled(ImVec2(x, cy - 3 * S), ImVec2(x + w, cy + 3 * S), Col(kWhite, 0.15f), 3 * S);
    if (pos > x + 1) dl->AddRectFilled(ImVec2(x, cy - 3 * S), ImVec2(pos, cy + 3 * S), Col(kXp, 1), 3 * S);
    dl->AddRectFilled(ImVec2(mark - S, cy - 8 * S), ImVec2(mark + S, cy + 8 * S), Col(kWhite, 0.5f));
    dl->AddCircleFilled(ImVec2(pos, cy + 1 * S), knob + 1 * S, Col({0, 0, 0}, 0.5f), 32);
    dl->AddCircleFilled(ImVec2(pos, cy), hovered || g.sliding == index ? knob * 1.12f : knob, Col(kWhite, 1), 32);
}

void ValueBox(const Frame& fr, int index, const Rule& r, float value, bool changed, float x, float cy, float w) {
    const float S = fr.S, h = 36 * S;
    const ImVec2 a(std::round(x), std::round(cy - h / 2)), b(a.x + w, a.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (g.editing == index) {
        const bool first = g.editFocus;
        if (first) ImGui::SetKeyboardFocusHere();
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7 * S);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * S, (h - fr.f.text->FontSize) / 2));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0.6f));
        ImGui::SetCursorScreenPos(a);
        ImGui::SetNextItemWidth(w);
        ImGui::InputText("##edit", g.edit, sizeof(g.edit), ImGuiInputTextFlags_AutoSelectAll);
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        if (ImGui::IsItemDeactivated()) {  // Enter, Tab or a click elsewhere; Escape drops it
            float typed = 0;
            if (!ImGui::IsKeyPressed(ImGuiKey_Escape, false) && rules::Parse(r, g.edit, typed)) SetValue(index, typed);
            g.editing = -1;
        }
        g.editFocus = false;
        dl->AddRect(a, b, Col(kXp, 1), 7 * S, 0, 1.5f * S);
        return;
    }
    bool hovered = false;
    const std::string text = rules::Format(r, value);
    if (Hit("##value", a, b, true, &hovered)) {
        g.editing = index;
        g.editFocus = true;
        snprintf(g.edit, sizeof(g.edit), "%s", r.unit == rules::Unit::Clock ? text.c_str() : rules::GameText(r, value).c_str());
    }
    dl->AddRectFilled(a, b, Col({0, 0, 0}, 0.45f), 7 * S);
    dl->AddRect(a, b, changed ? Col(kGold, 1) : Col(kWhite, hovered ? 0.4f : 0.12f), 7 * S, 0, 1 * S);
    const std::string fits = Shorten(fr.f.text, text, w - 8 * S);
    Text(dl, fr.f.text, (a.x + b.x - Width(fr.f.text, fits)) / 2, cy, Col(changed ? kGold : kWhite, 1), fits);
}

// One rule; returns its height.
float RuleRow(const Frame& fr, int index, float x, float y, float w) {
    const Rule& r = rules::All()[size_t(index)];
    const float S = fr.S, value = ValueOf(fr, index);
    const bool changed = rules::Changed(r, value);
    const float undo = 30 * S, box = 92 * S, gap = 18 * S, slider = std::clamp(w * 0.34f, 150 * S, 290 * S);
    const float controls = x + w - undo - gap, boxX = controls - box, sliderX = boxX - gap - slider;
    const float nameW = (r.kind == Kind::Number ? sliderX : r.kind == Kind::Whole ? boxX : controls - 52 * S) - gap - x;
    const std::vector<std::string> names = Wrap(fr.f.text, r.name, nameW), lines = Wrap(fr.f.label, r.help, nameW);
    const float nameH = 25 * S, lineH = 22 * S, textH = nameH * float(names.size()) + lineH * float(lines.size());
    const float h = std::max(58 * S, std::round(textH + 22 * S)), cy = std::round(y + h / 2);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool inSight = y + h > dl->GetClipRectMin().y && y < dl->GetClipRectMax().y;
    if (!inSight && g.sliding != index && g.editing != index) return h;

    ImGui::PushID(index);
    float ty = cy - textH / 2;
    for (const std::string& line : names) {
        Text(dl, fr.f.text, x, ty + nameH / 2, Col(kWhite, 1), line);
        ty += nameH;
    }
    for (const std::string& line : lines) {
        Text(dl, fr.f.label, x, ty + lineH / 2, Col(kWhite, 0.62f), line);
        ty += lineH;
    }
    if (r.kind == Kind::Switch) {
        if (Toggle(fr, "##switch", value > 0.5f, controls, cy)) SetValue(index, value > 0.5f ? 0.0f : 1.0f);
    } else {
        if (r.kind == Kind::Number) Slider(fr, index, r, value, sliderX, cy, slider);
        ValueBox(fr, index, r, value, changed, boxX, cy, box);
    }
    if (changed && IconButton("##undo", icons::kUndo, ImVec2(x + w - 13 * S, cy), 20 * S, kGold)) SetValue(index, r.standard);
    dl->AddLine(ImVec2(x, y + h), ImVec2(x + w, y + h), Col(kWhite, 0.07f), 1);
    ImGui::PopID();
    return h;
}

// The drawer's title and cross; returns where what's beside the cross ends.
float Head(const Frame& fr, const char* title, ImVec2 a, ImVec2 b) {
    const float S = fr.S, cy = a.y + 44 * S;
    Text(ImGui::GetWindowDrawList(), fr.f.title, a.x + 26 * S, cy, Col(kWhite, 1), title);
    if (IconButton("##close", icons::kX, ImVec2(b.x - 38 * S, cy), 22 * S, kWhite)) g.drawer = Drawer::None;
    return b.x - 74 * S;
}

void RulesDrawer(const Frame& fr, ImVec2 a, ImVec2 b) {
    const float S = fr.S, left = a.x + 26 * S, right = b.x - 26 * S;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float end = Head(fr, "Rules", a, b);
    const auto& all = rules::All();
    const int changed = ChangedRules(fr);

    // Resetting takes a second click, as there's no undo for it.
    const bool sure = ImGui::GetTime() - g.resetAsked < 5 && changed > 0;
    const std::string reset = sure ? "Yes, reset " + std::to_string(changed) + (changed == 1 ? " rule" : " rules") : "Reset all";
    ImGui::PushID("reset");
    if (Button(fr, icons::kUndo, reset, ImVec2(end - ButtonWidth(fr, reset), a.y + 24 * S), ImVec2(end, a.y + 64 * S), changed > 0, sure ? kGold : kWhite)) {
        if (sure && ImGui::GetTime() - g.resetAsked > 0.5) {  // not by a double click
            for (int i = 0; i < int(all.size()); ++i)
                if (Has(fr, i) && rules::Changed(all[size_t(i)], ValueOf(fr, i))) SetValue(i, all[size_t(i)].standard);
            g.resetAsked = -10;
        } else if (!sure) {
            g.resetAsked = ImGui::GetTime();
        }
    }
    ImGui::PopID();

    const float searchY = a.y + 98 * S, searchW = std::min(420 * S, (right - left) * 0.5f);
    if (Input(fr, "##rulesearch", "Search all rules", true, g.search, sizeof(g.search), left, searchY, searchW, 38 * S)) {
        g.toTop = true;
        g.changedOnly = false;
    }
    if (changed == 0 && g.sliding < 0) g.changedOnly = false;
    if (changed > 0) {
        const float h = 38 * S;
        const ImVec2 c0(std::round(left + searchW + 12 * S), std::round(searchY - h / 2)), c1(c0.x + std::round(Width(fr.f.text, "Changed") + 92 * S), c0.y + h);
        bool hovered = false;
        if (Hit("##changed", c0, c1, true, &hovered)) {
            g.changedOnly = !g.changedOnly;
            g.search[0] = 0;
            g.toTop = true;
        }
        dl->AddRectFilled(c0, c1, Col(g.changedOnly ? Mix(kPanel, kXp, 0.36f) : Mix(kPanel, kWhite, hovered ? 0.14f : 0.06f), 1), h / 2);
        dl->AddRect(c0, c1, Col(g.changedOnly ? kXp : kWhite, g.changedOnly ? 0.9f : 0.12f), h / 2, 0, 1 * S);
        Icon(dl, icons::kPencil, ImVec2(c0.x + 24 * S, searchY), 17 * S, Col(kGold, 1));
        Text(dl, fr.f.text, c0.x + 41 * S, searchY, Col(kWhite, 1), "Changed");
        Badge(fr, ImVec2(c1.x - 25 * S, searchY), changed);
    }

    // The categories.
    const bool searching = g.search[0] != 0, mixed = searching || g.changedOnly;
    const float top = a.y + 130 * S;
    float navW = 0;
    for (int c = 0; c < int(Category::Count); ++c) navW = std::max(navW, Width(fr.f.text, rules::CategoryName(Category(c))));
    navW = std::round(navW + 100 * S);
    for (int c = 0; c < int(Category::Count); ++c) {
        const ImVec2 n0(left, top + float(c) * 48 * S), n1(left + navW, n0.y + 44 * S);
        const bool on = !mixed && g.category == c;
        const float cy = (n0.y + n1.y) / 2;
        bool hovered = false;
        ImGui::PushID(c);
        if (Hit("##category", n0, n1, true, &hovered)) {
            g.category = c;
            g.search[0] = 0;
            g.changedOnly = false;
            g.toTop = true;
        }
        ImGui::PopID();
        if (on || hovered) dl->AddRectFilled(n0, n1, Col(on ? Mix(kPanel, kXp, 0.36f) : Mix(kPanel, kWhite, 0.10f), 1), 9 * S);
        if (on) dl->AddRect(n0, n1, Col(kXp, 1), 9 * S, 0, 1 * S);
        Icon(dl, kCategoryIcons[c], ImVec2(n0.x + 24 * S, cy), 20 * S, Col(on ? kXp : kWhite, on ? 1.0f : 0.7f));
        Text(dl, fr.f.text, n0.x + 46 * S, cy, Col(kWhite, on ? 1.0f : 0.85f), rules::CategoryName(Category(c)));
        if (const int n = ChangedRules(fr, c)) Badge(fr, ImVec2(n1.x - 25 * S, cy), n);
    }

    // The rules themselves.
    const ImVec2 l0(left + navW + 28 * S, top), l1(b.x - 12 * S, b.y - 14 * S);
    if (BeginList("##rules", fr, l0, l1)) {
        if (g.toTop) ImGui::SetScrollY(0);
        g.toTop = false;
        ImDrawList* ldl = ImGui::GetWindowDrawList();
        const float x = l0.x, w = right - x;
        const std::string word = Lower(g.search);
        float y = ImGui::GetCursorScreenPos().y;
        std::string heading;
        int shown = 0;
        auto add = [&](int i, const std::string& over) {
            if (!over.empty() && over != heading) {  // a heading for what comes from all over, or for the groups in a category
                if (shown) y += 22 * S;
                Text(ldl, fr.f.heading, x, y + 20 * S, Col(kXp, 1), over);
                y += 44 * S;
                heading = over;
            }
            y += RuleRow(fr, i, x, y, w);
            ++shown;
        };
        for (int c = 0; c < int(Category::Count); ++c) {
            if (mixed ? c == 0 : c != g.category) continue;
            for (int i = 0; i < int(all.size()); ++i) {
                const Rule& r = all[size_t(i)];
                if (!Has(fr, i) || !(c == 0 ? r.essential : int(r.category) == c)) continue;
                // One that was just put back stays a moment, so the list doesn't jump under the mouse.
                if (g.changedOnly && !rules::Changed(r, ValueOf(fr, i)) && g.sliding != i && !g.wishes.contains(i)) continue;
                const std::string category = rules::CategoryName(r.category), group = r.group ? r.group : "";
                if (searching && !Contains(Lower(std::string(r.name) + "\n" + r.help + "\n" + group + "\n" + category), word)) continue;
                add(i, mixed && group.empty() ? category : group);
            }
        }
        if (!shown) {
            Text(ldl, fr.f.text, x, y + 26 * S, Col(kWhite, 0.65f), searching ? "No rule like that." : "Nothing here.");
            y += 52 * S;
        }
        ListEnd(y + 10 * S);
    }
    EndList();
}

// --- Mods ----------------------------------------------------------------------------------

struct PushMod {
    explicit PushMod(uint64_t id) { ImGui::PushID(std::to_string(id).c_str()); }
    ~PushMod() { ImGui::PopID(); }
};

// The mods that are on, numbered by priority; returns where they end.
float ModsOn(const Frame& fr, const std::string& word, float left, float w, float y) {
    const float S = fr.S, rowH = 54 * S, boxH = 50 * S, pad = 14 * S;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool searching = !word.empty();

    // In the order they were just dropped in, until the game has it too.
    std::vector<const state::StartMod*> on;
    for (const auto& m : fr.s.on) on.push_back(&m);
    auto keepOrder = [&] {
        auto place = [&](const state::StartMod* m) { return std::find(g.order.begin(), g.order.end(), m->id) - g.order.begin(); };
        std::stable_sort(on.begin(), on.end(), [&](auto* p, auto* q) { return place(p) < place(q); });
    };
    if (ImGui::GetTime() - g.orderAt < 1.0) keepOrder();
    Text(dl, fr.f.label, left + pad, y + 12 * S, Col(kWhite, 0.62f),
         on.empty() ? "No mods are on. Switch one on below." : on.size() == 1 ? "On" : "On: drag to reorder, the top one takes priority");
    y += 28 * S;

    const float first = y, mouseY = ImGui::GetIO().MousePos.y;
    int from = -1, to = -1;
    for (int i = 0; i < int(on.size()); ++i)
        if (g.dragMod && !searching && on[size_t(i)]->id == g.dragMod) from = i;
    if (from >= 0) {
        to = std::clamp(int(std::floor((mouseY - first) / rowH)), 0, int(on.size()) - 1);
        if (!ImGui::IsMouseDown(0)) {  // dropped
            if (to != from) {
                g.order.clear();
                for (auto* m : on) g.order.push_back(m->id);
                g.order.erase(g.order.begin() + from);
                g.order.insert(g.order.begin() + to, g.dragMod);
                g.orderAt = ImGui::GetTime();
                host::MoveMod(g.dragMod, to);
                keepOrder();
            }
            from = to = -1;
        }
    }
    if (from < 0) g.dragMod = 0;

    auto row = [&](const state::StartMod& m, int number, float ry, bool lifted) {
        const PushMod id(m.id);
        const ImVec2 r0(left, std::round(ry)), r1(left + w, r0.y + boxH);
        const float cy = (r0.y + r1.y) / 2;
        if (lifted) dl->AddRectFilled(ImVec2(r0.x, r0.y + 6 * S), ImVec2(r1.x, r1.y + 8 * S), Col({0, 0, 0}, 0.5f), 9 * S);
        dl->AddRectFilled(r0, r1, Col(Mix(kPanel, kXp, lifted ? 0.25f : 0.10f), 1), 9 * S);
        dl->AddRect(r0, r1, Col(kXp, lifted ? 1.0f : 0.55f), 9 * S, 0, 1 * S);
        dl->AddCircleFilled(ImVec2(r0.x + 28 * S, cy), 14 * S, Col(kXp, 1), 32);
        const std::string n = std::to_string(number);
        Text(dl, fr.f.label, r0.x + 28 * S - Width(fr.f.label, n) / 2, cy, Col(kPanel, 1), n);
        Text(dl, fr.f.text, r0.x + 56 * S, cy, Col(kWhite, 1), Shorten(fr.f.text, m.name, w - 180 * S));
        if (Toggle(fr, "##on", true, r1.x - pad, cy)) host::SetMod(m.id, false);
        if (on.size() > 1) {  // all of the row can be dragged
            bool hovered = false;
            Hit("##drag", r0, ImVec2(r1.x - pad - 60 * S, r1.y), true, &hovered);
            if (ImGui::IsItemActivated() && !searching) {
                g.dragMod = m.id;
                g.dragFrom = mouseY - ry;
            }
            Icon(dl, icons::kGrip, ImVec2(r1.x - pad - 76 * S, cy), 20 * S, Col(kWhite, hovered || lifted ? 1.0f : 0.5f));
        }
    };
    if (searching) {
        int place = 0;
        for (int i = 0; i < int(on.size()); ++i)
            if (Contains(Lower(on[size_t(i)]->name), word)) row(*on[size_t(i)], i + 1, first + float(place++) * rowH, false);
        return first + float(place) * rowH;
    }
    for (int i = 0; i < int(on.size()); ++i) {
        if (i == from) continue;  // drawn last, on top
        const int slot = from < 0 ? i : i > from && i <= to ? i - 1 : i < from && i >= to ? i + 1 : i;
        row(*on[size_t(i)], slot + 1, first + float(slot) * rowH, false);
    }
    const float all = float(on.size()) * rowH;
    if (from >= 0) row(*on[size_t(from)], to + 1, std::clamp(mouseY - g.dragFrom, first - 10 * S, first + all - rowH + 10 * S), true);
    return first + all;
}

void ModsDrawer(const Frame& fr, ImVec2 a, ImVec2 b) {
    const float S = fr.S, left = a.x + 26 * S, right = b.x - 26 * S, w = right - left;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float end = Head(fr, "Mods", a, b);
    const bool any = !fr.s.on.empty() || !fr.s.off.empty(), updating = !fr.s.updating.empty();
    if (Button(fr, icons::kRefresh, "Update all", ImVec2(end - ButtonWidth(fr, "Update all"), a.y + 24 * S), ImVec2(end, a.y + 64 * S), any && !updating))
        host::UpdateMods();
    Input(fr, "##modsearch", "Search mods", true, g.modSearch, sizeof(g.modSearch), left, a.y + 98 * S, std::min(420 * S, w), 38 * S);
    float top = a.y + 130 * S;
    if (updating) {
        Text(dl, fr.f.label, left + 14 * S, top + 10 * S, Col(kGold, 1), Shorten(fr.f.label, fr.s.updating, w - 14 * S));
        top += 30 * S;
    }

    if (BeginList("##mods", fr, ImVec2(left, top), ImVec2(b.x - 12 * S, b.y - 14 * S))) {
        ImDrawList* ldl = ImGui::GetWindowDrawList();
        const std::string word = Lower(g.modSearch);
        const float boxH = 50 * S, pad = 14 * S;
        float y = ImGui::GetCursorScreenPos().y;
        if (any) y = ModsOn(fr, word, left, w, y) + 16 * S;
        if (!fr.s.off.empty()) {
            Text(ldl, fr.f.label, left + pad, y + 12 * S, Col(kWhite, 0.62f), "Off");
            y += 28 * S;
        }
        for (const auto& m : fr.s.off) {
            if (!Contains(Lower(m.name), word)) continue;
            const PushMod id(m.id);
            const ImVec2 r0(left, std::round(y)), r1(left + w, r0.y + boxH);
            const float cy = (r0.y + r1.y) / 2;
            bool hovered = false;
            const bool clicked = Hit("##row", r0, ImVec2(r1.x - pad - 56 * S, r1.y), true, &hovered);  // the name works too
            if (hovered) ldl->AddRectFilled(r0, r1, Col(kWhite, 0.06f), 9 * S);
            Text(ldl, fr.f.text, r0.x + pad, cy, Col(kWhite, 1), Shorten(fr.f.text, m.name, w - 100 * S));
            if (Toggle(fr, "##off", false, r1.x - pad, cy) || clicked) host::SetMod(m.id, true);
            y += 54 * S;
        }
        if (!any) {
            Text(ldl, fr.f.text, left + pad, y + 20 * S, Col(kWhite, 0.65f), "No mods are installed. They come from the Steam Workshop.");
            y += 48 * S;
        }
        ListEnd(y + 10 * S);
    }
    EndList();
}

// --- Backups -------------------------------------------------------------------------------

void Ask(std::string title, std::string text, std::string no, std::string yes, const char* icon, Rgb color, std::function<void()> action) {
    g.ask = {true, std::move(title), std::move(text), std::move(no), std::move(yes), icon, color, std::move(action)};
}

void AskDeleteSave(const std::string& name, const std::string& map, int index, int backups) {
    std::string text = "Your character, your ships and everything you built there will be gone";
    text += backups ? ", except in the backups you have of it." : " for good: there's no backup of it.";
    Ask("Delete the save of " + name + "?", text, "Keep it", "Delete", icons::kTrash, kRed, [=] { host::DeleteSave(index, map); });
}

std::string Size(uint64_t bytes) {
    char t[32];
    const double mb = double(bytes) / (1024 * 1024);
    snprintf(t, sizeof(t), mb < 10 ? "%.1f MB" : "%.0f MB", std::max(mb, 0.1));
    return t;
}

void BackupsDrawer(const Frame& fr, const world_map::World* map, ImVec2 a, ImVec2 b) {
    const float S = fr.S, left = a.x + 26 * S, right = b.x - 26 * S, w = right - left;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float end = Head(fr, "Backups", a, b);
    if (Button(fr, icons::kPlus, "Back up now", ImVec2(end - ButtonWidth(fr, "Back up now"), a.y + 24 * S), ImVec2(end, a.y + 64 * S), fr.world && fr.world->saved))
        host::BackUp();
    float y = a.y + 100 * S;
    const std::string about = fr.s.keepBackups > 0 ? "Made each time the game starts, if you've played since. The newest " + std::to_string(fr.s.keepBackups) +
                                                         " stay, and the ones you lock."
                                                   : "Backing up when the game starts is turned off.";
    for (const std::string& line : Wrap(fr.f.text, about, w)) {
        Text(dl, fr.f.text, left, y, Col(kWhite, 0.75f), line);
        y += 27 * S;
    }
    if (!fr.s.backupNote.empty()) {
        Text(dl, fr.f.text, left, y + 6 * S, Col(fr.s.backupFailed ? kRed : kXp, 1), Shorten(fr.f.text, fr.s.backupNote, w));
        y += 33 * S;
    }
    y += 4 * S;
    if (fr.world && BeginList("##backups", fr, ImVec2(left, y), ImVec2(b.x - 12 * S, b.y - 14 * S))) {
        ImDrawList* ldl = ImGui::GetWindowDrawList();
        const float rowH = 76 * S, pad = 16 * S, restoreW = ButtonWidth(fr, "Restore");
        float ry = ImGui::GetCursorScreenPos().y;
        for (const state::StartBackup& k : fr.s.backups) {
            ImGui::PushID(k.id.c_str());
            const ImVec2 r0(left, std::round(ry)), r1(left + w, r0.y + rowH);
            const float cy = (r0.y + r1.y) / 2;
            ldl->AddRectFilled(r0, r1, Col(k.current ? Mix(kPanel, kXp, 0.14f) : Mix(kPanel, kWhite, 0.055f), 1), 10 * S);
            if (k.current) ldl->AddRect(r0, r1, Col(kXp, 0.6f), 10 * S, 0, 1 * S);

            std::string when = Day(k.savedAt);
            when[0] = char(std::toupper(static_cast<unsigned char>(when[0])));
            state::StartWorld at = *fr.world;  // where it was saved
            at.saved = true;
            at.x = k.x;
            at.y = k.y;
            const world_map::Region* region = RegionOf(at, map);
            std::string note = region ? region->name + " (" + region->id + ")" : "";
            if (!k.dated) note += (note.empty() ? "" : ", ") + ("\"" + k.id + "\"");
            else if (k.madeAt) note += (note.empty() ? "Backed up " : ", backed up ") + Day(k.madeAt);
            note += (note.empty() ? "" : ", ") + Size(k.bytes);

            const float buttons = r1.x - pad - restoreW, trash = buttons - 32 * S, lock = trash - 44 * S, room = lock - 30 * S - (r0.x + pad);
            Text(ldl, fr.f.heading, r0.x + pad, cy - 14 * S, Col(kWhite, 1), Shorten(fr.f.heading, when, room));
            Text(ldl, fr.f.label, r0.x + pad, cy + 16 * S, Col(kWhite, 0.68f), Shorten(fr.f.label, note, room));
            if (k.current) {
                const std::string same = "Your save now";
                Text(ldl, fr.f.text, r1.x - pad - (restoreW + Width(fr.f.text, same)) / 2, cy, Col(kXp, 1), same);
            } else if (Button(fr, nullptr, "Restore", ImVec2(buttons, cy - 21 * S), ImVec2(r1.x - pad, cy + 21 * S), !fr.s.starting)) {
                const std::string id = k.id, world = fr.world->map;
                Ask("Go back to " + Day(k.savedAt) + "?",
                    fr.world->saved ? "Everything in " + fr.world->name + " will be as it was then. What you have now is backed up first, so you can come back to it."
                                    : "Everything in " + fr.world->name + " will be as it was then.",
                    "Cancel", "Restore", icons::kUndo, kXp, [=] { host::RestoreBackup(id, world); });
            }
            if (IconButton("##trash", icons::kTrash, ImVec2(trash, cy), 20 * S, kRed)) {
                const std::string id = k.id;
                Ask("Delete this backup?", "The save from " + Day(k.savedAt) + (k.worlds > 1 ? ", and the other worlds in it, will be gone for good." : " will be gone for good."),
                    "Keep it", "Delete", icons::kTrash, kRed, [=] { host::DeleteBackup(id); });
            }
            if (k.dated) {  // one the player renamed is kept as it is
                if (IconButton("##lock", icons::kLock, ImVec2(lock, cy), 20 * S, k.kept ? kGold : Mix(kPanel, kWhite, 0.45f))) host::KeepBackup(k.id, !k.kept);
            } else {
                Icon(ldl, icons::kLock, ImVec2(lock, cy), 20 * S, Col(kGold, 0.85f));
            }
            ImGui::PopID();
            ry += rowH + 10 * S;
        }
        if (fr.s.backups.empty()) {
            Text(ldl, fr.f.text, left, ry + 20 * S, Col(kWhite, 0.65f), "There's no backup of " + fr.world->name + " yet.");
            ry += 48 * S;
        }
        ListEnd(ry);
    }
    if (fr.world) EndList();
}

// --- Hosting -------------------------------------------------------------------------------

int OnlyLettersAndDigits(ImGuiInputTextCallbackData* data) {  // all the game takes
    const ImWchar c = data->EventChar;
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ? 0 : 1;
}

void HostDrawer(const Frame& fr, ImVec2 a, ImVec2 b) {
    const float S = fr.S, left = a.x + 26 * S, right = b.x - 26 * S, w = right - left;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    Head(fr, "Host for friends", a, b);
    if (!g.hostFilled) {  // as last time
        g.hostFilled = true;
        size_t n = 0;
        for (char c : fr.s.sessionName)
            if (n + 1 < sizeof(g.sessionName) && std::isalnum(static_cast<unsigned char>(c)) && static_cast<unsigned char>(c) < 128) g.sessionName[n++] = c;
        g.sessionName[n] = 0;
        g.password[0] = 0;
        snprintf(g.players, sizeof(g.players), "%d", fr.s.maxPlayers > 1 ? std::min(fr.s.maxPlayers, 999) : 8);
    }
    float y = a.y + 98 * S;
    for (const std::string& line : Wrap(fr.f.text, "You play as always, and friends can join while you do.", w)) {
        Text(dl, fr.f.text, left, y, Col(kWhite, 0.75f), line);
        y += 27 * S;
    }
    y += 18 * S;
    auto field = [&](const char* label, const char* help, const char* id, const char* hint, char* buf, size_t size, float width, ImGuiInputTextFlags flags,
                     ImGuiInputTextCallback filter) {
        Text(dl, fr.f.text, left, y, Col(kWhite, 1), label);
        y += 24 * S;
        if (help) {
            Text(dl, fr.f.label, left, y, Col(kWhite, 0.62f), Shorten(fr.f.label, help, w));
            y += 24 * S;
        }
        Input(fr, id, hint, false, buf, size, left, y + 14 * S, width, 42 * S, flags, filter);
        y += 66 * S;
    };
    constexpr ImGuiInputTextFlags kWord = ImGuiInputTextFlags_CallbackCharFilter;
    field("Name", "What friends look for. Letters and numbers only.", "##name", "For example: Freeport", g.sessionName, sizeof(g.sessionName), w, kWord, OnlyLettersAndDigits);
    field("Password", "Letters and numbers only. Without one, anyone can join.", "##password", "None", g.password, sizeof(g.password), w, kWord, OnlyLettersAndDigits);
    field("Most players", nullptr, "##players", "8", g.players, sizeof(g.players), 110 * S, ImGuiInputTextFlags_CharsDecimal, nullptr);
    const int players = std::atoi(g.players);
    const bool ready = g.sessionName[0] && players >= 1 && fr.world && !fr.s.starting;
    if (MainButton(fr, icons::kPlay, fr.world ? "Host " + fr.world->name : "Host", ImVec2(left, y), ImVec2(right, y + 60 * S), ready))
        host::HostGame(g.sessionName, g.password, players);
    if (!g.sessionName[0]) Text(dl, fr.f.label, left, y + 82 * S, Col(kGold, 1), "Give it a name first.");
}

// --- The page ------------------------------------------------------------------------------

void Background(const Frame& fr, const world_map::World* map) {
    const float S = fr.S;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ImVec2 p0(0, 0), p1 = fr.screen;
    dl->PushClipRect(p0, p1, false);
    dl->AddRectFilled(p0, p1, Col(kBack, 1));
    if (map && fr.world && fr.world->map == "Ocean") {
        const world_map::Region* region = RegionOf(*fr.world, map);
        // The region it was left in, or else the middle of the world from further away.
        const float scale = (region ? 900 : 430) * S;
        const float mx = region ? float(region->x) + 0.5f : float(map->columns) / 2, my = region ? float(region->y) + 0.5f : float(map->rows) / 2;
        const ImVec2 c((600 * S + fr.screen.x) / 2, fr.screen.y / 2);
        auto at = [&](float x, float y) { return ImVec2(c.x + (x - mx) * scale, c.y + (y - my) * scale); };
        if (const ImTextureID all = map_tiles::WholeWorld(map->pictures, 2048)) dl->AddImage(all, at(0, 0), at(float(map->columns), float(map->rows)));
        const int x0 = std::max(0, int(std::floor(mx - c.x / scale))), x1 = std::min(map->columns - 1, int(std::floor(mx + (p1.x - c.x) / scale)));
        const int y0 = std::max(0, int(std::floor(my - c.y / scale))), y1 = std::min(map->rows - 1, int(std::floor(my + (p1.y - c.y) / scale)));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x)
                if (const ImTextureID tile = map_tiles::Region(map->pictures, x, y, scale)) {
                    constexpr float kIn = 0.5f / 512;  // as on the atlas: no seams
                    dl->AddImage(tile, at(float(x), float(y)), at(float(x + 1), float(y + 1)), ImVec2(kIn, kIn), ImVec2(1 - kIn, 1 - kIn));
                }
        dl->AddRectFilled(p0, p1, Col(kBack, 0.12f));
        if (region && g.slide < 1) {
            // Only the region is known, not where in it: so a frame around it, not a pin.
            const ImVec2 r0 = at(float(region->x), float(region->y)), r1 = at(float(region->x + 1), float(region->y + 1));
            const float corner = 46 * S;
            const float alpha = 1 - g.slide;  // away when a drawer covers half of it
            const ImU32 color = Col(kXp, 0.9f * alpha);
            for (int i = 0; i < 4; ++i) {
                const float x = i & 1 ? r1.x : r0.x, y = i & 2 ? r1.y : r0.y, dx = i & 1 ? -corner : corner, dy = i & 2 ? -corner : corner;
                const ImVec2 bend[3] = {ImVec2(x + dx, y), ImVec2(x, y), ImVec2(x, y + dy)};
                dl->AddPolyline(bend, 3, color, 0, 3 * S);
            }
            const std::string text = "You left off in " + region->name;
            const float w = Width(fr.f.text, text) + 66 * S, h = 42 * S, cx = (r0.x + r1.x) / 2;
            const ImVec2 b0(std::round(cx - w / 2), std::round(r0.y - h / 2)), b1(b0.x + w, b0.y + h);
            dl->AddRectFilled(b0, b1, Col(kPanel, 0.95f * alpha), h / 2);
            dl->AddRect(b0, b1, color, h / 2, 0, 1.5f * S);
            Icon(dl, icons::kMapPin, ImVec2(b0.x + 27 * S, (b0.y + b1.y) / 2), 20 * S, Col(kXp, alpha));
            Text(dl, fr.f.text, b0.x + 46 * S, (b0.y + b1.y) / 2, Col(kWhite, alpha), text);
        }
    } else {
        const ImU32 top = Col({0.06f, 0.10f, 0.11f}, 1), low = Col({0.02f, 0.035f, 0.045f}, 1);
        dl->AddRectFilledMultiColor(p0, p1, top, top, low, low);
    }
    // The column at the left is read on near black.
    const float solid = 560 * S, clear = 1050 * S;
    const ImU32 c0 = Col(kBack, 0.96f), c1 = Col(kBack, 0.84f), c2 = Col(kBack, 0);
    dl->AddRectFilledMultiColor(p0, ImVec2(solid, p1.y), c0, c1, c1, c0);
    dl->AddRectFilledMultiColor(ImVec2(solid, 0), ImVec2(clear, p1.y), c1, c2, c2, c1);
    dl->PopClipRect();
}

void WorldCards(const Frame& fr, const world_map::World* map, float x, float y, float w, float h) {
    const float S = fr.S, gap = 14 * S, cardW = std::round((w - gap) / 2), edge = 4 * S;
    const int n = int(fr.s.worlds.size());
    const bool more = n > 2;  // two fit; with more (worlds from mods) the row scrolls
    ImGui::SetCursorScreenPos(ImVec2(x - edge, y - edge));
    if (more) ImGui::SetNextWindowContentSize(ImVec2(float(n) * (cardW + gap) - gap + 2 * edge, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 8 * S);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    if (ImGui::BeginChild("##worlds", ImVec2(w + 2 * edge, h + (more ? 22 * S : 2 * edge)), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse | (more ? ImGuiWindowFlags_HorizontalScrollbar : ImGuiWindowFlags_NoScrollbar))) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float wheel = ImGui::GetIO().MouseWheel;
        if (more && wheel != 0 && ImGui::IsWindowHovered()) ImGui::SetScrollX(ImGui::GetScrollX() - wheel * cardW * 0.6f);
        const float start = x - ImGui::GetScrollX();
        for (int i = 0; i < n; ++i) {
            const state::StartWorld& world = fr.s.worlds[size_t(i)];
            const ImVec2 a(std::round(start + float(i) * (cardW + gap)), y), b(a.x + cardW, y + h);
            bool hovered = false;
            ImGui::PushID(i);
            if (Hit("##world", a, b, fr.enabled && !fr.s.starting, &hovered) && !world.selected) host::SelectWorld(i);
            ImGui::PopID();
            dl->AddRectFilled(a, b, Col(Mix(kPanel, kWhite, hovered ? 0.11f : 0.06f), 1), 14 * S);
            if (const ImTextureID picture = map && world.map == "Ocean" ? map_tiles::WholeWorld(map->pictures, 2048) : ImTextureID{}) {
                const float tall = (b.y - a.y) / (b.x - a.x) * 0.84f;  // how much of its height shows
                dl->AddImageRounded(picture, a, b, ImVec2(0.08f, 0.5f - tall / 2), ImVec2(0.92f, 0.5f + tall / 2),
                                    Col(kWhite, hovered || world.selected ? 1.0f : 0.8f), 14 * S);
                const ImU32 none = Col(kBack, 0), dark = Col(kBack, 0.85f);
                dl->AddRectFilledMultiColor(ImVec2(a.x, b.y - 70 * S), ImVec2(b.x, b.y - 14 * S), none, none, dark, dark);
                dl->AddRectFilled(ImVec2(a.x, b.y - 14 * S), b, dark, 14 * S, ImDrawFlags_RoundCornersBottom);
            } else {
                Icon(dl, world.map == "Blackwood" ? icons::kTrees : icons::kGlobe, ImVec2((a.x + b.x) / 2, a.y + h * 0.42f), 48 * S, Col({0.45f, 0.53f, 0.51f}, 0.9f));
            }
            dl->AddRect(a, b, world.selected ? Col(kXp, 1) : Col(kWhite, hovered ? 0.35f : 0.14f), 14 * S, 0, (world.selected ? 3 : 1) * S);
            Text(dl, fr.f.heading, a.x + 15 * S, b.y - 24 * S, Col(kWhite, 1), Shorten(fr.f.heading, world.name, cardW - 30 * S));
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

// "Rules >" and the like: opens its drawer, or closes it.
void DrawerRow(const Frame& fr, Drawer drawer, const char* icon, const char* label, const std::string& note, bool gold, ImVec2 a, ImVec2 b) {
    const float S = fr.S, cy = (a.y + b.y) / 2;
    const bool on = g.drawer == drawer;
    bool hovered = false;
    if (Hit(label, a, b, fr.enabled && !fr.s.starting, &hovered)) g.drawer = on ? Drawer::None : drawer;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(on ? Mix(kPanel, kXp, 0.33f) : Mix(kPanel, kWhite, hovered ? 0.12f : 0.06f), 0.96f), 12 * S);
    dl->AddRect(a, b, Col(on ? kXp : kWhite, on ? 1.0f : 0.11f), 12 * S, 0, 1 * S);
    Icon(dl, icon, ImVec2(a.x + 30 * S, cy), 23 * S, Col(kXp, 1));
    Text(dl, fr.f.heading, a.x + 54 * S, cy, Col(kWhite, 1), label);
    Text(dl, fr.f.text, b.x - 48 * S - Width(fr.f.text, note), cy, gold ? Col(kGold, 1) : Col(kWhite, 0.7f), note);
    Icon(dl, icons::kChevronRight, ImVec2(b.x - 27 * S, cy), 20 * S, Col(kWhite, 0.8f));
}

void LeftColumn(const Frame& fr, const world_map::World* map) {
    const float S = fr.S, x = 80 * S, w = std::min(520 * S, fr.screen.x - 160 * S), right = x + w;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool ready = fr.enabled && fr.world && !fr.s.starting;

    const ImVec2 m0(x - 12 * S, 56 * S), m1(x + Width(fr.f.text, "Main menu") + 46 * S, 98 * S);
    bool hovered = false;
    if (Hit("##back", m0, m1, fr.enabled && !fr.s.starting, &hovered)) host::Back();
    if (hovered) dl->AddRectFilled(m0, m1, Col(kWhite, 0.08f), 9 * S);
    Icon(dl, icons::kArrowLeft, ImVec2(x + 10 * S, 77 * S), 21 * S, Col(kWhite, hovered ? 1.0f : 0.8f));
    Text(dl, fr.f.text, x + 33 * S, 77 * S, Col(kWhite, hovered ? 1.0f : 0.85f), "Main menu");

    Text(dl, fr.f.label, x, 148 * S, Col(kWhite, 0.62f), "World");
    float y = 166 * S;
    WorldCards(fr, map, x, y, w, 150 * S);
    y += (fr.s.worlds.size() > 2 ? 172 : 150) * S;
    if (!fr.world) {
        Text(dl, fr.f.text, x, y + 50 * S, Col(kWhite, 0.75f), "Choose a world.");
        return;
    }

    const state::StartWorld& world = *fr.world;
    const bool fits = Width(fr.huge, world.name) <= w;
    Text(dl, fits ? fr.huge : fr.f.title, x - (fits ? 2 * S : 0), y + 72 * S, Col(kWhite, 1), Shorten(fits ? fr.huge : fr.f.title, world.name, w));
    y += 106 * S;
    for (const std::string& line : Wrap(fr.f.text, About(world), w)) {
        Text(dl, fr.f.text, x, y + 14 * S, Col(kWhite, 0.68f), line);
        y += 27 * S;
    }
    const world_map::Region* region = RegionOf(world, map);
    std::string saved = world.saved ? "Saved " + Day(world.savedAt) : "Not played yet";
    if (region) saved += ", in " + region->name + " (" + region->id + ")";
    Icon(dl, world.saved ? icons::kMapPin : icons::kCompass, ImVec2(x + 10 * S, y + 29 * S), 20 * S, Col(kXp, 1));
    Text(dl, fr.f.text, x + 30 * S, y + 29 * S, Col(kWhite, 1), Shorten(fr.f.text, saved, w - 30 * S));
    y += 62 * S;

    const std::string play = fr.s.starting ? "Starting..." : world.saved ? "Continue" : "Start";
    if (MainButton(fr, fr.s.starting ? nullptr : icons::kPlay, play, ImVec2(x, y), ImVec2(right, y + 64 * S), ready)) host::Play();
    y += 78 * S;
    const float half = world.saved ? (w - 12 * S) / 2 : w;
    const ImVec2 h0(x, y), h1(x + half, y + 44 * S);
    if (Button(fr, icons::kUsers, "Host for friends", h0, h1, ready)) {
        g.drawer = g.drawer == Drawer::Host ? Drawer::None : Drawer::Host;
        g.hostFilled = false;
    }
    if (g.drawer == Drawer::Host) dl->AddRect(h0, h1, Col(kXp, 1), 8 * S, 0, 1.5f * S);
    if (world.saved && Button(fr, icons::kTrash, "Delete save...", ImVec2(right - half, y), ImVec2(right, y + 44 * S), ready, kRed)) {
        AskDeleteSave(world.name, world.map, int(fr.world - fr.s.worlds.data()), int(fr.s.backups.size()));
    }
    y += 72 * S;
    if (fr.s.failed) {
        for (const std::string& line : Wrap(fr.f.text, "The world didn't start. F8 shows the game's own menu, which may say why.", w)) {
            Text(dl, fr.f.text, x, y, Col(kRed, 1), line);
            y += 26 * S;
        }
        y += 6 * S;
    }
    dl->AddLine(ImVec2(x, y), ImVec2(right, y), Col(kWhite, 0.1f), 1);
    y += 18 * S;

    const int changed = ChangedRules(fr);
    DrawerRow(fr, Drawer::Rules, icons::kSliders, "Rules", changed ? std::to_string(changed) + " changed from default" : "All at their defaults", changed > 0, ImVec2(x, y),
              ImVec2(right, y + 64 * S));
    y += 74 * S;
    const size_t on = fr.s.on.size(), off = fr.s.off.size();
    const std::string mods = on + off == 0 ? "None installed" : on == 0 ? "All " + std::to_string(off) + " off" : std::to_string(on) + " on, " + std::to_string(off) + " off";
    DrawerRow(fr, Drawer::Mods, icons::kPuzzle, "Mods", mods, false, ImVec2(x, y), ImVec2(right, y + 64 * S));
    y += 74 * S;
    const size_t backups = fr.s.backups.size();
    DrawerRow(fr, Drawer::Backups, icons::kArchive, "Backups", backups ? std::to_string(backups) + (backups == 1 ? " save" : " saves") : "None yet", false, ImVec2(x, y),
              ImVec2(right, y + 64 * S));
}

void AskDialog(const Frame& fr) {
    const float S = fr.S, w = 560 * S, pad = 30 * S;
    const std::vector<std::string> title = Wrap(fr.f.title, g.ask.title, w - 2 * pad);
    const std::vector<std::string> lines = Wrap(fr.f.text, g.ask.text, w - 2 * pad);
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
    if (Button(fr, nullptr, g.ask.no, ImVec2(a.x + pad, top), ImVec2(a.x + pad + half, top + 52 * S), true)) g.ask.open = false;
    if (MainButton(fr, g.ask.icon, g.ask.yes, ImVec2(b.x - pad - half, top), ImVec2(b.x - pad, top + 52 * S), true, g.ask.color)) {
        if (g.ask.action) g.ask.action();
        g.ask.open = false;
    }
}

void DrawScreen(Frame& fr) {
    const float S = fr.S;
    const auto map = world_map::Get();
    Background(fr, map.get());

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(fr.screen);
    ImGui::SetNextWindowBgAlpha(0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    constexpr ImGuiWindowFlags kStill = ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse;
    if (ImGui::Begin("##af_start", nullptr, flags)) {
        ImGui::PushFont(fr.f.text);
        // Escape in a text field only leaves the field.
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ImGui::IsAnyItemActive() && !fr.s.starting) {
            if (g.ask.open) g.ask.open = false;
            else if (g.drawer != Drawer::None) g.drawer = Drawer::None;
            else host::Back();
        }

        // Where the drawer goes; on a narrow screen it lies over the column.
        if (g.drawer != Drawer::None && g.drawer != g.shown) {
            g.shown = g.drawer;
            g.slide = std::min(g.slide, 0.4f);
        }
        g.slide = Approach(g.slide, g.drawer == Drawer::None ? 0.0f : 1.0f, 16.0f, ImGui::GetIO().DeltaTime);
        if (g.slide > 0.995f) g.slide = 1;
        if (g.drawer == Drawer::None && g.slide < 0.02f) {
            g.shown = Drawer::None;
            g.slide = 0;
        }
        const float want = (g.shown == Drawer::Rules ? 1180 : g.shown == Drawer::Mods || g.shown == Drawer::Backups ? 760 : 600) * S, drawerW = std::min(want, fr.screen.x - 80 * S);
        const ImVec2 d1(std::round(fr.screen.x - 40 * S + (1 - g.slide) * 60 * S), fr.screen.y - 40 * S), d0(std::round(d1.x - drawerW), 40 * S);
        const bool covered = g.shown != Drawer::None && d0.x < 605 * S;

        fr.enabled = !g.ask.open && !covered;
        LeftColumn(fr, map.get());
        if (g.shown != Drawer::None) {
            ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.0f);
            ImGui::BeginDisabled(g.ask.open || fr.s.starting || g.drawer == Drawer::None);
            ImGui::SetCursorScreenPos(d0);
            if (ImGui::BeginChild("##drawer", ImVec2(d1.x - d0.x, d1.y - d0.y), ImGuiChildFlags_None, kStill)) {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(d0, d1, Col(Mix(kPanel, {0, 0, 0}, 0.25f), 1), 14 * S);
                dl->AddRect(d0, d1, Col(kWhite, 0.13f), 14 * S, 0, 1 * S);
                if (g.shown == Drawer::Rules) RulesDrawer(fr, d0, d1);
                else if (g.shown == Drawer::Mods) ModsDrawer(fr, d0, d1);
                else if (g.shown == Drawer::Backups) BackupsDrawer(fr, map.get(), d0, d1);
                else HostDrawer(fr, d0, d1);
            }
            ImGui::EndChild();
            ImGui::EndDisabled();
            ImGui::PopStyleVar();
        }
        if (g.ask.open) {  // a child of its own, to lie on top of the drawer
            ImGui::SetCursorScreenPos(ImVec2(0, 0));
            if (ImGui::BeginChild("##dialog", fr.screen, ImGuiChildFlags_None, kStill)) AskDialog(fr);
            ImGui::EndChild();
        }
        ImGui::PopFont();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

}  // namespace

void Draw(const state::Snapshot& s) {
    const double now = ImGui::GetTime();
    if (s.tick != g.tick) {
        g.tick = s.tick;
        g.tickAt = now;
    }
    // While a world loads the game doesn't tick, and shows its loading screen: that's not ours
    // to cover.
    const bool loading = s.start.starting && now - g.tickAt > 0.4;
    const bool open = s.start.open && s.start.ours && !loading;
    if (open && !g_active) g.wishes.clear();
    if (!open && g_active) ImGui::GetIO().ClearInputKeys();  // the key that closed it is let go elsewhere
    g_active = open;
    if (!open) {
        if (!s.start.open) {  // starts afresh the next time
            g.drawer = g.shown = Drawer::None;
            g.slide = 0;
            g.ask.open = false;
            g.editing = g.sliding = -1;
            g.dragMod = 0;
        }
        return;
    }
    Frame fr{s.start, nullptr, ScreenFonts(), fonts::Get().screenHuge, fonts::Get().scale, ImGui::GetIO().DisplaySize, true};
    if (!fr.huge) fr.huge = fr.f.title;
    for (const auto& w : s.start.worlds)
        if (w.selected) fr.world = &w;
    ForgetWishes(fr);
    DrawScreen(fr);
}

bool Active() { return g_active; }

bool WantsKey(unsigned int vk) { return g_active && vk != 0x73 && vk != 0x12; }  // Alt+F4 still works

void Open(const char* what) {
    const std::string w = what;
    if (w == "rules") g.drawer = Drawer::Rules;
    if (w == "mods") g.drawer = Drawer::Mods;
    if (w == "host") g.drawer = Drawer::Host;
    if (w == "backups") g.drawer = Drawer::Backups;
    if (w == "delete") AskDeleteSave("Ocean", "Ocean", 0, 3);
    if (w == "changed") {
        g.drawer = Drawer::Rules;
        g.changedOnly = true;
    }
}

void Search(const char* text) {
    snprintf(g.search, sizeof(g.search), "%s", text);
    snprintf(g.modSearch, sizeof(g.modSearch), "%s", text);
}

void ShowCategory(int category) { g.category = std::clamp(category, 0, int(Category::Count) - 1); }

}  // namespace af::start_screen
