#include "render/options_screen.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include <imgui.h>

#include "core/config.h"
#include "game/option_list.h"
#include "game/options.h"
#include "render/controls.h"
#include "render/fonts.h"
#include "render/icons.h"
#include "render/screen_kit.h"
#include "render/ui_kit.h"

namespace af::options_screen {
namespace {

using namespace af::controls;
using namespace af::screen_kit;
using namespace af::ui;
using options::Category;
using options::Kind;
using options::Option;
using options::Store;
using options::Unit;

struct {
    int category = int(Category::Graphics);
    int pad = 0;  // the situation shown on the gamepad page
    bool toTop = false;
    char search[64] = "";
    double resetAsked = -10;
    Question ask;  // "are you sure"

    int editing = -1;  // the option whose box is being typed in
    bool editFocus = false;
    char edit[32] = "";
    int sliding = -1;
    struct Wish {
        float value;
        double at;
    };
    std::map<int, Wish> wishes;  // set by us, shown until the game has caught up

    int menu = -1;  // the option whose list is open, and the box it hangs from
    ImVec2 menuA, menuB;
    bool menuNew = false;

    double pictureAnswered = -10, waitedAt = -100;  // waited: for a key
} g;

std::atomic<bool> g_active{false};
std::atomic<int> g_waiting{-1};  // the use (of options::KeyUses()) that gets the next key

struct Frame : Look {
    const state::Options& s;
};

constexpr const char* kIcons[] = {icons::kMonitor, icons::kSparkles, icons::kVolume, icons::kMouse,   icons::kKeyboard,
                                  icons::kGamepad, icons::kVideo,    icons::kEye,    icons::kMessage, icons::kPuzzle};
static_assert(std::size(kIcons) == size_t(Category::Count));

const Option& Of(int option) { return options::All()[size_t(option)]; }

// --- Values --------------------------------------------------------------------------------

bool Ours(const Option& o) { return o.store == Store::Setting; }

bool Has(const Frame& fr, int option) {
    return Ours(Of(option)) || (option < int(fr.s.values.size()) && !std::isnan(fr.s.values[size_t(option)]));
}

float GameValue(const Frame& fr, int option) {
    const Option& o = Of(option);
    if (!Ours(o)) return fr.s.values[size_t(option)];
    if (o.kind == Kind::Switch) return config::GetBool(o.field, o.standard > 0.5f) ? 1.0f : 0.0f;  // without a standard: off
    return std::clamp(config::GetFloat(o.field, o.standard), o.low, o.high);
}

float ValueOf(const Frame& fr, int option) {
    const auto it = g.wishes.find(option);
    return it == g.wishes.end() ? GameValue(fr, option) : it->second.value;
}

void SetValue(int option, float value) {
    const Option& o = Of(option);
    g.wishes[option] = {value, ImGui::GetTime()};
    if (!Ours(o)) options::Set(option, value);
    else if (o.kind == Kind::Switch) config::SetBool(o.field, value > 0.5f);
    else if (g.sliding != option) config::SetFloat(o.field, value);  // only once let go: it's written to disk, and the HUD's fonts are made anew
}

void ForgetWishes(const Frame& fr) {
    const double now = ImGui::GetTime();
    std::erase_if(g.wishes, [&](const auto& w) {
        if (w.first == g.sliding) return false;
        const double age = now - w.second.at;
        const float near_ = Of(w.first).unit == Unit::X || Of(w.first).unit == Unit::Share ? 0.006f : 0.02f;
        return !Has(fr, w.first) || age > 1.5 || (age > 0.1 && std::fabs(GameValue(fr, w.first) - w.second.value) < near_);
    });
}

bool IsChanged(const Frame& fr, int option) { return Has(fr, option) && options::Changed(Of(option), ValueOf(fr, option)); }

int ChangedIn(const Frame& fr, int category) {
    int n = 0;
    for (int i = 0; i < int(options::All().size()); ++i) n += int(Of(i).category) == category && IsChanged(fr, i);
    return n;
}

const std::vector<std::string>& ChoicesOf(const Frame& fr, int option) {
    static const std::vector<std::string> none;
    return fr.s.choices && option < int(fr.s.choices->size()) ? (*fr.s.choices)[size_t(option)] : none;
}

// "1920x1080" -> "1920 x 1080"
std::string ChoiceName(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        const bool between = i > 0 && i + 1 < text.size() && isdigit(uint8_t(text[i - 1])) && isdigit(uint8_t(text[i + 1]));
        if (between && (text[i] == 'x' || text[i] == 'X')) out += " x ";
        else out += text[i];
    }
    return out;
}

// --- Controls ------------------------------------------------------------------------------

void Slider(const Frame& fr, int index, const Option& o, float value, float x, float cy, float w) {
    const float S = fr.S, knob = 10 * S;
    auto at = [&](float v) { return x + std::clamp((v - o.low) / (o.high - o.low), 0.0f, 1.0f) * w; };
    bool hovered = false;
    Hit("##slider", ImVec2(x - knob, cy - 16 * S), ImVec2(x + w + knob, cy + 16 * S), true, &hovered);
    if (ImGui::IsItemActivated()) g.sliding = index;
    if (g.sliding == index) {
        if (ImGui::IsItemActive()) {
            const float mouse = ImGui::GetIO().MousePos.x, step = o.unit == Unit::X ? 0.05f : o.unit == Unit::Share ? 0.01f : 1.0f;
            float v = o.low + std::clamp((mouse - x) / w, 0.0f, 1.0f) * (o.high - o.low);
            v = std::clamp(std::round(v / step) * step, std::max(o.low, o.least), o.high);
            if (std::fabs(mouse - at(o.standard)) < 5 * S) v = o.standard;  // easy to find again
            if (std::fabs(v - value) > 0.0001f) {
                SetValue(index, v);
                value = v;
            }
        } else {
            g.sliding = -1;
            if (g.wishes.contains(index)) SetValue(index, value);
        }
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pos = at(value), mark = std::round(at(o.standard));
    dl->AddRectFilled(ImVec2(x, cy - 3 * S), ImVec2(x + w, cy + 3 * S), Col(kWhite, 0.15f), 3 * S);
    if (pos > x + 1) dl->AddRectFilled(ImVec2(x, cy - 3 * S), ImVec2(pos, cy + 3 * S), Col(kXp, 1), 3 * S);
    if (!std::isnan(o.standard)) dl->AddRectFilled(ImVec2(mark - S, cy - 8 * S), ImVec2(mark + S, cy + 8 * S), Col(kWhite, 0.5f));
    dl->AddCircleFilled(ImVec2(pos, cy + 1 * S), knob + 1 * S, Col({0, 0, 0}, 0.5f), 32);
    dl->AddCircleFilled(ImVec2(pos, cy), hovered || g.sliding == index ? knob * 1.12f : knob, Col(kWhite, 1), 32);
}

// A number as typed, with a comma or a percent sign if they like.
bool Parse(const Option& o, std::string text, float& value) {
    std::replace(text.begin(), text.end(), ',', '.');
    char* end = nullptr;
    value = std::strtof(text.c_str(), &end);
    if (end == text.c_str() || !std::isfinite(value)) return false;
    if (o.unit == Unit::Share) value /= 100;
    value = std::clamp(value, std::max(o.low, o.least), o.high);
    return true;
}

void ValueBox(const Frame& fr, int index, const Option& o, float value, bool changed, float x, float cy, float w) {
    const float S = fr.S, h = 36 * S;
    const ImVec2 a(std::round(x), std::round(cy - h / 2)), b(a.x + w, a.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const std::string text = options::Format(o, value);
    if (g.editing == index) {
        if (g.editFocus) ImGui::SetKeyboardFocusHere();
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
            if (!ImGui::IsKeyPressed(ImGuiKey_Escape, false) && Parse(o, g.edit, typed)) SetValue(index, typed);
            g.editing = -1;
        }
        g.editFocus = false;
        dl->AddRect(a, b, Col(kXp, 1), 7 * S, 0, 1.5f * S);
        return;
    }
    bool hovered = false;
    if (Hit("##value", a, b, true, &hovered)) {
        g.editing = index;
        g.editFocus = true;
        snprintf(g.edit, sizeof(g.edit), "%s", text.substr(0, text.find('%')).c_str());
    }
    dl->AddRectFilled(a, b, Col({0, 0, 0}, 0.45f), 7 * S);
    dl->AddRect(a, b, changed ? Col(kGold, 1) : Col(kWhite, hovered ? 0.4f : 0.12f), 7 * S, 0, 1 * S);
    Text(dl, fr.f.text, (a.x + b.x - Width(fr.f.text, text)) / 2, cy, Col(changed ? kGold : kWhite, 1), text);
}

float SegmentWidth(const Frame& fr, const std::vector<std::string>& choices) {
    float w = 84 * fr.S;
    for (const std::string& c : choices) w = std::max(w, Width(fr.f.label, c) + 30 * fr.S);
    return std::round(w);
}

// The choices side by side; returns the one clicked, or -1.
int Segments(const Frame& fr, const std::vector<std::string>& choices, int chosen, int fixed, float right, float cy) {
    const float S = fr.S, each = SegmentWidth(fr, choices), h = 38 * S, w = each * float(choices.size()) + 6 * S;
    const ImVec2 a(std::round(right - w), std::round(cy - h / 2)), b(a.x + w, a.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(Mix(kPanel, kWhite, 0.10f), 1), 9 * S);
    int clicked = -1;
    for (int i = 0; i < int(choices.size()); ++i) {
        const ImVec2 c0(a.x + 3 * S + each * float(i), a.y + 3 * S), c1(c0.x + each, b.y - 3 * S);
        bool hovered = false;
        ImGui::PushID(i);
        if (Hit("##choice", c0, c1, i != fixed && i != chosen, &hovered)) clicked = i;
        ImGui::PopID();
        if (i == chosen) dl->AddRectFilled(c0, c1, Col(Mix(kPanel, kXp, 0.55f), 1), 7 * S);
        else if (hovered) dl->AddRectFilled(c0, c1, Col(kWhite, 0.10f), 7 * S);
        Text(dl, fr.f.label, (c0.x + c1.x - Width(fr.f.label, choices[size_t(i)])) / 2, cy, Col(kWhite, i == chosen ? 1.0f : 0.78f), choices[size_t(i)]);
    }
    return clicked;
}

// A box with the choice in it that opens the list of all of them.
void ListBox(const Frame& fr, int index, const std::string& chosen, float x, float cy, float w) {
    const float S = fr.S, h = 38 * S;
    const ImVec2 a(std::round(x), std::round(cy - h / 2)), b(a.x + w, a.y + h);
    bool hovered = false;
    if (Hit("##list", a, b, true, &hovered)) {
        g.menu = index;
        g.menuA = a;
        g.menuB = b;
        g.menuNew = true;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(Mix(kPanel, kWhite, hovered ? 0.18f : 0.10f), 1), 9 * S);
    Text(dl, fr.f.text, a.x + 16 * S, cy, Col(kWhite, 1), Shorten(fr.f.text, chosen, w - 60 * S));
    Icon(dl, icons::kChevronDown, ImVec2(b.x - 22 * S, cy), 18 * S, Col(kWhite, 0.8f));
}

void OpenList(const Frame& fr) {
    const float S = fr.S, rowH = 42 * S;
    const std::vector<std::string>& choices = ChoicesOf(fr, g.menu);
    const int chosen = int(std::lround(ValueOf(fr, g.menu)));
    std::vector<int> rows;
    for (int i = 0; i < int(choices.size()); ++i)
        if (i == chosen || Lower(choices[size_t(i)]) != "custom") rows.push_back(i);  // "Custom" can't be picked, only be so
    const float all = rowH * float(rows.size()) + 12 * S, h = std::min(all, 10.5f * rowH);
    const bool below = g.menuB.y + 6 * S + h < fr.screen.y - 20 * S;
    const ImVec2 a(g.menuA.x, std::round(below ? g.menuB.y + 6 * S : std::max(20 * S, g.menuA.y - 6 * S - h))), b(g.menuB.x, a.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(a.x - 2 * S, a.y + 4 * S), ImVec2(b.x + 2 * S, b.y + 10 * S), Col({0, 0, 0}, 0.5f), 12 * S);
    dl->AddRectFilled(a, b, Col(Mix(kPanel, kWhite, 0.08f), 1), 10 * S);
    dl->AddRect(a, b, Col(kWhite, 0.2f), 10 * S, 0, 1 * S);
    const bool away = ImGui::IsMouseClicked(0) && !ImGui::IsMouseHoveringRect(a, b, false) && !g.menuNew;
    if (BeginList("##choices", fr, ImVec2(a.x + 6 * S, a.y + 6 * S), ImVec2(b.x - 6 * S, b.y - 6 * S))) {
        ImDrawList* ldl = ImGui::GetWindowDrawList();
        const float w = b.x - a.x - 12 * S - (all > h ? 14 * S : 0);
        float y = ImGui::GetCursorScreenPos().y;
        for (const int i : rows) {
            const ImVec2 r0(a.x + 6 * S, y), r1(r0.x + w, y + rowH);
            bool hovered = false;
            ImGui::PushID(i);
            if (Hit("##row", r0, r1, true, &hovered)) {
                if (i != chosen) SetValue(g.menu, float(i));
                g.menu = -1;
            }
            ImGui::PopID();
            if (i == chosen && g.menuNew) ImGui::SetScrollHereY(0.5f);
            if (i == chosen || hovered) ldl->AddRectFilled(r0, r1, Col(i == chosen ? Mix(kPanel, kXp, 0.45f) : Mix(kPanel, kWhite, 0.18f), 1), 7 * S);
            Text(ldl, fr.f.text, r0.x + 10 * S, (r0.y + r1.y) / 2, Col(kWhite, 1), ChoiceName(choices[size_t(i)]));
            y += rowH;
            if (g.menu < 0) break;
        }
        ListEnd(y - 1);
    }
    EndList();
    g.menuNew = false;
    if (away) g.menu = -1;
}

// --- Rows ----------------------------------------------------------------------------------

// One option; returns its height.
float OptionRow(const Frame& fr, int index, float x, float y, float w) {
    const Option& o = Of(index);
    const float S = fr.S, value = ValueOf(fr, index);
    const bool changed = options::Changed(o, value);
    const float gap = 18 * S, box = 88 * S, controls = x + w - 46 * S;  // the rest is for putting it back
    const std::vector<std::string>& choices = ChoicesOf(fr, index);

    float controlW = 52 * S;
    const float segments = SegmentWidth(fr, choices) * float(choices.size()) + 6 * S, sliderW = std::clamp(w * 0.30f, 150 * S, 340 * S);
    const bool list = o.kind == Kind::Choice && (choices.size() > 5 || segments > w * 0.55f);
    if (o.kind == Kind::Choice) controlW = list ? 260 * S : segments;
    if (o.kind == Kind::Slider) controlW = sliderW + gap + 6 * S + box;
    const std::string label = o.label ? o.label : "";
    if (o.kind == Kind::Action) controlW = ButtonWidth(fr, label) - 20 * S;

    const float nameW = controls - controlW - gap - x;
    const std::vector<std::string> names = Wrap(fr.f.text, o.name, nameW), lines = o.help[0] ? Wrap(fr.f.label, o.help, nameW) : std::vector<std::string>{};
    const float nameH = 25 * S, lineH = 22 * S, textH = nameH * float(names.size()) + lineH * float(lines.size());
    const float h = std::max(54 * S, std::round(textH + 22 * S)), cy = std::round(y + h / 2);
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
        Text(dl, fr.f.label, x, ty + lineH / 2, Col(kWhite, 0.65f), line);
        ty += lineH;
    }
    switch (o.kind) {
        case Kind::Switch:
            if (Toggle(fr, "##switch", value > 0.5f, controls, cy)) SetValue(index, value > 0.5f ? 0.0f : 1.0f);
            break;
        case Kind::Slider:
            Slider(fr, index, o, value, controls - controlW + 6 * S, cy, sliderW - 6 * S);
            ValueBox(fr, index, o, value, changed, controls - box, cy, box);
            break;
        case Kind::Choice: {
            const int chosen = int(std::lround(value));
            if (list) {
                ListBox(fr, index, chosen >= 0 && chosen < int(choices.size()) ? ChoiceName(choices[size_t(chosen)]) : "", controls - controlW, cy, controlW);
            } else if (const int clicked = Segments(fr, choices, chosen, -1, controls, cy); clicked >= 0) {
                SetValue(index, float(clicked));
            }
            break;
        }
        case Kind::Action:
            if (Button(fr, nullptr, label, ImVec2(controls - controlW, cy - 19 * S), ImVec2(controls, cy + 19 * S), true)) options::Press(index);
            break;
    }
    if (changed && IconButton("##undo", icons::kUndo, ImVec2(x + w - 16 * S, cy), 20 * S, kGold)) SetValue(index, o.standard);
    dl->AddLine(ImVec2(x, y + h), ImVec2(x + w, y + h), Col(kWhite, 0.07f), 1);
    ImGui::PopID();
    return h;
}

// The overall quality, which sets most of the rest: a card of its own over the graphics.
float QualityCard(const Frame& fr, int index, float x, float y, float w) {
    const Option& o = Of(index);
    const float S = fr.S, h = 78 * S, cy = y + h / 2;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(x - 18 * S, y), ImVec2(x + w, y + h), Col(Mix(kPanel, kWhite, 0.05f), 1), 10 * S);
    Text(dl, fr.f.heading, x, cy - 13 * S, Col(kWhite, 1), o.name);
    Text(dl, fr.f.label, x, cy + 15 * S, Col(kWhite, 0.65f), o.help);
    const std::vector<std::string>& choices = ChoicesOf(fr, index);
    ImGui::PushID(index);
    const int custom = int(choices.size()) - 1;  // what it is once one of them is changed
    if (const int clicked = Segments(fr, choices, int(std::lround(ValueOf(fr, index))), custom, x + w - 20 * S, cy); clicked >= 0) SetValue(index, float(clicked));
    ImGui::PopID();
    return h + 8 * S;
}

