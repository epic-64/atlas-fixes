#include "render/atlas_screen.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <imgui.h>

#include "core/config.h"
#include "game/atlas.h"
#include "game/world_map.h"
#include "render/fonts.h"
#include "render/icons.h"
#include "render/map_tiles.h"
#include "render/screen_kit.h"
#include "render/ui_kit.h"

namespace af::atlas_screen {
namespace {

using namespace af::screen_kit;
using namespace af::ui;
using state::AtlasKind;
using state::AtlasThing;
using world_map::Place;
using world_map::Point;
using world_map::Region;
using world_map::World;

constexpr Rgb kShipColor{0.45f, 0.86f, 0.76f};
constexpr Rgb kBedColor{0.62f, 0.72f, 1.00f};
constexpr Rgb kMarkerColor{1.00f, 0.82f, 0.35f};
constexpr Rgb kTreasureColor{0.90f, 0.54f, 0.43f};
constexpr Rgb kSea{0.04f, 0.09f, 0.16f};
constexpr unsigned kMarkerColors[] = {0xFFFFD159, 0xFFFF6B5E, 0xFF73DBC2, 0xFF6FB1FF, 0xFFC79BFF, 0xFFFFFFFF};

// --- State ---------------------------------------------------------------------------------

// Something on the map that can be selected or sailed to.
struct Ref {
    enum What { None, Thing, PlaceAt, Spot } what = None;
    AtlasKind kind = AtlasKind::Ship;
    uint64_t key = 0;  // a thing's, or the place's index
    Point spot;
    bool operator==(const Ref& o) const {
        return what == o.what && kind == o.kind && key == o.key && spot.x == o.spot.x && spot.y == o.spot.y;
    }
};

enum Layer { Ships, Beds, Markers, Discoveries, Winds, LayerCount };
constexpr const char* kLayerNames[] = {"Ships", "Beds", "Markers", "Discoveries", "Trade winds"};
constexpr const char* kLayerKeys[] = {"atlas:ships", "atlas:beds", "atlas:markers", "atlas:discoveries", "atlas:winds"};

struct {
    float alpha = 0;
    bool loaded = false;  // the settings
    bool layers[LayerCount] = {true, true, true, true, true};
    bool logbook = false;
    int filter = -1;  // the logbook's, an AtlasKind, or all
    char search[64] = "";
    Ref selected, course;
    // The view: pixels per region, and the point in the middle. Both ease towards their targets.
    float scale = 0, scaleTo = 0;
    Point middle, middleTo;
    bool anchored = false;  // zooming with the wheel: `anchor` stays under `anchorMouse`
    Point anchor;
    ImVec2 anchorMouse{0, 0};
    float centreX = 0;  // of the part of the screen that's free
    // The form for a new marker.
    bool form = false, formFocus = false;
    Point formAt;
    ImVec2 formPos{0, 0};
    char formName[48] = "";
    int formColor = 0;
} g;

// Shared with the window procedure (game thread).
std::atomic<bool> g_active{false}, g_captureAll{false}, g_typing{false}, g_formOpen{false}, g_escape{false};
std::atomic<float> g_x0{0}, g_y0{0}, g_x1{0}, g_y1{0};

struct Frame {  // what one frame's drawing needs everywhere
    const state::Atlas& atlas;
    const World& world;
    Fonts f;
    float A, S;
    ImVec2 screen;
};

struct Box {
    ImVec2 a, b;
    bool Hits(const Box& o) const { return a.x < o.b.x && o.a.x < b.x && a.y < o.b.y && o.a.y < b.y; }
    bool Has(ImVec2 p) const { return p.x >= a.x && p.x < b.x && p.y >= a.y && p.y < b.y; }
};

// --- What things are -----------------------------------------------------------------------

struct Look {
    const char* icon;
    Rgb color;
};

Look LookOf(const AtlasThing& t) {
    switch (t.kind) {
        case AtlasKind::Ship: return {icons::kShip, kShipColor};
        case AtlasKind::Bed: return {icons::kBed, kBedColor};
        case AtlasKind::Treasure: return {icons::kGem, kTreasureColor};
        default: return {icons::kMapPin, t.color ? Mix(FromArgb(t.color), kWhite, 0.15f) : kMarkerColor};
    }
}

const char* KindName(AtlasKind kind) {
    switch (kind) {
        case AtlasKind::Ship: return "Ship";
        case AtlasKind::Bed: return "Bed";
        case AtlasKind::Treasure: return "Treasure";
        default: return "Marker";
    }
}

bool Shown(const AtlasThing& t) {
    return g.layers[t.kind == AtlasKind::Ship ? Ships : t.kind == AtlasKind::Bed ? Beds : Markers];
}

Ref RefTo(const AtlasThing& t) { return {Ref::Thing, t.kind, t.key, {}}; }

int FoundZones(const state::Atlas& atlas, const Place& p) {
    if (!atlas.found) return 0;
    return int(std::count_if(p.zones.begin(), p.zones.end(), [&](int id) { return std::binary_search(atlas.found->begin(), atlas.found->end(), id); }));
}

bool Seen(const state::Atlas& atlas, const World& world, Point p) {
    if (!atlas.fog) return true;
    const int x = int(p.x / float(world.columns) * float(atlas.fog->w)), y = int(p.y / float(world.rows) * float(atlas.fog->h));
    return x >= 0 && y >= 0 && x < atlas.fog->w && y < atlas.fog->h && atlas.fog->seen[size_t(y) * size_t(atlas.fog->w) + size_t(x)] != 0;
}

std::string Coordinates(const World& world, Point p) {
    const float east = p.x / float(world.columns) * 200 - 100, north = 100 - p.y / float(world.rows) * 200;
    char t[64];
    snprintf(t, sizeof(t), "%.1f\xC2\xB0 %c, %.1f\xC2\xB0 %c", std::fabs(north), north < 0 ? 'S' : 'N', std::fabs(east), east < 0 ? 'W' : 'E');
    return t;
}

std::string RegionId(const World& world, Point p) {
    const Region* r = world.At(p);
    return r ? r->id : "-";
}

// "C8", or "C8, at Bracepool Holm".
std::string Where(const state::Atlas& atlas, const World& world, Point p) {
    std::string text = RegionId(world, p);
    const Place* nearest = nullptr;
    float best = FLT_MAX;
    for (const Place& place : world.places) {
        const float d = std::hypot(place.at.x - p.x, place.at.y - p.y);
        if (d < best && d < std::clamp(place.size * 0.6f, 0.05f, 0.14f) && FoundZones(atlas, place)) nearest = &place, best = d;
    }
    return nearest ? text + ", at " + nearest->name : text;
}

struct Way {
    float metres = 0, heading = 0;  // degrees from north, clockwise
    float angle = 0;                // the same on screen: radians from the right, clockwise
    std::string distance;
    const char* direction = "";
};

Way WayTo(const Frame& fr, Point to) {
    Way w;
    const float dx = to.x - fr.atlas.x, dy = to.y - fr.atlas.y;
    w.metres = std::hypot(dx, dy) * fr.world.regionMetres;
    w.angle = std::atan2(dy, dx);
    w.heading = std::fmod(w.angle * 180 / kPi + 450, 360.0f);
    constexpr const char* kNames[] = {"north", "northeast", "east", "southeast", "south", "southwest", "west", "northwest"};
    w.direction = kNames[int(std::floor(w.heading / 45 + 0.5f)) % 8];
    char t[32];
    if (w.metres < 995) snprintf(t, sizeof(t), "%.0f m", std::round(w.metres / 10) * 10);
    else snprintf(t, sizeof(t), w.metres < 99500 ? "%.1f km" : "%.0f km", w.metres / 1000);
    w.distance = t;
    return w;
}

struct Target {
    std::string name, sub;
    Point at;
    Look look{nullptr, kWhite};
    const AtlasThing* thing = nullptr;
};

bool Resolve(const Frame& fr, const Ref& ref, Target& out) {
    if (ref.what == Ref::Thing) {
        for (const AtlasThing& t : fr.atlas.things) {
            if (t.kind != ref.kind || t.key != ref.key) continue;
            out = {t.name, (t.what.empty() ? KindName(t.kind) : t.what) + " \xC2\xB7 " + Where(fr.atlas, fr.world, {t.x, t.y}), {t.x, t.y}, LookOf(t), &t};
            return true;
        }
        return false;
    }
    if (ref.what == Ref::PlaceAt && ref.key < fr.world.places.size()) {
        const Place& p = fr.world.places[size_t(ref.key)];
        const int found = FoundZones(fr.atlas, p), all = int(p.zones.size());
        const std::string state = all == 1 ? (found ? "Discovered" : "Nothing found here yet")
                                           : std::to_string(found) + " of " + std::to_string(all) + " discovered";
        out = {found ? p.name : "Not discovered", RegionId(fr.world, p.at) + " \xC2\xB7 " + state, p.at, {icons::kLandmark, found ? kXp : kWeight}, nullptr};
        return true;
    }
    if (ref.what == Ref::Spot) {
        out = {"Spot on the map", RegionId(fr.world, ref.spot) + " \xC2\xB7 " + Coordinates(fr.world, ref.spot), ref.spot, {icons::kFlag, kGold}, nullptr};
        return true;
    }
    return false;
}

// --- The view ------------------------------------------------------------------------------

float Top(float S) { return std::round(104 * S); }  // below the tab bar
float CentreY(const Frame& fr) { return (Top(fr.S) + fr.screen.y - 80 * fr.S) / 2; }  // above the buttons

struct View {
    ImVec2 centre;
    float scale = 1;
    Point middle;
    ImVec2 At(Point p) const { return {centre.x + (p.x - middle.x) * scale, centre.y + (p.y - middle.y) * scale}; }
    Point From(ImVec2 m) const { return {middle.x + (m.x - centre.x) / scale, middle.y + (m.y - centre.y) / scale}; }
};

// The whole world, in the part of the screen that's free.
float MinScale(const Frame& fr, float left) {
    return std::min((fr.screen.x - left - 40 * fr.S) / float(fr.world.columns), (fr.screen.y - Top(fr.S) - 94 * fr.S) / float(fr.world.rows));
}
float MaxScale(float S) { return 2600 * S; }

Point Limit(const Frame& fr, Point p, float scale, float left) {
    auto one = [&](float v, float size, float pixels) {
        const float half = pixels / 2 / scale;
        if (2 * half >= size) return size / 2;
        const float edge = half * 0.5f;  // it can go past its edges by a bit
        return std::clamp(v, edge, size - edge);
    };
    return {one(p.x, float(fr.world.columns), fr.screen.x - left), one(p.y, float(fr.world.rows), fr.screen.y - Top(fr.S))};
}

View MoveView(const Frame& fr, float left) {
    const float dt = ImGui::GetIO().DeltaTime, lowest = MinScale(fr, left);
    g.centreX = g.centreX <= 0 ? (left + fr.screen.x) / 2 : Approach(g.centreX, (left + fr.screen.x) / 2, 12.0f, dt);
    const ImVec2 centre(g.centreX, CentreY(fr));
    g.scaleTo = std::clamp(g.scaleTo, lowest, MaxScale(fr.S));
    const float from = std::log(std::max(g.scale, lowest * 0.5f)), to = std::log(g.scaleTo);
    g.scale = std::fabs(to - from) < 0.002f ? g.scaleTo : std::exp(Approach(from, to, 12.0f, dt));
    if (g.anchored) {
        g.middleTo = g.middle = {g.anchor.x - (g.anchorMouse.x - centre.x) / g.scale, g.anchor.y - (g.anchorMouse.y - centre.y) / g.scale};
        if (g.scale == g.scaleTo) g.anchored = false;
    }
    g.middleTo = Limit(fr, g.middleTo, g.scaleTo, left);
    g.middle = {Approach(g.middle.x, g.middleTo.x, 12.0f, dt), Approach(g.middle.y, g.middleTo.y, 12.0f, dt)};
    if (!g.anchored) g.middle = Limit(fr, g.middle, g.scale, left);
    return {centre, g.scale, g.middle};
}

void GoTo(Point p, float atLeast) {
    g.middleTo = p;
    g.scaleTo = std::max(g.scaleTo, atLeast);
    g.anchored = false;
}

void StartCourse(const Ref& ref) { g.course = g.course == ref ? Ref{} : ref; }

// --- Parts ---------------------------------------------------------------------------------

constexpr float kPillH = 40;

float PillWidth(const Frame& fr, const char* icon, const char* label) {
    return std::round(Width(fr.f.text, label) + (icon ? 60 : 34) * fr.S);
}

// A rounded button with its left edge at `x`. `on`: lit, as the chosen one or a layer that shows.
bool PillButton(const Frame& fr, const char* icon, const char* label, bool on, float x, float cy, std::vector<Box>* boxes = nullptr) {
    const float S = fr.S, A = fr.A, h = kPillH * S;
    const ImVec2 a(std::round(x), std::round(cy - h / 2)), b(a.x + PillWidth(fr, icon, label), a.y + h);
    ImGui::SetCursorScreenPos(a);
    ImGui::PushID(icon ? icon : "");
    const bool clicked = ImGui::InvisibleButton(label, ImVec2(b.x - a.x, b.y - a.y));
    ImGui::PopID();
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(on ? Mix(kPanel, kXp, hovered ? 0.45f : 0.36f) : Mix(kPanel, kWhite, hovered ? 0.14f : 0.02f), 0.95f * A), h / 2);
    dl->AddRect(a, b, Col(on ? kXp : kWhite, (on ? 0.8f : 0.14f) * A), h / 2, 0, 1 * S);
    if (icon) Icon(dl, icon, ImVec2(a.x + 26 * S, cy), 19 * S, Col(on ? kXp : kWhite, (on ? 1.0f : 0.85f) * A));
    Text(dl, fr.f.text, a.x + (icon ? 43 : 17) * S, cy, Col(kWhite, (on ? 1.0f : 0.88f) * A), label);
    if (boxes) boxes->push_back({a, b});
    return clicked;
}

// A button filling its box.
bool WideButton(const Frame& fr, const char* icon, const char* label, bool primary, ImVec2 a, ImVec2 b, bool enabled = true) {
    ImGui::SetCursorScreenPos(a);
    ImGui::BeginDisabled(!enabled);
    const bool clicked = ImGui::InvisibleButton(label, ImVec2(b.x - a.x, b.y - a.y));
    ImGui::EndDisabled();
    const bool hovered = enabled && ImGui::IsItemHovered();
    const float alpha = fr.A * (enabled ? 1.0f : 0.5f), cy = (a.y + b.y) / 2;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(primary ? Mix(kPanel, kXp, hovered ? 0.55f : 0.45f) : Mix(kPanel, kWhite, hovered ? 0.17f : 0.09f), alpha), 8 * fr.S);
    const float w = Width(fr.f.text, label), lead = icon ? 28 * fr.S : 0, x = (a.x + b.x - w - lead) / 2;
    if (icon) Icon(dl, icon, ImVec2(x + 9 * fr.S, cy), 19 * fr.S, Col(kWhite, 0.95f * alpha));
    Text(dl, fr.f.text, x + lead, cy, Col(kWhite, alpha), label);
    return clicked;
}

