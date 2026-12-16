#include "game/skeleton_camps.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <format>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/atlas.h"
#include "game/camps.h"
#include "game/safe_read.h"
#include "game/state.h"
#include "game/ue.h"
#include "game/world_map.h"
#include "talk/talk.h"

namespace af::skeleton_camps {
namespace {

// The Army of the Damned as the game's beach and inland spawns have them: gold when beaten.
constexpr wchar_t kMelee[] = L"/Game/Atlas/Test/HumanNPC_BP_Enemy_Melee_PvE.HumanNPC_BP_Enemy_Melee_PvE_C";
constexpr wchar_t kRanged[] = L"/Game/Atlas/Test/HumanNPC_BP_Enemy_Ranged_PvE.HumanNPC_BP_Enemy_Ranged_PvE_C";
constexpr wchar_t kFire[] = L"/Game/Atlas/Structures/Campfire/SM_Campfire.SM_Campfire";  // the mesh: cold, never lit
constexpr const wchar_t* kBones[] = {
    L"/Game/Atlas/Environment/Caves/Props/Bones/SM_Skeleton_Pile_01.SM_Skeleton_Pile_01",
    L"/Game/Atlas/Environment/Caves/Props/Bones/SM_Skeleton_Pile_03.SM_Skeleton_Pile_03",
    L"/Game/Atlas/Environment/Caves/Props/Bones/SM_Skeleton_Pile_05.SM_Skeleton_Pile_05",
    L"/Game/Atlas/Environment/Caves/Props/Bones/SM_Skeleton_Pose_01.SM_Skeleton_Pose_01",
    L"/Game/Atlas/Environment/Caves/Props/Bones/SM_Skeleton_Pose_03.SM_Skeleton_Pose_03",
    L"/Game/Atlas/Environment/Caves/Props/Bones/SM_Skeleton_Skull_02.SM_Skeleton_Skull_02",
};

constexpr float kNear = 12000;  // cm: a camp fills when the player comes this close
constexpr float kFar = 25000;   // ... and empties when the player is this far away
constexpr double kEpoch = 1767225600;  // 2026-01-01: cleared times are kept as minutes since then

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

struct Site {
    float x = 0, y = 0;  // planned, world cm
    bool tried = false, usable = false;
    Vec3 at;  // where it ended up, on the ground
    bool active = false;
    std::vector<void*> props, guards;
    double clearedUntil = 0;  // unix seconds
};

struct {
    int32_t root = -1, componentToWorld = -1, team = -1;
} off;

void* g_world = nullptr;
std::string g_island;
std::vector<Site> g_sites;

uint32_t Hash(const std::string& s, uint32_t seed = 2166136261u) {
    for (unsigned char c : s) seed = (seed ^ c) * 16777619u;
    return seed;
}

std::string Key(int site) {
    std::string name;
    for (char c : g_island) name += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
    return std::format("skeletons:cleared:{}:{}", name, site);
}

bool Where(const void* actor, Vec3& at) {
    void* root = nullptr;
    return actor && SafeRead(actor, off.root, root) && root && SafeRead(root, off.componentToWorld + 16, at) && std::isfinite(at.x);
}

float Flat(const Vec3& a, float x, float y) { return std::sqrt((a.x - x) * (a.x - x) + (a.y - y) * (a.y - y)); }

void Empty(Site& s) {
    for (void* p : s.props) camps::RemoveActor(p);
    for (void* g : s.guards)
        if (!camps::IsDead(g)) camps::RemoveActor(g);  // the beaten lie where they fell, the game clears them
    s.props.clear();
    s.guards.clear();
    s.active = false;
}

void Forget() {
    for (Site& s : g_sites) Empty(s);
    g_sites.clear();
    g_island.clear();
}

// The island the player is on, as world_map knows it, and the camps planned on it.
void Plan(void* world, const Vec3& me) {
    const auto map = world_map::Get();
    state::Atlas here;
    if (!map || !atlas::Here(here)) return;
    const world_map::Place* island = nullptr;
    for (const world_map::Place& p : map->places) {
        if (p.size <= 0) continue;
        const float d = std::hypot(p.at.x - here.x, p.at.y - here.y);
        if (d <= p.size * 0.55f && (!island || p.size < island->size)) island = &p;
    }
    const std::string name = island ? island->name : std::string();
    if (name == g_island) return;
    Forget();
    g_island = name;
    if (!island) return;

    const float size = map->regionMetres * 100;  // cm a region
    const float rx = std::floor(here.x), ry = std::floor(here.y);
    const float cx = (island->at.x - rx - 0.5f) * size, cy = (island->at.y - ry - 0.5f) * size;
    const float radius = island->size / 2 * size;
    const int count = std::clamp(int(radius / 15000), 2, 6);  // one per 150 m of radius
    const uint32_t seed = Hash(name);
    const double now = double(std::time(nullptr));
    for (int i = 0; i < count; ++i) {
        const float angle = float(seed % 360) + i * 137.5f;  // spread round, never in a line
        const float share = 0.3f + 0.45f * float(Hash(name, seed + uint32_t(i)) % 1000) / 1000.0f;
        Site s;
        s.x = cx + std::cos(angle / 57.29578f) * radius * share;
        s.y = cy + std::sin(angle / 57.29578f) * radius * share;
        s.clearedUntil = kEpoch + double(config::GetFloat(Key(i), 0)) * 60;
        if (s.clearedUntil < now) s.clearedUntil = 0;
        g_sites.push_back(std::move(s));
    }
    log::Info("skeleton camps: {} ({:.0f} m across), {} camps planned, {} still cleared; you're {:.0f} m from its middle", name,
              radius * 2 / 100, count, std::count_if(g_sites.begin(), g_sites.end(), [](const Site& s) { return s.clearedUntil > 0; }),
              std::hypot(me.x - cx, me.y - cy) / 100);
    (void)world;
}

// Dry, fairly flat ground at the planned spot or near it, away from the player's buildings.
bool Settle(void* world, Site& s, const Vec3& me, int team) {
    for (int ring = 0; ring < 3; ++ring)
        for (int k = 0; k < (ring ? 8 : 1); ++k) {
            const float a = k * 45 / 57.29578f, d = ring * 1500.0f;
            const float from[3] = {s.x + std::cos(a) * d, s.y + std::sin(a) * d, me.z + 8000};
            float g[3];
            if (!camps::GroundBetween(world, from, 0, 30000, g)) continue;
            float worst = 0;  // flat: the ground a few steps around isn't far above or below (a treetop is)
            bool dry = true;
            for (int j = 0; j < 4 && dry; ++j) {
                const float b = j * 90 / 57.29578f;
                const float near_[3] = {g[0] + std::cos(b) * 400, g[1] + std::sin(b) * 400, g[2] + 600};
                float h[3];
                dry = camps::GroundBetween(world, near_, 0, 1500, h);
                if (dry) worst = std::max(worst, std::fabs(h[2] - g[2]));
            }
            if (!dry || worst > 150 || camps::BuiltNear(world, g, 4000, team)) continue;
            s.at = {g[0], g[1], g[2]};
            return true;
        }
    return false;
}

void Fill(void* world, Site& s, int index) {
    const uint32_t seed = Hash(g_island, 7919u * uint32_t(index + 1));
    const float at[3] = {s.at.x, s.at.y, s.at.z};
    if (void* fire = camps::SpawnMeshAt(world, kFire, at, float(seed % 360))) s.props.push_back(fire);
    for (int i = 0; i < 3; ++i) {  // bones about the fire
        const float a = float((seed >> (i * 3)) % 360) / 57.29578f, d = 250.0f + float((seed >> i) % 150);
        const float from[3] = {s.at.x + std::cos(a) * d, s.at.y + std::sin(a) * d, s.at.z + 300};
        float g[3];
        if (camps::GroundBetween(world, from, 0, 800, g))
            if (void* p = camps::SpawnMeshAt(world, kBones[(seed + uint32_t(i) * 5) % std::size(kBones)], g, float((seed * (i + 3)) % 360)))
                s.props.push_back(p);
    }
    const int lowest = int(config::GetFloat("skeletons:lowestLevel", 2)), highest = int(config::GetFloat("skeletons:highestLevel", 6));
    const int guards = 3 + int(seed % 2);
    void *melee = camps::LoadActorClass(kMelee), *ranged = camps::LoadActorClass(kRanged);
    for (int i = 0; i < guards; ++i) {
        const float a = (float(seed % 360) + i * 360.0f / float(guards)) / 57.29578f, d = 450.0f;
        const float from[3] = {s.at.x + std::cos(a) * d, s.at.y + std::sin(a) * d, s.at.z + 300};
        float g[3];
        if (!camps::GroundBetween(world, from, 0, 800, g)) continue;
        const int level = lowest + int((seed >> (i * 2)) % uint32_t(std::max(1, highest - lowest + 1)));
        void* cls = i == guards - 1 && ranged ? ranged : melee;  // one archer
        if (void* npc = camps::SpawnCreatureAt(world, cls, g, a * 57.29578f, level)) s.guards.push_back(npc);
    }
    s.active = true;
    log::Info("skeleton camps: camp {} on {} filled at {:.0f}, {:.0f}, {:.0f}: {} pieces, {} skeletons", index, g_island, s.at.x, s.at.y, s.at.z,
              s.props.size(), s.guards.size());
}

}  // namespace

bool Init() {
    off.root = pdb::Offset("AActor", "RootComponent");
    off.componentToWorld = pdb::Offset("USceneComponent", "ComponentToWorld");
    off.team = pdb::Offset("AActor", "TargetingTeam");
    if (off.root < 0 || off.componentToWorld < 0 || off.team < 0) {
        log::Error("skeleton camps: offsets not found");
        return false;
    }
    return true;
}

void Update() {
    void* world = ue::World();
    if (world != g_world) g_sites.clear(), g_island.clear(), g_world = world;  // they went with the old world
    if (!world || !config::GetBool("skeletons:enabled", true)) {
        if (!g_sites.empty()) Forget();
        return;
    }
    static ULONGLONG next = 0;
    const ULONGLONG tick = GetTickCount64();
    if (tick < next) return;
    next = tick + 2000;

    void* pawn = ue::LocalPawn();
    Vec3 me;
    if (!pawn || !Where(pawn, me)) return;
    int32_t team = 0;
    SafeRead(pawn, off.team, team);
    Plan(world, me);

    const double now = double(std::time(nullptr));
    for (int i = 0; i < int(g_sites.size()); ++i) {
        Site& s = g_sites[size_t(i)];
        if (s.clearedUntil && now >= s.clearedUntil) s.clearedUntil = 0;  // filled again
        const float d = s.tried && s.usable ? Flat(me, s.at.x, s.at.y) : Flat(me, s.x, s.y);
        if (s.active) {
            if (!s.guards.empty() && std::all_of(s.guards.begin(), s.guards.end(), [](void* g) { return camps::IsDead(g); })) {
                const float minutes = config::GetFloat("skeletons:emptyForMinutes", 60);
                s.clearedUntil = now + double(minutes) * 60;
                config::SetFloat(Key(i), float((s.clearedUntil - kEpoch) / 60));
                log::Info("skeleton camps: camp {} on {} cleared; empty for {:.0f} min", i, g_island, minutes);
                talk::Happened("the captain beat every skeleton at a camp of the Army of the Damned on " + g_island);
                s.guards.clear();  // the bones and the fire stay till the captain leaves
            }
            if (d > kFar) Empty(s);
            continue;
        }
        if (s.clearedUntil || d > kNear) continue;
        if (!s.tried) {
            s.tried = true;
            s.usable = Settle(world, s, me, team);
            if (!s.usable) log::Info("skeleton camps: camp {} on {}: no dry, flat ground near {:.0f}, {:.0f}", i, g_island, s.x, s.y);
        }
        if (s.usable) Fill(world, s, i);
    }
}

}  // namespace af::skeleton_camps
