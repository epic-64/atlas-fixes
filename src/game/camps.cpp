#include "game/camps.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <format>
#include <mutex>
#include <type_traits>
#include <vector>

#include "core/config.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/footpath.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::camps {
namespace {

struct Vec3 {
    float x = 0, y = 0, z = 0;
};
struct Vec2 {
    float x = 0, y = 0;
};

// FActorSpawnParameters, filled in by its own constructor
constexpr size_t kParamsSize = 0x48;
struct alignas(8) SpawnParams {
    uint8_t bytes[kParamsSize];
};

// UClass* StaticLoadClass(base, outer, name, file, flags, sandbox)
using LoadClassFn = void*(__fastcall*)(void* base, void* outer, const wchar_t* name, const wchar_t* file, uint32_t flags,
                                       void* sandbox);
using StaticClassFn = void*(__fastcall*)(const wchar_t* package);
using ParamsFn = void*(__fastcall*)(SpawnParams* params);
// AActor* UWorld::SpawnActor(UClass*, const FVector*, const FRotator*, const FActorSpawnParameters&)
using SpawnFn = void*(__fastcall*)(void* world, void* cls, const Vec3* at, const Vec3* rotation, const SpawnParams* params);
// bool AActor::Destroy(bool bNetForce, bool bShouldModifyLevel)
using DestroyFn = bool(__fastcall*)(void* actor, bool netForce, bool modifyLevel);
// bool UVictoryCore::GetGroundLocation(UWorld*, FVector& out, const FVector& start, const FVector& up, const FVector& down)
using GroundFn = bool(__fastcall*)(void* world, Vec3* out, const Vec3* start, const Vec3* up, const Vec3* down);
using OceanZFn = float(__fastcall*)(void* world, Vec2 at);
// TArray<AActor*> UVictoryCore::ServerOctreeOverlapActors(UWorld*, FVector, float radius, group, bool)
using OverlapFn = ue::TArray<void*>*(__fastcall*)(ue::TArray<void*>* out, void* world, const Vec3* at, float radius, int group, bool sorted);
using FreeFn = void(__fastcall*)(void* memory);
// APrimalDinoCharacter* APrimalDinoCharacter::SpawnDino(...), as in pirates.cpp
using SpawnDinoFn = void*(__fastcall*)(void* world, void* const* cls, const Vec3* at, const Vec3* rotation, float levelMultiplier,
                                       int32_t extraLevel, bool addBeforeMultiplying, bool overrideLevel, bool dontWander,
                                       float aiRange, int32_t level, bool noCapsuleOffset, int32_t customBits);
LoadClassFn fnLoadClass = nullptr;
SpawnDinoFn fnSpawnDino = nullptr;
StaticClassFn fnActorClass = nullptr;
ParamsFn fnParams = nullptr;
SpawnFn fnSpawn = nullptr;
DestroyFn fnDestroy = nullptr;
GroundFn fnGround = nullptr;
OceanZFn fnOceanZ = nullptr;
OverlapFn fnOverlap = nullptr;
// void AActor::GetActorBounds(bool bOnlyCollidingComponents, FVector& Origin, FVector& BoxExtent) const; called
// directly, not through the vtable: the base version, from the actor's components.
using BoundsFn = void(__fastcall*)(const void* actor, bool colliding, Vec3* origin, Vec3* extent);
BoundsFn fnBounds = nullptr;
// The camp's furniture: plain meshes from the game, on actors of their own.
using LoadObjectFn = void*(__fastcall*)(void* cls, void* outer, const wchar_t* name, const wchar_t* file, uint32_t flags, void* sandbox,
                                        bool allowReconcile);
using ClassFn = void*(__fastcall*)();
using SetMobilityFn = void(__fastcall*)(void* component, uint8_t mobility);
using SetMeshFn = bool(__fastcall*)(void* component, void* mesh);
using SetLocationFn = bool(__fastcall*)(void* actor, const Vec3* at, bool sweep);
LoadObjectFn fnLoadObject = nullptr;
ClassFn fnMeshClass = nullptr, fnMeshActorClass = nullptr;
SetMobilityFn fnSetMobility = nullptr;
SetMeshFn fnSetMesh = nullptr;
SetLocationFn fnSetLocation = nullptr;
FreeFn fnFree = nullptr;

struct {
    int32_t root = -1, componentToWorld = -1, controlRotation = -1, role = -1, team = -1, created = -1;
    int32_t meshComponent = -1;  // AStaticMeshActor::StaticMeshComponent
} off;

// In a Freeport the shop is an invisible box, and the person standing in it only decoration.
constexpr wchar_t kShop[] = L"/Game/Atlas/AtlasCoreBP/SpecialStructures/CrewRecruiterNPC_BP.CrewRecruiterNPC_BP_C";
constexpr wchar_t kPerson[] = L"/Game/Atlas/Human/NPC/Merchants/NPC_Preset_CrewRecruiter.NPC_Preset_CrewRecruiter_C";
// The crew the recruiter hires out. Without an owner they can be hired by handing them coins, as
// the survivors of sunken ships are.
constexpr const wchar_t* kSailors[] = {L"/Game/Atlas/Test/HumanNPC_BP_Crew_Male.HumanNPC_BP_Crew_Male_C",
                                       L"/Game/Atlas/Test/HumanNPC_BP_Crew_Female.HumanNPC_BP_Crew_Female_C",
                                       L"/Game/Atlas/Test/HumanNPC_BP_Crew_Male.HumanNPC_BP_Crew_Male_C"};
constexpr uint8_t kAuthority = 3;  // ENetRole: this game runs the world
constexpr float kAway = 300;       // cm in front of the player
constexpr float kMiddle = 90;      // cm from the ground to the middle of a person

std::atomic<bool> g_wanted = false, g_sailorsWanted = false;
std::mutex g_mutex;
std::string g_status;

struct Sailor {
    void* actor = nullptr;
    int32_t team = 0;  // before being hired
};
std::array<Sailor, std::size(kSailors)> g_sailors;
void *g_shop = nullptr, *g_person = nullptr, *g_world = nullptr;

void SetStatus(std::string text) {
    std::lock_guard lock(g_mutex);
    g_status = std::move(text);
}

// --- Guarded calls (no C++ objects with destructors in here: __try needs that) ----------

void* LoadClass(const wchar_t* path) {
    __try {
        void* base = fnActorClass(nullptr);
        return base ? fnLoadClass(base, nullptr, path, nullptr, 0, nullptr) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// The ground (or whatever stands on it) below or a little above `from`.
bool Ground(void* world, const Vec3& from, Vec3& ground, float& water, float above = 300, float below = 1000) {
    __try {
        const Vec3 up{0, 0, above}, down{0, 0, -below};
        water = fnOceanZ(world, {from.x, from.y});
        return fnGround(world, &ground, &from, &up, &down);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* Spawn(void* world, void* cls, const Vec3& at, const Vec3& rotation) {
    __try {
        SpawnParams params{};
        fnParams(&params);  // sets bNoCollisionFail too
        return fnSpawn(world, cls, &at, &rotation, &params);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void* SpawnLevelled(void* world, void* cls, const Vec3& at, const Vec3& rotation, int level) {
    __try {
        return fnSpawnDino(world, &cls, &at, &rotation, 1.0f, 0, false, level > 0, true, 1.0f, level, false, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void* SpawnSailor(void* world, void* cls, const Vec3& at, const Vec3& rotation) {
    __try {
        return fnSpawnDino(world, &cls, &at, &rotation, 1.0f, 0, false, false, true, 1.0f, 0, false, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool Overlap(void* world, const Vec3& at, float radius, int group, ue::TArray<void*>& out) {
    __try {
        fnOverlap(&out, world, &at, radius, group, false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void Free(void* memory) {
    __try {
        fnFree(memory);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool Destroy(void* actor) {
    __try {
        return fnDestroy(actor, false, true);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* LoadMesh(const wchar_t* path) {
    __try {
        void* cls = fnMeshClass();
        return cls ? fnLoadObject(cls, nullptr, path, nullptr, 0, nullptr, true) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// A static mesh actor showing `mesh`; movable, or a mesh can't be set after it has started.
void* SpawnMesh(void* world, void* mesh, const Vec3& at, const Vec3& rotation) {
    __try {
        void* cls = fnMeshActorClass();
        if (!cls) return nullptr;
        SpawnParams params{};
        fnParams(&params);
        void* actor = fnSpawn(world, cls, &at, &rotation, &params);
        void* component = nullptr;
        if (!actor || !SafeRead(actor, off.meshComponent, component) || !component) return actor;
        fnSetMobility(component, 2);  // EComponentMobility::Movable
        fnSetMesh(component, mesh);
        return actor;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void MeshBounds(void* actor, Vec3& origin, Vec3& extent) {
    __try {
        fnBounds(actor, false, &origin, &extent);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        extent = {};
    }
}

bool MoveTo(void* actor, const Vec3& at) {
    __try {
        return fnSetLocation(actor, &at, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ----------------------------------------------------------------------------------------

bool Where(void* actor, Vec3& at) {
    void* root = nullptr;
    return SafeRead(actor, off.root, root) && SafeRead(root, off.componentToWorld + 16, at) && std::isfinite(at.x) &&
           std::isfinite(at.y) && std::isfinite(at.z);
}

void Remove(void*& actor) {
    if (actor && ue::IsLive(actor) && !Destroy(actor)) log::Error("camps: {} wouldn't go", ue::ObjectName(actor));
    actor = nullptr;
}

struct Place {
    void* world = nullptr;
    Vec3 me;
    float yaw = 0;
};

// Where the player is and looks, if a camp can be put there at all.
bool FindPlace(Place& place) {
    void *pawn = ue::LocalPawn(), *controller = ue::LocalPlayerController();
    Vec3 look;
    place.world = ue::World();
    uint8_t role = 0;
    if (!place.world || !pawn || !Where(pawn, place.me) || !SafeRead(controller, off.controlRotation, look))
        return SetStatus("Enter your world first."), false;
    if (!SafeRead(pawn, off.role, role) || role != kAuthority)
        return SetStatus("Only in your own world, not on a server."), false;
    place.yaw = look.y;  // pitch, yaw, roll
    return true;
}

// Dry ground `away` cm from the player, `turn` degrees off to the side.
bool FindGround(const Place& place, float turn, float away, Vec3& ground) {
    const float rad = (place.yaw + turn) / 57.29578f;
    float water = 0;
    if (!Ground(place.world, {place.me.x + std::cos(rad) * away, place.me.y + std::sin(rad) * away, place.me.z}, ground, water))
        return SetStatus("No ground in front of you."), false;
    if (ground.z < water) return SetStatus("That's under water. Go ashore and try again."), false;
    return true;
}

void PlaceSailors() {
    Place place;
    if (!FindPlace(place)) return;
    std::array<Vec3, std::size(kSailors)> spots;
    for (size_t i = 0; i < spots.size(); ++i)
        if (!FindGround(place, (float(i) - 1) * 30, kAway + 100, spots[i])) return;

    for (Sailor& s : g_sailors) Remove(s.actor);  // the hired ones aren't in there any more
    g_world = place.world;
    int placed = 0;
    for (size_t i = 0; i < spots.size(); ++i) {
        void* cls = LoadClass(kSailors[i]);
        void* actor = cls ? SpawnSailor(place.world, cls, {spots[i].x, spots[i].y, spots[i].z + kMiddle}, {0, place.yaw + 180, 0}) : nullptr;
        if (!actor) {
            log::Error("camps: sailor {} {}", i, cls ? "wouldn't spawn" : "couldn't be loaded");
            continue;
        }
        g_sailors[i].actor = actor;
        SafeRead(actor, off.team, g_sailors[i].team);
        // Only who's hired belongs in the save: see WatchSailors.
        const bool unsaved = ue::WriteBoolProperty(actor, "bPreventSaving", true);
        bool tameable = false, byHand = false;
        ue::ReadBoolProperty(actor, "bCanBeTamed", tameable), ue::ReadBoolProperty(actor, "bSupportWakingTame", byHand);
        log::Info("camps: placed {} (team {}), hireable {}, by hand {}, kept out of saves {}", ue::ObjectName(actor),
                  g_sailors[i].team, tameable, byHand, unsaved);
        ++placed;
    }
    SetStatus(placed ? std::format("{} sailors are looking for work. Put gold coins in the last hotbar slot and use one.", placed)
                     : "The sailors couldn't be placed.");
}

// A sailor who's been hired changes sides, and has to be saved from then on.
void WatchSailors() {
    for (Sailor& s : g_sailors) {
        if (!s.actor) continue;
        if (!ue::IsLive(s.actor)) {
            log::Info("camps: a sailor is gone");
            s.actor = nullptr;
            continue;
        }
        int32_t team = s.team;
        if (!SafeRead(s.actor, off.team, team) || team == s.team) continue;
        const bool saved = ue::WriteBoolProperty(s.actor, "bPreventSaving", false);
        log::Info("camps: {} was hired (team {} to {}), saved from now on: {}", ue::ObjectName(s.actor), s.team, team, saved);
        SetStatus(saved ? "A sailor was hired." : "A sailor was hired, but won't be there after loading.");
        s.actor = nullptr;
    }
}

void PlaceNow() {
    Place place;
    Vec3 ground;
    if (!FindPlace(place) || !FindGround(place, 0, kAway, ground)) return;
    const auto& [world, me, yaw] = place;

    void *shop = LoadClass(kShop), *person = LoadClass(kPerson);
    if (!shop || !person) {
        log::Error("camps: couldn't load {}", !shop ? "the recruiter's shop" : "the recruiter's person");
        return SetStatus("The recruiter couldn't be loaded.");
    }
    Remove(g_shop), Remove(g_person);

    const Vec3 at{ground.x, ground.y, ground.z + kMiddle}, facing{0, yaw + 180, 0};
    g_world = world;
    g_shop = Spawn(world, shop, at, facing);
    if (!g_shop) {
        log::Error("camps: the recruiter's shop wouldn't spawn");
        return SetStatus("The game didn't place the recruiter.");
    }
    g_person = Spawn(world, person, at, facing);
    if (!g_person) log::Error("camps: the recruiter's person wouldn't spawn");  // the shop works without

    bool unsaved = false;
    const bool known = ue::ReadBoolProperty(g_shop, "bPreventSaving", unsaved);
    log::Info("camps: placed {} and {} at {:.0f}, {:.0f}, {:.0f}; you're at {:.0f}, {:.0f}, {:.0f}; kept out of saves: {}",
              ue::ObjectName(g_shop), g_person ? ue::ObjectName(g_person) : "nobody", at.x, at.y, at.z, me.x, me.y, me.z,
              !known ? "unknown" : unsaved ? "yes" : "no");
    SetStatus(g_person ? "The recruiter is in front of you." : "The recruiter is in front of you, but can't be seen.");
}


// --- Camps at shipyards --------------------------------------------------------------------

// Shipyards attract sailors: a while after one of the player's shipyards is placed, a small camp
// appears near it, a campfire with a few sailors looking for work, hired by handing them coins.
// The camp isn't saved; it's put back each time the world is loaded, at the same spot. Who's hired
// joins the crew and is saved from then on. New sailors turn up a while after one was hired.
constexpr int kPawnGroup = 3, kStructureGroup = 4;  // EServerOctreeGroup
constexpr float kNear = 30000;     // cm: shipyards this close to the player get their camp
constexpr int kPeople = 3;         // looking for work at a camp
constexpr float kRing = 250;       // cm from the fire to where they stand
constexpr wchar_t kFire[] = L"/Game/Atlas/Structures/Containers/Campfire/StructureBP_Campfire.StructureBP_Campfire_C";

struct Camp {
    void* shipyard = nullptr;
    Vec3 yard;
    Vec3 at;              // the fire
    bool placed = false, waitLogged = false, notLoadedLogged = false;
    double nextLook = 0;  // world time to look for a spot again
    float front = 0;      // degrees: from the fire towards the shipyard
    void* fire = nullptr;
    std::vector<void*> props;
    std::vector<Sailor> people;
    double nextComer = 0;  // world time when the next one turns up, after a hire
};
std::vector<Camp> g_camps;
void* g_campWorld = nullptr;

double Minutes(const char* key, float fallback) { return double(config::GetFloat(key, fallback)) * 60; }

std::vector<void*> Around(void* world, const Vec3& at, float radius, int group) {
    ue::TArray<void*> found{};
    std::vector<void*> out;
    if (!Overlap(world, at, radius, group, found)) return out;
    for (int i = 0; i < std::min(found.num, 4000); ++i) {
        void* actor = nullptr;
        if (SafeRead(found.data, i * int32_t(sizeof(void*)), actor) && ue::IsLive(actor)) out.push_back(actor);
    }
    if (found.data) Free(found.data);
    return out;
}

bool IsShipyard(const void* actor) {
    return ue::IsA(actor, "PrimalStructure") && ue::ClassName(actor).find("Shipyard") != std::string::npos;
}

// The ground at (x, y), searched from 3 m above `z` to 10 m below, if it's dry.
bool DryGround(void* world, float x, float y, float z, Vec3& ground) {
    float water = -1e9f;
    return Ground(world, {x, y, z}, ground, water) && ground.z > water + 50;
}

// The shipyard's box on the ground (axis-aligned, so a turned one gets a little more room than it
// needs), or a 10 m square around its middle if the game can't say.
struct Box {
    float x0, y0, x1, y1, top, bottom;
    bool Inside(float x, float y, float margin) const { return x > x0 - margin && x < x1 + margin && y > y0 - margin && y < y1 + margin; }
};
Box BoundsOf(const void* actor, const Vec3& at) {
    Vec3 o = at, e{1000, 1000, 1000};
    if (fnBounds) {
        __try {
            fnBounds(actor, true, &o, &e);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            o = at, e = {1000, 1000, 1000};
        }
    }
    if (!std::isfinite(e.x) || !std::isfinite(e.y) || e.x <= 0 || e.y <= 0 || e.x > 20000 || e.y > 20000) o = at, e = {1000, 1000, 1000};
    return {o.x - e.x, o.y - e.y, o.x + e.x, o.y + e.y, o.z + e.z, o.z - e.z};
}

// A spot for the camp on dry land beside the shipyard: 5 to 40 m from its edge, never on it. Of all
// tried, the best: open over blocked, flat over steep, near over far. Tried in the same order every
// time, so it's the same spot after loading.
enum class Spot { Found, NotLoaded, None };  // None: the ground is there, but none of it will do
Spot FindSpot(void* world, const void* shipyard, const Vec3& yard, Vec3& spot) {
    const Box box = BoundsOf(shipyard, yard);
    const float cx = (box.x0 + box.x1) / 2, cy = (box.y0 + box.y1) / 2;
    const float reach = std::max(box.x1 - box.x0, box.y1 - box.y0) / 2;  // middle to the box's furthest side
    const uint32_t seed = uint32_t(int32_t(yard.x / 100) * 73856093) ^ uint32_t(int32_t(yard.y / 100) * 19349663);
    const float start = float(seed % 360);
    int tried = 0, noGround = 0, wet = 0, onYard = 0;
    float best = FLT_MAX;
    for (const float away : {500.0f, 1000.0f, 1500.0f, 2200.0f, 3000.0f, 4000.0f})
        for (int k = 0; k < 24; ++k) {
            const float rad = (start + k * 15.0f) / 57.29578f;
            const float x = cx + std::cos(rad) * (reach + away), y = cy + std::sin(rad) * (reach + away);
            ++tried;
            if (box.Inside(x, y, 300)) {
                ++onYard;
                continue;
            }
            Vec3 c;
            float water = -1e9f;
            // From well above the shipyard's top down to well below its bottom: the land by a
            // shipyard is often metres above the sea it stands in.
            if (!Ground(world, {x, y, box.top + 3000}, c, water, 0, box.top - box.bottom + 6000)) {
                ++noGround;
                continue;
            }
            if (c.z < water + 30) {
                ++wet;
                continue;
            }
            int shut = 0;
            float slope = 0;
            for (int j = 0; j < 8; ++j) {
                const float a = j * 45 / 57.29578f;
                Vec3 g;
                float w = -1e9f;
                if (!Ground(world, {c.x + std::cos(a) * 250, c.y + std::sin(a) * 250, c.z + 300}, g, w) || g.z < w + 30 ||
                    box.Inside(g.x, g.y, 100)) {
                    slope += 300;  // water, a drop or the shipyard next to it: no room for the ring
                    continue;
                }
                slope += std::min(300.0f, std::fabs(g.z - c.z));
                if (!footpath::Clear(world, {c.x, c.y, c.z + 130}, {g.x, g.y, g.z + 130}, nullptr)) ++shut;
            }
            const float score = shut * 300 + slope + away / 10;
            if (score < best) best = score, spot = c;
        }
    if (noGround < tried - onYard)  // while nothing is loaded yet, it says the same every few seconds
        log::Info("camps: {} spots tried 5 to 40 m from the shipyard's edge ({:.0f} x {:.0f} m): {} on it, {} without ground, {} wet{}", tried,
              (box.x1 - box.x0) / 100, (box.y1 - box.y0) / 100, onYard, noGround, wet,
              best < FLT_MAX ? std::format("; the best scores {:.0f}", best) : std::string());
    if (best < FLT_MAX) return Spot::Found;
    return noGround == tried - onYard ? Spot::NotLoaded : Spot::None;  // no ground anywhere: not loaded yet
}

// Someone looking for work, standing around the fire: each in their own place, a step apart, two
// facing whoever comes from the shipyard and one with their back to the shelter.
constexpr float kStand[kPeople] = {-60, 60, 180};  // degrees from the camp's front
Sailor NewComer(void* world, const Vec3& fire, float front, int slot) {
    Vec3 ground = fire;
    bool found = false;
    for (int turn = 0; turn < 6 && !found; ++turn)  // their own third of the ring first, then a little round it
        for (const float ring : {kRing, kRing + 100, kRing - 60}) {
            const float rad = (front + kStand[slot % kPeople] + (turn % 2 ? 1 : -1) * ((turn + 1) / 2) * 20.0f) / 57.29578f;
            if (DryGround(world, fire.x + std::cos(rad) * ring, fire.y + std::sin(rad) * ring, fire.z + 200, ground)) {
                found = true;
                break;
            }
        }
    if (!found) {  // nowhere dry: on the fire's height, still a step apart
        const float rad = (front + kStand[slot % kPeople]) / 57.29578f;
        ground = {fire.x + std::cos(rad) * kRing, fire.y + std::sin(rad) * kRing, fire.z};
        log::Info("camps: no dry ground by the fire for sailor {}; standing at the fire's height", slot);
    }
    void* cls = LoadClass(kSailors[slot % std::size(kSailors)]);
    const float facing = std::atan2(fire.y - ground.y, fire.x - ground.x) * 57.29578f;
    void* actor = cls ? SpawnSailor(world, cls, {ground.x, ground.y, ground.z + kMiddle}, {0, facing, 0}) : nullptr;
    if (!actor) {
        log::Error("camps: a sailor {}", cls ? "wouldn't spawn" : "couldn't be loaded");
        return {};
    }
    Sailor s{actor, 0};
    SafeRead(actor, off.team, s.team);
    ue::WriteBoolProperty(actor, "bPreventSaving", true);  // until hired: see Watch
    return s;
}
// What stands around the fire, placed from the camp's front (towards the shipyard): benches by the
// fire, a shelter behind it with the stores beside it, and a sign out front saying crew are for hire.
struct Furniture {
    const wchar_t* mesh;
    float angle, ring;  // degrees from the front, cm from the fire
    float turn;         // degrees added to facing the fire
};
constexpr Furniture kFurniture[] = {
    {L"/Game/PrimalEarth/Structures/Furniture/WoodBench/SM_WoodBench_2.SM_WoodBench_2", -120, 200, 90},
    {L"/Game/PrimalEarth/Structures/Furniture/WoodBench/SM_WoodBench_2.SM_WoodBench_2", 120, 200, 90},
    {L"/Game/Atlas/Environment/Architecture/Medieval/Deco/SM_Stall_A.SM_Stall_A", 180, 620, 0},
    {L"/Game/Atlas/Environment/Architecture/Medieval/Deco/SM_Crate_Stack_A.SM_Crate_Stack_A", 145, 640, 20},
    {L"/Game/Atlas/Environment/Architecture/Medieval/Dock/SM_Dock_Barrel.SM_Dock_Barrel", -145, 600, 0},
    {L"/Game/Atlas/Environment/Architecture/Medieval/Dock/SM_Dock_Barrel_B.SM_Dock_Barrel_B", -158, 690, 40},
    {L"/Game/Atlas/Environment/Architecture/Medieval/Deco/SM_Crate_A.SM_Crate_A", -128, 680, 15},
    {L"/Game/Atlas/Environment/Architecture/Medieval/Deco/SM_RopePileA.SM_RopePileA", 120, 470, 0},
    {L"/Game/Atlas/Environment/Architecture/Medieval/Town/Merchants/SM_CrewSign.SM_CrewSign", 25, 480, 180},
};

std::string Narrow(const wchar_t* text) {
    std::string out;
    for (; *text; ++text) out += char(*text < 128 ? *text : '?');
    return out;
}

void Furnish(Camp& c, void* world) {
    if (!fnLoadObject || !fnMeshClass || !fnMeshActorClass || !fnSetMobility || !fnSetMesh || off.meshComponent < 0) return;
    const Box box = BoundsOf(c.shipyard, c.yard);
    int skipped = 0;
    for (const Furniture& f : kFurniture) {
        std::string name = Narrow(f.mesh);
        name = name.substr(name.rfind('.') + 1);
        const float rad = (c.front + f.angle) / 57.29578f;
        Vec3 ground;
        const float x = c.at.x + std::cos(rad) * f.ring, y = c.at.y + std::sin(rad) * f.ring;
        if (box.Inside(x, y, 100) || !DryGround(world, x, y, c.at.z + 200, ground) || std::fabs(ground.z - c.at.z) > 150) {
            ++skipped;
            log::Info("camps: no room for {} ({:.0f} deg, {:.1f} m)", name, f.angle, f.ring / 100);
            continue;
        }
        void* mesh = LoadMesh(f.mesh);
        if (!mesh) {
            log::Error("camps: {} couldn't be loaded", name);
            continue;
        }
        const float facing = std::atan2(c.at.y - ground.y, c.at.x - ground.x) * 57.29578f + f.turn;
        void* actor = SpawnMesh(world, mesh, ground, {0, facing, 0});
        if (!actor) {
            log::Error("camps: {} wouldn't spawn", name);
            continue;
        }
        c.props.push_back(actor);
        // Stand it on the ground whatever its pivot: its box's bottom where the ground is
        Vec3 o{}, e{};
        if (fnBounds) MeshBounds(actor, o, e);
        if (e.z > 0 && std::fabs(o.z - e.z - ground.z) > 3 && fnSetLocation) MoveTo(actor, {ground.x, ground.y, ground.z + (ground.z - (o.z - e.z))});
        log::Info("camps: {} {:.1f} x {:.1f} x {:.1f} m at {:.0f} deg, {:.1f} m", name, e.x / 50, e.y / 50, e.z / 50, f.angle, f.ring / 100);
    }
    if (skipped) log::Info("camps: {} of {} pieces left out for want of room", skipped, std::size(kFurniture));
}

void Pitch(Camp& c, void* world) {
    c.front = std::atan2(c.yard.y - c.at.y, c.yard.x - c.at.x) * 57.29578f;
    if (void* cls = LoadClass(kFire)) {
        c.fire = Spawn(world, cls, c.at, {0, 0, 0});
        if (c.fire) ue::WriteBoolProperty(c.fire, "bPreventSaving", true);
    }
    if (config::GetBool("camps:furniture", true)) Furnish(c, world);
    for (int i = 0; i < kPeople; ++i)
        if (Sailor s = NewComer(world, c.at, c.front, i); s.actor) c.people.push_back(s);
    c.placed = true;
    log::Info("camps: a camp by {} at {:.0f}, {:.0f}, {:.0f}, {:.0f} m from it: fire {}, {} pieces, {} sailors", ue::ObjectName(c.shipyard), c.at.x,
              c.at.y, c.at.z, std::sqrt((c.at.x - c.yard.x) * (c.at.x - c.yard.x) + (c.at.y - c.yard.y) * (c.at.y - c.yard.y)) / 100,
              c.fire ? "yes" : "no", c.props.size(), c.people.size());
}

void Strike(Camp& c) {
    Remove(c.fire);
    for (void*& p : c.props) Remove(p);
    c.props.clear();
    for (Sailor& s : c.people) Remove(s.actor);
    c.people.clear();
}

// Hired: they're crew now, and saved. Gone: killed, or the world let them go.
void Watch(Camp& c, double now) {
    for (auto it = c.people.begin(); it != c.people.end();) {
        int32_t team = it->team;
        if (!ue::IsLive(it->actor)) {
            it = c.people.erase(it);
            if (!c.nextComer) c.nextComer = now + Minutes("camps:newComerMinutes", 15);
            continue;
        }
        if (SafeRead(it->actor, off.team, team) && team != it->team) {
            const bool saved = ue::WriteBoolProperty(it->actor, "bPreventSaving", false);
            log::Info("camps: {} was hired at a camp, saved from now on: {}", ue::ObjectName(it->actor), saved);
            it = c.people.erase(it);
            if (!c.nextComer) c.nextComer = now + Minutes("camps:newComerMinutes", 15);
            continue;
        }
        ++it;
    }
}

void Camps() {
    void* world = ue::World();
    if (world != g_campWorld) g_camps.clear(), g_campWorld = world;  // they went with the old world
    if (!world || !config::GetBool("camps:enabled", true)) return;
    const double now = ue::WorldTime();
    for (auto it = g_camps.begin(); it != g_camps.end();) {
        Camp& c = *it;
        if (!ue::IsLive(c.shipyard)) {  // the shipyard is gone, and so are the sailors
            log::Info("camps: a shipyard is gone, and its camp with it");
            Strike(c);
            it = g_camps.erase(it);
            continue;
        }
        if (c.placed) {
            Watch(c, now);
            if (c.nextComer && now >= c.nextComer) {
                c.nextComer = 0;
                if (int(c.people.size()) < kPeople)
                    if (Sailor s = NewComer(world, c.at, c.front, int(c.people.size())); s.actor) {
                        c.people.push_back(s);
                        log::Info("camps: a new sailor turned up at the camp by {}", ue::ObjectName(c.shipyard));
                    }
                if (int(c.people.size()) < kPeople) c.nextComer = now + Minutes("camps:newComerMinutes", 15);
            }
        }
        ++it;
    }

    static double next = 0;
    if (now < next && now > next - 60) return;
    next = now + 3;
    void* pawn = ue::LocalPawn();
    Vec3 me;
    uint8_t role = 0;
    if (!pawn || !Where(pawn, me) || !SafeRead(pawn, off.role, role) || role != kAuthority) return;
    int32_t team = 0;
    SafeRead(pawn, off.team, team);
    for (void* actor : Around(world, me, kNear, kStructureGroup)) {
        int32_t its = -1;
        if (!IsShipyard(actor) || !SafeRead(actor, off.team, its) || its != team) continue;
        if (std::none_of(g_camps.begin(), g_camps.end(), [&](const Camp& c) { return c.shipyard == actor; })) {
            Camp c;
            c.shipyard = actor;
            const bool known = Where(actor, c.yard);
            log::Info("camps: {} at {:.0f}, {:.0f}, {:.0f}{}; you're at {:.0f}, {:.0f}, {:.0f}", ue::ObjectName(actor), c.yard.x, c.yard.y, c.yard.z,
                      known ? "" : " (unknown)", me.x, me.y, me.z);
            g_camps.push_back(std::move(c));
        }
    }
    for (Camp& c : g_camps) {
        if (c.placed || now < c.nextLook) continue;
        double created = 0;
        SafeRead(c.shipyard, off.created, created);
        const double age = now - created, wait = Minutes("camps:waitMinutes", 10);
        if (age < wait) {
            if (!c.waitLogged) log::Info("camps: {} has stood {:.0f} min; sailors come after {:.0f}", ue::ObjectName(c.shipyard), age / 60, wait / 60);
            c.waitLogged = true;
            continue;
        }
        const Spot spot = FindSpot(world, c.shipyard, c.yard, c.at);
        if (spot == Spot::NotLoaded) {  // the same search finds it once the ground is loaded, seconds after the world: soon again
            c.nextLook = now + 3;
            if (!c.notLoadedLogged) log::Info("camps: no ground near {} yet; looking again every few seconds", ue::ObjectName(c.shipyard));
            c.notLoadedLogged = true;
            continue;
        }
        if (spot == Spot::None) {  // the same search would say the same: not until the world is loaded again
            c.nextLook = DBL_MAX;
            log::Info("camps: no dry land within 40 m of {}; no camp there", ue::ObjectName(c.shipyard));
            continue;
        }
        Pitch(c, world);
    }
}

}  // namespace

void* LoadActorClass(const wchar_t* path) { return fnLoadClass && fnActorClass ? LoadClass(path) : nullptr; }

bool GroundAt(void* world, const float from[3], float ground[3]) {
    if (!fnGround || !fnOceanZ) return false;
    Vec3 found{};
    float water = -1e9f;
    if (!Ground(world, {from[0], from[1], from[2]}, found, water) || found.z < water + 20) return false;
    ground[0] = found.x, ground[1] = found.y, ground[2] = found.z;
    return true;
}

void* SpawnActorAt(void* world, void* cls, const float at[3], float yaw) {
    return fnSpawn && fnParams && cls ? Spawn(world, cls, {at[0], at[1], at[2]}, {0, yaw, 0}) : nullptr;
}

bool GroundBetween(void* world, const float from[3], float above, float below, float ground[3], float dry) {
    if (!fnGround || !fnOceanZ) return false;
    Vec3 found{};
    float water = -1e9f;
    if (!Ground(world, {from[0], from[1], from[2]}, found, water, above, below) || found.z < water + dry) return false;
    ground[0] = found.x, ground[1] = found.y, ground[2] = found.z;
    return true;
}

void* SpawnCreatureAt(void* world, void* cls, const float at[3], float yaw, int level) {
    if (!fnSpawnDino || !cls) return nullptr;
    void* actor = SpawnLevelled(world, cls, {at[0], at[1], at[2] + kMiddle}, {0, yaw, 0}, level);
    if (actor) ue::WriteBoolProperty(actor, "bPreventSaving", true);
    return actor;
}

void* SpawnMeshAt(void* world, const wchar_t* mesh, const float at[3], float yaw) {
    if (!fnSpawn || !fnLoadObject || !fnMeshClass || !fnMeshActorClass || !fnSetMobility || !fnSetMesh || off.meshComponent < 0) return nullptr;
    void* m = LoadMesh(mesh);
    if (!m) return nullptr;
    const Vec3 ground{at[0], at[1], at[2]};
    void* actor = SpawnMesh(world, m, ground, {0, yaw, 0});
    if (!actor) return nullptr;
    Vec3 o{}, e{};
    if (fnBounds) MeshBounds(actor, o, e);
    if (e.z > 0 && std::fabs(o.z - e.z - ground.z) > 3 && fnSetLocation) MoveTo(actor, {ground.x, ground.y, ground.z + (ground.z - (o.z - e.z))});
    return actor;
}

void RemoveActor(void* actor) { Remove(actor); }

bool Sea(void* world, float x, float y, float& surface, float& depth) {
    if (!fnGround || !fnOceanZ) return false;
    Vec3 found{};
    float water = 0;
    const bool hit = Ground(world, {x, y, 0}, found, water, 0, 0);  // only the water level, first
    (void)hit;
    if (!std::isfinite(water) || water < -1e8f) return false;
    surface = water;
    if (!Ground(world, {x, y, water + 3000}, found, water, 0, 60000)) depth = 1e6f;
    else depth = std::max(0.0f, water - found.z);
    return true;
}

bool Bounds(void* actor, float origin[3], float extent[3]) {
    if (!fnBounds) return false;
    Vec3 o{}, e{};
    MeshBounds(actor, o, e);
    if (e.x <= 0 && e.y <= 0) return false;
    origin[0] = o.x, origin[1] = o.y, origin[2] = o.z;
    extent[0] = e.x, extent[1] = e.y, extent[2] = e.z;
    return true;
}

bool BuiltNear(void* world, const float at[3], float radius, int team) {
    if (!fnOverlap) return false;
    for (void* actor : Around(world, {at[0], at[1], at[2]}, radius, kStructureGroup)) {
        int32_t its = -1;
        if (SafeRead(actor, off.team, its) && its == team) return true;
    }
    return false;
}

bool IsDead(const void* character) {
    bool dead = false;
    return !ue::IsLive(character) || (ue::ReadBoolProperty(character, "bIsDead", dead) && dead);
}

bool Init() {
    struct {
        const char *type, *field;
        int32_t* out;
    } const fields[] = {
        {"AActor", "RootComponent", &off.root},
        {"AActor", "Role", &off.role},
        {"AActor", "TargetingTeam", &off.team},
        {"USceneComponent", "ComponentToWorld", &off.componentToWorld},
        {"AController", "ControlRotation", &off.controlRotation},
        {"AActor", "OriginalCreationTime", &off.created},
    };
    bool ok = true;
    for (const auto& f : fields)
        if ((*f.out = pdb::Offset(f.type, f.field)) < 0) log::Error("camps: {}::{} not found", f.type, f.field), ok = false;
    if (pdb::SizeOf("FActorSpawnParameters") != kParamsSize) log::Error("camps: FActorSpawnParameters has changed"), ok = false;

    auto find = [&](auto& fn, const char* name, int params) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(pdb::Address(name, params));
        if (!fn) log::Error("camps: {} not found", name), ok = false;
    };
    find(fnLoadClass, "StaticLoadClass", 6);
    find(fnActorClass, "AActor::GetPrivateStaticClass", 1);
    find(fnParams, "FActorSpawnParameters::FActorSpawnParameters", 0);
    find(fnDestroy, "AActor::Destroy", 2);
    find(fnGround, "UVictoryCore::GetGroundLocation", 5);
    find(fnOceanZ, "UVictoryCore::GetOceanZAtLocation", 2);
    find(fnSpawnDino, "APrimalDinoCharacter::SpawnDino", 14);
    fnBounds = reinterpret_cast<BoundsFn>(pdb::Address("AActor::GetActorBounds", 3));
    if (!fnBounds) log::Error("camps: AActor::GetActorBounds not found; camps keep 10 m from a shipyard's middle");
    find(fnOverlap, "UVictoryCore::ServerOctreeOverlapActors", 5);
    find(fnFree, "FMemory::Free", 1);
    find(fnSpawn, "UWorld::SpawnActor", 4);
    if (!ok) fnSpawn = nullptr;
    // The furniture is optional: without these, a camp is just the fire
    off.meshComponent = pdb::Offset("AStaticMeshActor", "StaticMeshComponent");
    fnLoadObject = reinterpret_cast<LoadObjectFn>(pdb::Address("StaticLoadObject", 7));
    fnMeshClass = reinterpret_cast<ClassFn>(pdb::Address("UStaticMesh::StaticClass", 0));
    fnMeshActorClass = reinterpret_cast<ClassFn>(pdb::Address("AStaticMeshActor::StaticClass", 0));
    fnSetMobility = reinterpret_cast<SetMobilityFn>(pdb::Address("USceneComponent::SetMobility", 1));
    fnSetMesh = reinterpret_cast<SetMeshFn>(pdb::Address("UStaticMeshComponent::SetStaticMesh", 1));
    fnSetLocation = reinterpret_cast<SetLocationFn>(pdb::Address("AActor::SetActorLocation", 2));
    if (off.meshComponent < 0 || !fnLoadObject || !fnMeshClass || !fnMeshActorClass || !fnSetMobility || !fnSetMesh)
        log::Error("camps: static mesh functions not found; camps get no furniture");
    return ok;
}

void Update() {
    if (!fnSpawn) return;
    if (g_world && ue::World() != g_world) {  // left the world, and they went with it
        g_shop = g_person = g_world = nullptr;
        g_sailors = {};
        SetStatus("");
    }
    if (g_shop && !ue::IsLive(g_shop)) {
        log::Info("camps: the recruiter's shop is gone");
        SetStatus("The recruiter is gone.");
        g_shop = nullptr;
    }
    WatchSailors();
    Camps();
    if (g_wanted.exchange(false)) PlaceNow();
    if (g_sailorsWanted.exchange(false)) PlaceSailors();
}

void PlaceTestRecruiter() { g_wanted = true; }

void PlaceTestSailors() { g_sailorsWanted = true; }

std::string TestStatus() {
    std::lock_guard lock(g_mutex);
    return g_status;
}

}  // namespace af::camps
