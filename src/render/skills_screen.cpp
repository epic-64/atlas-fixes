#include "render/skills_screen.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>

#include "core/config.h"
#include "game/skills.h"
#include "render/fonts.h"
#include "render/game_textures.h"
#include "render/icons.h"
#include "render/skill_chart.h"
#include "render/skill_tree.h"
#include "render/ui_kit.h"

namespace af::skills_screen {
namespace {

using namespace af::ui;
using skill_tree::Card;
using skill_tree::Edge;
using skill_tree::List;
using skill_tree::Tree;
using state::Skill;

// --- State ---------------------------------------------------------------------------------

struct {
    float alpha = 0;
    int discipline = 0;
    const void* selected = nullptr;  // a skill's class
    bool reveal = false;             // scroll the selected card into view
    char search[64] = "";
    std::shared_ptr<const List> list;    // the one on show
    int treeFor = -1;                    // the discipline `tree` was built for, from `list`
    Tree tree;
    std::map<const void*, float> flash;  // just learned: 1, fading
    double asked = -10;                  // when Learn was last clicked
} g;

// The star chart's own state. Its view: how far it's zoomed in, and which point of the chart
// is in the middle of the screen; both ease towards their targets.
struct {
    std::shared_ptr<const List> list;  // what `chart` was built from
    skill_chart::Chart chart;
    float zoom = 1, zoomTo = 1;
    ImVec2 middle{0, 0}, middleTo{0, 0};
    bool anchored = false;  // zooming with the wheel: `anchor` stays under `anchorMouse`
    ImVec2 anchor{0, 0}, anchorMouse{0, 0};
    const void* panelFor = nullptr;  // the skill the panel was placed for
    bool panelLeft = false;          // ... on the left, as it would cover that skill
} sky;

// Shared with the window procedure (game thread).
std::atomic<bool> g_active{false}, g_captureAll{false}, g_typing{false};
std::atomic<float> g_x0{0}, g_y0{0}, g_x1{0}, g_y1{0};

struct Fonts {
    ImFont *text, *label, *title, *heading;
};
Fonts ScreenFonts() {
    const fonts::Set& f = fonts::Get();
    if (!f.screenText) return {f.text, f.label, f.title, f.heading};
    return {f.screenText, f.screenLabel, f.screenTitle, f.screenHeading};
}

// --- Text ----------------------------------------------------------------------------------

float Width(ImFont* font, const std::string& text) { return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, text.c_str()).x; }

// Text with its capitals centred on `cy`.
void Text(ImDrawList* dl, ImFont* font, float x, float cy, ImU32 color, const std::string& text) {
    dl->AddText(font, font->FontSize, ImVec2(std::round(x), CentredTextY(font, cy)), color, text.c_str());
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

// Breaks at spaces and after hyphens, but not before a lone digit ("Tier 2").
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

// Short enough for a tab.
std::string TabName(const std::string& name) {
    constexpr const char* kShort[][2] = {{"Construction & Mercantilism", "Construction"}, {"Melee Weaponry", "Melee"},
                                         {"Ranged Weaponry", "Ranged"},                    {"Cooking & Farming", "Cooking"},
                                         {"Quest Skills", "Quests"}};
    for (auto& [full, brief] : kShort)
        if (name == full) return brief;
    return name;
}

const char* Points(int n) { return n == 1 ? "point" : "points"; }

// --- Cards ---------------------------------------------------------------------------------

enum class Look { Learned, Can, Dear, Locked };  // Dear: everything but the points

struct CardView {
    const Card* card;
    Look look = Look::Learned;
    int next = -1;    // the rank to learn next, -1 when all are
    int learned = 0;  // how many are
};

CardView View(const List& list, const Card& card, int points) {
    CardView v{&card};
    for (int i : card.ranks) {
        if (list[size_t(i)].learned) ++v.learned;
        else if (v.next < 0) v.next = i;
    }
    if (v.next >= 0) {
        const Skill& s = list[size_t(v.next)];
        v.look = !s.available ? Look::Locked : s.cost <= points ? Look::Can : Look::Dear;
    }
    return v;
}

// The skill a click on the card is about: the next rank, or the last when all are learned.
int Main(const CardView& v) { return v.next >= 0 ? v.next : v.card->ranks.back(); }

// `under`: written below the name instead of the cost (search results: the discipline).
bool DrawCard(ImDrawList* dl, const List& list, const CardView& v, ImVec2 a, ImVec2 size, bool selected, const std::string& under,
              float A, float S) {
    const Fonts f = ScreenFonts();
    const ImVec2 b(a.x + size.x, a.y + size.y);
    const bool some = v.learned > 0, can = v.look == Look::Can, bright = some || can || v.look == Look::Dear;
    ImGui::SetCursorScreenPos(a);
    ImGui::PushID(v.card->ranks[0]);
    const bool clicked = ImGui::InvisibleButton("card", size), hovered = ImGui::IsItemHovered();
    ImGui::PopID();

    const float round = 10 * S;
    const Rgb fill = bright ? Rgb{0.070f, 0.090f, 0.114f} : Rgb{0.055f, 0.070f, 0.090f};
    dl->AddRectFilled(a, b, Col(hovered ? Mix(fill, kWhite, 0.07f) : fill, A), round);
    float flash = 0;
    for (int i : v.card->ranks)
        if (auto it = g.flash.find(list[size_t(i)].cls); it != g.flash.end()) flash = std::max(flash, it->second);
    if (flash > 0) dl->AddRectFilled(a, b, Col(kXp, 0.45f * flash * A), round);
    if (can) dl->AddRect(a, b, Col(kGold, A), round, 0, 2 * S);
    else if (some) dl->AddRect(a, b, Col(kXp, A), round, 0, 2 * S);
    else if (v.look == Look::Dear) dl->AddRect(a, b, Col(kGold, 0.45f * A), round, 0, 2 * S);
    else dl->AddRect(a, b, Col(kWhite, 0.12f * A), round, 0, 1 * S);
    if (selected)
        dl->AddRect(ImVec2(a.x - 4 * S, a.y - 4 * S), ImVec2(b.x + 4 * S, b.y + 4 * S), Col(kWhite, A), round + 4 * S, 0, 2.5f * S);

    const Skill& shown = list[size_t(Main(v))];
    const float icon = 54 * S, cy = (a.y + b.y) / 2, light = bright ? 1.0f : 0.5f;
    const ImVec2 i0(a.x + 8 * S, cy - icon / 2), i1(i0.x + icon, i0.y + icon);
    GameIcon(dl, shown.icon, v.card->name, i0, i1, Col({light, light, light}, A), A);

    // The name on up to two lines, in the smaller font if it needs more room.
    const float tx = i1.x + 10 * S, tw = b.x - 6 * S - tx;
    ImFont* font = f.text;
    std::vector<std::string> lines = Wrap(font, v.card->name, tw);
    if (lines.size() > 2 || std::any_of(lines.begin(), lines.end(), [&](const std::string& l) { return Width(font, l) > tw; })) {
        font = f.label;
        lines = Wrap(font, v.card->name, tw);
    }
    while (lines.size() > 2) {
        lines[1] += " " + lines[2];
        lines.erase(lines.begin() + 2);
    }
    const float lead = font->FontSize * 0.86f, foot = f.label->FontSize * 0.75f;
    const float block = float(lines.size()) * lead + 5 * S + foot;
    float y = cy - block / 2 + lead / 2;
    for (const std::string& l : lines) {
        Text(dl, font, tx, y, Col(kWhite, (bright ? 1.0f : 0.62f) * A), Shorten(font, l, tw));
        y += lead;
    }

    // Below: a pip per rank, and what the next one costs.
    const float fy = cy + block / 2 - foot / 2;
    float x = tx;
    if (v.card->ranks.size() > 1) {
        const float pw = (v.card->ranks.size() > 4 ? 12 : 19) * S, ph = 7 * S;
        for (int i : v.card->ranks) {
            const bool have = list[size_t(i)].learned;
            dl->AddRectFilled(ImVec2(x, fy - ph / 2), ImVec2(x + pw, fy + ph / 2),
                              have ? Col(kXp, A) : i == v.next && can ? Col(kGold, A) : Col(kWhite, 0.17f * A), ph / 2);
            x += pw + 4 * S;
        }
        x += 5 * S;
    }
    if (!under.empty()) {
        Text(dl, f.label, x, fy, Col(kWhite, 0.62f * A), Shorten(f.label, under, b.x - 6 * S - x));
    } else if (v.next < 0) {
        Icon(dl, icons::kCheck, ImVec2(x + 8 * S, fy), 18 * S, Col(kXp, A));
    } else {
        Text(dl, f.label, x, fy, can ? Col(kGold, A) : Col(kWhite, 0.62f * A),
             shown.manual ? std::to_string(shown.cost) + " pts" : std::string("Not learned"));
    }
    return clicked;
}

// --- Parts of the screen -----------------------------------------------------------------------

void Tabs(ImDrawList* dl, const state::Skills& s, ImVec2 a, float width, float height, float A, float S) {
    const Fonts f = ScreenFonts();
    int count = 0;
    for (const auto& d : s.disciplines) count += d.shown;
    if (!count) return;
    const float gap = 4 * S, w = (width - gap * float(count - 1)) / float(count);
    float x = a.x;
    for (int d = 0; d < int(s.disciplines.size()); ++d) {
        const state::Discipline& disc = s.disciplines[size_t(d)];
        if (!disc.shown) continue;
        const ImVec2 t0(std::round(x), a.y), t1(std::round(x + w), a.y + height);
        x += w + gap;
        ImGui::SetCursorScreenPos(t0);
        ImGui::PushID(d);
        const bool clicked = ImGui::InvisibleButton("tab", ImVec2(t1.x - t0.x, height)), hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        if (clicked) {
            g.discipline = d;
            g.selected = nullptr;
            g.search[0] = 0;
        }
        const bool on = d == g.discipline && !g.search[0];
        if (on) {
            dl->AddRectFilled(t0, t1, Col(Mix(kPanel, kXp, 0.38f), A), 10 * S);
            dl->AddRect(t0, t1, Col(kXp, 0.85f * A), 10 * S, 0, 1 * S);
        } else if (hovered) {
            dl->AddRectFilled(t0, t1, Col(kWhite, 0.07f * A), 10 * S);
        }
        const float ink = (disc.open ? (on || hovered ? 1.0f : 0.82f) : (on || hovered ? 0.75f : 0.5f)) * A;
        const float cx = (t0.x + t1.x) / 2, icon = 32 * S, iy = t0.y + 8 * S;
        if (disc.icon) GameIcon(dl, disc.icon, disc.name, ImVec2(cx - icon / 2, iy), ImVec2(cx + icon / 2, iy + icon), Col(kWhite, ink), ink);
        else Icon(dl, icons::kStar, ImVec2(cx, iy + icon / 2), 28 * S, Col(kWhite, ink));
        const std::string name = Shorten(f.label, TabName(disc.name), t1.x - t0.x - 6 * S);
        Text(dl, f.label, cx - Width(f.label, name) / 2, t1.y - 17 * S, Col(kWhite, ink), name);

        // How many skills could be learned right now, or a lock.
        int ready = 0;
        for (const Skill& k : *s.list) ready += k.discipline == d && k.available && k.cost <= s.points;
        const ImVec2 corner(cx + icon / 2 + 16 * S, t0.y + 17 * S);
        if (!disc.open) {
            Icon(dl, icons::kLock, corner, 17 * S, Col(kWhite, ink));
        } else if (ready > 0) {
            const std::string n = std::to_string(ready);
            const float tw = Width(f.label, n), hh = 11 * S, hw = std::max(tw / 2 + 6 * S, hh);
            dl->AddRectFilled(ImVec2(corner.x - hw, corner.y - hh), ImVec2(corner.x + hw, corner.y + hh), Col(kGold, A), hh);
            Text(dl, f.label, corner.x - tw / 2, corner.y, Col(kPanel, A), n);
        }
    }
}

// Scrolls the current child window with the wheel (sideways if that's the only way to go,
// or with Shift) and by dragging it.
void Pan(float S) {
    if (!ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) return;
    const ImGuiIO& io = ImGui::GetIO();
    // With Shift held ImGui already turns the wheel into a sideways one.
    if (io.MouseWheelH != 0) ImGui::SetScrollX(ImGui::GetScrollX() - io.MouseWheelH * 180 * S);
    if (io.MouseWheel != 0) {
        if (ImGui::GetScrollMaxY() > 0) ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseWheel * 100 * S);
        else ImGui::SetScrollX(ImGui::GetScrollX() - io.MouseWheel * 180 * S);
    }
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 6 * S)) {
        ImGui::SetScrollX(ImGui::GetScrollX() - io.MouseDelta.x);
        ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseDelta.y);
    }
}