// A cross to close something.
bool CloseButton(const Frame& fr, ImVec2 centre) {
    const float r = 15 * fr.S;
    ImGui::SetCursorScreenPos(ImVec2(centre.x - r, centre.y - r));
    const bool clicked = ImGui::InvisibleButton("##close", ImVec2(2 * r, 2 * r));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hovered) dl->AddCircleFilled(centre, r, Col(kWhite, 0.12f * fr.A), 32);
    Icon(dl, icons::kX, centre, 18 * fr.S, Col(kWhite, (hovered ? 1.0f : 0.7f) * fr.A));
    return clicked;
}

// Pointing along `angle`, like a compass needle's tip.
void Arrow(ImDrawList* dl, ImVec2 c, float r, float angle, ImU32 fill, ImU32 edge, float thick) {
    auto at = [&](float along, float across) {
        return ImVec2(c.x + r * (along * std::cos(angle) - across * std::sin(angle)), c.y + r * (along * std::sin(angle) + across * std::cos(angle)));
    };
    const ImVec2 p[4] = {at(1.0f, 0), at(-0.75f, 0.75f), at(-0.35f, 0), at(-0.75f, -0.75f)};
    if (fill) {
        dl->AddTriangleFilled(p[0], p[1], p[2], fill);
        dl->AddTriangleFilled(p[0], p[2], p[3], fill);
    }
    if (edge) dl->AddPolyline(p, 4, edge, ImDrawFlags_Closed, thick);
}

// Text that has to be read on top of the map.
void MapText(ImDrawList* dl, ImFont* font, float x, float cy, Rgb color, float alpha, const std::string& text) {
    ShadowText(dl, font, ImVec2(std::round(x), CentredTextY(font, cy)), Col(color, alpha), alpha, text.c_str());
}