float Heading(const Frame& fr, const std::string& text, float x, float y, bool first) {
    const float S = fr.S, gap = first ? 0 : 22 * S;
    Text(ImGui::GetWindowDrawList(), fr.f.heading, x, y + gap + 20 * S, Col(kXp, 1), text);
    return gap + 44 * S;
}

void KeyRow(const Frame& fr, int use, float x, float y, float w) {
    const float S = fr.S, h = 48 * S, cy = std::round(y + h / 2);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (y + h < dl->GetClipRectMin().y || y > dl->GetClipRectMax().y) return;
    const bool waiting = g_waiting == use;
    const std::string key = options::KeyName((*fr.s.keys)[size_t(use)]);
    const std::string text = waiting ? "Press a key" : key.empty() ? "No key" : key;
    const float capW = std::max(112 * S, Width(fr.f.text, text) + 32 * S), capH = 36 * S;
    const ImVec2 b(x + w, std::round(cy + capH / 2)), a(std::round(b.x - capW), b.y - capH);
    Text(dl, fr.f.text, x, cy, Col(kWhite, 1), Shorten(fr.f.text, options::KeyUses()[size_t(use)].name, w - capW - 14 * S));
    bool hovered = false;
    ImGui::PushID(use);
    if (Hit("##key", a, b, true, &hovered)) g_waiting = use;
    ImGui::PopID();
    dl->AddRectFilled(a, b, Col(waiting ? Mix(kPanel, kXp, 0.45f) : Mix(kPanel, kWhite, hovered ? 0.20f : 0.11f), 1), 7 * S);
    dl->AddRect(a, b, waiting ? Col(kXp, 1) : Col(kWhite, hovered ? 0.4f : 0.14f), 7 * S, 0, 1 * S);
    Text(dl, fr.f.text, (a.x + b.x - Width(fr.f.text, text)) / 2, cy, Col(key.empty() && !waiting ? kGold : kWhite, 1), text);
    dl->AddLine(ImVec2(x, y + h), ImVec2(x + w, y + h), Col(kWhite, 0.07f), 1);
}

