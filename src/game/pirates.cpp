#include "game/pirates.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <mutex>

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
    return ok;
}

void Update() {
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
