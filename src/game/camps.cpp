#include "game/camps.h"

#include <windows.h>

#include <array>
#include <atomic>
#include <cmath>
#include <format>
#include <mutex>
#include <type_traits>

#include "core/log.h"
#include "core/pdb.h"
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

struct {
    int32_t root = -1, componentToWorld = -1, controlRotation = -1, role = -1, team = -1;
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
bool Ground(void* world, const Vec3& from, Vec3& ground, float& water) {
    __try {
        const Vec3 up{0, 0, 300}, down{0, 0, -1000};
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

void* SpawnSailor(void* world, void* cls, const Vec3& at, const Vec3& rotation) {
    __try {
        return fnSpawnDino(world, &cls, &at, &rotation, 1.0f, 0, false, false, true, 1.0f, 0, false, 0);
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
    find(fnSpawn, "UWorld::SpawnActor", 4);
    if (!ok) fnSpawn = nullptr;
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