// The keys whose name has the word in it, in two columns; returns where they end.
float Keys(const Frame& fr, const std::string& word, float x, float y, float w, int& shown) {
    if (!fr.s.keys) return y;
    const float S = fr.S, between = 44 * S, colW = std::floor((w - between) / 2), rowH = 48 * S;
    const auto& uses = options::KeyUses();
    for (int group = 0; group < int(options::KeyGroup::Count); ++group) {
        const std::string name = options::KeyGroupName(options::KeyGroup(group));
        std::vector<int> rows;
        for (int i = 0; i < int(uses.size()); ++i) {
            if (int(uses[size_t(i)].group) != group || (*fr.s.keys)[size_t(i)].empty()) continue;
            const std::string about = std::string(uses[size_t(i)].name) + "\nkeys\n" + options::KeyName((*fr.s.keys)[size_t(i)]);
            if (word.empty() || Contains(Lower(about), word) || Lower(name).starts_with(word)) rows.push_back(i);
        }
        if (rows.empty()) continue;
        y += Heading(fr, word.empty() ? name : "Keys: " + name, x, y, shown == 0);
        const int lines = int(rows.size() + 1) / 2;  // down the left column, then the right one
        for (int i = 0; i < int(rows.size()); ++i) KeyRow(fr, rows[size_t(i)], x + float(i / lines) * (colW + between), y + float(i % lines) * rowH, colW);
        y += float(lines) * rowH;
        shown += int(rows.size());
    }
    return y;
}

