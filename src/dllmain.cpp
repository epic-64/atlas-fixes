#include <windows.h>

#include <chrono>
#include <string>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "core/save_backup.h"
#include "game/atlas.h"
#include "game/state.h"
#include "game/camps.h"
#include "game/skeleton_camps.h"
#include "game/canvas_text.h"
#include "game/costs.h"
#include "game/survival.h"
#include "game/creature_tag.h"
#include "game/crew.h"
#include "game/climb.h"
#include "game/footpath.h"
#include "game/party.h"
#include "game/free_camera.h"
#include "game/host.h"
#include "game/hub.h"
#include "game/hotkeys.h"
#include "game/inventory.h"
#include "game/options.h"
#include "game/pirates.h"
#include "game/grass.h"
#include "game/ladders.h"
#include "game/rigging.h"
#include "game/ship_spots.h"
#include "game/shipyards.h"
#include "core/crash_log.h"
#include "game/save_guard.h"
#include "game/ship_sway.h"
#include "game/helm.h"
#include "game/preload.h"
#include "game/skills.h"
#include "game/meals.h"
#include "game/field_repair.h"
#include "game/knockback.h"
#include "game/weapon_harvest.h"
#include "game/wild_levels.h"
#include "game/ue.h"
#include "game/vanilla_hud.h"
#include "render/game_textures.h"
#include "render/overlay.h"

namespace af::proxy {
void Init();
}