bool SearchBox(const Frame& fr, float x, float cy, float w, bool onMap) {
    const float S = fr.S;
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, kPillH * S / 2);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(42 * S, (kPillH * S - fr.f.text->FontSize) / 2));
    const ImVec4 back = onMap ? ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.95f) : ImVec4(0, 0, 0, 0.45f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, back);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, back);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, back);
    ImGui::SetCursorScreenPos(ImVec2(std::round(x), std::round(cy - kPillH * S / 2)));
    ImGui::SetNextItemWidth(w);
    screen_kit::BeforeClear(g.search);
    const bool enter = ImGui::InputTextWithHint("##search", "Search places and things", g.search, sizeof(g.search), ImGuiInputTextFlags_EnterReturnsTrue);
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    if (ImGui::IsItemActive()) g_typing = true;
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(2);
    Icon(ImGui::GetWindowDrawList(), icons::kSearch, ImVec2(x + 23 * S, cy), 18 * S, Col(kWhite, 0.65f * fr.A));
    screen_kit::ClearButton("##searchclear", g.search, a, b, S, fr.A);
    return enter;
}

// --- Lists ---------------------------------------------------------------------------------

struct Entry {
    Ref ref;
    std::string name, sub;
    Look look;
    Point at;
    float distance = 0;
};

void ByDistance(std::vector<Entry>& list) {
    std::stable_sort(list.begin(), list.end(), [](const Entry& a, const Entry& b) { return a.distance < b.distance; });
}

Entry EntryOf(const Frame& fr, const AtlasThing& t) {
    return {RefTo(t), t.name, (t.what.empty() ? KindName(t.kind) : t.what) + " \xC2\xB7 " + RegionId(fr.world, {t.x, t.y}), LookOf(t), {t.x, t.y},
            std::hypot(t.x - fr.atlas.x, t.y - fr.atlas.y)};
}

// The player's things, then discovered places, then regions, each nearest first.
std::vector<Entry> Find(const Frame& fr, const std::string& text) {
    const std::string needle = Lower(text);
    auto has = [&](const std::string& s) { return Lower(s).find(needle) != std::string::npos; };
    std::vector<Entry> things, places, regions;
    for (const AtlasThing& t : fr.atlas.things)
        if (has(t.name) || has(t.what)) things.push_back(EntryOf(fr, t));
    for (size_t i = 0; i < fr.world.places.size(); ++i) {
        const Place& p = fr.world.places[i];
        if (!has(p.name) || !FoundZones(fr.atlas, p)) continue;  // others would give away what's there
        places.push_back({{Ref::PlaceAt, AtlasKind::Ship, i, {}}, p.name, "Discovered \xC2\xB7 " + RegionId(fr.world, p.at), {icons::kLandmark, kXp}, p.at,
                          std::hypot(p.at.x - fr.atlas.x, p.at.y - fr.atlas.y)});
    }
    for (const Region& r : fr.world.regions) {
        if (Lower(r.id) != needle && !(needle.size() > 2 && has(r.name))) continue;
        const Point at{float(r.x) + 0.5f, float(r.y) + 0.5f};
        regions.push_back({{Ref::Spot, AtlasKind::Ship, 0, at}, r.id + (r.name.empty() ? "" : " " + r.name), "Region", {icons::kMap, kWeight}, at,
                           std::hypot(at.x - fr.atlas.x, at.y - fr.atlas.y)});
    }
    for (auto* list : {&things, &places, &regions}) ByDistance(*list);
    things.insert(things.end(), places.begin(), places.end());
    things.insert(things.end(), regions.begin(), regions.end());
    return things;
}

void Open(const Frame& fr, const Entry& e) {
    g.selected = e.ref;
    GoTo(e.at, (e.ref.what == Ref::Spot ? 600.0f : 800.0f) * fr.S);
}

constexpr float kRowH = 58;

void Row(const Frame& fr, const Entry& e, ImVec2 a, float w, int id) {
    const float S = fr.S, A = fr.A, h = kRowH * S, cy = a.y + h / 2, em = fr.f.label->FontSize;
    const ImVec2 b(a.x + w, a.y + h);
    ImGui::SetCursorScreenPos(a);
    ImGui::PushID(id);
    if (ImGui::InvisibleButton("row", ImVec2(w, h))) Open(fr, e);
    ImGui::PopID();
    if (!ImGui::IsRectVisible(a, b)) return;
    const bool hovered = ImGui::IsItemHovered(), on = g.selected == e.ref;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(on ? Mix(kPanel, kXp, 0.26f) : Mix(kPanel, kWhite, hovered ? 0.1f : 0.045f), 0.95f * A), 8 * S);
    if (on) dl->AddRect(a, b, Col(kXp, 0.9f * A), 8 * S, 0, 1.5f * S);
    Icon(dl, e.look.icon, ImVec2(a.x + 26 * S, cy), 24 * S, Col(e.look.color, A));
    float right = b.x - 14 * S;
    if (fr.atlas.here) {
        const Way way = WayTo(fr, e.at);
        Arrow(dl, ImVec2(right - 10 * S, cy), 10 * S, way.angle, 0, Col(kWhite, 0.8f * A), 1.8f * S);
        right -= 32 * S + Width(fr.f.text, way.distance);
        Text(dl, fr.f.text, right, cy, Col(kWhite, 0.95f * A), way.distance);
    }
    const float x = a.x + 52 * S, room = right - 12 * S - x;
    Text(dl, fr.f.text, x, cy - em * 0.5f, Col(kWhite, 0.97f * A), Shorten(fr.f.text, e.name, room));
    Text(dl, fr.f.label, x, cy + em * 0.58f, Col(kWhite, 0.62f * A), Shorten(fr.f.label, e.sub, room));
}

// --- Panels --------------------------------------------------------------------------------

bool BeginPanel(const char* id, const Frame& fr, ImVec2 a, ImVec2 b) {
    ImGui::SetCursorScreenPos(a);
    const bool open = ImGui::BeginChild(id, ImVec2(b.x - a.x, b.y - a.y), ImGuiChildFlags_None,
                                        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(kPanel, 0.96f * fr.A), 14 * fr.S);
    dl->AddRect(a, b, Col(kWhite, 0.14f * fr.A), 14 * fr.S, 0, 1 * fr.S);
    return open;
}