std::vector<std::string> Lines(const std::string& text) {
    std::vector<std::string> out;
    for (size_t at = 0; at < text.size();) {
        const size_t next = std::min(text.find('\n', at), text.size());
        out.push_back(text.substr(at, next - at));
        at = next + 1;
    }
    return out;
}

float Gamepad(const Frame& fr, float x, float y, float w) {
    const float S = fr.S;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!fr.s.gamepad || fr.s.gamepad->empty()) {
        Text(dl, fr.f.text, x, y + 26 * S, Col(kWhite, 0.65f), "The game doesn't say what the buttons do.");
        return y + 52 * S;
    }
    const auto& pages = *fr.s.gamepad;
    g.pad = std::clamp(g.pad, 0, int(pages.size()) - 1);
    Text(dl, fr.f.text, x, y + 16 * S, Col(kWhite, 0.75f), "What the buttons do. The game has no way to change them.");
    y += 46 * S;
    float px = x;  // the situations, over as many lines as they need
    for (int i = 0; i < int(pages.size()); ++i) {
        const float pw = std::round(Width(fr.f.text, pages[size_t(i)].name) + 36 * S), h = 40 * S;
        if (px > x && px + pw > x + w) {
            px = x;
            y += h + 10 * S;
        }
        const ImVec2 a(px, std::round(y)), b(px + pw, a.y + h);
        const bool on = i == g.pad;
        bool hovered = false;
        ImGui::PushID(i);
        if (Hit("##pad", a, b, true, &hovered)) g.pad = i;
        ImGui::PopID();
        dl->AddRectFilled(a, b, Col(on ? Mix(kPanel, kXp, 0.36f) : Mix(kPanel, kWhite, hovered ? 0.18f : 0.09f), 1), h / 2);
        if (on) dl->AddRect(a, b, Col(kXp, 0.9f), h / 2, 0, 1 * S);
        Text(dl, fr.f.text, a.x + 18 * S, (a.y + b.y) / 2, Col(kWhite, 1), pages[size_t(i)].name);
        px += pw + 10 * S;
    }
    y += 62 * S;
    const state::GamepadPage& page = pages[size_t(g.pad)];
    const float between = 44 * S, colW = std::floor((w - between) / 2), buttonW = 150 * S;
    const int lines = int(page.buttons.size() + 1) / 2;
    float ends[2] = {y, y};
    for (int i = 0; i < int(page.buttons.size()); ++i) {
        const int col = i / std::max(lines, 1);
        const float cx = x + float(col) * (colW + between);
        std::vector<std::string> use;
        for (const std::string& line : Lines(page.buttons[size_t(i)].second))
            for (std::string& part : Wrap(fr.f.text, line, colW - buttonW)) use.push_back(std::move(part));
        const float top = ends[col], rowH = std::max(44 * S, 26 * S * float(use.size()) + 18 * S);
        Text(dl, fr.f.text, cx, top + rowH / 2, Col(kXp, 1), page.buttons[size_t(i)].first);
        for (int l = 0; l < int(use.size()); ++l)
            Text(dl, fr.f.text, cx + buttonW, top + rowH / 2 + (float(l) - float(use.size() - 1) / 2) * 26 * S, Col(kWhite, 1), use[size_t(l)]);
        ends[col] += rowH;
        dl->AddLine(ImVec2(cx, ends[col]), ImVec2(cx + colW, ends[col]), Col(kWhite, 0.07f), 1);
    }
    y = std::max(ends[0], ends[1]);
    if (!page.combos.empty()) {
        y += Heading(fr, "Together", x, y, false);
        for (const std::string& line : Lines(page.combos))
            for (const std::string& part : Wrap(fr.f.text, line, w)) {
                Text(dl, fr.f.text, x, y + 15 * S, Col(kWhite, 1), part);
                y += 30 * S;
            }
    }
    return y;
}