namespace {

HMODULE g_module = nullptr;

// version.dll is loaded by every exe in the folder (server, BattlEye launcher, ...);
// only the game client gets the mod.
bool IsGameClient() {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    std::wstring exe(path, n);
    exe = exe.substr(exe.find_last_of(L"\\/") + 1);
    return _wcsicmp(exe.c_str(), L"AtlasGame.exe") == 0;
}

// Runs on the game thread after every engine tick.
// Each part of the tick, timed: one that takes long is logged (a freeze to track down).
template <class F>
void Timed(const char* name, F&& f) {
    const auto start = std::chrono::steady_clock::now();
    f();
    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    if (ms > 100) af::log::Info("slow tick: {} took {:.0f} ms", name, ms);
}

void OnGameTick(float delta) {
    af::crash_log::Beat();
    af::host::Update();  // before the snapshot, so it shows what was changed at once
    Timed("af::options::Update", [&] { af::options::Update(); });
    Timed("af::state::Update", [&] { af::state::Update(delta); });
    Timed("af::free_camera::Update", [&] { af::free_camera::Update(delta); });
    Timed("af::inventory::Update", [&] { af::inventory::Update(); });
    Timed("af::hub::Update", [&] { af::hub::Update(); });
    Timed("af::skills::Update", [&] { af::skills::Update(); });
    Timed("af::atlas::Update", [&] { af::atlas::Update(); });
    Timed("af::vanilla_hud::Update", [&] { af::vanilla_hud::Update(); });
    Timed("af::rigging::Update", [&] { af::rigging::Update(); });
    Timed("af::ship_spots::Update", [&] { af::ship_spots::Update(); });
    Timed("af::pirates::Update", [&] { af::pirates::Update(); });
    Timed("af::camps::Update", [&] { af::camps::Update(); });
    Timed("af::skeleton_camps::Update", [&] { af::skeleton_camps::Update(); });
    Timed("af::preload::Update", [&] { af::preload::Update(); });
    Timed("af::costs::Update", [&] { af::costs::Update(); });
    Timed("af::shipyards::Update", [&] { af::shipyards::Update(); });
    Timed("af::survival::Update", [&] { af::survival::Update(); });
    Timed("af::crew::Update", [&] { af::crew::Update(); });
    Timed("af::climb::Update", [&] { af::climb::Update(); });
    Timed("af::hotkeys::Update", [&] { af::hotkeys::Update(); });
    Timed("af::party::Update", [&] { af::party::Update(); });
    Timed("af::grass::Update", [&] { af::grass::Update(); });
    af::canvas_text::EndFrame();
}

DWORD WINAPI InitThread(LPVOID) {
    using namespace af;
    using Clock = std::chrono::steady_clock;
    log::Init(g_module);
    config::Init(g_module);
    proxy::Init();
    log::Info("atlas-fixes {} starting", ATLAS_FIXES_VERSION);
    save_backup::AtStartup();  // before the game opens them, and whatever fails below

    auto t0 = Clock::now();
    if (!pdb::Load()) {
        log::Error("could not load AtlasGame.pdb; mod disabled");
        return 1;
    }
    log::Info("PDB loaded in {} ms",
              std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count());

    if (!ue::Resolve() || !state::Init()) {
        log::Error("engine symbols missing; mod disabled (game version changed?)");
        return 1;
    }
    if (!inventory::Init()) log::Error("inventory screen unavailable");
    if (!hub::Init()) log::Error("hub tab bar unavailable");
    if (!skills::Init()) log::Error("skills screen unavailable");
    if (!atlas::Init()) log::Error("atlas screen unavailable");
    if (!vanilla_hud::Init()) log::Error("vanilla HUD hiding unavailable");
    game_textures::Init();

    // Wait for the engine to exist before hooking its tick.
    while (!ue::Engine()) Sleep(100);
    log::Info("GEngine is up");

    if (!hooks::Init()) return 1;
    if (!ue::InstallTickHook(&OnGameTick)) return 1;
    if (!host::Init()) log::Error("start screen unavailable");
    if (!options::Init()) log::Error("options screen unavailable");
    if (!vanilla_hud::InstallHooks()) log::Error("hiding the ship info box unavailable");
    if (!canvas_text::Init()) log::Error("canvas text restyling unavailable");
    if (!creature_tag::Init()) log::Error("the tag over crew and tames unavailable");
    if (!wild_levels::Init()) log::Error("fixed wild levels unavailable");
    if (!weapon_harvest::Init()) log::Error("harvesting with a weapon unavailable");
    if (!meals::Init()) log::Error("filling meals unavailable");
    if (!field_repair::Init()) log::Error("repairing anywhere unavailable");
    if (!hotkeys::Init()) log::Error("hotbar keys for unhurried presses unavailable");
    if (!knockback::Init()) log::Error("gentler knockback unavailable");
    if (!free_camera::Init()) log::Error("free camera unavailable");
    if (!rigging::Init()) log::Error("climbing the rigging unavailable");
    if (!ladders::Init()) log::Error("the ladder fix unavailable");
    if (!grass::Init()) log::Error("the grass fix unavailable");
    if (!ship_spots::Init()) log::Error("places on ships unavailable");
    if (!pirates::Init()) log::Error("pirate ships unavailable");
    if (!camps::Init()) log::Error("sailors' camps unavailable");
    if (!skeleton_camps::Init()) log::Error("skeleton camps unavailable");
    if (!preload::Init()) log::Error("loading in the background unavailable");
    if (!costs::Init()) log::Error("cheaper smithy, ships and building unavailable");
    if (!survival::Init()) log::Error("gentler survival unavailable");
    footpath::Init();
    if (!crew::Init()) log::Error("talking to the crew unavailable");
    if (!climb::Init()) log::Error("the crew climbing after you unavailable");
    if (!party::Init()) log::Error("keeping the crew together unavailable");
    if (!shipyards::Init()) log::Error("the Tiny Shipyard's sloop unavailable");
    if (!crash_log::Init()) log::Error("crash log unavailable");
    if (!save_guard::Init()) log::Error("save guard unavailable");
    if (!ship_sway::Init()) log::Error("ship sway unavailable");
    if (!helm::Init()) log::Error("the sloop's gentler helm unavailable");
    if (!overlay::Install(g_module)) log::Error("overlay hooks failed; running without overlay");
    log::Info("atlas-fixes ready");
    return 0;
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        g_module = module;
        if (IsGameClient()) {
            HANDLE t = CreateThread(nullptr, 0, &InitThread, nullptr, 0, nullptr);
            if (t) CloseHandle(t);
        }
    }
    return TRUE;
}