bool BeginScroll(const char* id, ImVec2 a, ImVec2 size, float S) {
    ImGui::SetCursorScreenPos(a);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 10 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    return ImGui::BeginChild(id, size, ImGuiChildFlags_None,
                             ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}

void EndScroll() {
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

void DrawTree(const state::Skills& s, const std::vector<int>& path, ImVec2 a, ImVec2 size, float A, float S) {
    const List& list = *g.list;
    const Tree& t = g.tree;
    const ImVec2 card(224 * S, 76 * S);
    const float edge = 8 * S, bar = 12 * S;  // room for the selection's outline and a scroll bar
    const float availW = size.x - 2 * edge - card.x, availH = size.y - 2 * edge - bar - card.y;
    const float stepX = t.columns > 1 ? std::clamp(availW / float(t.columns - 1), card.x + 36 * S, card.x + 120 * S) : 0;
    const float stepY = t.rows > 1 ? std::clamp(availH / (t.rows - 1), card.y + 12 * S, card.y + 26 * S) : 0;
    const float w = float(std::max(0, t.columns - 1)) * stepX + card.x + 2 * edge;
    const float h = std::max(0.0f, t.rows - 1) * stepY + card.y + 2 * edge;

    ImGui::PushID(g.discipline);  // each tree keeps its own scroll position
    if (BeginScroll("##tree", a, size, S)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 start = ImGui::GetCursorScreenPos();
        // Centred when it's smaller than the space.
        const ImVec2 o(std::round(start.x + edge + std::max(0.0f, (size.x - w) / 2)),
                       std::round(start.y + edge + std::max(0.0f, (size.y - bar - h) / 2)));
        auto at = [&](const Card& c) { return ImVec2(std::round(o.x + float(c.column) * stepX), std::round(o.y + c.row * stepY)); };

        // Lines, the plain ones first, so the ones that matter lie on top.
        auto onPath = [&](int skill) { return std::find(path.begin(), path.end(), skill) != path.end(); };
        for (int pass = 0; pass < 3; ++pass)
            for (const Edge& e : t.edges) {
                const Card &from = t.cards[size_t(e.from)], &to = t.cards[size_t(e.to)];
                const int kind = onPath(e.skill) ? 2 : list[size_t(e.skill)].learned ? 1 : 0;
                if (kind != pass) continue;
                const ImVec2 p(at(from).x + card.x, at(from).y + card.y / 2), q(at(to).x, at(to).y + card.y / 2);
                // One bend, right before the card or right after its parent: whichever keeps
                // the long stretch clear of the cards in between.
                auto blocked = [&](float row) {
                    return std::any_of(t.cards.begin(), t.cards.end(), [&](const Card& c) {
                        return c.column > from.column && c.column < to.column && std::fabs(c.row - row) * stepY < card.y / 2 + 2 * S;
                    });
                };
                const float half = (stepX - card.x) / 2;
                const float mx = std::round(blocked(from.row) && !blocked(to.row) ? p.x + half : q.x - half);
                const ImU32 col = kind == 2 ? Col(kGold, A) : kind == 1 ? Col(kXp, A) : Col(kWhite, 0.24f * A);
                const ImVec2 pts[] = {p, ImVec2(mx, p.y), ImVec2(mx, q.y), q};
                if (std::fabs(p.y - q.y) < 1) dl->AddLine(p, q, col, (kind ? 3 : 2) * S);
                else dl->AddPolyline(pts, 4, col, ImDrawFlags_None, (kind ? 3 : 2) * S);
            }

        for (const Card& c : t.cards) {
            const CardView v = View(list, c, s.points);
            const bool selected = std::any_of(c.ranks.begin(), c.ranks.end(), [&](int i) { return list[size_t(i)].cls == g.selected; });
            const ImVec2 p = at(c);
            if (selected && g.reveal) {  // the least scrolling that shows it
                const float l = p.x - start.x - edge, r = p.x - start.x + card.x + edge;
                const float u = p.y - start.y - edge, d = p.y - start.y + card.y + edge + bar;
                ImGui::SetScrollX(std::min(std::max(ImGui::GetScrollX(), r - size.x), l));
                ImGui::SetScrollY(std::min(std::max(ImGui::GetScrollY(), d - size.y), u));
                g.reveal = false;
            }
            if (DrawCard(dl, list, v, p, card, selected, {}, A, S)) g.selected = list[size_t(Main(v))].cls;
        }
        Pan(S);
        ImGui::SetCursorPos(ImVec2(0, 0));
        ImGui::Dummy(ImVec2(std::max(1.0f, w), std::max(1.0f, h)));
    }
    EndScroll();
    ImGui::PopID();
}

// Whether its name, or the name of something it lets you craft, has the (lower case) text in it.
bool Matches(const Skill& k, const std::string& needle) {
    auto has = [&](const std::string& name) { return Lower(name).find(needle) != std::string::npos; };
    return has(k.name) || std::any_of(k.items.begin(), k.items.end(), [&](const state::SkillItem& it) { return has(it.name); });
}

// What the search found, as cards.
void DrawResults(const state::Skills& s, ImVec2 a, ImVec2 size, float A, float S) {
    const List& list = *g.list;
    const Fonts f = ScreenFonts();
    const std::string needle = Lower(g.search);
    std::vector<Card> found;
    for (int i = 0; i < int(list.size()); ++i)
        if (Matches(list[size_t(i)], needle)) found.push_back({{i}, list[size_t(i)].name});
    if (BeginScroll("##results", a, size, S)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 o = ImGui::GetCursorScreenPos();
        const float edge = 8 * S, gap = 14 * S, inner = size.x - 2 * edge - 12 * S;
        const int cols = std::max(1, int((inner + gap) / (280 * S + gap)));
        const ImVec2 card(std::floor((inner - float(cols - 1) * gap) / float(cols)), 76 * S);
        for (size_t i = 0; i < found.size(); ++i) {
            const Skill& k = list[size_t(found[i].ranks[0])];
            const ImVec2 p(o.x + edge + float(int(i) % cols) * (card.x + gap), o.y + edge + float(int(i) / cols) * (card.y + gap));
            if (DrawCard(dl, list, View(list, found[i], s.points), p, card, k.cls == g.selected,
                         TabName(s.disciplines[size_t(k.discipline)].name), A, S)) {
                g.selected = k.cls;  // off to its tree
                g.discipline = k.discipline;
                g.search[0] = 0;
                g.reveal = true;
            }
        }
        if (found.empty()) {
            const char* msg = "No skill by that name, and none that lets you craft it";
            Text(dl, f.text, a.x + (size.x - Width(f.text, msg)) / 2, a.y + 60 * S, Col(kWhite, 0.62f * A), msg);
        }
        Pan(S);
        ImGui::SetCursorPos(ImVec2(0, 0));
        ImGui::Dummy(ImVec2(1, 2 * edge + float((int(found.size()) + cols - 1) / cols) * (card.y + gap)));
    }
    EndScroll();
}

// A big button; greyed out and dead when not enabled.
bool BigButton(const std::string& label, ImVec2 a, ImVec2 size, bool enabled, float A, float S) {
    const Fonts f = ScreenFonts();
    ImGui::SetCursorScreenPos(a);
    const bool clicked = ImGui::InvisibleButton("##learn", size) && enabled;
    const bool hovered = enabled && ImGui::IsItemHovered(), held = enabled && ImGui::IsItemActive();
    const Rgb base = enabled ? Mix(kPanel, kXp, held ? 0.7f : hovered ? 0.6f : 0.48f) : Mix(kPanel, kWhite, 0.08f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 b(a.x + size.x, a.y + size.y);
    dl->AddRectFilled(a, b, Col(base, A), 10 * S);
    dl->AddRect(a, b, enabled ? Col(kXp, 0.85f * A) : Col(kWhite, 0.1f * A), 10 * S, 0, 1 * S);
    const std::string text = Shorten(f.text, label, size.x - 16 * S);
    Text(dl, f.text, (a.x + b.x - Width(f.text, text)) / 2, (a.y + b.y) / 2, Col(kWhite, (enabled ? 1.0f : 0.65f) * A), text);
    return clicked;
}

constexpr float kChip = 30;

// A button per rank of a skill, to look at each.
void RankChips(ImDrawList* dl, const Card& card, int selected, float x, float cy, float A, float S) {
    const List& list = *g.list;
    const Fonts f = ScreenFonts();
    const float chip = kChip * S;
    for (int r = 0; r < int(card.ranks.size()); ++r) {
        const Skill& k = list[size_t(card.ranks[size_t(r)])];
        const ImVec2 c0(std::round(x), std::round(cy - chip / 2)), c1(c0.x + chip, c0.y + chip);
        ImGui::SetCursorScreenPos(c0);
        ImGui::PushID(r);
        if (ImGui::InvisibleButton("rank", ImVec2(chip, chip))) g.selected = k.cls;
        const bool hovered = ImGui::IsItemHovered(), on = card.ranks[size_t(r)] == selected;
        ImGui::PopID();
        dl->AddRectFilled(c0, c1, k.learned ? Col(Mix(kPanel, kXp, hovered ? 0.5f : 0.38f), A) : Col(kWhite, (hovered ? 0.16f : 0.08f) * A), 7 * S);
        if (on) dl->AddRect(c0, c1, Col(kWhite, A), 7 * S, 0, 2 * S);
        const std::string n = std::to_string(r + 1);
        Text(dl, f.label, (c0.x + c1.x - Width(f.label, n)) / 2, cy, Col(kWhite, (on ? 1.0f : 0.8f) * A), n);
        x += chip + 6 * S;
    }
}

// The name, with a button per rank to look at the others.
void DetailsName(ImDrawList* dl, int selected, float x, float cy, float width, float A, float S) {
    const List& list = *g.list;
    const Fonts f = ScreenFonts();
    const Card* card = nullptr;
    for (const Card& c : g.tree.cards)
        if (std::find(c.ranks.begin(), c.ranks.end(), selected) != c.ranks.end()) card = &c;
    const int ranks = card ? int(card->ranks.size()) : 1;
    const float chipsW = ranks > 1 ? float(ranks) * (kChip + 6) * S + 12 * S : 0;
    const std::string name = Shorten(f.heading, list[size_t(selected)].name, width - chipsW);
    Text(dl, f.heading, x, cy, Col(kWhite, A), name);
    if (ranks < 2) return;
    x += Width(f.heading, name) + 18 * S;
    RankChips(dl, *card, selected, x, cy, A, S);
}

std::string Description(const Skill& k) {
    std::string text = k.description;
    for (size_t p; (p = text.find("\n\n")) != std::string::npos;) text.erase(p, 1);  // blank lines only cost room
    return text;
}

// Scrolls if it's long.
void DetailsDescription(int selected, ImVec2 a, ImVec2 size, float S) {
    const std::string text = Description((*g.list)[size_t(selected)]);
    ImGui::SetCursorScreenPos(a);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 8 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 0.88f));
    ImGui::PushID(selected);
    if (ImGui::BeginChild("##description", size, ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground)) {
        ImGui::PushTextWrapPos(size.x - 14 * S);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
    ImGui::PopID();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

// What a skill opens: whole disciplines, items to craft.
std::vector<state::SkillItem> Unlocks(const state::Skills& s, const Skill& k) {
    std::vector<state::SkillItem> out;
    for (int d : k.opens)
        if (s.disciplines[size_t(d)].shown) out.push_back({s.disciplines[size_t(d)].name + " skills", s.disciplines[size_t(d)].icon});
    out.insert(out.end(), k.items.begin(), k.items.end());
    return out;
}

// What it opens, and what comes along with it.
void DetailsUnlocks(ImDrawList* dl, const state::Skills& s, int selected, const std::vector<int>& path, ImVec2 a, ImVec2 b, float A, float S) {
    const List& list = *g.list;
    const Fonts f = ScreenFonts();
    const Skill& k = list[size_t(selected)];
    const float em = f.label->FontSize * 0.75f, w = b.x - a.x;
    const std::vector<state::SkillItem> entries = Unlocks(s, k);
    std::string first;  // everything that has to be learned before it
    for (size_t i = 0; i + 1 < path.size(); ++i) first += (i ? ", " : "") + list[size_t(path[i])].name;
    constexpr const char* kFirst = "Needs first:";

    if (entries.empty()) {
        if (first.empty()) return;
        Text(dl, f.label, a.x, a.y + em / 2, Col(kGold, A), kFirst);
        const float lead = em * 1.5f;
        std::vector<std::string> lines = Wrap(f.label, first, w);
        const size_t fit = size_t(std::max(1.0f, (b.y - a.y - em) / lead));
        if (lines.size() > fit) {
            lines[fit - 1] += " " + lines[fit];  // too long now: ends in dots
            lines.resize(fit);
        }
        for (size_t i = 0; i < lines.size(); ++i)
            Text(dl, f.label, a.x, a.y + em / 2 + lead * float(i + 1), Col(kWhite, 0.88f * A), Shorten(f.label, lines[i], w));
        return;
    }

    float y = a.y, bottom = b.y;
    if (!first.empty()) {
        const float cy = b.y - em / 2, lw = Width(f.label, kFirst) + 8 * S;
        Text(dl, f.label, a.x, cy, Col(kGold, A), kFirst);
        Text(dl, f.label, a.x + lw, cy, Col(kWhite, 0.88f * A), Shorten(f.label, first, w - lw));
        bottom -= em + 8 * S;
    }
    Text(dl, f.label, a.x, y + em / 2, Col(kWhite, 0.62f * A), "Unlocks");
    y += em + 9 * S;

    // Two to a row. What doesn't fit is counted, and everything listed on hover.
    const float box = 34 * S, rowH = box + 4 * S, colW = w / 2;
    const int rows = std::max(1, int((bottom - y + 8 * S) / rowH)), count = int(entries.size());
    const bool over = count > rows * 2;
    const int shown = over ? rows * 2 - 1 : count;
    bool cut = over;
    for (int i = 0; i < shown; ++i) {
        const state::SkillItem& e = entries[size_t(i)];
        const float ex = a.x + float(i % 2) * colW, ey = y + float(i / 2) * rowH;
        const bool alone = i == count - 1 && i % 2 == 0;  // its name may use the whole row
        GameIcon(dl, e.icon, e.name, ImVec2(ex, ey), ImVec2(ex + box, ey + box), Col(kWhite, A), A);
        const std::string name = Shorten(f.text, e.name, (alone ? w : colW) - box - 19 * S);
        cut |= name != e.name;
        Text(dl, f.text, ex + box + 9 * S, ey + box / 2, Col(kWhite, 0.95f * A), name);
    }
    if (over)
        Text(dl, f.text, a.x + colW, y + float(shown / 2) * rowH + box / 2, Col(kWhite, 0.65f * A),
             "and " + std::to_string(count - shown) + " more");
    if (cut && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(a, ImVec2(b.x, bottom))) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * S, 11 * S));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.97f));
        if (ImGui::BeginTooltip()) {
            constexpr size_t kRows = 20;  // per column: some skills unlock 60 items
            for (size_t i = 0; i < entries.size(); i += kRows) {
                if (i) ImGui::SameLine(0, 30 * S);
                ImGui::BeginGroup();
                for (size_t j = i; j < std::min(i + kRows, entries.size()); ++j) ImGui::TextUnformatted(entries[j].name.c_str());
                ImGui::EndGroup();
            }
            ImGui::EndTooltip();
        }
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
    }
}