// Everything the player has, nearest first. `a`, `b`: the whole panel.
void Logbook(const Frame& fr, ImVec2 a, ImVec2 b) {
    const float S = fr.S, A = fr.A, pad = 24 * S, x = a.x + pad, right = b.x - pad, w = right - x;
    if (BeginPanel("##logbook", fr, a, b)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        float y = a.y + 38 * S;
        Text(dl, fr.f.title, x, y, Col(kWhite, A), "Logbook");
        if (CloseButton(fr, ImVec2(right - 12 * S, y))) g.logbook = false, config::SetBool("atlas:logbook", false);
        if (fr.atlas.here) {
            const Region* r = fr.world.At({fr.atlas.x, fr.atlas.y});
            const std::string at = r ? Shorten(fr.f.label, r->id + " " + r->name, w - Width(fr.f.title, "Logbook") - 60 * S) : "";
            Text(dl, fr.f.label, right - 38 * S - Width(fr.f.label, at), y, Col(kWhite, 0.65f * A), at);
        }
        y += 50 * S;

        // Filters, in as many lines as they take.
        struct {
            const char* label;
            int kind;
        } const filters[] = {{"All", -1}, {"Ships", int(AtlasKind::Ship)}, {"Beds", int(AtlasKind::Bed)}, {"Markers", int(AtlasKind::Marker)}, {"Treasure", int(AtlasKind::Treasure)}};
        float cx = x;
        for (const auto& filter : filters) {
            const float cw = PillWidth(fr, nullptr, filter.label);
            if (cx > x && cx + cw > right + 1) cx = x, y += (kPillH + 8) * S;
            if (PillButton(fr, nullptr, filter.label, g.filter == filter.kind, cx, y)) g.filter = filter.kind;
            cx += cw + 8 * S;
        }
        y += 52 * S;
        const bool enter = SearchBox(fr, x, y, w, false);
        y += 34 * S;

        ImGui::SetCursorScreenPos(ImVec2(x, y));
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 8 * S);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
        const float foot = fr.atlas.here ? 74 * S : 20 * S;
        if (ImGui::BeginChild("##list", ImVec2(w + 14 * S, b.y - foot - y), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground)) {
            ImDrawList* ldl = ImGui::GetWindowDrawList();
            const ImVec2 o = ImGui::GetCursorScreenPos();
            float ly = o.y;
            int id = 0;
            auto section = [&](const char* title, const std::vector<Entry>& list) {
                Text(ldl, fr.f.label, o.x + 2 * S, ly + 12 * S, Col(kWhite, 0.65f * A), title);
                ly += 30 * S;
                for (const Entry& e : list) {
                    Row(fr, e, ImVec2(o.x, ly), w, id++);
                    ly += (kRowH + 6) * S;
                }
                ly += 8 * S;
            };
            auto wanted = [](const Entry& e) { return g.filter < 0 || (e.ref.what == Ref::Thing && int(e.ref.kind) == g.filter); };
            std::string nothing;
            if (g.search[0]) {
                std::vector<Entry> found = Find(fr, g.search);
                std::erase_if(found, [&](const Entry& e) { return !wanted(e); });
                if (enter && !found.empty()) Open(fr, found.front());
                if (found.size() > 100) found.resize(100);
                if (!found.empty()) section("Found", found);
                else nothing = "Nothing found";
            } else {
                struct {
                    const char* title;
                    AtlasKind kind;
                } const sections[] = {{"Ships", AtlasKind::Ship}, {"Beds", AtlasKind::Bed}, {"Markers", AtlasKind::Marker}, {"Treasure", AtlasKind::Treasure}};
                for (const auto& s : sections) {
                    std::vector<Entry> list;
                    if (g.filter < 0 || g.filter == int(s.kind))
                        for (const AtlasThing& t : fr.atlas.things)
                            if (t.kind == s.kind) list.push_back(EntryOf(fr, t));
                    ByDistance(list);
                    if (!list.empty()) section(s.title, list);
                }
                if (ly == o.y)
                    nothing = g.filter == int(AtlasKind::Ship)       ? "You have no ships"
                              : g.filter == int(AtlasKind::Bed)      ? "You have no beds"
                              : g.filter == int(AtlasKind::Marker)   ? "No markers yet: right-click the map for one"
                              : g.filter == int(AtlasKind::Treasure) ? "You carry no treasure maps"
                                                                     : "Your ships, beds and markers will be listed here";
            }
            if (!nothing.empty())
                for (const std::string& l : Wrap(fr.f.text, nothing, w)) {
                    Text(ldl, fr.f.text, o.x + 2 * S, ly + 20 * S, Col(kWhite, 0.7f * A), l);
                    ly += fr.f.text->FontSize;
                }
            ImGui::SetCursorScreenPos(o);
            ImGui::Dummy(ImVec2(w, std::max(1.0f, ly - o.y)));
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        if (fr.atlas.here && WideButton(fr, icons::kMapPinPlus, "Marker where I am", false, ImVec2(x, b.y - 62 * S), ImVec2(right, b.y - 18 * S))) {
            g.form = g.formFocus = true;
            g.formAt = {fr.atlas.x, fr.atlas.y};
            g.formPos = ImVec2(b.x + 20 * S, b.y - 300 * S);
            g.formName[0] = 0;
        }
    }
    ImGui::EndChild();
}

// The selected thing, in the lower right corner.
void Details(const Frame& fr, const Target& t, std::vector<Box>& boxes) {
    const float S = fr.S, A = fr.A, pad = 18 * S, w = 440 * S, icon = 72 * S, buttonH = 44 * S;
    const bool way = fr.atlas.here;
    const float h = pad + icon + 15 * S + (way ? 16 * S + 32 * S : 0) + 8 * S + buttonH + pad;
    const ImVec2 b(std::round(fr.screen.x - 40 * S), std::round(fr.screen.y - 30 * S)), a(std::round(b.x - w), std::round(b.y - h));
    boxes.push_back({a, b});
    if (BeginPanel("##details", fr, a, b)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float x = a.x + pad, right = b.x - pad, tx = x + icon + 16 * S;
        float y = a.y + pad;
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + icon, y + icon), Col(Mix(kPanel, t.look.color, 0.14f), A), 10 * S);
        Icon(dl, t.look.icon, ImVec2(x + icon / 2, y + icon / 2), 40 * S, Col(t.look.color, A));
        if (CloseButton(fr, ImVec2(right - 8 * S, y + 10 * S))) g.selected = {};
        Text(dl, fr.f.heading, tx, y + 23 * S, Col(kWhite, A), Shorten(fr.f.heading, t.name, right - 30 * S - tx));
        Text(dl, fr.f.label, tx, y + 51 * S, Col(kWhite, 0.66f * A), Shorten(fr.f.label, t.sub, right - tx));
        y += icon + 15 * S;
        dl->AddLine(ImVec2(x, y), ImVec2(right, y), Col(kWhite, 0.1f * A), 1 * S);
        if (way) {
            const Way to = WayTo(fr, t.at);
            const float cy = y + 27 * S;
            Arrow(dl, ImVec2(x + 11 * S, cy), 10 * S, to.angle, 0, Col(kGold, A), 2 * S);
            Text(dl, fr.f.text, x + 32 * S, cy, Col(kWhite, A), to.metres < 30 ? std::string("You're here") : to.distance + " " + to.direction);
            char heading[32];
            snprintf(heading, sizeof(heading), "Heading %.0f\xC2\xB0", to.heading);
            Text(dl, fr.f.text, right - Width(fr.f.text, heading), cy, Col(kWhite, 0.66f * A), heading);
        }
        y = b.y - pad - buttonH;
        const float mid = (x + right) / 2;
        if (WideButton(fr, icons::kFlag, g.course == g.selected ? "Clear course" : "Set course", true, ImVec2(x, y), ImVec2(mid - 5 * S, y + buttonH)))
            StartCourse(g.selected);
        if (t.thing && t.thing->kind == AtlasKind::Marker) {
            if (WideButton(fr, icons::kTrash, "Remove", false, ImVec2(mid + 5 * S, y), ImVec2(right, y + buttonH))) {
                atlas::RemoveMarker(*t.thing);
                if (g.course == g.selected) g.course = {};
                g.selected = {};
            }
        } else if (WideButton(fr, icons::kMapPinPlus, "Add marker", false, ImVec2(mid + 5 * S, y), ImVec2(right, y + buttonH))) {
            g.form = g.formFocus = true;
            g.formAt = t.at;
            g.formPos = ImVec2(a.x, a.y - 300 * S);
            g.formName[0] = 0;
        }
    }
    ImGui::EndChild();
}

void MarkerForm(const Frame& fr, std::vector<Box>& boxes) {
    const float S = fr.S, A = fr.A, pad = 20 * S, w = 372 * S, h = 264 * S;
    const ImVec2 a(std::round(std::clamp(g.formPos.x, 20 * S, fr.screen.x - w - 20 * S)), std::round(std::clamp(g.formPos.y, Top(S) + 8 * S, fr.screen.y - h - 20 * S)));
    const ImVec2 b(a.x + w, a.y + h);
    boxes.push_back({a, b});
    if (BeginPanel("##marker", fr, a, b)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float x = a.x + pad, right = b.x - pad;
        float y = a.y + 32 * S;
        Text(dl, fr.f.heading, x, y, Col(kWhite, A), "New marker");
        if (CloseButton(fr, ImVec2(right - 8 * S, y))) g.form = false;
        y += 31 * S;
        Text(dl, fr.f.label, x, y, Col(kWhite, 0.66f * A), RegionId(fr.world, g.formAt) + " \xC2\xB7 " + Coordinates(fr.world, g.formAt));
        y += 22 * S;
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8 * S);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14 * S, (44 * S - fr.f.text->FontSize) / 2));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(1, 1, 1, 0.07f));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(1, 1, 1, 0.1f));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(1, 1, 1, 0.1f));
        ImGui::SetCursorScreenPos(ImVec2(x, y));
        ImGui::SetNextItemWidth(right - x);
        if (g.formFocus) ImGui::SetKeyboardFocusHere();
        g.formFocus = false;
        bool add = ImGui::InputTextWithHint("##name", "Name", g.formName, sizeof(g.formName), ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsItemActive()) g_typing = true;
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(2);
        y += 44 * S + 30 * S;
        const float r = 14 * S;
        for (int i = 0; i < int(std::size(kMarkerColors)); ++i) {
            const ImVec2 c(x + r + 3 * S + float(i) * 46 * S, y);
            ImGui::SetCursorScreenPos(ImVec2(c.x - 20 * S, c.y - 20 * S));
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("color", ImVec2(40 * S, 40 * S))) g.formColor = i;
            ImGui::PopID();
            dl->AddCircleFilled(c, r, Col(FromArgb(kMarkerColors[i]), (ImGui::IsItemHovered() || g.formColor == i ? 1.0f : 0.85f) * A), 32);
            if (g.formColor == i) dl->AddCircle(c, r + 4 * S, Col(kWhite, A), 32, 2 * S);
        }
        const float mid = (x + right) / 2, by = b.y - pad - 44 * S;
        add |= WideButton(fr, nullptr, "Add marker", true, ImVec2(x, by), ImVec2(mid - 5 * S, by + 44 * S));
        if (WideButton(fr, nullptr, "Cancel", false, ImVec2(mid + 5 * S, by), ImVec2(right, by + 44 * S))) g.form = false;
        if (add) {
            atlas::AddMarker(g.formAt.x, g.formAt.y, g.formName[0] ? g.formName : "Marker", kMarkerColors[g.formColor]);
            g.form = false;
        }
    }
    ImGui::EndChild();
}

