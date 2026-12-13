// The atlas screen's sample, and a stand-in for game/atlas.cpp: requests are printed, and
// carried out on the sample.
#include "atlas_sample.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "game/atlas.h"
#include "game/world_map.h"
#include "render/atlas_screen.h"

namespace af {
namespace {
std::vector<state::AtlasThing> g_added;
std::vector<uint64_t> g_removed;
}  // namespace

namespace atlas {

void AddMarker(float x, float y, std::string name, uint32_t color) {
    printf("atlas: add marker \"%s\" at %.3f %.3f colour %08X\n", name.c_str(), x, y, color);
    g_added.push_back({state::AtlasKind::Marker, 1000 + g_added.size(), name, "", x, y, color, 0});
}

void RemoveMarker(const state::AtlasThing& marker) {
    printf("atlas: remove marker \"%s\"\n", marker.name.c_str());
    g_removed.push_back(marker.key);
}

}  // namespace atlas

namespace preview {

bool LoadAtlas(const std::string& scenario, state::Snapshot& s) {
    wchar_t folder[512];
    if (!GetEnvironmentVariableW(L"ATLAS_GAME", folder, 512)) wcscpy_s(folder, L"E:\\SteamBlitz\\steamapps\\common\\ATLAS\\ShooterGame");
    world_map::Start(folder);
    for (int i = 0; i < 500 && !world_map::Get(); ++i) Sleep(20);
    const auto world = world_map::Get();
    if (!world) return false;

    state::Atlas& a = s.atlas;
    a.open = a.ours = a.here = true;
    a.x = 1.86f;
    a.y = 7.48f;
    a.yaw = -35;
    using K = state::AtlasKind;
    a.things = {{K::Ship, 1, "Little Wren", "Sloop", 1.905f, 7.515f},
                {K::Ship, 2, "Old Barge", "Raft", 1.56f, 7.19f},
                {K::Ship, 3, "Grey Heron", "Schooner", 2.324f, 7.425f},
                {K::Bed, 4, "Beach bed", "", 1.826f, 7.396f},
                {K::Bed, 5, "Camp bed", "", 2.261f, 7.33f},
                {K::Marker, 6, "Good harbour", "", 1.64f, 6.75f, 0xFFFFD159, 0},
                {K::Marker, 7, "Iron", "", 2.66f, 7.71f, 0xFFFF6B5E, 1},
                {K::Treasure, 8, "Treasure map", "", 2.72f, 7.2f}};
    if (scenario.find("crowd") != std::string::npos) {  // a fleet at anchor, with beds aboard
        for (int i = 0; i < 9; ++i) a.things.push_back({i % 3 ? K::Bed : K::Ship, uint64_t(20 + i), "Crew bunk " + std::to_string(i + 1), "", 1.9f, 7.51f});
        for (int i = 0; i < 12; ++i) a.things.push_back({K::Marker, uint64_t(40 + i), "Marker with quite a long name " + std::to_string(i + 1), "", 0.3f + float(i) * 0.8f, 1.5f + float(i % 5), 0, i});
    }
    auto found = std::make_shared<std::vector<int>>();
    for (const world_map::Place& p : world->places) {
        const float d = std::hypot(p.at.x - 2.1f, p.at.y - 7.2f);
        if (p.name == "Bracepool Holm" || p.name == "Bredenmark Reef" || p.name == "Camswell Islet" || p.name == "The Killing Isles" || d < 0.35f)
            found->insert(found->end(), p.zones.begin(), p.zones.begin() + ptrdiff_t((p.zones.size() + 1) / 2));
    }
    std::sort(found->begin(), found->end());
    a.found = found;
    auto fog = std::make_shared<state::Fog>();
    fog->w = fog->h = 256;
    fog->seen.resize(256 * 256);
    for (int y = 0; y < 256; ++y)
        for (int x = 0; x < 256; ++x) {
            const float wx = (float(x) + 0.5f) / 256 * 11, wy = (float(y) + 0.5f) / 256 * 11;
            fog->seen[size_t(y * 256 + x)] = wx > 0.6f && wx < 3.0f && wy > 6.3f && wy < 8.4f ? 255 : 0;
        }
    a.fog = fog;

    auto has = [&](const char* word) { return scenario.find(word) != std::string::npos; };
    atlas_screen::ShowLogbook(has("logbook"));
    if (has("course")) atlas_screen::Select(a.things[2], true);
    if (has("marker")) atlas_screen::Select(a.things[6], false);
    if (has("world")) atlas_screen::Zoom(0);
    if (has("far")) atlas_screen::Zoom(240);
    if (has("near")) atlas_screen::Zoom(2200);
    if (const size_t at = scenario.find('?'); at != std::string::npos) atlas_screen::Search(scenario.c_str() + at + 1);
    return true;
}

void ApplyMarkers(state::Atlas& a) {
    for (auto& m : g_added)
        if (std::none_of(a.things.begin(), a.things.end(), [&](const state::AtlasThing& t) { return t.key == m.key; })) a.things.push_back(m);
    g_added.clear();
    std::erase_if(a.things, [](const state::AtlasThing& t) {
        return t.kind == state::AtlasKind::Marker && std::find(g_removed.begin(), g_removed.end(), t.key) != g_removed.end();
    });
    g_removed.clear();
}

}  // namespace preview
}  // namespace af