// What it costs, and the button that learns it with everything it needs.
void DetailsLearn(ImDrawList* dl, const state::Snapshot& snap, int selected, const std::vector<int>& path, float x, float right, float cy,
                  float A, float S) {
    const List& list = *g.list;
    const Fonts f = ScreenFonts();
    const int points = snap.skills.points;
    int cost = 0, level = 0;
    bool quest = false;
    for (int i : path) {
        const Skill& k = list[size_t(i)];
        cost += k.cost;
        level = std::max(level, k.level);
        quest |= !k.manual;
    }
    std::string label, caption, value;
    bool ready = false, missing = false;
    if (list[size_t(selected)].learned) {
        label = "Learned";
    } else if (quest) {
        label = "Not for points: earned in the world";
    } else {
        label = path.size() > 1 ? "Learn " + std::to_string(path.size()) + " skills" : "Learn";
        label += " \xC2\xB7 " + std::to_string(cost) + " " + Points(cost);
        if (level > snap.player.level) {
            missing = true;
            caption = "Needs character level";
            value = std::to_string(level);
        } else if (cost > points) {
            missing = true;
            caption = "Points missing";
            value = std::to_string(cost - points);
        } else {
            caption = "Points left after";
            value = std::to_string(points - cost) + " of " + std::to_string(points);
            ready = ImGui::GetTime() - g.asked > 1.0;  // not twice while the game works on it
        }
    }
    const float bh = 52 * S, by = std::round(caption.empty() ? cy - bh / 2 : cy - 6 * S), ly = by - 24 * S;
    Text(dl, f.label, x, ly, Col(kWhite, 0.68f * A), caption);
    Text(dl, f.text, right - Width(f.text, value), ly, missing ? Col(kWarn, A) : Col(kWhite, A), value);
    if (BigButton(label, ImVec2(x, by), ImVec2(right - x, bh), ready, A, S)) {
        std::vector<const void*> classes;
        for (int i : path) classes.push_back(list[size_t(i)].cls);
        skills::Learn(std::move(classes));
        g.asked = ImGui::GetTime();
    }
}