// Where the course goes, while something else is selected. Centred on `cx`.
void CoursePill(const Frame& fr, float cx, float cy, std::vector<Box>& boxes) {
    Target t;
    if (g.course.what == Ref::None || g.course == g.selected || !fr.atlas.here || !Resolve(fr, g.course, t)) return;
    const Way way = WayTo(fr, t.at);
    char text[160];
    snprintf(text, sizeof(text), "%s \xC2\xB7 %s \xC2\xB7 heading %.0f\xC2\xB0", Shorten(fr.f.text, t.name, 280 * fr.S).c_str(), way.distance.c_str(), way.heading);
    const float S = fr.S, w = Width(fr.f.text, text) + 100 * S, h = 44 * S;
    const ImVec2 a(std::round(cx - w / 2), std::round(cy - h / 2)), b(a.x + w, a.y + h);
    boxes.push_back({a, b});
    ImGui::SetCursorScreenPos(a);
    if (ImGui::InvisibleButton("##course", ImVec2(w - 46 * S, h))) {
        g.selected = g.course;
        GoTo(t.at, 0);
    }
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(Mix(kPanel, kGold, hovered ? 0.14f : 0.04f), 0.96f * fr.A), h / 2);
    dl->AddRect(a, b, Col(kGold, 0.85f * fr.A), h / 2, 0, 1.5f * S);
    Icon(dl, icons::kFlag, ImVec2(a.x + 28 * S, cy), 19 * S, Col(kGold, fr.A));
    Text(dl, fr.f.text, a.x + 48 * S, cy, Col(kWhite, fr.A), text);
    ImGui::PushID("course");
    if (CloseButton(fr, ImVec2(b.x - 26 * S, cy))) g.course = {};
    ImGui::PopID();
}

// The whole world, with what the screen shows of it. A click goes there.
void SmallMap(const Frame& fr, const View& view, std::vector<Box>& boxes) {
    const float S = fr.S, A = fr.A, size = 276 * S, pad = 8 * S, inner = size - 2 * pad;
    const float cell = inner / float(std::max(fr.world.columns, fr.world.rows));
    const ImVec2 a(std::round(fr.screen.x - 40 * S - size), std::round(112 * S)), b(a.x + size, a.y + 2 * pad + cell * float(fr.world.rows));
    const ImVec2 o(a.x + pad, a.y + pad), e(o.x + cell * float(fr.world.columns), o.y + cell * float(fr.world.rows));
    boxes.push_back({a, b});
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col(kPanel, 0.95f * A), 12 * S);
    dl->AddRect(a, b, Col(kWhite, 0.14f * A), 12 * S, 0, 1 * S);
    ImGui::SetCursorScreenPos(a);
    ImGui::InvisibleButton("##smallmap", ImVec2(b.x - a.x, b.y - a.y));
    if (ImGui::IsItemActive()) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        GoTo({(m.x - o.x) / cell, (m.y - o.y) / cell}, 0);
    }
    if (const ImTextureID picture = map_tiles::WholeWorld(fr.world.pictures, inner)) dl->AddImage(picture, o, e, ImVec2(0, 0), ImVec2(1, 1), Col(kWhite, A));
    if (const ImTextureID fog = map_tiles::Fog(fr.atlas.fog)) dl->AddImage(fog, o, e, ImVec2(0, 0), ImVec2(1, 1), Col(kWhite, 0.7f * A));
    auto at = [&](Point p) { return ImVec2(o.x + p.x * cell, o.y + p.y * cell); };
    for (int i = 1; i < fr.world.columns; ++i) dl->AddLine(at({float(i), 0}), at({float(i), float(fr.world.rows)}), Col(kWhite, 0.09f * A));
    for (int i = 1; i < fr.world.rows; ++i) dl->AddLine(at({0, float(i)}), at({float(fr.world.columns), float(i)}), Col(kWhite, 0.09f * A));
    dl->PushClipRect(o, e, true);
    for (const AtlasThing& t : fr.atlas.things)
        if (Shown(t)) dl->AddCircleFilled(at({t.x, t.y}), 2.6f * S, Col(LookOf(t).color, A), 10);
    if (fr.atlas.here) Arrow(dl, at({fr.atlas.x, fr.atlas.y}), 7 * S, fr.atlas.yaw * kPi / 180, Col(kWhite, A), Col({0, 0, 0}, 0.8f * A), 1 * S);
    dl->AddRect(at(view.From(ImVec2(0, 0))), at(view.From(fr.screen)), Col(kWhite, 0.95f * A), 2 * S, 0, 2 * S);
    dl->PopClipRect();
}

// --- The map -------------------------------------------------------------------------------

void DrawPictures(const Frame& fr, ImDrawList* dl, const View& view) {
    const World& world = fr.world;
    const ImVec2 w0 = view.At({0, 0}), w1 = view.At({float(world.columns), float(world.rows)});
    if (const ImTextureID all = map_tiles::WholeWorld(world.pictures, view.scale * float(world.columns)))
        dl->AddImage(all, w0, w1, ImVec2(0, 0), ImVec2(1, 1), Col(kWhite, fr.A));
    if (view.scale > 190) {  // sharper than the world's own picture
        const Point p0 = view.From(ImVec2(0, 0)), p1 = view.From(fr.screen);
        for (int y = std::max(0, int(p0.y)); y < world.rows && float(y) < p1.y; ++y)
            for (int x = std::max(0, int(p0.x)); x < world.columns && float(x) < p1.x; ++x) {
                const ImTextureID tile = map_tiles::Region(world.pictures, x, y, view.scale);
                if (!tile) continue;
                constexpr float kIn = 0.5f / 512;  // keeps the far edge from showing through at the seams
                dl->AddImage(tile, view.At({float(x), float(y)}), view.At({float(x + 1), float(y + 1)}), ImVec2(kIn, kIn), ImVec2(1 - kIn, 1 - kIn), Col(kWhite, fr.A));
            }
    }
    if (const ImTextureID fog = map_tiles::Fog(fr.atlas.fog)) dl->AddImage(fog, w0, w1, ImVec2(0, 0), ImVec2(1, 1), Col(kWhite, 0.72f * fr.A));
}

void DrawWinds(const Frame& fr, ImDrawList* dl, const View& view) {
    const Box screen{ImVec2(0, 0), fr.screen};
    std::vector<ImVec2> line;
    for (const world_map::Wind& wind : fr.world.winds) {
        line.clear();
        Box box{ImVec2(FLT_MAX, FLT_MAX), ImVec2(-FLT_MAX, -FLT_MAX)};
        for (Point p : wind.path) {
            const ImVec2 q = view.At(p);
            line.push_back(q);
            box.a = ImVec2(std::min(box.a.x, q.x), std::min(box.a.y, q.y));
            box.b = ImVec2(std::max(box.b.x, q.x), std::max(box.b.y, q.y));
        }
        const float width = std::max(wind.width * view.scale, 3 * fr.S);
        box = {ImVec2(box.a.x - width, box.a.y - width), ImVec2(box.b.x + width, box.b.y + width)};
        if (line.size() < 2 || !box.Hits(screen)) continue;
        dl->AddPolyline(line.data(), int(line.size()), Col(kWhite, 0.11f * fr.A), 0, width);
        if (width < 14 * fr.S) continue;
        float along = 0;  // dashes down its middle
        const float dash = 20 * fr.S, gap = 22 * fr.S;
        for (size_t i = 1; i < line.size(); ++i) {
            const ImVec2 p = line[i - 1], q = line[i];
            const float len = std::hypot(q.x - p.x, q.y - p.y);
            const Box part{ImVec2(std::min(p.x, q.x), std::min(p.y, q.y)), ImVec2(std::max(p.x, q.x) + 1, std::max(p.y, q.y) + 1)};
            if (len > 0 && part.Hits(screen))
                for (float at = std::floor(along / (dash + gap)) * (dash + gap); at < along + len; at += dash + gap) {
                    const float s = std::max(0.0f, at - along) / len, e = std::min(len, at + dash - along) / len;
                    if (e > s) dl->AddLine(ImVec2(p.x + (q.x - p.x) * s, p.y + (q.y - p.y) * s), ImVec2(p.x + (q.x - p.x) * e, p.y + (q.y - p.y) * e), Col(kWhite, 0.35f * fr.A), 2 * fr.S);
                }
            along += len;
        }
    }
}

