#include "game/pirates.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::pirates {
namespace {

struct Vec3 {
    float x = 0, y = 0, z = 0;
};
struct Vec2 {
    float x = 0, y = 0;
};

// UClass* StaticLoadClass(base, outer, name, file, flags, sandbox)
using LoadClassFn = void*(__fastcall*)(void* base, void* outer, const wchar_t* name, const wchar_t* file, uint32_t flags,
                                       void* sandbox);
using StaticClassFn = void*(__fastcall*)(const wchar_t* package);
// float UVictoryCore::GetOceanZAtLocation(UWorld*, FVector2D) and the shore ones, which take it by reference
using OceanZFn = float(__fastcall*)(void* world, Vec2 at);
using ShoreFn = float(__fastcall*)(void* world, const Vec2* at);
// APrimalDinoCharacter* APrimalDinoCharacter::SpawnDino(...). The PDB lists one parameter more
// (the overridden base level), but the compiler dropped it as it's unused: this is what the
// function reads and what the game's own calls pass (APrimalRaft::RefreshTradingShipCrew).
using SpawnFn = void*(__fastcall*)(void* world, void* const* cls, const Vec3* at, const Vec3* rotation, float levelMultiplier,
                                   int32_t extraLevel, bool addBeforeMultiplying, bool overrideLevel, bool dontWander,
                                   float aiRange, int32_t level, bool noCapsuleOffset, int32_t customBits);
LoadClassFn fnLoadClass = nullptr;
StaticClassFn fnDinoClass = nullptr;
OceanZFn fnOceanZ = nullptr;
ShoreFn fnShoreDistance = nullptr, fnShoreDepth = nullptr;
SpawnFn fnSpawn = nullptr;

struct {
    int32_t root = -1, componentToWorld = -1, controller = -1, target = -1, controlRotation = -1;
    int32_t status = -1, current = -1, max = -1, baseLevel = -1;
    int32_t hull = -1, planks = -1, plankSize = -1, plankActor = -1, sinkHealth = -1, sails = -1;
} off;

constexpr wchar_t kSloop[] = L"/Game/Atlas/AtlasCoreBP/AI/ShipNPC_Pirate_Sloop.ShipNPC_Pirate_Sloop_C";
constexpr float kAway = 40000;           // cm; they notice others from 34000 on
constexpr float kFromShore = 12000;      // cm of open water the spot needs (their AI keeps 10000)
constexpr double kReportEvery = 5;       // s of game time

std::atomic<bool> g_wanted = false;
std::mutex g_mutex;
std::string g_status;

void* g_ship = nullptr;
void* g_world = nullptr;
double g_spawnedAt = 0, g_reportAt = 0;
Vec3 g_last;

void SetStatus(std::string text) {
    std::lock_guard lock(g_mutex);
    g_status = std::move(text);
}

// --- Guarded calls (no C++ objects with destructors in here: __try needs that) ----------

void* LoadClass(const wchar_t* path) {
    __try {
        void* base = fnDinoClass(nullptr);
        return base ? fnLoadClass(base, nullptr, path, nullptr, 0, nullptr) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool Water(void* world, Vec2 at, float& z, float& shore, float& depth) {
    __try {
        z = fnOceanZ(world, at);
        shore = fnShoreDistance(world, &at);
        depth = fnShoreDepth(world, &at);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* Spawn(void* world, void* cls, const Vec3& at, const Vec3& rotation) {
    __try {
        return fnSpawn(world, &cls, &at, &rotation, 1.0f, 0, false, false, false, 1.0f, 0, false, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// --- Reading ---------------------------------------------------------------------------

template <typename T>
T Value(const void* base, int32_t offset, T otherwise = {}) {
    T v{};
    return base && offset >= 0 && SafeRead(base, offset, v) ? v : otherwise;
}

bool Where(void* actor, Vec3& at) {
    void* root = Value<void*>(actor, off.root);
    return root && SafeRead(root, off.componentToWorld + 16, at) && std::isfinite(at.x) && std::isfinite(at.y);
}

float Apart(const Vec3& a, const Vec3& b) { return std::hypot(a.x - b.x, a.y - b.y); }

void SpawnNow() {
    void *world = ue::World(), *pawn = ue::LocalPawn();
    Vec3 me;
    if (!world || !pawn || !Where(pawn, me)) return SetStatus("Enter your world first.");

    // Straight ahead if there's enough open water, else the next best direction to either side.
    const float ahead = Value<Vec3>(ue::LocalPlayerController(), off.controlRotation).y;
    Vec3 at;
    float yaw = 0, best = -1;
    for (int i = 0; i < 24; ++i) {
        const float turn = ahead + float((i + 1) / 2 * 15) * (i % 2 ? 1 : -1), rad = turn / 57.29578f;
        const Vec2 spot{me.x + std::cos(rad) * kAway, me.y + std::sin(rad) * kAway};
        float z = 0, shore = 0, depth = 0;
        if (!Water(world, spot, z, shore, depth)) return SetStatus("The game wouldn't say where the water is.");
        log::Info("pirates: {:.0f} deg: water at {:.0f}, shore {:.0f} m away, depth {:.0f}", turn, z, shore / 100, depth);
        if (shore > best) best = shore, at = {spot.x, spot.y, z + 35}, yaw = turn;  // 35 as in the game's spawn lists
        if (shore >= kFromShore) break;
    }
    if (best < kFromShore) return SetStatus("Too close to land here. Sail out further and try again.");

    void* cls = LoadClass(kSloop);
    if (!cls) {
        log::Error("pirates: the pirate sloop couldn't be loaded");
        return SetStatus("The pirate sloop couldn't be loaded.");
    }
    const Vec3 rotation{0, yaw + 90, 0};  // pitch, yaw, roll: side on
    void* ship = Spawn(world, cls, at, rotation);
    if (!ship) {
        log::Error("pirates: {} wouldn't spawn", ue::ObjectName(cls));
        return SetStatus("The game didn't spawn the ship.");
    }
    g_ship = ship, g_world = world, g_last = at;
    g_spawnedAt = ue::WorldTime(), g_reportAt = g_spawnedAt + 1;
    log::Info("pirates: spawned {} {:.0f} m away at {:.0f}, {:.0f}, {:.0f}", ue::ObjectName(ship), Apart(me, at) / 100, at.x,
              at.y, at.z);
    SetStatus("A pirate sloop is on its way.");
}

void Report(double now) {
    const double age = now - g_spawnedAt;
    bool dead = false;
    if (!ue::IsLive(g_ship) || !ue::IsA(g_ship, "PrimalRaft")) {
        log::Info("pirates: {:.0f} s: the ship is gone", age);
        SetStatus("The pirate sloop is gone.");
        g_ship = nullptr;
        return;
    }
    ue::ReadBoolProperty(g_ship, "bIsDead", dead);
    Vec3 at, me;
    if (!Where(g_ship, at)) return;
    const bool haveMe = Where(ue::LocalPawn(), me);
    const float away = haveMe ? Apart(at, me) / 100 : -1;
    const float speed = Apart(at, g_last) / 100 / float(std::max(now - g_reportAt + kReportEvery, 0.1));
    g_last = at;

    void *hull = Value<void*>(g_ship, off.hull), *status = Value<void*>(g_ship, off.status);
    void* ai = Value<void*>(g_ship, off.controller);
    void* target = Value<void*>(ai, off.target);
    int planks = 0, places = 0;
    const auto list = Value<ue::TArray<uint8_t>>(hull, off.planks);
    if (list.data && off.plankSize > 0) {
        places = std::clamp(list.num, 0, 400);
        for (int i = 0; i < places; ++i)
            if (Value<void*>(list.data, i * off.plankSize + off.plankActor)) ++planks;
    }
    log::Info(
        "pirates: {:.0f} s: {:.0f} m away at {:.0f}, {:.0f}, {:.0f}, {:.1f} m/s, level {}, health {:.0f}/{:.0f}, planks {}/{}, "
        "sails {}, hull water {:.1f}, AI {}, target {}{}",
        age, away, at.x, at.y, at.z, speed, Value<int32_t>(status, off.baseLevel), Value<float>(status, off.current),
        Value<float>(status, off.max), planks, places, Value<ue::TArray<void*>>(g_ship, off.sails).num,
        Value<float>(hull, off.sinkHealth), ai ? ue::ClassName(ai) : "none",
        target && ue::IsLive(target) ? ue::ObjectName(target) : "none", dead ? ", sinking" : "");
    SetStatus(dead ? std::string("The pirate sloop is sinking.")
                   : std::format("Pirate sloop: {:.0f} m away, {:.1f} m/s, {}", away, speed,
                                 target ? "it has seen someone" : "sailing about"));
}

// --- Pirates instead of the Ships of the Damned -----------------------------------------------
//
// The ships at sea come from NPCShipZoneManager_Blueprint, one or more per region, with the list
// DinoSpawnEntries_NPCShips: the damned schooner, brigantine and galleon. ANPCZoneManager::BeginPlay
// copies that list into the manager (NPCSpawnEntries) and works out how many ships it keeps
// (MinDesiredNumberOfNPC times DesiredNumberOfNPCMultiplier, which its blueprint has just set from
// the region's NPCShipNumMult). Swapped there: the list's damned ships for pirate ones, by how
// dangerous the region is (its NPCShipDifficultyMult in ServerGrid.json), and fewer of them.

constexpr const wchar_t* kPirate[] = {
    L"/Game/Atlas/AtlasCoreBP/AI/ShipNPC_Pirate_Sloop.ShipNPC_Pirate_Sloop_C",
    L"/Game/Atlas/AtlasCoreBP/AI/ShipNPC_Pirate_Schooner.ShipNPC_Pirate_Schooner_C",
    L"/Game/Atlas/AtlasCoreBP/AI/ShipNPC_Pirate_Brig.ShipNPC_Pirate_Brig_C",
    L"/Game/Atlas/AtlasCoreBP/AI/ShipNPC_Pirate_Galleon.ShipNPC_Pirate_Galleon_C",
};
enum Size { Sloop, Schooner, Brig, Galleon, Damned };  // Damned: left as it is
constexpr std::string_view kDamned[] = {"ShipNPC_Schooner_C", "ShipNPC_Brig_C", "ShipNPC_Galleon_C"};

struct Tier {
    const char* name;
    Size instead[3];  // of the damned schooner, brigantine, galleon
    float share;      // of the usual number of ships
};
constexpr Tier kTiers[] = {
    {"calm (starter waters)", {Sloop, Sloop, Sloop}, 0.3f},
    {"fair", {Sloop, Schooner, Schooner}, 0.5f},
    {"rough", {Schooner, Brig, Brig}, 0.6f},
    {"dangerous", {Schooner, Brig, Galleon}, 0.75f},
    {"deadly", {Brig, Galleon, Damned}, 0.75f},  // a few damned galleons: "Scourge of the Damned" needs them
};

using BeginPlayFn = void(__fastcall*)(void* manager);
using ServerInfoFn = void*(__fastcall*)(void* grid);
using DestroyFn = bool(__fastcall*)(void* actor, bool netForce, bool modifyLevel);
BeginPlayFn origBeginPlay = nullptr;
ServerInfoFn fnServerInfo = nullptr;
DestroyFn fnDestroy = nullptr;

struct {
    int32_t container = -1, entries = -1, limits = -1, minNum = -1, spMinNum = -1, maxNum = -1, useNum = -1;
    int32_t entrySize = -1, toSpawn = -1, remap = -1, remapSize = -1, remapTo = -1, limitSize = -1, limitClass = -1;
    int32_t gameInstance = -1, gridInfo = -1, home = -1, data1 = -1, data2 = -1;
} sea;

void* g_pirates[4] = {};
std::unordered_set<void*> g_damnedClasses;  // seen in the lists, to find them at sea
int g_tier = -1;                             // of the region the last manager began in
double g_sweepAt = 0;

void* ServerInfo(void* grid) {
    __try {
        return grid && fnServerInfo ? fnServerInfo(grid) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool Destroy(void* actor) {
    __try {
        return fnDestroy(actor, false, true);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool On() { return config::GetBool("gameplay:pirateShips", true); }

// The region's NPCShipDifficultyMult and whether it's a home server (Freeports and the lawless
// regions around them), from the game's own copy of ServerGrid.json.
int RegionTier(std::string& said) {
    void* instance = Value<void*>(ue::World(), sea.gameInstance);
    void* grid = Value<void*>(instance, sea.gridInfo);  // a TUniquePtr
    void* info = ServerInfo(grid);
    if (!info) {
        said = "region unknown";
        return 1;
    }
    const bool home = Value<uint8_t>(info, sea.home) != 0;
    const auto keys = Value<ue::TArray<uint8_t>>(info, sea.data1), values = Value<ue::TArray<uint8_t>>(info, sea.data2);
    float mult = 1;
    bool found = false;
    for (int i = 0; i < std::min(keys.num, values.num) && i < 64 && !found; ++i)
        if (ue::ReadFString(keys.data, i * 16) == "NPCShipDifficultyMult") {
            mult = std::strtof(ue::ReadFString(values.data, i * 16).c_str(), nullptr);
            found = mult > 0;
            if (!found) mult = 1;
        }
    const int x = Value<int16_t>(info, 0), y = Value<int16_t>(info, 2);
    said = std::format("{}{}, {}difficulty {:.2f}", char('A' + x), y + 1, home ? "home region, " : "", mult);
    if (home || mult <= 0.6f) return 0;
    if (mult <= 1.15f) return 1;
    if (mult <= 1.45f) return 2;
    if (mult < 2.0f) return 3;
    return 4;
}

void* PirateClass(Size size) {
    if (!g_pirates[size]) g_pirates[size] = LoadClass(kPirate[size]);
    return g_pirates[size];
}

// The pirate ship for a damned one in this tier; null if the class is no damned ship, or stays.
void* Instead(void* cls, const Tier& tier) {
    if (!cls) return nullptr;
    const std::string name = ue::ObjectName(cls);
    for (int i = 0; i < 3; ++i)
        if (name == kDamned[i]) {
            g_damnedClasses.insert(cls);
            return tier.instead[i] == Damned ? nullptr : PirateClass(tier.instead[i]);
        }
    return nullptr;
}

int SwapIn(uint8_t* data, int32_t count, int32_t stride, const Tier& tier) {
    int swapped = 0;
    for (int i = 0; i < std::clamp(count, 0, 64); ++i) {
        void** slot = reinterpret_cast<void**>(data + ptrdiff_t(i) * stride);
        if (void* pirate = Instead(Value<void*>(slot, 0), tier)) *slot = pirate, ++swapped;
    }
    return swapped;
}

// Every damned class in a list of spawn entries (and in its limits) made the pirate one.
int SwapList(void* entriesArray, void* limitsArray, const Tier& tier) {
    int swapped = 0;
    __try {
        const auto entries = Value<ue::TArray<uint8_t>>(entriesArray, 0);
        for (int e = 0; e < std::clamp(entries.num, 0, 64); ++e) {
            uint8_t* entry = entries.data + ptrdiff_t(e) * sea.entrySize;
            const auto ships = Value<ue::TArray<uint8_t>>(entry, sea.toSpawn);
            swapped += SwapIn(ships.data, ships.num, 8, tier);
            const auto remaps = Value<ue::TArray<uint8_t>>(entry, sea.remap);
            for (int r = 0; r < std::clamp(remaps.num, 0, 64); ++r) {
                const auto to = Value<ue::TArray<uint8_t>>(remaps.data + ptrdiff_t(r) * sea.remapSize, sea.remapTo);
                swapped += SwapIn(to.data, to.num, 8, tier);
            }
        }
        if (limitsArray) {
            const auto limits = Value<ue::TArray<uint8_t>>(limitsArray, 0);
            swapped += SwapIn(limits.data + sea.limitClass, limits.num, sea.limitSize, tier);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log::Error("pirates: the spawn list couldn't be changed");
    }
    return swapped;
}

bool IsShipManager(void* manager) {
    void* container = Value<void*>(manager, sea.container);
    return container && ue::ObjectName(container) == "DinoSpawnEntries_NPCShips_C";
}

void __fastcall BeginPlayDetour(void* manager) {
    if (!On() || sea.entries < 0 || !IsShipManager(manager)) return origBeginPlay(manager);
    std::string where;
    g_tier = RegionTier(where);
    const Tier& tier = kTiers[g_tier];
    const auto scale = [&](int32_t at) {
        int32_t n = Value<int32_t>(manager, at);
        if (n > 0) *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(manager) + at) = std::max(1, int32_t(std::lround(n * tier.share)));
        return n;
    };
    const int32_t before = scale(sea.minNum);
    scale(sea.spMinNum);
    scale(sea.maxNum);
    origBeginPlay(manager);
    // Its own copy of the list, made in there.
    const int swapped = SwapList(static_cast<uint8_t*>(manager) + sea.entries, static_cast<uint8_t*>(manager) + sea.limits, tier);
    log::Info("pirates: {} ({}, {}): at least {} ships instead of {}, keeps {}; {} damned entries made pirates",
              ue::ObjectName(manager), where, tier.name, Value<int32_t>(manager, sea.minNum), before, Value<int32_t>(manager, sea.useNum),
              swapped);
}

// Damned ships already at sea (from the save, or spawned before the list was changed): gone,
// the managers send pirates in their place. Every half minute.
void Sweep() {
    if (!fnDestroy || g_tier < 0 || g_damnedClasses.empty()) return;
    const Tier& tier = kTiers[g_tier];
    int gone = 0;
    const int32_t count = ue::ObjectCount();
    for (int32_t i = 0; i < count; ++i) {
        void* object = ue::ObjectAt(i);
        void* cls = object ? ue::ClassOf(object) : nullptr;
        if (!cls || !g_damnedClasses.contains(cls) || !ue::IsLive(object) || ue::ObjectName(object).starts_with("Default__")) continue;
        if (!Instead(cls, tier)) continue;  // kept in this region
        if (Destroy(object)) ++gone;
    }
    if (gone) log::Info("pirates: {} Ships of the Damned taken off the sea", gone);
}

}  // namespace

bool Init() {
    struct {
        const char *type, *field;
        int32_t* out;
    } const fields[] = {
        {"AActor", "RootComponent", &off.root},
        {"USceneComponent", "ComponentToWorld", &off.componentToWorld},
        {"APawn", "Controller", &off.controller},
        {"AController", "ControlRotation", &off.controlRotation},
        {"APrimalDinoAIController", "Target", &off.target},
        {"APrimalCharacter", "MyCharacterStatusComponent", &off.status},
        {"UPrimalCharacterStatusComponent", "CurrentStatusValues", &off.current},
        {"UPrimalCharacterStatusComponent", "MaxStatusValues", &off.max},
        {"UPrimalCharacterStatusComponent", "BaseCharacterLevel", &off.baseLevel},
        {"APrimalRaft", "MyShipHull", &off.hull},
        {"APrimalRaft", "AttachedSails", &off.sails},
        {"APrimalStructureShipHull", "SnappedPlankData", &off.planks},
        {"APrimalStructureShipHull", "SinkHealth", &off.sinkHealth},
        {"FHullPlankData", "PlankActor", &off.plankActor},
    };
    bool ok = true;
    for (const auto& f : fields)
        if ((*f.out = pdb::Offset(f.type, f.field)) < 0) log::Error("pirates: {}::{} not found", f.type, f.field), ok = false;
    off.plankSize = int32_t(pdb::SizeOf("FHullPlankData"));

    auto find = [&](auto& fn, const char* name, int params) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(pdb::Address(name, params));
        if (!fn) log::Error("pirates: {} not found", name), ok = false;
    };
    find(fnLoadClass, "StaticLoadClass", 6);
    find(fnDinoClass, "APrimalDinoCharacter::GetPrivateStaticClass", 1);
    find(fnOceanZ, "UVictoryCore::GetOceanZAtLocation", 2);
    find(fnShoreDistance, "UVictoryCore::GetDistanceToShore", 2);
    find(fnShoreDepth, "UVictoryCore::GetShoreDepth", 2);
    find(fnSpawn, "APrimalDinoCharacter::SpawnDino", 14);
    if (!ok) fnSpawn = nullptr;

    struct {
        const char *type, *field;
        int32_t* out;
    } const seaFields[] = {
        {"ANPCZoneManager", "NPCSpawnEntriesContainerObject", &sea.container},
        {"ANPCZoneManager", "NPCSpawnEntries", &sea.entries},
        {"ANPCZoneManager", "NPCSpawnLimits", &sea.limits},
        {"ANPCZoneManager", "MinDesiredNumberOfNPC", &sea.minNum},
        {"ANPCZoneManager", "SP_MinDesiredNumberOfNPC", &sea.spMinNum},
        {"ANPCZoneManager", "AbsoluteMaxNumberOfNPC", &sea.maxNum},
        {"ANPCZoneManager", "UseDesiredNumberOfNPC", &sea.useNum},
        {"FNPCSpawnEntry", "NPCsToSpawn", &sea.toSpawn},
        {"FNPCSpawnEntry", "NPCRandomSpawnClassWeights", &sea.remap},
        {"FClassRemappingWeight", "ToClasses", &sea.remapTo},
        {"FNPCSpawnLimit", "NPCClass", &sea.limitClass},
        {"UWorld", "OwningGameInstance", &sea.gameInstance},
        {"UShooterGameInstance", "GridInfo", &sea.gridInfo},
        {"FSeamlessServerInfo", "bIsHomeServer", &sea.home},
        {"FSeamlessServerInfo", "ServerCustomDatas1", &sea.data1},
        {"FSeamlessServerInfo", "ServerCustomDatas2", &sea.data2},
    };
    bool seaOk = true;
    for (const auto& f : seaFields)
        if ((*f.out = pdb::Offset(f.type, f.field)) < 0) log::Error("pirates: {}::{} not found", f.type, f.field), seaOk = false;
    sea.entrySize = int32_t(pdb::SizeOf("FNPCSpawnEntry"));
    sea.remapSize = int32_t(pdb::SizeOf("FClassRemappingWeight"));
    sea.limitSize = int32_t(pdb::SizeOf("FNPCSpawnLimit"));
    find(fnServerInfo, "FSeamlessGridInfo::GetCurrentServerInfo", 0);
    find(fnDestroy, "AActor::Destroy", 2);
    if (seaOk && sea.entrySize > 0 && sea.remapSize > 0 && sea.limitSize > 0 && fnLoadClass && fnDinoClass) {
        if (const uintptr_t at = pdb::Address("ANPCZoneManager::BeginPlay", 0))
            hooks::Install("ANPCZoneManager::BeginPlay", at, &BeginPlayDetour, &origBeginPlay);
    } else {
        sea.entries = -1;
        log::Error("pirates: the ships at sea stay as they are");
    }
    return ok;
}

void Update() {
    if (ue::WorldTime() + 60 < g_sweepAt) g_sweepAt = 0;  // another world
    if (On() && ue::World() && ue::WorldTime() >= g_sweepAt) {
        Sweep();
        g_sweepAt = ue::WorldTime() + 30;
    }
    if (!fnSpawn) return;
    if (g_ship && ue::World() != g_world) {  // left the world
        g_ship = nullptr;
        SetStatus("");
    }
    if (g_wanted.exchange(false)) SpawnNow();
    if (!g_ship) return;
    const double now = ue::WorldTime();
    if (now < g_reportAt) return;
    Report(now);
    g_reportAt = now + kReportEvery;
}

void SpawnTestShip() { g_wanted = true; }

std::string TestStatus() {
    std::lock_guard lock(g_mutex);
    return g_status;
}

}  // namespace af::pirates