void Details(const state::Snapshot& snap, int selected, const std::vector<int>& path, ImVec2 a, ImVec2 b, float A, float S) {
    const Fonts f = ScreenFonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col({0, 0, 0}, 0.32f * A), 12 * S);
    const float pad = 18 * S, cy = (a.y + b.y) / 2;
    if (selected < 0) {
        const char* msg = "Select a skill to see what it does";
        Text(dl, f.text, (a.x + b.x - Width(f.text, msg)) / 2, cy, Col(kWhite, 0.62f * A), msg);
        return;
    }
    const Skill& k = (*g.list)[size_t(selected)];
    const float icon = b.y - a.y - 2 * pad;
    GameIcon(dl, k.icon, k.name, ImVec2(a.x + pad, a.y + pad), ImVec2(a.x + pad + icon, a.y + pad + icon), Col(kWhite, A), A);

    // Columns: the text, what it unlocks, the button.
    const float textX = a.x + pad + icon + 22 * S, learnX = b.x - pad - 330 * S;
    const float lineX = std::round(textX + (learnX - textX) * 0.52f), textW = lineX - textX - 22 * S, nameY = a.y + pad + 12 * S;
    DetailsName(dl, selected, textX, nameY, textW, A, S);
    const float descY = nameY + 22 * S;
    DetailsDescription(selected, ImVec2(textX, descY), ImVec2(textW, b.y - 10 * S - descY), S);
    dl->AddLine(ImVec2(lineX, a.y + pad), ImVec2(lineX, b.y - pad), Col(kWhite, 0.1f * A), 1 * S);
    DetailsUnlocks(dl, snap.skills, selected, path, ImVec2(lineX + 22 * S, a.y + pad), ImVec2(learnX - 24 * S, b.y - pad), A, S);
    DetailsLearn(dl, snap, selected, path, learnX, b.x - pad, cy, A, S);
}

int Find(const List& list, const void* cls) {
    for (size_t i = 0; cls && i < list.size(); ++i)
        if (list[i].cls == cls) return int(i);
    return -1;
}

void EnsureTree() {
    if (g.treeFor == g.discipline) return;
    g.tree = skill_tree::Build(*g.list, g.discipline);
    g.treeFor = g.discipline;
}

// A new list: light up what has been learned since the last one, and if that was the selected
// skill, go on to its card's next rank.
void TakeList(const std::shared_ptr<const List>& list) {
    if (g.list)
        for (const Skill& k : *list)
            if (int old = k.learned ? Find(*g.list, k.cls) : -1; old >= 0 && !(*g.list)[size_t(old)].learned) g.flash[k.cls] = 1;
    g.list = list;
    g.treeFor = -1;
    const int now = Find(*list, g.selected);
    if (now < 0 || !g.flash.contains(g.selected)) return;
    const Tree tree = skill_tree::Build(*list, (*list)[size_t(now)].discipline);
    for (const Card& c : tree.cards)
        if (std::find(c.ranks.begin(), c.ranks.end(), now) != c.ranks.end()) g.selected = (*list)[size_t(Main(View(*list, c, 0)))].cls;
}

constexpr const char* kChartKey = "skills:chart";  // the chart instead of the trees
constexpr float kPillH = 40;

float PointsWidth(const state::Skills& s, float S) {
    return Width(ScreenFonts().text, std::to_string(s.points) + " " + Points(s.points) + " to spend") + 58 * S;
}

void PointsPill(ImDrawList* dl, const state::Skills& s, float x, float cy, float A, float S) {
    const Fonts f = ScreenFonts();
    const bool some = s.points > 0;
    const Rgb ink = some ? kGold : kWhite;
    const ImVec2 b0(std::round(x), std::round(cy - kPillH * S / 2)), b1(b0.x + PointsWidth(s, S), b0.y + kPillH * S);
    dl->AddRectFilled(b0, b1, Col(some ? Mix(kPanel, kGold, 0.13f) : Mix(kPanel, kWhite, 0.05f), A), kPillH * S / 2);
    dl->AddRect(b0, b1, Col(ink, (some ? 0.6f : 0.15f) * A), kPillH * S / 2, 0, 1 * S);
    Icon(dl, icons::kStar, ImVec2(b0.x + 23 * S, cy), 18 * S, Col(ink, (some ? 1.0f : 0.65f) * A));
    Text(dl, f.text, b0.x + 40 * S, cy, Col(ink, (some ? 1.0f : 0.75f) * A),
         std::to_string(s.points) + " " + Points(s.points) + " to spend");
}

void SearchBox(ImDrawList* dl, float x, float cy, float w, float back, float A, float S) {
    const Fonts f = ScreenFonts();
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, kPillH * S / 2);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(42 * S, (kPillH * S - f.text->FontSize) / 2));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, back));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, std::min(1.0f, back + 0.1f)));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, std::min(1.0f, back + 0.2f)));
    ImGui::SetCursorScreenPos(ImVec2(std::round(x), std::round(cy - kPillH * S / 2)));
    ImGui::SetNextItemWidth(w);
    ImGui::InputTextWithHint("##search", "Search skills and items", g.search, sizeof(g.search));
    g_typing = ImGui::IsItemActive();
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(2);
    Icon(dl, icons::kSearch, ImVec2(x + 23 * S, cy), 18 * S, Col(kWhite, 0.65f * A));
}