void DrawGrid(const Frame& fr, ImDrawList* dl, const View& view, std::vector<Box>& taken) {
    const World& world = fr.world;
    const float S = fr.S, A = fr.A;
    const ImU32 line = Col(kWhite, 0.2f * A);
    for (int i = 0; i <= world.columns; ++i) {
        const float x = std::round(view.At({float(i), 0}).x);
        dl->AddLine(ImVec2(x, view.At({0, 0}).y), ImVec2(x, view.At({0, float(world.rows)}).y), line, 1 * S);
    }
    for (int i = 0; i <= world.rows; ++i) {
        const float y = std::round(view.At({0, float(i)}).y);
        dl->AddLine(ImVec2(view.At({0, 0}).x, y), ImVec2(view.At({float(world.columns), 0}).x, y), line, 1 * S);
    }
    const bool large = view.scale > 300 * S;
    ImFont* font = large ? fr.f.heading : fr.f.label;
    for (const Region& r : world.regions) {
        const ImVec2 a = view.At({float(r.x), float(r.y)}), b = view.At({float(r.x + 1), float(r.y + 1)});
        if (b.x < 0 || a.x > fr.screen.x || b.y < Top(S) || a.y > fr.screen.y) continue;
        const float inset = large ? 16 * S : 7 * S, id = Width(font, r.id);
        const bool named = large && !r.name.empty();
        const float w = id + (named ? 9 * S + Width(fr.f.label, r.name) : 0), h = font->FontSize;
        float x = std::max(a.x, 0.0f) + inset;  // stays in sight
        const float cy = std::max(a.y, large ? Top(S) : 0.0f) + (large ? 28 : 17) * S;
        Box box{};
        bool free = false;
        for (int tries = 0; tries < 4 && !free; ++tries) {
            box = {ImVec2(x - 4 * S, cy - h / 2), ImVec2(x + w + 4 * S, cy + h / 2)};
            free = true;
            for (const Box& t : taken)
                if (t.Hits(box)) x = t.b.x + inset, free = false;
        }
        if (!free || x + w > b.x - 6 * S || cy + h / 2 > b.y) continue;
        if (large) taken.push_back(box);
        MapText(dl, font, x, cy, kWhite, (large ? 0.95f : 0.6f) * A, r.id);
        if (named) MapText(dl, fr.f.label, x + id + 9 * S, cy + 1 * S, kWhite, 0.66f * A, r.name);
    }
}

void DrawCourse(const Frame& fr, ImDrawList* dl, const View& view) {
    Target t;
    if (!fr.atlas.here || g.course.what == Ref::None || !Resolve(fr, g.course, t)) return;
    const ImVec2 p = view.At({fr.atlas.x, fr.atlas.y}), q = view.At(t.at);
    const float len = std::hypot(q.x - p.x, q.y - p.y), dash = 14 * fr.S, gap = 8 * fr.S;
    if (len < 1) return;
    // The part of it on the screen.
    float from = 0, to = 1;
    for (auto [start, delta, size] : {std::tuple{p.x, q.x - p.x, fr.screen.x}, std::tuple{p.y, q.y - p.y, fr.screen.y}}) {
        if (std::fabs(delta) < 0.01f) {
            if (start < 0 || start > size) return;
            continue;
        }
        const float a = -start / delta, b = (size - start) / delta;
        from = std::max(from, std::min(a, b));
        to = std::min(to, std::max(a, b));
    }
    for (float at = std::floor(from * len / (dash + gap)) * (dash + gap); at < to * len; at += dash + gap) {
        const float s = at / len, e = std::min(at + dash, len) / len;
        const ImVec2 a(p.x + (q.x - p.x) * s, p.y + (q.y - p.y) * s), b(p.x + (q.x - p.x) * e, p.y + (q.y - p.y) * e);
        dl->AddLine(a, b, Col({0, 0, 0}, 0.35f * fr.A), 6 * fr.S);
        dl->AddLine(a, b, Col(kGold, fr.A), 3.5f * fr.S);
    }
}

struct Pin {
    const AtlasThing* thing;
    Ref ref;
    ImVec2 at;
    bool selected = false;
};

// Where the pins go: each at its place, or beside it if another one is there already, as with a
// bed on a ship.
std::vector<Pin> PlacePins(const Frame& fr, const View& view, float r) {
    std::vector<Pin> pins;
    for (const AtlasThing& t : fr.atlas.things) {
        const Ref ref = RefTo(t);
        const bool selected = ref == g.selected;
        if (!Shown(t) && !selected && !(ref == g.course)) continue;
        const ImVec2 p = view.At({t.x, t.y});
        if (p.x < -60 * fr.S || p.y < -60 * fr.S || p.x > fr.screen.x + 60 * fr.S || p.y > fr.screen.y + 60 * fr.S) continue;
        pins.push_back({&t, ref, p, selected});
    }
    // The same order each time, whatever the game's: otherwise they'd jump about.
    std::sort(pins.begin(), pins.end(), [](const Pin& a, const Pin& b) { return std::pair(a.ref.kind, a.ref.key) < std::pair(b.ref.kind, b.ref.key); });
    for (size_t i = 0; i < pins.size(); ++i) {
        const ImVec2 home = pins[i].at;
        for (int step = 0; step < 37; ++step) {  // itself, then rings of 6, 12 and 18 around it
            ImVec2 at = home;
            if (step > 0) {
                const int ring = step <= 6 ? 1 : step <= 18 ? 2 : 3, first = ring == 1 ? 1 : ring == 2 ? 7 : 19;
                const float angle = float(step - first) / float(6 * ring) * 2 * kPi;
                at = ImVec2(home.x + std::cos(angle) * float(ring) * r * 2.1f, home.y + std::sin(angle) * float(ring) * r * 2.1f);
            }
            const bool free = std::none_of(pins.begin(), pins.begin() + ptrdiff_t(i), [&](const Pin& o) { return std::hypot(o.at.x - at.x, o.at.y - at.y) < r * 1.7f; });
            if (!free) continue;
            pins[i].at = at;
            break;
        }
    }
    return pins;
}

void DrawPin(const Frame& fr, ImDrawList* dl, const Pin& pin, float r, bool hovered) {
    const Look look = LookOf(*pin.thing);
    const float grow = hovered || pin.selected ? 1.12f : 1.0f;
    r *= grow;
    dl->AddCircleFilled(pin.at, r, Col(kPanel, fr.A), 40);
    dl->AddCircle(pin.at, r, Col(pin.selected ? kWhite : look.color, fr.A), 40, (pin.selected ? 3.5f : 2) * fr.S);
    Icon(dl, look.icon, pin.at, r * 1.15f, Col(look.color, fr.A));
}

// A name on a dark tag, centred below `p`. False if something's there already.
bool Tag(const Frame& fr, ImDrawList* dl, ImVec2 p, const std::string& text, bool always, std::vector<Box>& taken) {
    const float S = fr.S, w = Width(fr.f.label, text) + 20 * S, h = 28 * S;
    const ImVec2 a(std::round(p.x - w / 2), std::round(p.y)), b(a.x + w, a.y + h);
    const Box box{a, b};
    if (!always && std::any_of(taken.begin(), taken.end(), [&](const Box& t) { return t.Hits(box); })) return false;
    taken.push_back(box);
    dl->AddRectFilled(a, b, Col(kPanel, 0.88f * fr.A), 7 * S);
    Text(dl, fr.f.label, a.x + 10 * S, (a.y + b.y) / 2, Col(kWhite, fr.A), text);
    return true;
}