// --- The panel -----------------------------------------------------------------------------

void Categories(const Frame& fr, float x, float y, float w) {
    const float S = fr.S;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int c = 0; c < int(Category::Count); ++c) {
        const ImVec2 a(x, std::round(y + float(c) * 56 * S)), b(x + w, a.y + 52 * S);
        const bool on = !g.search[0] && g.category == c;
        const float cy = (a.y + b.y) / 2;
        bool hovered = false;
        ImGui::PushID(c);
        if (Hit("##category", a, b, true, &hovered)) {
            g.category = c;
            g.search[0] = 0;
            g.toTop = true;
            g.resetAsked = -10;
        }
        ImGui::PopID();
        if (on || hovered) dl->AddRectFilled(a, b, Col(on ? Mix(kPanel, kXp, 0.30f) : Mix(kPanel, kWhite, 0.08f), 1), 9 * S);
        Icon(dl, kIcons[c], ImVec2(a.x + 27 * S, cy), 22 * S, Col(on ? kXp : kWhite, on ? 1.0f : 0.75f));
        Text(dl, fr.f.text, a.x + 52 * S, cy, Col(kWhite, on ? 1.0f : 0.9f), options::CategoryName(Category(c)));
        if (const int n = ChangedIn(fr, c)) {
            const std::string count = std::to_string(n);
            Text(dl, fr.f.text, b.x - 16 * S - Width(fr.f.text, count), cy, Col(kGold, 1), count);
        }
    }
}