// The Trees / Chart switch, its right end at `right`. Returns its left end.
float StyleSwitch(ImDrawList* dl, float right, float cy, float A, float S) {
    const Fonts f = ScreenFonts();
    constexpr const char* kNames[] = {"Trees", "Chart"};
    const bool chart = config::GetBool(kChartKey, false);
    float widths[2], total = 0;
    for (int i = 0; i < 2; ++i) total += widths[i] = std::round(Width(f.text, kNames[i]) + 32 * S);
    const float x0 = std::round(right - total), y0 = std::round(cy - kPillH * S / 2), y1 = y0 + kPillH * S;
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(right, y1), Col(Mix(kPanel, kWhite, 0.04f), A), kPillH * S / 2);
    dl->AddRect(ImVec2(x0, y0), ImVec2(right, y1), Col(kWhite, 0.15f * A), kPillH * S / 2, 0, 1 * S);
    float x = x0;
    for (int i = 0; i < 2; ++i) {
        const ImVec2 a(x, y0), b(x + widths[i], y1);
        const bool on = chart == (i == 1);
        ImGui::SetCursorScreenPos(a);
        const bool clicked = ImGui::InvisibleButton(kNames[i], ImVec2(widths[i], y1 - y0)), hovered = ImGui::IsItemHovered();
        if (on) {
            dl->AddRectFilled(a, b, Col(Mix(kPanel, kXp, 0.38f), A), kPillH * S / 2);
            dl->AddRect(a, b, Col(kXp, 0.85f * A), kPillH * S / 2, 0, 1 * S);
        }
        Text(dl, f.text, (a.x + b.x - Width(f.text, kNames[i])) / 2, cy, Col(kWhite, (on || hovered ? 1.0f : 0.7f) * A), kNames[i]);
        if (clicked && !on) {
            config::SetBool(kChartKey, i == 1);
            // Whatever is selected comes along.
            if (int k = Find(*g.list, g.selected); k >= 0) g.discipline = (*g.list)[size_t(k)].discipline;
            g.reveal = true;
        }
        x += widths[i];
    }
    return x0;
}

// The line below the tabs: the tree's name and progress, the switch, the search, the points.
void Header(ImDrawList* dl, const state::Skills& s, float x0, float x1, float cy, float A, float S) {
    const Fonts f = ScreenFonts();
    const bool searching = g.search[0] != 0;
    const std::string title = searching ? "Search" : s.disciplines[size_t(g.discipline)].name;
    Text(dl, f.title, x0, cy, Col(kWhite, A), title);
    if (!searching) {
        int have = 0, all = 0;
        for (const Skill& k : *g.list) {
            all += k.discipline == g.discipline;
            have += k.discipline == g.discipline && k.learned;
        }
        Text(dl, f.label, x0 + Width(f.title, title) + 16 * S, cy + 3 * S, Col(kWhite, 0.62f * A),
             std::to_string(have) + " of " + std::to_string(all) + " learned");
    }
    const float left = StyleSwitch(dl, x1, cy, A, S);
    const float points = left - 14 * S - PointsWidth(s, S);
    PointsPill(dl, s, points, cy, A, S);
    SearchBox(dl, points - 14 * S - 320 * S, cy, 320 * S, 0.45f, A, S);
}

// --- The star chart ------------------------------------------------------------------------------

// Where the chart is on screen.
struct ChartView {
    ImVec2 centre, scale;  // the middle of the screen's part for it; pixels per chart unit at the current zoom
    ImVec2 At(skill_chart::Point p) const { return {centre.x + (p.x - sky.middle.x) * scale.x, centre.y + (p.y - sky.middle.y) * scale.y}; }
    ImVec2 From(ImVec2 m) const { return {sky.middle.x + (m.x - centre.x) / scale.x, sky.middle.y + (m.y - centre.y) / scale.y}; }
};

constexpr float kMaxZoom = 4.0f;

// Eases the view to where it should be. `a`, `b`: the part of the screen the whole chart fits in.
ChartView MoveView(ImVec2 a, ImVec2 b) {
    const ImVec2 centre((a.x + b.x) / 2, (a.y + b.y) / 2);
    const ImVec2 fit((b.x - a.x) / 2 / skill_chart::kRadiusX, (b.y - a.y) / 2 / skill_chart::kRadiusY);
    const float dt = ImGui::GetIO().DeltaTime;
    sky.zoom = std::fabs(sky.zoomTo - sky.zoom) < 0.002f ? sky.zoomTo : Approach(sky.zoom, sky.zoomTo, 12.0f, dt);
    const ImVec2 scale(fit.x * sky.zoom, fit.y * sky.zoom);
    if (sky.anchored) {
        sky.middleTo = sky.middle = ImVec2(sky.anchor.x - (sky.anchorMouse.x - centre.x) / scale.x, sky.anchor.y - (sky.anchorMouse.y - centre.y) / scale.y);
        if (sky.zoom == sky.zoomTo) sky.anchored = false;
    }
    // Zoomed out it stays put; zoomed in it can go a little past its edges.
    auto limit = [](ImVec2 p, float zoom) {
        const float past = std::clamp(zoom - 1, 0.0f, 1.0f) * 0.15f, part = 1 - 1 / zoom + past;
        const float x = skill_chart::kRadiusX * part, y = skill_chart::kRadiusY * part;
        return ImVec2(std::clamp(p.x, -x, x), std::clamp(p.y, -y, y));
    };
    sky.middleTo = limit(sky.middleTo, sky.zoomTo);
    sky.middle.x = Approach(sky.middle.x, sky.middleTo.x, 12.0f, dt);
    sky.middle.y = Approach(sky.middle.y, sky.middleTo.y, 12.0f, dt);
    sky.middle = limit(sky.middle, sky.zoom);
    return {centre, scale};
}

// Zooms in on a discipline.
void Focus(int discipline) {
    float x0 = FLT_MAX, y0 = FLT_MAX, x1 = -FLT_MAX, y1 = -FLT_MAX;
    for (const skill_chart::Star& s : sky.chart.stars) {
        if (s.discipline != discipline) continue;
        x0 = std::min(x0, s.at.x), x1 = std::max(x1, s.at.x);
        y0 = std::min(y0, s.at.y), y1 = std::max(y1, s.at.y);
    }
    if (x1 < x0) return;
    sky.zoomTo = std::clamp(std::min(2 * skill_chart::kRadiusX / (x1 - x0 + 160), 2 * skill_chart::kRadiusY / (y1 - y0 + 90)), 1.5f, 3.5f);
    sky.middleTo = ImVec2((x0 + x1) / 2, (y0 + y1) / 2);
    sky.anchored = false;
}

float StarRadius(const skill_chart::Star& star, float S) { return (star.middle ? 16.0f : 17.0f) * std::pow(sky.zoom, 0.7f) * S; }

// `size`: 1 the whole star with its icon, towards 0 only a dot.
void DrawStar(ImDrawList* dl, const CardView& v, ImVec2 p, float full, float size, bool selected, bool hovered, bool lit, float A, float S) {
    const List& list = *g.list;
    const float dot = 5.5f * S, r = dot + (full - dot) * size;
    const bool bright = v.learned > 0 || v.look != Look::Locked || lit;
    float flash = 0;
    for (int i : v.card->ranks)
        if (auto it = g.flash.find(list[size_t(i)].cls); it != g.flash.end()) flash = std::max(flash, it->second);
    if (flash > 0) dl->AddCircleFilled(p, r * (1.2f + 0.9f * flash), Col(kXp, 0.5f * flash * A));
    dl->AddCircleFilled(p, r, Col({0.05f, 0.065f, 0.085f}, A));
    if (size < 1) dl->AddCircleFilled(p, r, Col(kWhite, 0.2f * (1 - size) * A));
    if (size > 0.3f) {
        const Skill& shown = list[size_t(Main(v))];
        const float light = bright ? 1.0f : hovered ? 0.85f : 0.5f, alpha = (size - 0.3f) / 0.7f * A;
        const ImVec2 a(p.x - r, p.y - r), b(p.x + r, p.y + r);
        if (ImTextureID tex = game_textures::Get(shown.icon)) dl->AddImageRounded(tex, a, b, ImVec2(0, 0), ImVec2(1, 1), Col({light, light, light}, alpha), r);
        else GameIcon(dl, nullptr, v.card->name, a, b, 0, light * alpha);
    }
    // The ring has a part for each rank, clockwise from the top.
    const int ranks = int(v.card->ranks.size());
    const float part = 2 * 3.14159265f / float(ranks), gap = 3.0f * S / r;
    for (int n = 0; n < ranks; ++n) {
        const int i = v.card->ranks[size_t(n)];
        const bool next = i == v.next;
        const ImU32 ink = list[size_t(i)].learned ? Col(kXp, A)
                          : next && v.look == Look::Can ? Col(kGold, A)
                          : next && v.look == Look::Dear ? Col(kGold, 0.5f * A)
                                                         : Col(kWhite, (lit ? 0.7f : 0.25f) * A);
        const float width = (bright ? 2.4f : 1.4f) * S;
        if (ranks == 1) {
            dl->AddCircle(p, r, ink, 0, width);
            break;
        }
        const float from = -3.14159265f / 2 + part * float(n);
        dl->PathArcTo(p, r, from + gap, from + part - gap);
        dl->PathStroke(ink, ImDrawFlags_None, width);
    }
    if (selected) dl->AddCircle(p, r + 5 * S, Col(kWhite, A), 0, 2.8f * S);
    else if (hovered) dl->AddCircle(p, r + 3.5f * S, Col(kWhite, 0.6f * A), 0, 1.5f * S);
}