// The places to discover: names when zoomed in, dots from further away.
void DrawPlaces(const Frame& fr, ImDrawList* dl, const View& view, std::vector<Box>& taken) {
    const float S = fr.S;
    const bool names = view.scale > 330 * S;
    if (view.scale < 130 * S) return;
    for (size_t i = 0; i < fr.world.places.size(); ++i) {
        const Place& p = fr.world.places[i];
        const ImVec2 at = view.At(p.at);
        if (at.x < -200 * S || at.y < -100 * S || at.x > fr.screen.x + 200 * S || at.y > fr.screen.y + 100 * S) continue;
        const int found = FoundZones(fr.atlas, p);
        if (!found && !Seen(fr.atlas, fr.world, p.at)) continue;
        const bool selected = g.selected == Ref{Ref::PlaceAt, AtlasKind::Ship, i, {}};
        if (selected) dl->AddCircle(at, std::clamp(p.size * view.scale * 0.5f, 22 * S, 160 * S), Col(kWhite, 0.8f * fr.A), 64, 2 * S);
        if (!names) {
            if (found) dl->AddCircleFilled(at, 4 * S, Col(kXp, 0.9f * fr.A), 16);
            else dl->AddCircle(at, 4 * S, Col(kWhite, 0.55f * fr.A), 16, 1.5f * S);
            continue;
        }
        std::string text = found ? p.name : "Not discovered";
        if (found && p.zones.size() > 1 && found < int(p.zones.size())) text += " \xC2\xB7 " + std::to_string(found) + " of " + std::to_string(p.zones.size());
        ImFont* font = found ? fr.f.text : fr.f.label;
        const float lead = found ? 22 * S : 0, w = Width(font, text) + lead, h = font->FontSize;
        const float cy = at.y + std::clamp(p.size * view.scale * 0.42f, 18 * S, 130 * S) + h / 2;
        const Box box{ImVec2(at.x - w / 2, cy - h / 2), ImVec2(at.x + w / 2, cy + h / 2)};
        if (!selected && std::any_of(taken.begin(), taken.end(), [&](const Box& t) { return t.Hits(box); })) continue;
        taken.push_back(box);
        if (found) Icon(dl, icons::kCheck, ImVec2(box.a.x + 8 * S, cy), 18 * S, Col(kXp, fr.A));
        MapText(dl, font, box.a.x + lead, cy, kWhite, (found ? 0.97f : 0.6f) * fr.A, text);
    }
}

void Tooltip(const Frame& fr, const Target& t) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * fr.S, 11 * fr.S));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 2 * fr.S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.97f));
    if (ImGui::BeginTooltip()) {
        ImGui::TextUnformatted(t.name.c_str());
        ImGui::PushFont(fr.f.label);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 0.7f));
        std::string sub = t.sub;
        if (fr.atlas.here) {
            const Way way = WayTo(fr, t.at);
            sub += " \xC2\xB7 " + way.distance + " " + way.direction;
        }
        ImGui::TextUnformatted(sub.c_str());
        ImGui::PopStyleColor();
        ImGui::PopFont();
        ImGui::EndTooltip();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

// --- All of it -----------------------------------------------------------------------------

// Where the player is, and which layers show: the column on the left without the logbook.
void LeftColumn(const Frame& fr, std::vector<Box>& boxes) {
    const float S = fr.S, A = fr.A, left = 40 * S;
    float y = 112 * S;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (fr.atlas.here) {
        const Region* r = fr.world.At({fr.atlas.x, fr.atlas.y});
        const std::string name = r && !r->name.empty() ? r->name : "Open sea";
        const std::string sub = RegionId(fr.world, {fr.atlas.x, fr.atlas.y}) + " \xC2\xB7 " + Coordinates(fr.world, {fr.atlas.x, fr.atlas.y});
        const ImVec2 a(left, y), b(left + std::max(Width(fr.f.heading, name), Width(fr.f.label, sub)) + 42 * S, y + 82 * S);
        ImGui::SetCursorScreenPos(a);
        ImGui::InvisibleButton("##here", ImVec2(b.x - a.x, b.y - a.y));  // keeps the map's drag off it
        dl->AddRectFilled(a, b, Col(kPanel, 0.95f * A), 12 * S);
        dl->AddRect(a, b, Col(kWhite, 0.1f * A), 12 * S, 0, 1 * S);
        Text(dl, fr.f.heading, a.x + 21 * S, a.y + 29 * S, Col(kWhite, A), name);
        Text(dl, fr.f.label, a.x + 21 * S, a.y + 56 * S, Col(kWhite, 0.68f * A), sub);
        boxes.push_back({a, b});
        y = b.y + 18 * S;
    }
    constexpr const char* kIcons[] = {icons::kShip, icons::kBed, icons::kMapPin, icons::kLandmark, icons::kWind};
    for (int i = 0; i < LayerCount; ++i) {
        if (PillButton(fr, kIcons[i], kLayerNames[i], g.layers[i], left, y + kPillH * S / 2, &boxes)) {
            g.layers[i] = !g.layers[i];
            config::SetBool(kLayerKeys[i], g.layers[i]);
        }
        y += (kPillH + 6) * S;
    }
}

// What the search finds, above its box.
void Results(const Frame& fr, float left, float bottom, bool enter, std::vector<Box>& boxes) {
    const float S = fr.S, w = 440 * S, pad = 10 * S;
    std::vector<Entry> found = Find(fr, g.search);
    if (enter && !found.empty()) Open(fr, found.front());
    const size_t rows = std::min<size_t>(found.size(), 6);
    const bool more = found.size() > rows;
    const float h = 2 * pad + (rows ? float(rows) * (kRowH + 6) * S - 6 * S : 34 * S) + (more ? 28 * S : 0);
    const ImVec2 a(left, std::round(bottom - h)), b(left + w, bottom);
    boxes.push_back({a, b});
    if (BeginPanel("##results", fr, a, b)) {
        for (size_t i = 0; i < rows; ++i) Row(fr, found[i], ImVec2(a.x + pad, a.y + pad + float(i) * (kRowH + 6) * S), w - 2 * pad, int(i));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (!rows) Text(dl, fr.f.text, a.x + 20 * S, (a.y + b.y) / 2, Col(kWhite, 0.75f * fr.A), "Nothing found");
        if (more) Text(dl, fr.f.label, a.x + 20 * S, b.y - 20 * S, Col(kWhite, 0.65f * fr.A), std::to_string(found.size() - rows) + " more");
    }
    ImGui::EndChild();
}