// Puts back what's on the page; `end`: where the button ends.
void PutBack(const Frame& fr, float end, float cy) {
    const float S = fr.S, h = 42 * S;
    if (g.category == int(Category::Keys) && !g.search[0]) {
        const std::string label = "Put all keys back";
        const float x = end - ButtonWidth(fr, label);
        if (Button(fr, icons::kUndo, label, ImVec2(x, cy - h / 2), ImVec2(end, cy + h / 2), true))
            g.ask = {true, "Put all keys back?", "Every key goes back to the game's own, the gamepad's too.", "Keep mine", "Put them back", icons::kUndo, kGold,
                     [] { options::ResetKeys(); }};
        return;
    }
    const int changed = g.search[0] ? 0 : ChangedIn(fr, g.category);
    if (!changed) return;
    // Takes a second click, as there's no undo for it.
    const bool sure = ImGui::GetTime() - g.resetAsked < 5;
    const std::string label = sure ? "Yes, put " + std::to_string(changed) + " back" : "Put " + std::to_string(changed) + " back";
    const float x = end - ButtonWidth(fr, label);
    ImGui::PushID("reset");
    if (Button(fr, icons::kUndo, label, ImVec2(x, cy - h / 2), ImVec2(end, cy + h / 2), true, sure ? kGold : kWhite)) {
        if (sure && ImGui::GetTime() - g.resetAsked > 0.5) {  // not by a double click
            for (int i = 0; i < int(options::All().size()); ++i)
                if (int(Of(i).category) == g.category && IsChanged(fr, i)) SetValue(i, Of(i).standard);
            g.resetAsked = -10;
        } else if (!sure) {
            g.resetAsked = ImGui::GetTime();
        }
    }
    ImGui::PopID();
}