struct Box {
    ImVec2 a, b;
    bool Meets(const Box& o) const { return a.x < o.b.x && b.x > o.a.x && a.y < o.b.y && b.y > o.a.y; }
    bool Has(ImVec2 p) const { return p.x >= a.x && p.x < b.x && p.y >= a.y && p.y < b.y; }
};

// The chart itself, in the window between `a` and `b`; the whole of it fits between `f0` and `f1`.
void DrawChart(ImDrawList* dl, const state::Skills& s, const std::vector<int>& path, ImVec2 a, ImVec2 b, ImVec2 f0, ImVec2 f1, float A, float S) {
    const List& list = *g.list;
    const Fonts f = ScreenFonts();
    const ImGuiIO& io = ImGui::GetIO();
    ImGui::SetCursorScreenPos(a);
    const bool clicked = ImGui::InvisibleButton("##chart", ImVec2(b.x - a.x, b.y - a.y));
    const bool hovered = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    const bool dragged = io.MouseDragMaxDistanceSqr[0] > 36 * S * S;

    ChartView view = MoveView(f0, f1);
    if (held && dragged) {
        sky.anchored = false;
        sky.middle.x -= io.MouseDelta.x / view.scale.x;
        sky.middle.y -= io.MouseDelta.y / view.scale.y;
        sky.middleTo = sky.middle;
    }
    if (hovered && io.MouseWheel != 0) {
        sky.anchor = view.From(io.MousePos);
        sky.anchorMouse = io.MousePos;
        sky.anchored = true;
        sky.zoomTo = std::clamp(sky.zoomTo * std::pow(1.25f, io.MouseWheel), 1.0f, kMaxZoom);
    }

    dl->PushClipRect(a, b, true);
    const std::vector<skill_chart::Star>& stars = sky.chart.stars;
    const std::string needle = Lower(g.search);
    std::vector<CardView> views;
    std::vector<bool> onPath(stars.size()), lit(stars.size()), learning(list.size());
    for (int i : path) learning[size_t(i)] = true;
    int chosen = -1;  // the selected star
    for (size_t i = 0; i < stars.size(); ++i) {
        views.push_back(View(list, stars[i].card, s.points));
        for (int k : stars[i].card.ranks) {
            if (learning[size_t(k)]) onPath[i] = true;
            if (!needle.empty() && Matches(list[size_t(k)], needle)) lit[i] = true;
            if (list[size_t(k)].cls == g.selected) chosen = int(i);
        }
    }

    // The circle in the middle.
    const ImVec2 ring(skill_chart::kRing * view.scale.x, skill_chart::kRing * view.scale.y);
    dl->AddEllipseFilled(view.At({0, 0}), ring, Col(kWhite, 0.025f * A), 0, 96);
    dl->AddEllipse(view.At({0, 0}), ring, Col(kWhite, 0.12f * A), 0, 96, 1.5f * S);

    // Lines, the plain ones first. The way to the selected skill keeps its colour in a search.
    for (int pass = 0; pass < 3; ++pass)
        for (const skill_chart::Link& l : sky.chart.links) {
            const bool open = l.opens ? views[size_t(l.from)].learned > 0 : list[size_t(l.skill)].learned;
            const int kind = learning[size_t(l.skill)] && (!l.opens || onPath[size_t(l.from)]) ? 2 : open ? 1 : 0;
            if (kind != pass) continue;
            const float dim = needle.empty() || kind == 2 ? 1.0f : 0.4f;
            const ImU32 col = kind == 2   ? Col(kGold, A)
                              : kind == 1 ? Col(kXp, (l.opens ? 0.4f : 0.85f) * dim * A)
                                          : Col(kWhite, (l.opens ? 0.08f : 0.15f) * dim * A);
            const skill_chart::Point p = stars[size_t(l.from)].at, q = stars[size_t(l.to)].at;
            const float thick = (kind == 2 ? 3.5f : kind == 1 ? 2.5f : 1.5f) * S;
            if (!l.round) {
                dl->AddLine(view.At(p), view.At(q), col, thick);
                continue;
            }
            const float from = std::atan2(p.y, p.x), by = std::remainder(std::atan2(q.y, q.x) - from, 2 * 3.14159265f);
            for (int i = 0; i <= 24; ++i) {
                const float angle = from + by * float(i) / 24;
                dl->PathLineTo(view.At({skill_chart::kRing * std::cos(angle), skill_chart::kRing * std::sin(angle)}));
            }
            dl->PathStroke(col, ImDrawFlags_None, thick);
        }

    // The disciplines' labels: click one to zoom in on it.
    struct Pill {
        Box box;
        int discipline;
        std::string name;
        int have, all;
    };
    std::vector<Pill> pills;
    const float pillH = 34 * S;
    int overPill = -1;
    for (const skill_chart::Label& l : sky.chart.labels) {
        const state::Discipline& d = s.disciplines[size_t(l.discipline)];
        int have = 0, all = 0;
        for (const Skill& k : list) {
            all += k.discipline == l.discipline;
            have += k.discipline == l.discipline && k.learned;
        }
        Pill p{{}, l.discipline, TabName(d.name), have, all};
        const float w = 44 * S + Width(f.label, p.name) + (d.open ? 16 : 40) * S;
        const ImVec2 at = view.At(l.at);
        p.box.a = ImVec2(std::round(at.x - w / 2), std::round(at.y - pillH / 2));
        p.box.b = ImVec2(p.box.a.x + w, p.box.a.y + pillH);
        if (hovered && p.box.Has(io.MousePos)) overPill = int(pills.size());
        pills.push_back(std::move(p));
    }

    // The star under the cursor: the nearest, within a bit more than its own size.
    int over = -1;
    if (hovered && overPill < 0 && !(held && dragged)) {
        float best = FLT_MAX;
        for (size_t i = 0; i < stars.size(); ++i) {
            const ImVec2 p = view.At(stars[i].at);
            const float away = std::hypot(p.x - io.MousePos.x, p.y - io.MousePos.y);
            if (away < StarRadius(stars[i], S) + 3 * S && away < best) best = away, over = int(i);
        }
    }
    if (clicked && !dragged) {
        if (overPill >= 0) Focus(pills[size_t(overPill)].discipline);
        else g.selected = over >= 0 ? list[size_t(Main(views[size_t(over)]))].cls : nullptr;
    }

    // Stars, the ones that matter last, so they lie on top. Off screen ones are left out.
    std::vector<Box> taken;
    for (const Pill& p : pills) taken.push_back(p.box);
    std::vector<std::pair<int, int>> order;  // importance, star
    for (size_t i = 0; i < stars.size(); ++i) {
        const ImVec2 p = view.At(stars[i].at);
        const float r = StarRadius(stars[i], S);
        if (p.x < a.x - 90 * S || p.x > b.x + 90 * S || p.y < a.y - 90 * S || p.y > b.y + 90 * S) continue;
        const CardView& v = views[i];
        const bool next = v.look == Look::Can || v.look == Look::Dear;
        order.push_back({int(i) == chosen ? 5 : lit[i] ? 4 : onPath[i] ? 3 : next ? 2 : v.learned ? 1 : 0, int(i)});
        taken.push_back({ImVec2(p.x - r, p.y - r), ImVec2(p.x + r, p.y + r)});
    }
    std::stable_sort(order.begin(), order.end(), [](auto& x, auto& y) { return x.first < y.first; });
    // Skills still out of reach are only dots until zoomed in.
    const float near_ = std::clamp((sky.zoom - 1.15f) / 0.35f, 0.0f, 1.0f);
    for (auto [rank, i] : order) {
        const bool special = lit[size_t(i)] || rank == 3 || rank == 5;
        const float dim = needle.empty() || special ? 1.0f : 0.3f;
        DrawStar(dl, views[size_t(i)], view.At(stars[size_t(i)].at), StarRadius(stars[size_t(i)], S), rank > 0 || i == over ? 1.0f : near_, rank == 5,
                 i == over, special, dim * A, S);
    }

    for (size_t i = 0; i < pills.size(); ++i) {
        const Pill& p = pills[i];
        const state::Discipline& d = s.disciplines[size_t(p.discipline)];
        const float cy = (p.box.a.y + p.box.b.y) / 2, ink = (d.open || int(i) == overPill ? 1.0f : 0.65f) * A;
        dl->AddRectFilled(p.box.a, p.box.b, Col(int(i) == overPill ? Mix(kPanel, kXp, 0.3f) : kPanel, 0.9f * A), pillH / 2);
        dl->AddRect(p.box.a, p.box.b, Col(int(i) == overPill ? kXp : kWhite, (int(i) == overPill ? 0.8f : 0.08f) * A), pillH / 2, 0, 1 * S);
        const ImVec2 ic(p.box.a.x + 24 * S, cy);
        if (d.icon) GameIcon(dl, d.icon, d.name, ImVec2(ic.x - 12 * S, ic.y - 12 * S), ImVec2(ic.x + 12 * S, ic.y + 12 * S), Col(kWhite, ink), ink);
        else Icon(dl, icons::kStar, ic, 20 * S, Col(kWhite, ink));
        const float x = p.box.a.x + 44 * S;
        Text(dl, f.label, x, cy, Col(kWhite, ink), p.name);
        if (!d.open) Icon(dl, icons::kLock, ImVec2(p.box.b.x - 22 * S, cy), 16 * S, Col(kWhite, ink));
    }

    // Names below the stars as far as they fit, the important ones first: all of them once
    // there's room, zoomed in; before that only what's selected or searched for.
    const float nameA = std::clamp((sky.zoom - 1.35f) / 0.25f, 0.0f, 1.0f);
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        const auto [rank, i] = *it;
        const float alpha = rank >= 4 ? 1.0f : needle.empty() ? nameA : 0.0f;
        if (alpha <= 0) continue;
        const skill_chart::Star& star = stars[size_t(i)];
        const ImVec2 p = view.At(star.at);
        const float lead = f.label->FontSize * 0.86f;
        const std::vector<std::string> lines = Wrap(f.label, star.card.name, 150 * S);
        float w = 0;
        for (const std::string& l : lines) w = std::max(w, Width(f.label, l));
        const float y = p.y + StarRadius(star, S) + (rank == 5 ? 8 : 4) * S;
        const Box box{ImVec2(p.x - w / 2 - 3 * S, y), ImVec2(p.x + w / 2 + 3 * S, y + lead * float(lines.size()))};
        if (std::any_of(taken.begin(), taken.end(), [&](const Box& o) { return o.Meets(box); })) continue;
        taken.push_back(box);
        dl->AddRectFilled(box.a, box.b, Col(kPanel, 0.65f * alpha * A), 5 * S);  // the lines stay behind it
        for (size_t n = 0; n < lines.size(); ++n)
            Text(dl, f.label, p.x - Width(f.label, lines[n]) / 2, y + lead * (float(n) + 0.5f), Col(kWhite, (rank > 0 ? 1.0f : 0.72f) * alpha * A), lines[n]);
    }
    dl->PopClipRect();

    if (over < 0 && overPill < 0) return;
    std::string name, below;
    Rgb ink{0.68f, 0.68f, 0.7f};
    if (over >= 0) {
        const CardView& v = views[size_t(over)];
        const Skill& k = list[size_t(Main(v))];
        const int ranks = int(v.card->ranks.size());
        name = v.card->name;
        below = v.next < 0 ? "Learned" : k.manual ? std::to_string(k.cost) + " " + Points(k.cost) : std::string("Not learned");
        if (ranks > 1 && v.next >= 0) below = "Rank " + std::to_string(v.learned + 1) + " of " + std::to_string(ranks) + " \xC2\xB7 " + below;
        if (v.next < 0) ink = kXp;
        else if (v.look == Look::Can) ink = kGold;
    } else {
        const Pill& p = pills[size_t(overPill)];
        name = s.disciplines[size_t(p.discipline)].name;
        below = std::to_string(p.have) + " of " + std::to_string(p.all) + " learned \xC2\xB7 click to zoom in";
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * S, 11 * S));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 2 * S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.97f));
    if (ImGui::BeginTooltip()) {
        ImGui::TextUnformatted(name.c_str());
        ImGui::PushFont(f.label);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(ink.r, ink.g, ink.b, 1));
        ImGui::TextUnformatted(below.c_str());
        ImGui::PopStyleColor();
        ImGui::PopFont();
        ImGui::EndTooltip();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