void DrawScreen(const Frame& fr) {
    const float S = fr.S, A = fr.A;
    const float logRight = 560 * S, left = g.logbook ? logRight : 0.0f;
    const ImVec2 p0(0, Top(S)), p1 = fr.screen;
    ImGui::SetNextWindowPos(p0);
    ImGui::SetNextWindowSize(ImVec2(p1.x - p0.x, p1.y - p0.y));
    ImGui::SetNextWindowBgAlpha(0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, A);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse;
    g_typing = false;
    if (ImGui::Begin("##af_atlas", nullptr, flags)) {
        ImGui::PushFont(fr.f.text);
        const ImGuiIO& io = ImGui::GetIO();

        // The controls come first, so they get the mouse before the map; they lie on top of
        // it, as it's drawn behind all windows. The map keeps its names out from under them.
        std::vector<Box> boxes{{ImVec2(fr.screen.x * 0.23f, 0), ImVec2(fr.screen.x * 0.77f, 96 * S)}};  // the tab bar
        const float low = fr.screen.y - 50 * S;
        float x = 40 * S;
        if (g.logbook) {
            const ImVec2 a(40 * S, 112 * S), b(logRight - 20 * S, fr.screen.y - 30 * S);
            boxes.push_back({a, b});
            Logbook(fr, a, b);
            x = logRight;
        } else {
            LeftColumn(fr, boxes);
            const bool enter = SearchBox(fr, x, low, 340 * S, true);
            boxes.push_back({ImVec2(x, low - 20 * S), ImVec2(x + 340 * S, low + 20 * S)});
            if (g.search[0]) Results(fr, x, low - 30 * S, enter, boxes);
            x += 352 * S;
        }
        if (PillButton(fr, icons::kNotebook, "Logbook", g.logbook, x, low, &boxes)) {
            g.logbook = !g.logbook;
            config::SetBool("atlas:logbook", g.logbook);
        }
        x += PillWidth(fr, icons::kNotebook, "Logbook") + 12 * S;
        if (fr.atlas.here) {
            if (PillButton(fr, icons::kLocate, "Me", false, x, low, &boxes)) GoTo({fr.atlas.x, fr.atlas.y}, 800 * S);
            x += PillWidth(fr, icons::kLocate, "Me") + 12 * S;
        }
        if (PillButton(fr, icons::kGlobe, "Whole world", g.scaleTo < MinScale(fr, left) * 1.02f, x, low, &boxes)) {
            g.scaleTo = 0;  // as far out as it goes
            g.anchored = false;
        }
        x += PillWidth(fr, icons::kGlobe, "Whole world");
        if (const View last{ImVec2(g.centreX, CentreY(fr)), g.scale, g.middle}; g.scale > MinScale(fr, left) * 1.4f) SmallMap(fr, last, boxes);
        CoursePill(fr, (left + fr.screen.x) / 2, Top(S) + 30 * S, boxes);
        Target chosen;
        if (g.selected.what != Ref::None && Resolve(fr, g.selected, chosen)) Details(fr, chosen, boxes);
        if (g.form) MarkerForm(fr, boxes);
        if (!g.search[0] && !g.logbook)
            MapText(ImGui::GetWindowDrawList(), fr.f.label, 46 * S, low - 43 * S, kWhite, 0.8f * A, "Scroll to zoom \xC2\xB7 drag to move \xC2\xB7 right-click for a marker");

        // The map itself.
        ImGui::SetCursorScreenPos(p0);
        ImGui::InvisibleButton("##map", ImVec2(p1.x - p0.x, p1.y - p0.y), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        const bool hovered = ImGui::IsItemHovered(), held = ImGui::IsItemActive() && io.MouseDown[0];
        const bool dragged = io.MouseDragMaxDistanceSqr[0] > 36 * S * S;
        const bool clicked = hovered && ImGui::IsItemDeactivated() && io.MouseReleased[0] && !dragged;
        const bool asked = hovered && ImGui::IsItemDeactivated() && io.MouseReleased[1];
        if (held && dragged) {
            g.anchored = false;
            g.middle.x -= io.MouseDelta.x / g.scale;
            g.middle.y -= io.MouseDelta.y / g.scale;
            g.middleTo = g.middle;
            g.scaleTo = g.scale;
        }
        if (hovered && io.MouseWheel != 0) {
            const View now{ImVec2(g.centreX, CentreY(fr)), g.scale, g.middle};
            g.anchor = now.From(io.MousePos);
            g.anchorMouse = io.MousePos;
            g.anchored = true;
            g.scaleTo = std::clamp(g.scaleTo * std::pow(1.3f, io.MouseWheel), MinScale(fr, left), MaxScale(S));
        }
        const View view = MoveView(fr, left);

        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        dl->PushClipRect(ImVec2(0, 0), fr.screen, false);
        dl->AddRectFilled(ImVec2(0, 0), fr.screen, Col(kSea, A));
        DrawPictures(fr, dl, view);
        if (g.layers[Winds]) DrawWinds(fr, dl, view);
        std::vector<Box> taken = boxes;
        DrawGrid(fr, dl, view, taken);
        DrawCourse(fr, dl, view);

        const float far = std::clamp((view.scale / S - 90) / 260, 0.0f, 1.0f);  // 0 from far away, 1 close up
        const float r = (11 + 7 * far) * S;
        const std::vector<Pin> pins = PlacePins(fr, view, r);
        const Pin* over = nullptr;
        if (hovered)
            for (const Pin& pin : pins)
                if (std::hypot(pin.at.x - io.MousePos.x, pin.at.y - io.MousePos.y) < r + 4 * S) over = &pin;
        std::vector<const Pin*> tagged;
        const Point mouse = view.From(io.MousePos);
        for (const Pin& pin : pins) {  // names keep off all the pins, and the chosen one's comes first
            taken.push_back({ImVec2(pin.at.x - r, pin.at.y - r), ImVec2(pin.at.x + r, pin.at.y + r)});
            if (pin.selected) tagged.insert(tagged.begin(), &pin);
            else if (far > 0.6f) tagged.push_back(&pin);
        }
        if (fr.atlas.here) {
            const ImVec2 me = view.At({fr.atlas.x, fr.atlas.y});
            taken.push_back({ImVec2(me.x - 14 * S, me.y - 14 * S), ImVec2(me.x + 14 * S, me.y + 14 * S)});
        }
        for (const Pin* pin : tagged) Tag(fr, dl, ImVec2(pin->at.x, pin->at.y + r * 1.12f + 8 * S), Shorten(fr.f.label, pin->thing->name, 220 * S), pin->selected, taken);
        if (g.layers[Discoveries]) DrawPlaces(fr, dl, view, taken);
        for (const Pin& pin : pins)
            if (!pin.selected && &pin != over) DrawPin(fr, dl, pin, r, false);
        for (const Pin& pin : pins)
            if (pin.selected || &pin == over) DrawPin(fr, dl, pin, r, &pin == over);
        if (g.selected.what == Ref::Spot) {
            const ImVec2 at = view.At(g.selected.spot);
            dl->AddCircle(at, 9 * S, Col(kWhite, A), 32, 2.5f * S);
        }
        if (g.form) {  // where the new marker goes
            const ImVec2 at = view.At(g.formAt);
            dl->AddCircleFilled(at, r, Col(kPanel, A), 40);
            dl->AddCircle(at, r, Col(FromArgb(kMarkerColors[g.formColor]), A), 40, 3 * S);
            Icon(dl, icons::kMapPin, at, r * 1.15f, Col(FromArgb(kMarkerColors[g.formColor]), A));
        }
        if (fr.atlas.here)
            Arrow(dl, view.At({fr.atlas.x, fr.atlas.y}), (12 + 5 * far) * S, fr.atlas.yaw * kPi / 180, Col(kWhite, A), Col({0, 0, 0}, 0.85f * A), 2 * S);
        // The tab bar and the line below it stand out from the map.
        dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(fr.screen.x, 120 * S), Col({0, 0, 0}, 0.5f * A), Col({0, 0, 0}, 0.5f * A), Col({0, 0, 0}, 0), Col({0, 0, 0}, 0));
        dl->PopClipRect();

        // The place under the mouse, if any.
        Ref under;
        if (over) {
            under = over->ref;
        } else if (hovered && g.layers[Discoveries] && view.scale >= 130 * S) {
            float best = FLT_MAX;
            for (size_t i = 0; i < fr.world.places.size(); ++i) {
                const Place& p = fr.world.places[i];
                const float d = std::hypot(p.at.x - mouse.x, p.at.y - mouse.y) * view.scale;
                if (d >= best || d > std::clamp(p.size * view.scale * 0.5f, 14 * S, 90 * S)) continue;
                if (!FoundZones(fr.atlas, p) && !Seen(fr.atlas, fr.world, p.at)) continue;
                best = d;
                under = {Ref::PlaceAt, AtlasKind::Ship, i, {}};
            }
        }
        Target tip;
        if (under.what != Ref::None && !(held && dragged) && !(under == g.selected) && Resolve(fr, under, tip)) Tooltip(fr, tip);
        if (clicked) {
            g.selected = under;
            g.form = false;
        }
        if (asked && fr.world.At(mouse)) {
            g.form = g.formFocus = true;
            g.formAt = over ? Point{over->thing->x, over->thing->y} : mouse;
            g.formPos = ImVec2(io.MousePos.x + 34 * S, io.MousePos.y - 60 * S);
            g.formName[0] = 0;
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
    g_formOpen = g.form;
}

}  // namespace

void Draw(const state::Snapshot& s) {
    const auto world = s.atlas.open && s.atlas.ours ? world_map::Get() : nullptr;
    const bool open = world != nullptr, opened = open && !g_active;
    g.alpha = open ? Approach(g.alpha, 1.0f, 14.0f, ImGui::GetIO().DeltaTime) : 0.0f;
    g_active = open;
    if (!open) {
        g_typing = g_captureAll = g_formOpen = g_escape = false;
        g.form = false;
        g.search[0] = 0;
        return;
    }
    const Frame fr{s.atlas, *world, ScreenFonts(), g.alpha, fonts::Get().scale, ImGui::GetIO().DisplaySize};
    if (!g.loaded) {
        g.loaded = true;
        for (int i = 0; i < LayerCount; ++i) g.layers[i] = config::GetBool(kLayerKeys[i], true);
        g.logbook = config::GetBool("atlas:logbook", false);
    }
    if (opened) {  // starts on the player, as close as last time
        if (g.scale <= 0) g.scale = g.scaleTo = 800 * fr.S;
        if (s.atlas.here) g.middle = g.middleTo = {s.atlas.x, s.atlas.y};
        else g.middle = g.middleTo = {float(world->columns) / 2, float(world->rows) / 2};
        g.anchored = false;
        g.centreX = 0;
    }
    if (g_escape.exchange(false)) g.form = false;
    DrawScreen(fr);
}

bool Active() { return g_active; }

bool WantsMouse(float x, float y) {
    if (!g_active) return false;
    return g_captureAll || (x >= g_x0 && x < g_x1 && y >= g_y0 && y < g_y1);
}

bool WantsKey(unsigned int vk) {
    if (!g_active) return false;
    if (vk == 0x1B) {  // Escape closes the form, or else the game's page
        if (!g_formOpen) return false;
        g_escape = true;
        return true;
    }
    return g_typing;
}

void ShowLogbook(bool show) { g.logbook = show, g.loaded = true; }

void Search(const char* text) { snprintf(g.search, sizeof(g.search), "%s", text); }

void Select(const AtlasThing& thing, bool course) {
    g.selected = RefTo(thing);
    if (course) g.course = g.selected;
}

void Zoom(float scale) { g.scale = g.scaleTo = std::max(1.0f, scale * fonts::Get().scale); }

}  // namespace af::atlas_screen
