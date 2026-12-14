// The start screen's sample, and a stand-in for game/host.cpp: requests are printed, and carried
// out on the sample.
#include "start_sample.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <vector>

#include "game/host.h"
#include "game/rules.h"
#include "game/world_map.h"
#include "render/start_screen.h"

namespace af {
namespace {
std::vector<std::function<void(state::Start&)>> g_asked;
}

namespace host {

void SelectWorld(int index) {
    printf("host: world %d\n", index);
    g_asked.push_back([=](state::Start& s) {
        for (int i = 0; i < int(s.worlds.size()); ++i) s.worlds[size_t(i)].selected = i == index;
    });
}
void SetRule(int rule, float value) {
    printf("host: \"%s\" to %g\n", rules::All()[size_t(rule)].name, value);
    g_asked.push_back([=](state::Start& s) { s.rules[size_t(rule)] = value; });
}
void SetMod(uint64_t id, bool on) {
    printf("host: mod %llu %s\n", id, on ? "on" : "off");
    g_asked.push_back([=](state::Start& s) {
        auto &from = on ? s.off : s.on, &to = on ? s.on : s.off;
        auto it = std::find_if(from.begin(), from.end(), [&](auto& m) { return m.id == id; });
        if (it == from.end()) return;
        to.push_back(*it);
        from.erase(it);
    });
}
void MoveMod(uint64_t id, int place) {
    printf("host: mod %llu to place %d\n", id, place);
    g_asked.push_back([=](state::Start& s) {
        auto it = std::find_if(s.on.begin(), s.on.end(), [&](auto& m) { return m.id == id; });
        if (it == s.on.end()) return;
        const state::StartMod mod = *it;
        s.on.erase(it);
        s.on.insert(s.on.begin() + place, mod);
    });
}
void UpdateMods() { printf("host: update mods\n"); }
void Play() {
    printf("host: play\n");
    g_asked.push_back([](state::Start& s) { s.starting = true; });
}
void HostGame(std::string name, std::string password, int maxPlayers) {
    printf("host: host \"%s\" \"%s\" %d\n", name.c_str(), password.c_str(), maxPlayers);
}
void DeleteSave(int index, std::string map) { printf("host: delete %d %s\n", index, map.c_str()); }
void BackUp() { printf("host: back up\n"); }
void RestoreBackup(std::string id, std::string map) {
    printf("host: restore \"%s\" of %s\n", id.c_str(), map.c_str());
    g_asked.push_back([=](state::Start& s) {
        for (auto& b : s.backups) b.current = b.id == id;
        s.backupNote = "Restored. What you had before is in the list too.";
    });
}
void KeepBackup(std::string id, bool keep) {
    printf("host: keep \"%s\" %d\n", id.c_str(), keep);
    g_asked.push_back([=](state::Start& s) {
        for (auto& b : s.backups)
            if (b.id == id) b.kept = keep;
    });
}
void DeleteBackup(std::string id) { printf("host: delete backup \"%s\"\n", id.c_str()); }
void Back() { printf("host: back\n"); }

}  // namespace host

namespace preview {

bool LoadStart(const std::string& scenario, state::Snapshot& snap) {
    wchar_t folder[512];
    if (!GetEnvironmentVariableW(L"ATLAS_GAME", folder, 512)) wcscpy_s(folder, L"E:\\SteamBlitz\\steamapps\\common\\ATLAS\\ShooterGame");
    world_map::Start(folder);
    for (int i = 0; i < 500 && !world_map::Get(); ++i) Sleep(20);
    if (!world_map::Get()) return false;

    auto has = [&](const char* word) { return scenario.find(word) != std::string::npos; };
    snap = {};
    state::Start& s = snap.start;
    s.open = s.ours = true;
    s.worlds = {{"Ocean", "Ocean", "", !has("blackwood"), !has("new"), int64_t(std::time(nullptr)) - 5400, 1, 7},
                {"Blackwood", "Blackwood", "", has("blackwood")}};
    if (has("many")) {
        s.worlds.push_back({"The Lost Archipelago", "LostArchipelago", "Lost Archipelago Map Pack"});
        s.worlds.push_back({"Test", "Test", "Test"});
    }
    const auto& all = rules::All();
    for (const auto& r : all) s.rules.push_back(r.standard);
    auto set = [&](const char* name, float value) {
        for (size_t i = 0; i < all.size(); ++i)
            if (std::string(all[i].name) == name) s.rules[i] = value;
    };
    if (!has("plain")) {
        set("Experience", 2);
        set("Harvest amount", 1.5f);
        set("Taming speed", 2);
        set("Number of creatures", 0.8f);
        s.on = {{1, "Custom Shipyards"}, {2, "Reusable Tools"}, {3, "Better Kraken"}};
    }
    uint64_t id = 10;
    for (const char* name : {"[SPUK] Advanced Structures", "LC Atlas Lantern", "ATLAS Architect (v1.3)", "ATLAS Overseer (v0.9)", "ATLAS Shipwright (v0.8)",
                             "ATLAS Beastmaster (v0.11.1)", "Rustic Buildings", "Enhanced QOL", "Marvelous Spyglass", "eco's RP Decor (Continued)", "FarSight",
                             "More Crops", "A mod whose name goes on for so long that it really can't fit on one line of this list", "Weather Control", "Small Docks",
                             "Tavern Music"})
        s.off.push_back({id++, name});
    if (has("updating")) s.updating = "Updating 3 of 28: Custom Shipyards, 41%";
    s.failed = has("failed");
    s.sessionName = "Freeport";
    s.maxPlayers = 8;
    s.keepBackups = 10;
    if (!has("new") && !has("blackwood")) {
        const int64_t now = std::time(nullptr);
        constexpr uint64_t kMB = 1 << 20;
        s.backups = {{"a", true, false, now - 600, now - 5400, 2 * kMB, 1, 1, 7, true},
                     {"b", true, true, now - 90000, now - 93000, 19 * kMB / 10, 2, 1, 8},
                     {"Before the kraken, with the big galleon", false, true, 0, now - 270000, 17 * kMB / 10, 1, 3, 4},
                     {"d", true, false, now - 900000, now - 990000, 140 * kMB, 1, 5, 5}};
        for (int i = 0; has("many") && i < 12; ++i) s.backups.push_back({"m" + std::to_string(i), true, false, now - 1000000 - i * 90000, now - 1003000 - i * 90000, kMB, 1, 2, 2});
    }
    if (has("failed")) {
        s.backupNote = "Not restored. The log says why.";
        s.backupFailed = true;
    }
    for (const char* what : {"rules", "changed", "mods", "backups", "host", "delete"})
        if (has(what)) start_screen::Open(what);
    if (has("loading")) s.starting = true;
    if (const size_t at = scenario.find('#'); at != std::string::npos) start_screen::ShowCategory(std::atoi(scenario.c_str() + at + 1));
    if (const size_t at = scenario.find('?'); at != std::string::npos) start_screen::Search(scenario.c_str() + at + 1);
    return true;
}

void ApplyStart(state::Start& s) {
    const auto asked = std::move(g_asked);
    g_asked.clear();
    for (const auto& ask : asked) ask(s);
}

}  // namespace preview
}  // namespace af