void Page(const Frame& fr, ImVec2 a, ImVec2 b) {
    const float S = fr.S;
    const bool searching = g.search[0] != 0;
    const bool waiting = g_waiting >= 0;
    if (waiting) g.waitedAt = ImGui::GetTime();
    if (searching ? ImGui::GetTime() - g.waitedAt < 15 : g.category == int(Category::Keys)) {  // stays above the list
        const std::string note = waiting           ? "Press the new key or mouse button. Escape leaves it as it is."
                                 : !fr.s.keyNote.empty() ? fr.s.keyNote
                                                         : "Click a key to change it, then press the new one.";
        Text(ImGui::GetWindowDrawList(), fr.f.text, a.x + 18 * S, a.y + 16 * S, waiting || fr.s.keyNote.empty() ? Col(kWhite, 0.75f) : Col(kGold, 1),
             Shorten(fr.f.text, note, b.x - a.x - 40 * S));
        a.y += 42 * S;
    }
    if (BeginList("##options", fr, a, b)) {
        if (g.toTop) ImGui::SetScrollY(0);
        g.toTop = false;
        const float x = a.x + 18 * S, w = b.x - 30 * S - x;
        float y = ImGui::GetCursorScreenPos().y;
        const std::string word = Lower(g.search);
        std::string heading;
        int shown = 0;
        const auto& all = options::All();
        for (int i = 0; i < int(all.size()); ++i) {
            const Option& o = all[size_t(i)];
            if (!Has(fr, i) || (!searching && int(o.category) != g.category)) continue;
            const std::string category = options::CategoryName(o.category), group = o.group ? o.group : "";
            if (searching && !Contains(Lower(std::string(o.name) + "\n" + o.help + "\n" + group + "\n" + category), word)) continue;
            if (!searching && std::string(o.field) == "GraphicsQualityComboBox") {
                y += QualityCard(fr, i, x, y, w);
                ++shown;
                continue;
            }
            const std::string over = !searching ? group : group.empty() ? category : category + ": " + group;
            if (!over.empty() && over != heading) y += Heading(fr, over, x, y, shown == 0);
            heading = over;
            y += OptionRow(fr, i, x, y, w);
            ++shown;
        }
        if (searching || g.category == int(Category::Keys)) y = Keys(fr, word, x, y, w, shown);
        if (!searching && g.category == int(Category::Gamepad)) {
            y = Gamepad(fr, x, y, w);
            ++shown;
        }
        if (!shown) {
            Text(ImGui::GetWindowDrawList(), fr.f.text, x, y + 26 * S, Col(kWhite, 0.65f), searching ? "No option like that." : "Nothing here.");
            y += 52 * S;
        }
        ListEnd(y + 14 * S);
    }
    EndList();
}

void Panel(const Frame& fr, ImVec2 a, ImVec2 b) {
    const float S = fr.S, left = a.x + 30 * S, right = b.x - 30 * S, headY = a.y + 50 * S;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(Mix(kPanel, {0, 0, 0}, 0.15f), 1), 14 * S);
    dl->AddRect(a, b, Col(kWhite, 0.13f), 14 * S, 0, 1 * S);
    Text(dl, fr.f.title, left, headY, Col(kWhite, 1), "Options");
    if (IconButton("##close", icons::kX, ImVec2(right - 12 * S, headY), 22 * S, kWhite)) options::Close();
    // The search stays where it is, whatever the button beside it says.
    PutBack(fr, right - 42 * S, headY);
    const float end = right - 42 * S - ButtonWidth(fr, "Put all keys back"), searchW = 360 * S;
    if (Input(fr, "##search", "Search all options", true, g.search, sizeof(g.search), end - 20 * S - searchW, headY, searchW, 40 * S)) g.toTop = true;

    float navW = 0;
    for (int c = 0; c < int(Category::Count); ++c) navW = std::max(navW, Width(fr.f.text, options::CategoryName(Category(c))));
    navW = std::max(290 * S, std::round(navW + 110 * S));
    Categories(fr, left, a.y + 100 * S, navW);
    Page(fr, ImVec2(left + navW + 12 * S, a.y + 100 * S), ImVec2(b.x - 12 * S, b.y - 16 * S));
}

void PictureDialog(const Frame& fr) {
    Question q;
    q.open = true;
    q.title = "Keep it like this?";
    q.text = "If you don't answer, it goes back in " + std::to_string(fr.s.pictureAsk) + (fr.s.pictureAsk == 1 ? " second." : " seconds.");
    q.no = "Go back";
    q.yes = "Keep it";
    q.icon = icons::kCheck;
    bool keep = false;
    q.action = [&] { keep = true; };
    AskDialog(fr, q);
    if (!q.open) {
        options::KeepPicture(keep);
        g.pictureAnswered = ImGui::GetTime();
    }
}