// The selected skill, in a panel in a lower corner.
void ChartDetails(const state::Snapshot& snap, int selected, const Card& card, const std::vector<int>& path, ImVec2 star, float A, float S) {
    const state::Skills& s = snap.skills;
    const Skill& k = (*g.list)[size_t(selected)];
    const Fonts f = ScreenFonts();
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float pad = 18 * S, w = 440 * S, inner = w - 2 * pad, icon = 76 * S, em = f.label->FontSize * 0.75f;

    // As high as what's in it.
    const float text = f.text->CalcTextSizeA(f.text->FontSize, FLT_MAX, inner - 14 * S, Description(k).c_str()).y;
    const float textH = std::min(text + 2 * S, 5 * f.text->FontSize);
    const bool first = path.size() > 1;
    const int count = int(Unlocks(s, k).size());
    const float rows = float(std::min((count + 1) / 2, 2));
    const float unlocksH = count ? em + 9 * S + rows * 38 * S + (first ? em + 8 * S : 0) : first ? em * 5.5f : 0;
    const bool caption = !k.learned && std::all_of(path.begin(), path.end(), [&](int i) { return (*g.list)[size_t(i)].manual; });
    const float learnH = (caption ? 88 : 52) * S;
    const float chipsH = card.ranks.size() > 1 ? (kChip + 14) * S : 0;
    const float h = pad + icon + 14 * S + chipsH + textH + (unlocksH > 0 ? 14 * S + unlocksH : 0) + 18 * S + learnH + pad;

    const float bottom = screen.y - 30 * S, right = screen.x - 40 * S;
    if (sky.panelFor != k.cls) {  // not over the star itself
        sky.panelFor = k.cls;
        sky.panelLeft = star.x > right - w - 40 * S && star.y > bottom - h - 40 * S;
    }
    const ImVec2 a(std::round(sky.panelLeft ? 40 * S : right - w), std::round((sky.panelLeft ? bottom - 56 * S : bottom) - h));  // left: above the search
    ImGui::SetCursorScreenPos(a);
    if (ImGui::BeginChild("##selected", ImVec2(w, h), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 b(a.x + w, a.y + h);
        dl->AddRectFilled(a, b, Col(kPanel, 0.96f * A), 14 * S);
        dl->AddRect(a, b, Col(kWhite, 0.22f * A), 14 * S, 0, 1 * S);
        const float x = a.x + pad, x1 = b.x - pad;
        float y = a.y + pad;
        GameIcon(dl, k.icon, k.name, ImVec2(x, y), ImVec2(x + icon, y + icon), Col(kWhite, A), A);
        const float tx = x + icon + 16 * S;
        std::vector<std::string> name = Wrap(f.heading, k.name, x1 - tx);
        if (name.size() > 2) name[1] += " " + name[2], name.resize(2);
        const float lead = f.heading->FontSize * 0.9f, block = lead * float(name.size()) + em + 6 * S;
        float ty = y + (icon - block) / 2 + lead / 2;
        for (const std::string& l : name) {
            Text(dl, f.heading, tx, ty, Col(kWhite, A), Shorten(f.heading, l, x1 - tx));
            ty += lead;
        }
        Text(dl, f.label, tx, ty - lead / 2 + 6 * S + em / 2, Col(kWhite, 0.65f * A),
             TabName(s.disciplines[size_t(k.discipline)].name) + (k.manual ? " \xC2\xB7 " + std::to_string(k.cost) + " " + Points(k.cost) : ""));
        y += icon + 14 * S;
        if (chipsH > 0) {
            const float cy = y + kChip * S / 2;
            Text(dl, f.label, x, cy, Col(kWhite, 0.65f * A), "Rank");
            RankChips(dl, card, selected, x + Width(f.label, "Rank") + 12 * S, cy, A, S);
            y += chipsH;
        }
        DetailsDescription(selected, ImVec2(x, y), ImVec2(inner, textH), S);
        y += textH;
        if (unlocksH > 0) {
            y += 14 * S;
            DetailsUnlocks(dl, s, selected, path, ImVec2(x, y), ImVec2(x1, y + unlocksH), A, S);
        }
        const float foot = b.y - pad;  // the button's lower edge
        DetailsLearn(dl, snap, selected, path, x, x1, caption ? foot - 46 * S : foot - 26 * S, A, S);
    }
    ImGui::EndChild();
}

void DrawChartScreen(const state::Snapshot& snap) {
    const state::Skills& s = snap.skills;
    if (sky.list != g.list) {
        sky.chart = skill_chart::Build(*g.list, s.disciplines);
        sky.list = g.list;
    }
    const Fonts f = ScreenFonts();
    const float S = fonts::Get().scale, A = g.alpha;
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), screen, Col({0.025f, 0.037f, 0.052f}, 0.985f * A));

    // All of the screen below the tab bar.
    const ImVec2 p0(0, std::round(104 * S)), p1 = screen;
    ImGui::SetNextWindowPos(p0);
    ImGui::SetNextWindowSize(ImVec2(p1.x - p0.x, p1.y - p0.y));
    ImGui::SetNextWindowBgAlpha(0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, A);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse;
    if (ImGui::Begin("##af_skill_chart", nullptr, flags)) {
        ImGui::PushFont(f.text);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        // The controls come first, so they get the mouse before the chart, but lie on top of it.
        dl->ChannelsSplit(2);
        dl->ChannelsSetCurrent(1);
        const float top = 134 * S, low = screen.y - 50 * S, left = 40 * S;
        StyleSwitch(dl, screen.x - 40 * S, top, A, S);
        PointsPill(dl, s, left, top, A, S);
        SearchBox(dl, left, low, 340 * S, 0.93f, A, S);
        if (g.search[0]) {
            int found = 0;
            for (const skill_chart::Star& star : sky.chart.stars)
                found += std::any_of(star.card.ranks.begin(), star.card.ranks.end(), [&](int i) { return Matches((*g.list)[size_t(i)], Lower(g.search)); });
            Text(dl, f.label, left + 356 * S, low, Col(kWhite, 0.8f * A), found ? std::to_string(found) + " found" : std::string("Nothing found"));
        }
        if (sky.zoomTo > 1.01f) {
            const char* label = "Show all";
            const ImVec2 a(std::round(left + PointsWidth(s, S) + 12 * S), std::round(top - kPillH * S / 2));
            const ImVec2 b(a.x + Width(f.text, label) + 36 * S, a.y + kPillH * S);
            ImGui::SetCursorScreenPos(a);
            if (ImGui::InvisibleButton("##all", ImVec2(b.x - a.x, b.y - a.y))) {
                sky.zoomTo = 1;
                sky.middleTo = ImVec2(0, 0);
                sky.anchored = false;
            }
            dl->AddRectFilled(a, b, Col(Mix(kPanel, kWhite, ImGui::IsItemHovered() ? 0.14f : 0.05f), A), kPillH * S / 2);
            dl->AddRect(a, b, Col(kWhite, 0.2f * A), kPillH * S / 2, 0, 1 * S);
            Text(dl, f.text, a.x + 18 * S, top, Col(kWhite, A), label);
        } else if (!sky.panelLeft || !g.selected) {
            Text(dl, f.label, left + 6 * S, low - 38 * S, Col(kWhite, 0.65f * A), "Scroll to zoom \xC2\xB7 drag to move");
        }
        dl->ChannelsSetCurrent(0);
        auto path = [&](int i) { return i < 0 ? std::vector<int>{} : skill_tree::PathTo(*g.list, s.disciplines, i); };
        const ImVec2 f0(70 * S, 130 * S), f1(screen.x - 70 * S, screen.y - 40 * S);
        DrawChart(dl, s, path(Find(*g.list, g.selected)), p0, p1, f0, f1, A, S);
        // Zoomed in, the chart fades out below the tab bar.
        constexpr Rgb kSky{0.025f, 0.037f, 0.052f};
        dl->AddRectFilledMultiColor(p0, ImVec2(p1.x, p0.y + 26 * S), Col(kSky, A), Col(kSky, A), Col(kSky, 0), Col(kSky, 0));
        dl->ChannelsMerge();

        if (const int selected = Find(*g.list, g.selected); selected >= 0 && sky.chart.starOf[size_t(selected)] >= 0) {
            const skill_chart::Star& star = sky.chart.stars[size_t(sky.chart.starOf[size_t(selected)])];
            const ImVec2 centre((f0.x + f1.x) / 2, (f0.y + f1.y) / 2);
            const ChartView view{centre, ImVec2((f1.x - f0.x) / 2 / skill_chart::kRadiusX * sky.zoom, (f1.y - f0.y) / 2 / skill_chart::kRadiusY * sky.zoom)};
            ChartDetails(snap, selected, star.card, path(selected), view.At(star.at), A, S);
        } else {
            sky.panelFor = nullptr;
        }
        g_captureAll = ImGui::IsAnyItemActive();
        ImGui::PopFont();
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
    g_x0 = p0.x;
    g_y0 = p0.y;
    g_x1 = p1.x;
    g_y1 = p1.y;
}

}  // namespace