void DrawScreen(const Frame& fr) {
    const float S = fr.S;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(fr.screen);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    constexpr ImGuiWindowFlags kStill = ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    const ImGuiWindowFlags flags = kStill | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##af_options", nullptr, flags)) {
        ImGui::PushFont(fr.f.text);
        const bool picture = fr.s.pictureAsk > 0 && ImGui::GetTime() - g.pictureAnswered > 0.5;
        if (g_waiting < 0 && ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ImGui::IsAnyItemActive()) {  // in a text field it only leaves the field
            if (picture) {
                options::KeepPicture(false);
                g.pictureAnswered = ImGui::GetTime();
            } else if (g.ask.open) {
                g.ask.open = false;
            } else if (g.menu >= 0) {
                g.menu = -1;
            } else if (g.search[0]) {
                g.search[0] = 0;
                g.toTop = true;
            } else {
                options::Close();
            }
        }
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(0, 0), fr.screen, Col({0, 0, 0}, 0.6f));

        const float w = std::min(1500 * S, fr.screen.x - 40 * S), h = std::min(960 * S, fr.screen.y - 40 * S);
        const ImVec2 a(std::round((fr.screen.x - w) / 2), std::round((fr.screen.y - h) / 2)), b(a.x + w, a.y + h);
        ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.0f);
        ImGui::BeginDisabled(picture || g.ask.open || g.menu >= 0);
        ImGui::SetCursorScreenPos(a);
        if (ImGui::BeginChild("##panel", ImVec2(w, h), ImGuiChildFlags_None, kStill)) Panel(fr, a, b);
        ImGui::EndChild();
        ImGui::EndDisabled();
        ImGui::PopStyleVar();
        if (picture || g.ask.open || g.menu >= 0) {  // a child of its own, to lie on top
            ImGui::SetCursorScreenPos(ImVec2(0, 0));
            if (ImGui::BeginChild("##over", fr.screen, ImGuiChildFlags_None, kStill)) {
                if (picture) PictureDialog(fr);
                else if (g.ask.open) AskDialog(fr, g.ask);
                else OpenList(fr);
            }
            ImGui::EndChild();
        }
        ImGui::PopFont();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

}  // namespace

void Draw(const state::Snapshot& s) {
    const bool open = s.options.open && s.options.ours;
    if (!open && g_active) ImGui::GetIO().ClearInputKeys();  // the key that closed it is let go elsewhere
    g_active = open;
    if (!open) {
        g_waiting = -1;
        g.wishes.clear();
        g.ask.open = false;
        g.editing = g.sliding = g.menu = -1;
        g.resetAsked = -10;
        if (!s.options.open) g.search[0] = 0;
        return;
    }
    const Frame fr{{ScreenFonts(), fonts::Get().scale, ImGui::GetIO().DisplaySize}, s.options};
    ForgetWishes(fr);
    DrawScreen(fr);
}

bool Active() { return g_active; }

bool WantsKey(unsigned int vk) { return g_active && vk != VK_F4 && vk != VK_MENU; }  // Alt+F4 still works

bool TakeKey(UINT msg, WPARAM wp, LPARAM lp) {
    const int use = g_waiting;
    if (use < 0) return false;
    int key = 0;
    switch (msg) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            const bool extended = lp & (1 << 24);
            key = int(wp);
            if (wp == VK_ESCAPE) {
                g_waiting = -1;
                return true;
            }
            if (wp == VK_SHIFT) key = int(MapVirtualKeyW(UINT(lp >> 16) & 0xFF, MAPVK_VSC_TO_VK_EX));
            if (wp == VK_CONTROL) key = extended ? VK_RCONTROL : VK_LCONTROL;
            if (wp == VK_MENU) key = extended ? VK_RMENU : VK_LMENU;
            break;
        }
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: key = VK_LBUTTON; break;
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK: key = VK_RBUTTON; break;
        case WM_MBUTTONDOWN:
        case WM_MBUTTONDBLCLK: key = VK_MBUTTON; break;
        case WM_XBUTTONDOWN:
        case WM_XBUTTONDBLCLK: key = HIWORD(wp) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2; break;
        case WM_MOUSEWHEEL: key = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? options::kWheelUp : options::kWheelDown; break;
        default: return false;  // a release goes the usual way, so nothing stays pressed
    }
    if (key) {
        options::SetKey(use, key);
        g_waiting = -1;
    }
    return true;
}

void ShowCategory(int category) { g.category = std::clamp(category, 0, int(Category::Count) - 1); }

void Search(const char* text) { snprintf(g.search, sizeof(g.search), "%s", text); }

void WaitForKey(int use) { g_waiting = use; }

}  // namespace af::options_screen