void Draw(const state::Snapshot& snap) {
    const state::Skills& s = snap.skills;
    const bool open = s.open && s.ours && s.list && !s.list->empty();
    const float dt = ImGui::GetIO().DeltaTime;
    g.alpha = open ? Approach(g.alpha, 1.0f, 14.0f, dt) : 0.0f;
    g_active = open;
    if (!open) {
        g_typing = g_captureAll = false;
        g.list.reset();
        g.flash.clear();
        g.search[0] = 0;
        return;
    }
    if (s.list != g.list) TakeList(s.list);
    for (auto it = g.flash.begin(); it != g.flash.end();) it = (it->second -= dt / 1.2f) <= 0 ? g.flash.erase(it) : std::next(it);
    auto shown = [&](int d) { return d >= 0 && size_t(d) < s.disciplines.size() && s.disciplines[size_t(d)].shown; };
    for (int d = 0; !shown(g.discipline) && d < int(s.disciplines.size()); ++d)
        if (shown(d)) g.discipline = d;
    if (!shown(g.discipline)) return;
    EnsureTree();
    if (config::GetBool(kChartKey, false)) {
        DrawChartScreen(snap);
        return;
    }

    const Fonts f = ScreenFonts();
    const float S = fonts::Get().scale, A = g.alpha;
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float width = std::round(std::min(screen.x - 80 * S, 1840 * S));
    const ImVec2 p0(std::round((screen.x - width) / 2), std::round(112 * S));
    const ImVec2 p1(p0.x + width, std::round(std::max(p0.y + 500 * S, screen.y - 36 * S)));

    ImGui::SetNextWindowPos(p0);
    ImGui::SetNextWindowSize(ImVec2(p1.x - p0.x, p1.y - p0.y));
    ImGui::SetNextWindowBgAlpha(0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, A);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse;
    if (ImGui::Begin("##af_skills", nullptr, flags)) {
        ImGui::PushFont(f.text);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, p1, Col(kPanel, 0.94f * A), 16 * S);
        dl->AddRect(p0, p1, Col(kWhite, 0.08f * A), 16 * S, 0, 1 * S);
        const float x0 = p0.x + 24 * S, x1 = p1.x - 24 * S, in0 = p0.x + 16 * S, in1 = p1.x - 16 * S;

        Tabs(dl, s, ImVec2(in0, p0.y + 14 * S), in1 - in0, 74 * S, A, S);
        dl->AddLine(ImVec2(x0, p0.y + 99 * S), ImVec2(x1, p0.y + 99 * S), Col(kWhite, 0.08f * A), 1 * S);
        EnsureTree();  // a tab may have been clicked
        Header(dl, s, x0, x1, p0.y + 131 * S, A, S);

        // The tree (or what the search found), and the selected skill below it.
        auto path = [&](int i) { return i < 0 ? std::vector<int>{} : skill_tree::PathTo(*g.list, s.disciplines, i); };
        const ImVec2 d0(in0, p1.y - (16 + 158) * S), d1(in1, p1.y - 16 * S);
        const ImVec2 t0(in0, p0.y + 160 * S), size(in1 - in0, d0.y - 10 * S - t0.y);
        if (g.search[0]) {
            DrawResults(s, t0, size, A, S);
            EnsureTree();  // ... or a result
        } else {
            DrawTree(s, path(Find(*g.list, g.selected)), t0, size, A, S);
        }
        const int selected = Find(*g.list, g.selected);
        Details(snap, selected, path(selected), d0, d1, A, S);
        g_captureAll = ImGui::IsAnyItemActive();
        ImGui::PopFont();
    }
    ImGui::End();
    ImGui::PopStyleVar(3);

    // For the window procedure.
    g_x0 = p0.x;
    g_y0 = p0.y;
    g_x1 = p1.x;
    g_y1 = p1.y;
}

bool Active() { return g_active; }

bool WantsMouse(float x, float y) {
    if (!g_active) return false;
    return g_captureAll || (x >= g_x0 && x < g_x1 && y >= g_y0 && y < g_y1);
}

bool WantsKey(unsigned int vk) {
    return g_active && g_typing && vk != 0x1B;  // Escape still closes the game's page
}

void Show(int discipline, const void* skill) {
    g.discipline = discipline;
    g.selected = skill;
    g.reveal = true;
}

void UseChart(bool on) { config::SetBool(kChartKey, on); }

void Search(const char* text) { snprintf(g.search, sizeof(g.search), "%s", text); }

}  // namespace af::skills_screen
