#include "game/crew.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstring>
#include <condition_variable>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <type_traits>
#include <vector>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/atlas.h"
#include "game/camps.h"
#include "game/safe_read.h"
#include "game/state.h"
#include "game/world_map.h"
#include "game/ue.h"
#include "talk/talk.h"

namespace af::crew {
namespace {

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

// EDinoTamedOrder::Type
enum TamedOrder : uint8_t { kPassive = 0, kNeutral = 1, kAggressive = 2, kAttackTarget = 3, kFollowMe = 5, kStopFollowing = 6 };

constexpr uint8_t kAuthority = 3;          // ENetRole: this game runs the world
constexpr int kPawns = 3;                  // EServerOctreeGroup::PAWNS
constexpr int kStructures = 4;             // EServerOctreeGroup::STRUCTURES
constexpr float kReach = 1500;             // cm, containers near the captain
constexpr double kTripSeconds = 150;       // a gathering trip, in game time
constexpr int kHaul = 100;                 // what a trip brings back, all kinds together
constexpr float kEarshot = 4000;           // cm
constexpr float kSight = 10000;            // cm, for what's to be attacked
constexpr double kEvery = 0.5;             // seconds between looks around
constexpr size_t kMostCrew = 24;           // the nearest; a big ship's whole crew would only cost
constexpr auto kPatience = std::chrono::seconds(3);

// TArray<AActor*> UVictoryCore::ServerOctreeOverlapActors(UWorld*, FVector, float radius, group, bool)
using OverlapFn = ue::TArray<void*>*(__fastcall*)(ue::TArray<void*>* out, void* world, const Vec3* at, float radius, int group, bool sorted);
using FreeFn = void(__fastcall*)(void* memory);
// void APrimalCharacter::ServerDinoOrder(APrimalDinoCharacter*, EDinoTamedOrder::Type, AActor* target)
using OrderFn = void(__fastcall*)(void* pawn, void* sailor, uint8_t order, void* target);
using ThrottleFn = void(__fastcall*)(void* raft, float ratio, bool);
using SerialFn = int32_t(__fastcall*)(void* objects, int32_t index);
using RaftFn = void*(__fastcall*)(void* character, bool, bool);
using CountFn = int(__fastcall*)(void* raft);
using LevelFn = float(__fastcall*)(void* character);  // a float, though it counts levels
OverlapFn fnOverlap = nullptr;
FreeFn fnFree = nullptr;
OrderFn fnOrder = nullptr;
ThrottleFn fnThrottle = nullptr;
SerialFn fnSerial = nullptr;
void* g_objects = nullptr;  // GUObjectArray
RaftFn fnRaft = nullptr;
CountFn fnMannedSails = nullptr;
LevelFn fnLevel = nullptr;

struct {
    int32_t root = -1, componentToWorld = -1, controlRotation = -1, role = -1, team = -1;
    int32_t name = -1, tamedName = -1, following = -1, aggression = -1, seat = -1, seatName = -1;
    int32_t controller = -1, forcedTarget = -1, forcedTeam = -1, forcedTeamTime = -1, throttle = -1, index = -1;
    int32_t worldTime = -1, playerState = -1, skillPoints = -1, status = -1, current = -1, max = -1;
    int32_t inventory = -1, ownerId = -1, ownerName = -1, linkedId = -1, requirements = -1;
    int32_t boxInventory = -1, fuelTypes = -1, items = -1, quantity = -1, maxQuantity = -1, itemName = -1, itemId = -1, boxName = -1;
    int32_t seats = -1, perSeat = -1, followDistance = -1, bounds = -1, attached = -1, instances = -1, harvest = -1, baseHarvest = -1;
} off;

struct Known {
    void* actor = nullptr;
    int id = 0;
};

// Only for the game thread.
std::map<void*, std::pair<int, std::string>> g_ids;  // a sailor's number, and the name it was given to
std::vector<Known> g_crew;                           // as in the scene the talk thread has
void* g_target = nullptr;                            // what the player could have attacked
void* g_world = nullptr;
double g_next = 0;
int g_lastId = 0;

// An order on its way from the talk thread to the game thread and back.
struct Errand {
    talk::Order order;
    talk::Outcome outcome;
    bool done = false, given_up = false;
};
std::mutex g_mutex;
std::condition_variable g_answered;
std::vector<std::shared_ptr<Errand>> g_errands;

// --- Guarded calls (no C++ objects with destructors in here: __try needs that) ----------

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

bool Tell(void* pawn, void* sailor, uint8_t order, void* target) {
    __try {
        fnOrder(pawn, sailor, order, target);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// What the game's own whistle does in the end. The whistle itself also wants the right animation
// and an empty helm, and says nothing when it does nothing.
bool Sails(void* raft, bool open) {
    __try {
        fnThrottle(raft, open ? 1.0f : 0.0f, false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

using LoadClassFn = void*(__fastcall*)(void* base, void* outer, const wchar_t* name, const wchar_t* file, uint32_t flags, void* sandbox);
using StaticClassFn = void*(__fastcall*)(const wchar_t* package);
// bool UPrimalItem::TestMeetsCraftingRequirementsPercent(int, UPrimalInventoryComponent*, float, UPrimalInventoryComponent*)
using MeetsFn = bool(__fastcall*)(void* item, int index, void* inventory, float percent, void* second);
using ConsumeFn = void(__fastcall*)(void* item, int index, void* inventory, float percent, void* second);
LoadClassFn fnLoadClass = nullptr;
StaticClassFn fnItemClass = nullptr;
MeetsFn fnMeets = nullptr;
ConsumeFn fnConsume = nullptr;

void* LoadItemClass(const wchar_t* path) {
    __try {
        void* base = fnItemClass(nullptr);
        return base ? fnLoadClass(base, nullptr, path, nullptr, 0, nullptr) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

int Recipe(void* item, void* inventory, bool consume) {  // 1 has it (and took it), 0 hasn't, -1 failed
    __try {
        if (!fnMeets(item, 0, inventory, 1.0f, nullptr)) return 0;
        if (consume) fnConsume(item, 0, inventory, 1.0f, nullptr);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// Points a TWeakObjectPtr field at `object`: its index, then its serial number (made if it has none).
bool PointAt(void* base, int32_t offset, void* object) {
    __try {
        const int32_t index = *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(object) + off.index);
        const int32_t serial = fnSerial(g_objects, index);
        int32_t* weak = reinterpret_cast<int32_t*>(static_cast<uint8_t*>(base) + offset);
        weak[0] = index;
        weak[1] = serial;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename T>
bool Put(void* base, int32_t offset, T value) {
    __try {
        *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* RaftOf(void* character) {
    __try {
        return fnRaft(character, false, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

int Count(int(__fastcall* fn)(void*), void* object) {
    __try {
        return fn(object);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int Level(void* character) {
    __try {
        return int(fnLevel(character) + 0.5f);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The captain's own transfers between bag and container (FItemNetID goes by value in one register,
// as in inventory.cpp). They ask whether the captain could see into the container from where they
// stand; while a sailor does it, the container is in reach (AllowViewingDetour).
using TransferToFn = void(__fastcall*)(void* controller, void* remote, uint64_t id, bool alt, int amount, const ue::FString* folder);
using TransferFromFn = void(__fastcall*)(void* controller, void* remote, uint64_t id, int amount, int toIndex, bool equip, bool alt);
using AllowViewingFn = bool(__fastcall*)(void* inventory, void* controller, float extra);
using SetActiveFn = void(__fastcall*)(void* container, bool active);
using HideFn = void(__fastcall*)(void* actor, bool hidden);
using CollisionFn = void(__fastcall*)(void* actor, bool enable, bool);
// UPrimalItem* UPrimalItem::AddNewItem(TSubclassOf<UPrimalItem>, UPrimalInventoryComponent*, bool equip, bool dontStack,
//     float quality, bool forceNoBlueprint, int quantity, bool forceBlueprint, float clamp, bool onClient, TSubclassOf, bool)
using AddNewItemFn = void*(__fastcall*)(void* cls, void* inventory, bool equip, bool dontStack, float quality, bool noBlueprint,
                                         int quantity, bool blueprint, float clamp, bool onClient, void* approved, bool);
TransferToFn fnTransferTo = nullptr;
TransferFromFn fnTransferFrom = nullptr;
AllowViewingFn origAllowViewing = nullptr;
uintptr_t addrSetActive = 0, addrHide = 0;
CollisionFn fnCollision = nullptr;
AddNewItemFn fnAddNewItem = nullptr;
void* g_reach = nullptr;  // the inventory a sailor is at; game thread only

bool __fastcall AllowViewingDetour(void* inventory, void* controller, float extra) {
    if (inventory && inventory == g_reach) return true;
    return origAllowViewing(inventory, controller, extra);
}

bool Transfer(void* controller, void* remote, uint64_t id, int amount, bool in) {
    static const ue::FString kNoFolder{};
    __try {
        if (in) fnTransferTo(controller, remote, id, false, amount, &kNoFolder);
        else fnTransferFrom(controller, remote, id, amount, -1, false, false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Through the object's vtable at `slot`, so a class's own version runs.
bool CallSlot(void* object, int slot, bool value) {
    __try {
        void** table = *reinterpret_cast<void***>(object);
        reinterpret_cast<SetActiveFn>(table[slot])(object, value);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// APrimalStructure::NPC_OnArrivedAtStructure(APrimalCharacter*): what the game runs when a sailor
// it sent reaches a station: if the station takes them (NPC_CanUseStructure), they man it.
using ArrivedFn = void(__fastcall*)(void* station, void* character);
ArrivedFn fnArrived = nullptr;
uintptr_t addrRelease = 0;  // APrimalStructureSeating::Release(APrimalCharacter*)

bool Arrive(void* station, void* character) {
    __try {
        fnArrived(station, character);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallWith(void* object, int slot, uintptr_t direct, void* argument) {  // slot < 0: not virtual
    __try {
        void* fn = slot >= 0 ? (*reinterpret_cast<void***>(object))[slot] : reinterpret_cast<void*>(direct);
        reinterpret_cast<ArrivedFn>(fn)(object, argument);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Collide(void* actor, bool enable) {
    __try {
        fnCollision(actor, enable, false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool AddItems(void* cls, void* inventory, int quantity) {
    __try {
        return fnAddNewItem(cls, inventory, false, false, 0.0f, true, quantity, false, 0.0f, false, nullptr, false) != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ----------------------------------------------------------------------------------------

template <typename T>
T Value(const void* object, int32_t offset, T fallback = {}) {
    SafeRead(object, offset, fallback);
    return fallback;
}

bool Flag(const void* object, const char* property) {
    bool on = false;
    return ue::ReadBoolProperty(object, property, on) && on;
}

bool Where(const void* actor, Vec3& at) {
    void* root = nullptr;
    return SafeRead(actor, off.root, root) && SafeRead(root, off.componentToWorld + 16, at) && std::isfinite(at.x) &&
           std::isfinite(at.y) && std::isfinite(at.z);
}

std::string NameOf(const void* character) {
    std::string name;
    if (ue::IsA(character, "PrimalDinoCharacter")) name = ue::ReadFString(character, off.tamedName, 64);
    if (name.empty()) name = ue::ReadFString(character, off.name, 64);
    return name;
}

std::vector<void*> PawnsAround(void* world, const Vec3& at, float radius, int group = kPawns) {
    ue::TArray<void*> found{};
    std::vector<void*> out;
    if (!Overlap(world, at, radius, group, found)) return out;
    for (int i = 0; i < std::min(found.num, 2000); ++i) {
        void* actor = nullptr;
        if (SafeRead(found.data, i * int32_t(sizeof(void*)), actor) && ue::IsLive(actor)) out.push_back(actor);
    }
    if (found.data) Free(found.data);
    return out;
}

bool Alive(const void* character) { return !Flag(character, "bIsDead"); }

const char* Stance(int aggression) {
    switch (aggression) {
        case kPassive: return "peaceful";
        case kNeutral: return "defends";
        case kAggressive: return "attacks on sight";
        default: return "attacks whatever the captain attacks";
    }
}

int IdFor(void* actor, const std::string& name) {
    auto& entry = g_ids[actor];
    if (!entry.first || entry.second != name) entry = {++g_lastId, name};  // new, or somebody else at that address
    return entry.first;
}

const char* Direction(float dx, float dy) {  // on the map: y grows southwards
    constexpr const char* kNames[] = {"east", "south-east", "south", "south-west", "west", "north-west", "north", "north-east"};
    const float turn = std::atan2(dy, dx) / 6.2831853f;
    return kNames[(int(std::floor(turn * 8 + 0.5f)) % 8 + 8) % 8];
}

// How far the captain has come and what lies near, as text for the crew. Every few seconds:
// it changes slowly, and reading it walks lists.
std::string Progress(void* pawn) {
    static double next = 0;
    static std::string text;
    const double now = talk::Now();
    if (now < next) return text;
    next = now + 5;
    text.clear();
    state::Atlas at;
    const auto world = world_map::Get();
    int32_t points = 0;
    SafeRead(Value<void*>(ue::LocalPlayerController(), off.playerState), off.skillPoints, points);
    text += std::format("Captain's level {}, {} unspent skill points.\n", Level(pawn), points);
    if (!world || !atlas::Brief(at) || !at.here) return text;
    const float km = world->regionMetres / 1000;
    auto where = [&](float x, float y) {
        const float dx = x - at.x, dy = y - at.y, d = std::sqrt(dx * dx + dy * dy) * km;
        const world_map::Region* r = world->At({x, y});
        return d < 1 ? std::string("right here") : std::format("{:.0f} km {}{}", d, Direction(dx, dy), r ? " in " + r->id : "");
    };
    if (const world_map::Region* r = world->At({at.x, at.y})) text += std::format("Region {} ({}).\n", r->id, r->name);

    // Discoveries: the nearest places not found yet.
    const std::vector<int> none;
    const std::vector<int>& found = at.found ? *at.found : none;
    struct Near {
        float d;
        const world_map::Place* place;
    };
    std::vector<Near> open;
    int done = 0;
    for (const world_map::Place& p : world->places) {
        const bool seen = std::any_of(p.zones.begin(), p.zones.end(), [&](int z) { return std::binary_search(found.begin(), found.end(), z); });
        if (seen) ++done;
        else open.push_back({std::hypot(p.at.x - at.x, p.at.y - at.y), &p});
    }
    std::sort(open.begin(), open.end(), [](const Near& a, const Near& b) { return a.d < b.d; });
    text += std::format("Discovered {} of {} places.", done, world->places.size());
    if (!open.empty()) text += " Nearest not yet discovered:";
    for (size_t i = 0; i < std::min<size_t>(4, open.size()); ++i)
        text += std::format("{} {}, {}", i ? ";" : "", open[i].place->name, where(open[i].place->at.x, open[i].place->at.y));
    text += "\n";

    std::string ships, beds, maps, marks;
    int bedCount = 0;
    for (const state::AtlasThing& t : at.things) {
        const std::string here = where(t.x, t.y);
        switch (t.kind) {
            case state::AtlasKind::Ship: ships += std::format("{}{} ({}), {}", ships.empty() ? "" : "; ", t.name, t.what, here); break;
            case state::AtlasKind::Bed:
                if (++bedCount <= 3) beds += std::format("{}{}, {}", beds.empty() ? "" : "; ", t.name, here);
                break;
            case state::AtlasKind::Treasure: maps += std::format("{}{}, {}", maps.empty() ? "" : "; ", t.name, here); break;
            case state::AtlasKind::Marker:
                if (marks.size() < 300) marks += std::format("{}\"{}\", {}", marks.empty() ? "" : "; ", t.name, here);
                break;
            default: break;
        }
    }
    text += "Ships: " + (ships.empty() ? std::string("none known") : ships) + ".\n";
    if (!beds.empty()) text += std::format("Beds ({}): {}.\n", bedCount, beds);
    text += "Treasure maps: " + (maps.empty() ? std::string("none") : maps) + ".\n";
    if (!marks.empty()) text += "The captain's map markers: " + marks + ".\n";
    return text;
}

// A stat of a character as a share of its most, or -1. 0 health, 4 food, 5 water.
float Share(const void* character, int stat) {
    void* status = Value<void*>(character, off.status);
    float now = 0, most = 0;
    if (!status || !SafeRead(status, off.current + stat * 4, now) || !SafeRead(status, off.max + stat * 4, most) || most <= 0) return -1;
    return now / most;
}

// How the captain is, and what the crew could worry about. Every few seconds, like Progress.
void Condition(talk::Scene& scene) {
    static double next = 0;
    static std::string captain;
    static std::vector<talk::Scene::Concern> worries;
    const double now = talk::Now();
    if (now >= next) {
        next = now + 5;
        captain.clear();
        worries.clear();
        const state::Player p = state::Get().player;
        if (p.valid) {
            auto share = [&](int i) { return p.max[i] > 0 ? p.current[i] / p.max[i] : 1.0f; };
            captain = std::format("Captain's health {:.0f}%, food {:.0f}%, water {:.0f}%.", share(0) * 100, share(4) * 100, share(5) * 100);
            struct {
                state::StatusState s;
                const char *what, *key;
            } const kStates[] = {
                {state::StatusState::Hypothermia, "freezing", "cold"}, {state::StatusState::Cold, "cold", "cold"},
                {state::StatusState::Hyperthermia, "overheating", "hot"}, {state::StatusState::Hot, "hot", "hot"},
                {state::StatusState::Starvation, "starving", "food"}, {state::StatusState::Dehydration, "parched", "water"},
                {state::StatusState::Encumbered, "carrying too much", "weight"}, {state::StatusState::Exhausted, "exhausted", "tired"},
                {state::StatusState::Injured, "injured", "hurt"},
            };
            std::string states;
            for (const auto& s : kStates)
                if (p.In(s.s)) {
                    states += std::format("{}{}", states.empty() ? "" : ", ", s.what);
                    if (std::none_of(worries.begin(), worries.end(), [&](const auto& w) { return w.key == std::string("captain:") + s.key; }))
                        worries.push_back({std::string("captain:") + s.key, std::string("the captain is ") + s.what});
                }
            for (int v = 0; v < 4; ++v)
                for (int level = 0; level < 2; ++level)
                    if (p.In(state::VitaminState(v, level))) {
                        const std::string what = std::format("{} on vitamin {}", level ? "low" : "very low", char('A' + v));
                        states += (states.empty() ? "" : ", ") + what;
                        worries.push_back({std::format("captain:vitamin{}", char('A' + v)), "the captain is " + what});
                    }
            if (p.wetness > 0.5f) states += states.empty() ? "soaked" : ", soaked";
            if (share(0) < 0.35f) worries.push_back({"captain:health", "the captain is badly hurt"});
            else if (share(4) < 0.2f) worries.push_back({"captain:food", "the captain hasn't eaten in a long while"});
            if (!states.empty()) captain += " The captain is " + states + ".";
            std::string effects;
            for (const state::Buff& b : p.buffs)
                if (effects.size() < 240) effects += (effects.empty() ? "" : ", ") + b.name;
            if (!effects.empty()) captain += " Effects on the captain: " + effects + ".";
        }
    }
    scene.captain = captain;
    for (const auto& w : worries) scene.concerns.push_back(w);
}

// A fight of the captain's, from the game's combat state: who was close by, how low the
// captain's health went. When it ends with foes dead and the captain alive, the crew cheer.
struct Fight {
    bool on = false;
    double begun = 0, lastSeen = 0;
    float lowest = 1;
    std::map<void*, std::pair<std::string, int>> foes;  // name and level
};
Fight g_fight;

void WatchFight(void* pawn, const std::vector<void*>& close, bool alive) {
    const state::Player p = state::Get().player;
    const double now = talk::Now();
    const bool fighting = p.valid && p.In(state::StatusState::CombatState);
    if (fighting) {
        if (!g_fight.on) g_fight = {true, now, now, 1, {}};
        g_fight.lastSeen = now;
        if (p.max[0] > 0) g_fight.lowest = std::min(g_fight.lowest, p.current[0] / p.max[0]);
        for (void* foe : close)
            if (!g_fight.foes.count(foe) && g_fight.foes.size() < 16) g_fight.foes[foe] = {NameOf(foe), Level(foe)};
        return;
    }
    if (!g_fight.on || now - g_fight.lastSeen < 4) return;  // the game's state flickers between blows
    Fight fight = std::move(g_fight);
    g_fight = {};
    if (!alive || !config::GetBool("talk:unasked", true)) return;
    std::string killed;
    int count = 0, strongest = 0;
    for (const auto& [foe, about] : fight.foes)
        if (!ue::IsLive(foe) || !Alive(foe)) {
            ++count;
            strongest = std::max(strongest, about.second);
            if (count <= 4) killed += std::format("{}{} (level {})", killed.empty() ? "" : ", ", about.first, about.second);
        }
    if (!count) return;  // fled, or it fled: nothing to cheer
    const double seconds = fight.lastSeen - fight.begun;
    const float lost = 1 - fight.lowest;
    const int mine = Level(pawn);
    const float score = lost * 4 + (strongest > mine ? float(strongest - mine) / 10 : 0) + float(count - 1) * 0.5f + (seconds > 60 ? 1.0f : 0.0f);
    const char* grade = score < 0.8f ? "trivial" : score < 1.8f ? "decent" : score < 3 ? "hard" : "desperate, nearly lost";
    log::Info("crew: fight won, {} killed, {:.0f} s, lowest health {:.0f}%, score {:.1f} ({})", count, seconds, fight.lowest * 100, score, grade);
    talk::Happened(std::format("the captain won a {} fight, {:.0f} seconds long, killing {}{}; the captain's health went down to {:.0f}%",
                               grade, seconds, killed, count > 4 ? std::format(" and {} more", count - 4) : "", fight.lowest * 100));
}

// What a recipe takes, as "16 Wood, 12 Thatch", for a sailor to say what's missing.
std::string Needs(void* item) {
    struct Requirement {  // FCraftingResourceRequirement
        float amount;
        int32_t pad0;
        void* type;
        uint8_t rest[16];
    };
    static_assert(sizeof(Requirement) == 0x20);
    ue::TArray<Requirement> reqs{};
    std::string out;
    if (!SafeRead(item, off.requirements, reqs) || !reqs.data) return out;
    for (int i = 0; i < std::clamp(reqs.num, 0, 16); ++i) {
        Requirement r{};
        if (!SafeRead(reqs.data, i * int32_t(sizeof(r)), r) || !r.type) continue;
        std::string name = ue::ObjectName(r.type);  // PrimalItemResource_Wood_BASE_C
        for (const char* cut : {"PrimalItemResource_", "_BASE_C", "_Base_C", "_C"})
            if (const size_t at = name.find(cut); at != std::string::npos) name.erase(at, std::strlen(cut));
        out += std::format("{}{:.0f} {}", out.empty() ? "" : ", ", r.amount, name);
    }
    return out;
}

// --- What's carried and what containers hold ----------------------------------------------

struct Stack {
    void* item;
    void* cls;
    uint64_t id;
    std::string name;
    int quantity;
};

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::vector<Stack> Stacks(void* inventory) {
    std::vector<Stack> out;
    ue::TArray<void*> items{};
    if (!inventory || !SafeRead(inventory, off.items, items) || !items.data) return out;
    for (int i = 0; i < std::clamp(items.num, 0, 2000); ++i) {
        void* item = nullptr;
        Stack s{};
        if (!SafeRead(items.data, i * int32_t(sizeof(void*)), item) || !item || Flag(item, "bIsEngram") ||
            Flag(item, "bHideFromInventoryDisplay") || !SafeRead(item, off.itemId, s.id) || !s.id)
            continue;
        s.item = item;
        s.cls = ue::ClassOf(item);
        s.name = ue::ReadFString(item, off.itemName, 64);
        s.quantity = std::max(1, Value<int32_t>(item, off.quantity, 1));
        if (!s.name.empty()) out.push_back(std::move(s));
    }
    return out;
}

// "40 Wood, 12 Raw Meat": stacks of a name together, in the inventory's order.
std::string Summary(const std::vector<Stack>& stacks, size_t most) {
    std::vector<std::pair<std::string, int>> totals;
    for (const Stack& s : stacks) {
        auto it = std::find_if(totals.begin(), totals.end(), [&](const auto& t) { return t.first == s.name; });
        if (it == totals.end()) totals.push_back({s.name, s.quantity});
        else it->second += s.quantity;
    }
    std::string out;
    for (const auto& [name, count] : totals) {
        std::string one = std::format("{}{} {}", out.empty() ? "" : ", ", count, name);
        if (out.size() + one.size() > most) return out + ", and more";
        out += one;
    }
    return out;
}

int Total(void* inventory, const std::string& name) {
    int n = 0;
    for (const Stack& s : Stacks(inventory)) n += s.name == name ? s.quantity : 0;
    return n;
}

// The name of the stacks meant by `wanted`: the same name, else the shortest that contains it
// ("meat" in "Raw Meat" rather than "Raw Prime Meat").
std::string Meant(const std::vector<Stack>& stacks, const std::string& wanted) {
    const std::string w = Lower(wanted);
    std::string best;
    for (const Stack& s : stacks) {
        const std::string n = Lower(s.name);
        if (n == w) return s.name;
        if (!w.empty() && n.find(w) != std::string::npos && (best.empty() || s.name.size() < best.size())) best = s.name;
    }
    return best;
}

struct Moved {
    std::string name;  // empty: nothing of the kind was there
    int moved = 0, there = 0;
};

// From the captain's bag into `box` (in) or back, `amount` of what's meant by `wanted` (0: all).
Moved Move(void* bag, void* box, const std::string& wanted, int amount, bool in) {
    Moved m;
    const std::vector<Stack> from = Stacks(in ? bag : box);
    m.name = Meant(from, wanted);
    if (m.name.empty()) return m;
    for (const Stack& s : from) m.there += s.name == m.name ? s.quantity : 0;
    void* to = in ? box : bag;
    const int before = Total(to, m.name);
    int left = amount > 0 ? std::min(amount, m.there) : m.there;
    g_reach = box;
    for (const Stack& s : from) {
        if (left <= 0) break;
        if (s.name != m.name) continue;
        const int n = std::min(left, s.quantity);
        if (Transfer(ue::LocalPlayerController(), box, s.id, n, in)) left -= n;
    }
    g_reach = nullptr;
    m.moved = std::max(0, Total(to, m.name) - before);
    return m;
}

std::string NameOfClass(void* cls) {
    void* cdo = cls ? ue::DefaultObject(cls) : nullptr;
    return cdo ? ue::ReadFString(cdo, off.itemName, 64) : std::string();
}

std::vector<void*> Fuels(void* container) {
    ue::TArray<void*> types{};
    std::vector<void*> out;
    if (!SafeRead(container, off.fuelTypes, types) || !types.data) return out;
    for (int i = 0; i < std::clamp(types.num, 0, 16); ++i) {
        void* type = nullptr;
        if (SafeRead(types.data, i * int32_t(sizeof(void*)), type) && type) out.push_back(type);
    }
    return out;
}

bool Burns(void* container, void* cls) {
    for (void* fuel : Fuels(container))
        if (ue::IsChildOf(cls, fuel)) return true;
    return false;
}

std::string Fire(void* box, bool on) {  // lights it or puts it out; says how that went
    const char* kind = Fuels(box).empty() ? "running" : "burning";
    if (!Flag(box, "bCanToggleActivation")) return "it isn't something that's lit";
    if (Flag(box, "bContainerActivated") == on) return on ? std::format("it was {} already", kind) : "it was out already";
    void* inventory = Value<void*>(box, off.boxInventory);
    if (on && !Fuels(box).empty()) {
        const std::vector<Stack> inside = Stacks(inventory);
        if (std::none_of(inside.begin(), inside.end(), [&](const Stack& s) { return Burns(box, s.cls); })) {
            std::string names;
            for (void* fuel : Fuels(box))
                if (names.size() < 80) names += (names.empty() ? "" : " or ") + NameOfClass(fuel);
            return "it won't catch without something to burn in it (" + names + ")";
        }
    }
    static int slot = -3;
    if (slot == -3) slot = ue::FindVirtualSlot(box, "PrimalStructureItemContainer", addrSetActive);
    if (slot < 0 || !CallSlot(box, slot, on)) return on ? "it won't light" : "it won't go out";
    if (Flag(box, "bContainerActivated") != on) return on ? "it won't catch" : "it won't go out";
    ue::WriteBoolProperty(box, "bLastToggleActivated", on);  // as the game's own switch leaves it
    return on ? std::format("it's {} now", kind) : "it's out now";
}

// Containers near the captain, numbered the same while the game runs.
struct Box {
    void* actor;
    int id;
};
std::vector<Box> g_boxes;
std::map<void*, int> g_boxIds;
int g_lastBox = 0;

std::string Containers(void* world, void* pawn, const Vec3& me) {
    struct Nearby {
        void* actor;
        float d;
    };
    std::vector<Nearby> nearby;
    const int team = Value<int32_t>(pawn, off.team);
    for (void* actor : PawnsAround(world, me, kReach, kStructures)) {
        Vec3 at;
        if (!ue::IsA(actor, "PrimalStructureItemContainer") || Value<int32_t>(actor, off.team) != team || !Where(actor, at) ||
            !Value<void*>(actor, off.boxInventory))
            continue;
        nearby.push_back({actor, std::sqrt((at.x - me.x) * (at.x - me.x) + (at.y - me.y) * (at.y - me.y) + (at.z - me.z) * (at.z - me.z))});
    }
    std::sort(nearby.begin(), nearby.end(), [](const Nearby& a, const Nearby& b) { return a.d < b.d; });
    g_boxes.clear();
    std::string out;
    for (size_t i = 0; i < std::min<size_t>(nearby.size(), 8); ++i) {
        void* actor = nearby[i].actor;
        int& id = g_boxIds[actor];
        if (!id) id = ++g_lastBox;
        g_boxes.push_back({actor, id});
        std::string name = ue::ReadFString(actor, off.boxName, 64);
        if (name.empty()) name = ue::ReadFString(actor, off.seatName, 64);
        std::string line = std::format("{}: {}, {:.0f} m away", id, name.empty() ? "Container" : name, nearby[i].d / 100);
        if (Flag(actor, "bCanToggleActivation")) {
            const bool fuel = !Fuels(actor).empty();
            line += Flag(actor, "bContainerActivated") ? (fuel ? ", burning" : ", running") : (fuel ? ", not lit" : ", not running");
            std::string names;
            for (void* f : Fuels(actor))
                if (names.size() < 60) names += (names.empty() ? "" : ", ") + NameOfClass(f);
            if (!names.empty()) line += " (burns " + names + ")";
        }
        const std::string holds = Summary(Stacks(Value<void*>(actor, off.boxInventory)), 220);
        out += line + (holds.empty() ? ", empty\n" : ", holds " + holds + "\n");
    }
    return out;
}

talk::Outcome UseContainer(void* pawn, const talk::Order& order) {
    const auto box = std::find_if(g_boxes.begin(), g_boxes.end(), [&](const Box& b) { return b.id == order.container; });
    if (box == g_boxes.end() || !ue::IsLive(box->actor)) return {false, "That container isn't near the captain."};
    void* inventory = Value<void*>(box->actor, off.boxInventory);
    void* bag = Value<void*>(pawn, off.inventory);
    if (!inventory || !bag) return {false, "It can't be opened."};
    std::string done, failed;
    auto note = [](std::string& to, const std::string& what) { to += (to.empty() ? "" : "; ") + what; };
    for (const auto& [put, in] : {std::pair{&order.put, true}, std::pair{&order.take, false}})
        for (const talk::Order::Move& m : *put) {
            const Moved r = Move(bag, inventory, m.item, m.amount, in);
            const char* where = in ? "the captain doesn't carry" : "it holds no";
            if (r.name.empty()) note(failed, std::format("{} {}", where, m.item));
            else if (!r.moved) note(failed, std::format("{} wouldn't go {}", r.name, in ? "in" : "into the captain's bag"));
            else note(done, std::format("{} {} {} {}", in ? "put" : "took", r.moved, r.name, in ? "in" : "out"));
            if (r.moved && m.amount > r.moved) note(failed, std::format("there were only {} {}", r.there, r.name));
        }
    std::string fire;
    if (order.fire == "light" || order.fire == "put_out") fire = Fire(box->actor, order.fire == "light");
    log::Info("crew: {} at {}: {} | {} | {}", ue::ObjectName(box->actor), order.container, done, failed, fire);
    std::string text = done.empty() ? "Nothing was moved" : "Done: " + done;
    if (!failed.empty()) text += ". Not done: " + failed;
    if (!fire.empty()) text += ". The fire: " + fire;
    const bool ok = failed.empty() && (fire.empty() || fire.find("now") != std::string::npos || fire.find("already") != std::string::npos);
    return {ok && (!done.empty() || !fire.empty()), text + "."};
}

// A campfire beside the sailor, paid for from the captain's bag as if the captain had made one,
// with wood (else whatever it burns) put in and lit.
talk::Outcome MakeFire(void* pawn, void* sailor) {
    static void* item = nullptr;
    static void* structure = nullptr;
    if (!item) item = LoadItemClass(L"/Game/Atlas/Structures/Containers/Campfire/PrimalItemStructure_Campfire.PrimalItemStructure_Campfire_C");
    if (!structure) structure = camps::LoadActorClass(L"/Game/Atlas/Structures/Containers/Campfire/StructureBP_Campfire.StructureBP_Campfire_C");
    void* recipe = item ? ue::DefaultObject(item) : nullptr;
    void* bag = Value<void*>(pawn, off.inventory);
    if (!recipe || !structure || !bag) return {false, "There's nothing to build a fire with here."};
    if (RaftOf(pawn) || RaftOf(sailor)) return {false, "No fires on a ship's deck."};
    const int has = Recipe(recipe, bag, false);
    if (has < 0) return {false, "The fire won't come together."};
    if (has == 0) return {false, "The captain doesn't carry enough for a fire. It takes " + Needs(recipe) + "."};

    Vec3 at, me;
    if (!Where(sailor, at) || !Where(pawn, me)) return {false, "The sailor can't be found."};
    float dx = me.x - at.x, dy = me.y - at.y;  // between the sailor and the captain, a step from the sailor
    const float d = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
    const float step = std::min(150.0f, d / 2);
    const float from[3] = {at.x + dx / d * step, at.y + dy / d * step, at.z + 50};
    float ground[3];
    if (!camps::GroundAt(ue::World(), from, ground)) return {false, "There's no dry ground for a fire here."};
    void* fire = camps::SpawnActorAt(ue::World(), structure, ground, std::atan2(dy, dx) * 57.29578f);
    if (!fire) return {false, "The fire won't come together."};
    // Whose it is: the captain's team and the captain's own, as if placed by hand.
    Put(fire, off.team, Value<int32_t>(pawn, off.team));
    Put(fire, off.ownerId, int32_t(Value<uint64_t>(ue::LocalPlayerController(), off.linkedId)));
    Recipe(recipe, bag, true);
    log::Info("crew: {} built a campfire ({})", ue::ObjectName(sailor), ue::ObjectName(fire));

    // Fuel: wood burns longest, thatch shortest.
    void* inside = Value<void*>(fire, off.boxInventory);
    std::string fuel;
    int rank = INT_MAX;
    for (const Stack& s : Stacks(bag)) {
        if (!Burns(fire, s.cls)) continue;
        const std::string n = Lower(s.name);
        const int r = n.find("wood") != std::string::npos ? 0 : n.find("thatch") != std::string::npos ? 2 : 1;
        if (r < rank) rank = r, fuel = s.name;
    }
    if (fuel.empty() || !inside) return {true, "A campfire stands beside them, but the captain has nothing left that burns, so it isn't lit."};
    const Moved m = Move(bag, inside, fuel, rank == 0 ? 20 : 30, true);
    const std::string lit = Fire(fire, true);
    log::Info("crew: campfire fed {} {}: {}", m.moved, m.name, lit);
    if (!m.moved) return {true, "A campfire stands beside them, but the fuel wouldn't go in, so it isn't lit."};
    return {true, std::format("A campfire stands beside them with {} {} from the captain's bag in it; {}.", m.moved, m.name, lit)};
}

// --- Follow distance -----------------------------------------------------------------------

// APrimalDinoCharacter::FollowStoppingDistance steps, nearest first (their multipliers 0.25,
// 0.6, 1, 2 and 3.5: GetAIFollowStoppingDistanceMultiplier's table).
constexpr uint8_t kCloseness[] = {4, 3, 0, 1, 2};
constexpr const char* kClosenessWords[] = {"at the captain's heels", "close behind", "a few paces behind", "well behind", "far behind"};

int Closeness(const void* sailor) {
    const uint8_t step = Value<uint8_t>(sailor, off.followDistance);
    for (int i = 0; i < 5; ++i)
        if (kCloseness[i] == step) return i;
    return 2;
}

talk::Outcome Distance(const talk::Order& order) {
    const bool closer = order.what == "come_closer";
    std::string moved, stuck;
    for (int id : order.who) {
        const auto known = std::find_if(g_crew.begin(), g_crew.end(), [id](const Known& k) { return k.id == id; });
        if (known == g_crew.end() || !ue::IsLive(known->actor)) continue;
        const int now = Closeness(known->actor), next = now + (closer ? -1 : 1);
        const std::string name = NameOf(known->actor);
        if (next < 0 || next > 4) {
            stuck += std::format("{}{} is already as {} as they go ({})", stuck.empty() ? "" : "; ", name, closer ? "close" : "far back", kClosenessWords[now]);
            continue;
        }
        Put(known->actor, off.followDistance, kCloseness[next]);
        moved += std::format("{}{} now walks {}", moved.empty() ? "" : "; ", name, kClosenessWords[next]);
    }
    if (moved.empty() && stuck.empty()) return {false, "Those sailors aren't here."};
    return {!moved.empty(), (moved.empty() ? stuck : stuck.empty() ? moved : moved + "; " + stuck) + "."};
}

// --- Gathering trips -------------------------------------------------------------------------

// What grows or lies around `at`: the game's plants and rocks are instances of foliage meshes,
// each kind with a harvesting component that says what it gives. Walks every object once, so
// only when a sailor is sent off.
std::map<void*, float> Growing(const Vec3& at, float radius) {
    struct Bounds {
        Vec3 origin, extent;
        float sphere;
    };
    struct Entry {  // FHarvestResourceEntry
        uint8_t head[0xC];
        float weight;
        uint8_t pad[8];
        void* item;
        uint8_t rest[0x58];
    };
    static_assert(sizeof(Entry) == 0x78);
    std::map<void*, float> out;
    std::map<void*, bool> foliage, harvests;  // by class
    const int32_t count = ue::ObjectCount();
    for (int32_t i = 0; i < count; ++i) {
        void* object = ue::ObjectAt(i);
        void* cls = object ? ue::ClassOf(object) : nullptr;
        if (!cls) continue;
        auto f = foliage.find(cls);
        if (f == foliage.end()) f = foliage.emplace(cls, ue::IsA(object, "InstancedStaticMeshComponent")).first;
        if (!f->second) continue;
        void* attached = Value<void*>(object, off.attached);
        if (!attached) continue;
        auto h = harvests.find(attached);
        if (h == harvests.end()) h = harvests.emplace(attached, ue::IsA(ue::DefaultObject(attached), "PrimalHarvestingComponent")).first;
        if (!h->second) continue;
        Bounds b{};
        if (!SafeRead(object, off.bounds, b) || b.sphere <= 0) continue;
        const float dx = b.origin.x - at.x, dy = b.origin.y - at.y, dz = b.origin.z - at.z;
        if (dx * dx + dy * dy + dz * dz > (radius + b.sphere) * (radius + b.sphere)) continue;
        Vec3 base{};
        void* root = object;  // instances are relative to the component
        SafeRead(root, off.componentToWorld + 16, base);
        ue::TArray<uint8_t> instances{};
        if (!SafeRead(object, off.instances, instances) || !instances.data) continue;
        int close = 0;
        for (int k = 0; k < std::min(instances.num, 50000); ++k) {
            float t[3];
            if (!SafeRead(instances.data, k * 0x40 + 48, t)) break;
            const float ix = base.x + t[0] - at.x, iy = base.y + t[1] - at.y;
            close += ix * ix + iy * iy < radius * radius;
        }
        if (!close) continue;
        void* cdo = ue::DefaultObject(attached);
        for (const int32_t list : {off.harvest, off.baseHarvest}) {
            ue::TArray<Entry> entries{};
            if (!SafeRead(cdo, list, entries) || !entries.data) continue;
            for (int k = 0; k < std::clamp(entries.num, 0, 16); ++k) {
                Entry e{};
                if (SafeRead(entries.data, k * int32_t(sizeof(Entry)), e) && e.item) out[e.item] += close * std::max(e.weight, 0.01f);
            }
        }
    }
    return out;
}

struct Trip {
    void* actor;
    std::string name;
    Vec3 at;
    double back;
    bool following;
    std::string what;
    std::vector<std::pair<void*, int>> haul;
};
std::vector<Trip> g_trips;
void* g_tripWorld = nullptr;

bool Away(const void* actor) {
    return std::any_of(g_trips.begin(), g_trips.end(), [&](const Trip& t) { return t.actor == actor; });
}

bool Hide(void* actor, bool hidden) {
    static int slot = -3;
    if (slot == -3) slot = ue::FindVirtualSlot(actor, "Actor", addrHide);
    return slot >= 0 && CallSlot(actor, slot, hidden) && Collide(actor, !hidden);
}

talk::Outcome Gather(void* pawn, void* sailor, const std::string& what) {
    Vec3 at;
    if (!Where(sailor, at)) return {false, "The sailor can't be found."};
    if (RaftOf(sailor)) return {false, "There's nothing to gather on a ship; they'd have to be ashore."};
    const std::map<void*, float> growing = Growing(at, 6000);
    if (growing.empty()) return {false, "Nothing grows around here to gather."};
    // What's asked for: words of three letters and more, plurals cut ("berries" finds "Berry").
    std::vector<std::string> words;
    std::string w;
    for (char c : Lower(what) + " ") {
        if (std::isalpha(static_cast<unsigned char>(c))) w += c;
        else if (!w.empty()) {
            if (w.size() > 4 && w.ends_with("ies")) w.resize(w.size() - 3);
            else if (w.size() > 3 && w.back() == 's') w.pop_back();
            if (w.size() >= 3 && w != "any" && w != "anything" && w != "everything" && w != "whatever" && w != "some" && w != "the" && w != "and")
                words.push_back(w);
            w.clear();
        }
    }
    std::vector<std::pair<float, void*>> kinds;
    std::string there;
    for (const auto& [cls, weight] : growing) {
        const std::string name = NameOfClass(cls);
        if (name.empty()) continue;
        const std::string all = Lower(name + " " + ue::ObjectName(cls));
        if (there.size() < 300) there += (there.empty() ? "" : ", ") + name;
        if (words.empty() || std::any_of(words.begin(), words.end(), [&](const std::string& x) { return all.find(x) != std::string::npos; }))
            kinds.push_back({weight, cls});
    }
    if (kinds.empty()) return {false, "None of that grows around here. There is: " + there + "."};
    std::sort(kinds.begin(), kinds.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    kinds.resize(std::min<size_t>(kinds.size(), 3));
    float sum = 0;
    for (const auto& k : kinds) sum += k.first;
    Trip trip{sailor, NameOf(sailor), at, ue::WorldTime() + kTripSeconds, ue::ReadWeakObject(sailor, off.following) == pawn, what, {}};
    std::string list;
    for (const auto& [weight, cls] : kinds) {
        trip.haul.push_back({cls, std::max(5, int(kHaul * weight / sum))});
        list += (list.empty() ? "" : ", ") + NameOfClass(cls);
    }
    if (trip.following) Tell(pawn, sailor, kStopFollowing, nullptr);
    if (!Hide(sailor, true)) {
        if (trip.following) Tell(pawn, sailor, kFollowMe, nullptr);
        return {false, "They can't get away just now."};
    }
    log::Info("crew: {} off gathering {} ({})", ue::ObjectName(sailor), what, list);
    g_trips.push_back(std::move(trip));
    return {true, std::format("They head off to gather {} and will be back in a few minutes.", list)};
}

// Brings sailors back from their trips: when the time is up and the captain is near where they left.
void Trips() {
    if (ue::World() != g_tripWorld) g_trips.clear(), g_tripWorld = ue::World();
    if (g_trips.empty()) return;
    void* pawn = ue::LocalPawn();
    Vec3 me;
    const bool here = pawn && Where(pawn, me) && Alive(pawn) && Value<uint8_t>(pawn, off.role) == kAuthority;
    const double now = ue::WorldTime();
    for (auto it = g_trips.begin(); it != g_trips.end();) {
        Trip& t = *it;
        if (!ue::IsLive(t.actor) || !Alive(t.actor)) {
            it = g_trips.erase(it);
            continue;
        }
        const float dx = me.x - t.at.x, dy = me.y - t.at.y;
        if (now < t.back || !here || dx * dx + dy * dy > kEarshot * kEarshot) {
            ++it;
            continue;
        }
        Hide(t.actor, false);
        if (t.following) Tell(pawn, t.actor, kFollowMe, nullptr);
        void* bag = Value<void*>(pawn, off.inventory);
        std::string got;
        for (const auto& [cls, amount] : t.haul) {
            const int most = std::max(1, Value<int32_t>(ue::DefaultObject(cls), off.maxQuantity, 100));
            int given = 0;
            for (int left = amount; left > 0 && bag;) {
                const int n = std::min(left, most);
                if (!AddItems(cls, bag, n)) break;
                left -= n, given += n;
            }
            if (given) got += std::format("{}{} {}", got.empty() ? "" : ", ", given, NameOfClass(cls));
        }
        log::Info("crew: {} back from gathering: {}", ue::ObjectName(t.actor), got);
        talk::Happened(got.empty() ? std::format("{} came back from gathering {}, empty-handed: the captain's bag was full", t.name, t.what)
                                   : std::format("{} came back from gathering {} and put {} in the captain's bag", t.name, t.what, got));
        it = g_trips.erase(it);
    }
}

std::string AwayText() {
    std::string out;
    const double now = ue::WorldTime();
    for (const Trip& t : g_trips) {
        const double left = t.back - now;
        out += std::format("{}{} (gathering {}, {})", out.empty() ? "" : "; ", t.name, t.what,
                           left > 60 ? "back in a few minutes" : left > 0 ? "back any moment" : "back once the captain is near where they left");
    }
    return out;
}

// --- Stations ---------------------------------------------------------------------------------

std::vector<Box> g_stations;

std::string Stations(void* world, void* pawn, const Vec3& me) {
    struct Nearby {
        void* actor;
        float d;
    };
    std::vector<Nearby> nearby;
    const int team = Value<int32_t>(pawn, off.team);
    for (void* actor : PawnsAround(world, me, 3000, kStructures)) {
        Vec3 at;
        if (!ue::IsA(actor, "PrimalStructureSeating") || ue::IsA(actor, "PrimalStructureBed") || Value<int32_t>(actor, off.team) != team ||
            Value<int32_t>(actor, off.seats) < 1 || !Where(actor, at))
            continue;
        nearby.push_back({actor, std::sqrt((at.x - me.x) * (at.x - me.x) + (at.y - me.y) * (at.y - me.y) + (at.z - me.z) * (at.z - me.z))});
    }
    std::sort(nearby.begin(), nearby.end(), [](const Nearby& a, const Nearby& b) { return a.d < b.d; });
    g_stations.clear();
    // Where on the ship: along the raft's forward (x) and right (y) axes, from its rotation.
    struct Quat {
        float x, y, z, w;
    } q{};
    Vec3 ship{};
    void* raft = RaftOf(pawn);
    void* root = raft ? Value<void*>(raft, off.root) : nullptr;
    const bool aboard = root && SafeRead(root, off.componentToWorld, q) && Where(raft, ship);
    const Vec3 fwd{1 - 2 * (q.y * q.y + q.z * q.z), 2 * (q.x * q.y + q.w * q.z), 0};
    const Vec3 right{2 * (q.x * q.y - q.w * q.z), 1 - 2 * (q.x * q.x + q.z * q.z), 0};
    auto onShip = [&](void* actor) -> std::string {
        Vec3 at;
        if (!aboard || !Where(actor, at)) return "";
        const float dx = at.x - ship.x, dy = at.y - ship.y;
        const float along = dx * fwd.x + dy * fwd.y, side = dx * right.x + dy * right.y;
        std::string w = along > 250 ? "toward the bow" : along < -250 ? "toward the stern" : "amidships";
        if (side > 120) w += ", starboard";
        else if (side < -120) w += ", port";
        return ", " + w;
    };
    std::string out;
    for (size_t i = 0; i < std::min<size_t>(nearby.size(), 14); ++i) {
        void* actor = nearby[i].actor;
        int& id = g_boxIds[actor];
        if (!id) id = ++g_lastBox;
        g_stations.push_back({actor, id});
        const std::string name = ue::ReadFString(actor, off.seatName, 64);
        std::string who;
        ue::TArray<uint8_t> per{};
        if (SafeRead(actor, off.perSeat, per))
            for (int k = 0; k < std::clamp(per.num, 0, 8); ++k)
                if (void* c = ue::ReadWeakObject(per.data, k * 8); c && ue::IsA(c, "PrimalCharacter")) who += (who.empty() ? "" : " and ") + NameOf(c);
        out += std::format("{}: {}{}, {:.0f} m away, {}\n", id, name.empty() ? "Station" : name, onShip(actor), nearby[i].d / 100,
                           who.empty() ? "unmanned" : "manned by " + who);
    }
    return out;
}

talk::Outcome ManStation(void* sailor, int stationId) {
    const auto it = std::find_if(g_stations.begin(), g_stations.end(), [&](const Box& b) { return b.id == stationId; });
    if (it == g_stations.end() || !ue::IsLive(it->actor)) return {false, "That station isn't near the captain."};
    void* seat = ue::ReadWeakObject(sailor, off.seat);
    if (seat == it->actor) return {true, "They're at that station already."};
    if (seat && ue::IsA(seat, "PrimalStructureSeating")) {
        static int slot = -3;
        if (slot == -3) slot = ue::FindVirtualSlot(seat, "PrimalStructureSeating", addrRelease);
        CallWith(seat, slot, addrRelease, sailor);
    }
    if (!Arrive(it->actor, sailor)) return {false, "They can't get to it."};
    if (ue::ReadWeakObject(sailor, off.seat) != it->actor) return {false, "The station won't take them: it's manned already, or not one a sailor can work."};
    log::Info("crew: {} mans {}", ue::ObjectName(sailor), ue::ObjectName(it->actor));
    return {true, "They're at the " + ue::ReadFString(it->actor, off.seatName, 64) + " now."};
}

talk::Outcome LeaveStation(const talk::Order& order) {
    std::string left, idle;
    for (int id : order.who) {
        const auto known = std::find_if(g_crew.begin(), g_crew.end(), [id](const Known& k) { return k.id == id; });
        if (known == g_crew.end() || !ue::IsLive(known->actor)) continue;
        void* seat = ue::ReadWeakObject(known->actor, off.seat);
        const std::string name = NameOf(known->actor);
        if (!seat || !ue::IsA(seat, "PrimalStructureSeating")) {
            idle += (idle.empty() ? "" : ", ") + name;
            continue;
        }
        static int slot = -3;
        if (slot == -3) slot = ue::FindVirtualSlot(seat, "PrimalStructureSeating", addrRelease);
        CallWith(seat, slot, addrRelease, known->actor);
        if (ue::ReadWeakObject(known->actor, off.seat) == seat) idle += (idle.empty() ? "" : ", ") + name + " (couldn't get loose)";
        else left += (left.empty() ? "" : ", ") + name;
    }
    if (left.empty()) return {false, idle.empty() ? "Those sailors aren't here." : idle + ": not at a station."};
    log::Info("crew: left their stations: {}", left);
    return {true, left + " left their station and stand by" + (idle.empty() ? "." : "; " + idle + " weren't at one.")};
}

void LookAround() {
    talk::Scene scene;
    g_crew.clear();
    g_target = nullptr;
    void *world = ue::World(), *pawn = ue::LocalPawn(), *controller = ue::LocalPlayerController();
    if (world != g_world) g_ids.clear(), g_world = world;
    Vec3 me, look;
    // Elsewhere B and Enter are for other players, and nobody here to talk to.
    if (!world || !pawn || !ue::IsA(pawn, "ShooterCharacter") || !Where(pawn, me) || !SafeRead(controller, off.controlRotation, look) ||
        Value<uint8_t>(pawn, off.role) != kAuthority || !Alive(pawn)) {
        g_fight = {};  // a fight that ends in death, or elsewhere, is nothing to cheer about
        return talk::SetScene({});
    }
    scene.ready = true;

    const float yaw = look.y / 57.29578f, pitch = look.x / 57.29578f;
    const Vec3 forward{std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
    const int team = Value<int32_t>(pawn, off.team);
    struct Seen {
        void* actor;
        float distance;
        float off;  // cosine of the angle to where the player looks
        float pan;
        bool crew;
    };
    std::vector<Seen> seen;
    for (void* actor : PawnsAround(world, me, kSight)) {
        Vec3 at;
        if (actor == pawn || !ue::IsA(actor, "PrimalCharacter") || ue::IsA(actor, "PrimalRaft") || !Where(actor, at) || !Alive(actor)) continue;
        const Vec3 d{at.x - me.x, at.y - me.y, at.z - me.z};
        const float distance = std::max(1.0f, std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z));
        const float flat = std::max(1.0f, std::sqrt(d.x * d.x + d.y * d.y));
        const bool crew = Value<int32_t>(actor, off.team) == team;
        if (crew && (!ue::IsA(actor, "HumanDinoCharacter") || distance > kEarshot || Away(actor))) continue;
        seen.push_back({actor, distance, (d.x * forward.x + d.y * forward.y + d.z * forward.z) / distance,
                        (-d.x * std::sin(yaw) + d.y * std::cos(yaw)) / flat, crew});
    }
    std::sort(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) { return a.distance < b.distance; });
    std::vector<void*> close;  // possible foes
    for (const Seen& s : seen)
        if (!s.crew && s.distance < 3000) close.push_back(s.actor);
    WatchFight(pawn, close, true);

    float bestCrew = 0.96f, bestTarget = 0.985f;  // within 16 and 10 degrees
    for (const Seen& s : seen) {
        if (!s.crew) {
            if (s.off <= bestTarget) continue;
            bestTarget = s.off;
            g_target = s.actor;
            const int level = Level(s.actor);
            scene.target = level > 0 ? std::format("{} (level {}), {:.0f} m away", NameOf(s.actor), level, s.distance / 100)
                                     : std::format("{}, {:.0f} m away", NameOf(s.actor), s.distance / 100);
            continue;
        }
        if (scene.crew.size() >= kMostCrew) continue;
        talk::Sailor sailor;
        sailor.name = NameOf(s.actor);
        sailor.id = IdFor(s.actor, sailor.name);
        sailor.female = ue::ClassName(s.actor).find("Female") != std::string::npos || Flag(s.actor, "bIsFemale");
        sailor.level = Level(s.actor);
        sailor.distance = s.distance / 100;
        sailor.pan = s.pan;
        sailor.stance = Stance(Value<int32_t>(s.actor, off.aggression));
        void* seat = ue::ReadWeakObject(s.actor, off.seat);
        if (seat && ue::IsA(seat, "PrimalStructureSeating"))
            sailor.doing = "stationed at: " + ue::ReadFString(seat, off.seatName, 64);
        else
            sailor.doing = ue::ReadWeakObject(s.actor, off.following) == pawn ? std::string("following the captain, ") + kClosenessWords[Closeness(s.actor)]
                                                                               : std::string("standing by");
        if (Flag(s.actor, "bNeedsGoldPayment")) {
            sailor.doing += ", hasn't been paid";
            scene.concerns.push_back({std::format("{}:pay", sailor.id), sailor.name + " hasn't been paid"});
        }
        if (const float health = Share(s.actor, 0); health >= 0 && health < 0.5f) {
            sailor.doing += ", wounded";
            scene.concerns.push_back({std::format("{}:hurt", sailor.id), sailor.name + " is wounded"});
        }
        if (const float food = Share(s.actor, 4); food >= 0 && food < 0.25f) {
            sailor.doing += ", hungry";
            scene.concerns.push_back({std::format("{}:food", sailor.id), sailor.name + " is hungry"});
        }
        if (s.off > bestCrew) bestCrew = s.off, scene.facing = sailor.id;
        g_crew.push_back({s.actor, sailor.id});
        scene.crew.push_back(std::move(sailor));
    }

    scene.progress = Progress(pawn);
    Condition(scene);
    static double nextStock = 0;
    static std::string bag, containers, stations;
    if (talk::Now() >= nextStock || g_boxes.empty() != containers.empty()) {
        nextStock = talk::Now() + 2;
        bag = Summary(Stacks(Value<void*>(pawn, off.inventory)), 900);
        containers = Containers(world, pawn, me);
        stations = Stations(world, pawn, me);
    }
    scene.stations = stations;
    scene.bag = bag;
    scene.containers = containers;
    scene.away = AwayText();
    if (!config::GetBool("talk:unasked", true)) scene.concerns.clear();
    if (void* raft = RaftOf(pawn); raft && ue::IsLive(raft))
        scene.where = std::format("aboard the {}, with {} manned sails", NameOf(raft), Count(fnMannedSails, raft));
    else
        scene.where = "not aboard a ship";
    talk::SetScene(std::move(scene));
}

talk::Outcome CarryOut(const talk::Order& order) {
    void* pawn = ue::LocalPawn();
    if (!pawn || Value<uint8_t>(pawn, off.role) != kAuthority) return {false, "The captain isn't there."};

    if (order.what == "open_sails" || order.what == "close_sails") {
        void* raft = RaftOf(pawn);
        if (!raft) return {false, "The captain isn't aboard a ship."};
        const int manned = Count(fnMannedSails, raft);
        if (manned < 1) return {false, "No sailor is stationed at a sail."};
        const bool open = order.what == "open_sails";
        if (!Sails(raft, open) || Value<float>(raft, off.throttle, -1) != (open ? 1.0f : 0.0f))
            return {false, "The sails don't move."};
        log::Info("crew: sails {}, {} manned", open ? "opened" : "closed", manned);
        return {true, std::format("{} manned sails are being {}.", manned, open ? "opened" : "closed")};
    }

    if (order.what == "leave_station") return LeaveStation(order);
    if (order.what == "make_fire" || order.what == "gather" || order.what == "use_container" || order.what == "man_station") {
        const int id = order.who.empty() ? 0 : order.who.front();
        const auto known = std::find_if(g_crew.begin(), g_crew.end(), [id](const Known& k) { return k.id == id; });
        if (known == g_crew.end() || !ue::IsLive(known->actor) || Away(known->actor)) return {false, "That sailor isn't here."};
        if (order.what == "gather") return Gather(pawn, known->actor, order.gather);
        if (order.what == "man_station") return ManStation(known->actor, order.container);
        if (order.what == "use_container") {
            if (!origAllowViewing) return {false, "They can't get at containers."};
            return UseContainer(pawn, order);
        }
        return MakeFire(pawn, known->actor);
    }
    if (order.what == "come_closer" || order.what == "keep_distance") return Distance(order);

    uint8_t code = kFollowMe;
    if (order.what == "stay") code = kStopFollowing;
    if (order.what == "peaceful") code = kPassive;
    if (order.what == "defend") code = kNeutral;
    if (order.what == "attack_on_sight") code = kAggressive;
    void* target = nullptr;
    if (order.what == "attack_target") {
        code = kAttackTarget;
        target = g_target;
        if (!target || !ue::IsLive(target) || !Alive(target)) return {false, "There's nothing to attack in the captain's sight."};
    }
    int did = 0, didnt = 0;
    for (int id : order.who) {
        const auto known = std::find_if(g_crew.begin(), g_crew.end(), [id](const Known& k) { return k.id == id; });
        if (known == g_crew.end() || !ue::IsLive(known->actor) || !Alive(known->actor) || !Tell(pawn, known->actor, code, target)) {
            ++didnt;
            continue;
        }
        // The order alone only makes them attack what the captain attacks. Where to begin, the
        // game's own call tells their AI right after it, as here.
        void* ai = Value<void*>(known->actor, off.controller);
        if (code == kAttackTarget && ai && ue::IsLive(ai)) {
            PointAt(ai, off.forcedTarget, target);
            if (const int32_t team = Value<int32_t>(target, off.team); team > 50000) {  // a tribe's or player's: all of them
                Put(ai, off.forcedTeam, team);
                Put(ai, off.forcedTeamTime, Value<double>(ue::World(), off.worldTime));
            }
        }
        // The game says nothing when a sailor won't do it, so look whether they do.
        bool obeys = true;
        void* leader = ue::ReadWeakObject(known->actor, off.following);
        const int aggression = Value<int32_t>(known->actor, off.aggression);
        if (code == kFollowMe) obeys = leader == pawn;
        if (code == kStopFollowing) obeys = leader != pawn;
        if (code <= kAggressive) obeys = aggression == code;
        if (code == kAttackTarget) obeys = ai && ue::ReadWeakObject(ai, off.forcedTarget) == target;
        log::Info("crew: {} {}: following {}, stance {}", ue::ObjectName(known->actor), order.what, leader == pawn, aggression);
        ++(obeys ? did : didnt);
    }
    if (!did) return {false, "The game didn't let them do it."};
    return {didnt == 0, didnt ? std::format("{} do it, {} can't.", did, didnt) : std::string("Done.")};
}

// On the talk thread.
talk::Outcome Send(const talk::Order& order) {
    auto errand = std::make_shared<Errand>();
    errand->order = order;
    std::unique_lock lock(g_mutex);
    g_errands.push_back(errand);
    if (g_answered.wait_for(lock, kPatience, [&] { return errand->done; })) return errand->outcome;
    errand->given_up = true;  // not to be carried out later, when nobody expects it
    return {false, "Nobody got around to it."};
}

void RunErrands() {
    std::vector<std::shared_ptr<Errand>> errands;
    {
        std::lock_guard lock(g_mutex);
        errands.swap(g_errands);
        std::erase_if(errands, [](const auto& e) { return e->given_up; });
    }
    for (const auto& e : errands) {
        talk::Outcome outcome = CarryOut(e->order);
        std::lock_guard lock(g_mutex);
        e->outcome = std::move(outcome);
        e->done = true;
    }
    if (!errands.empty()) {
        g_answered.notify_all();
        g_next = 0;  // the crew does something else now
    }
}

}  // namespace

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
        {"APrimalCharacter", "DescriptiveName", &off.name},
        {"APrimalCharacter", "SeatingStructure", &off.seat},
        {"APrimalDinoCharacter", "TamedName", &off.tamedName},
        {"APrimalDinoCharacter", "TamedFollowTarget", &off.following},
        {"APrimalDinoCharacter", "TamedAggressionLevel", &off.aggression},
        {"APrimalTargetableActor", "DescriptiveName", &off.seatName},
        {"APawn", "Controller", &off.controller},
        {"APrimalDinoAIController", "ForcedAttackTarget", &off.forcedTarget},
        {"APrimalDinoAIController", "ForcedAttackEnemyTeam", &off.forcedTeam},
        {"APrimalDinoAIController", "LastForcedAttackEnemyTeamTime", &off.forcedTeamTime},
        {"APrimalRaft", "ThrottleRatio_Target", &off.throttle},
        {"UObjectBase", "InternalIndex", &off.index},
        {"UWorld", "TimeSeconds", &off.worldTime},
        {"AController", "PlayerState", &off.playerState},
        {"AShooterPlayerState", "FreeEngramPoints", &off.skillPoints},
        {"APrimalCharacter", "MyCharacterStatusComponent", &off.status},
        {"UPrimalCharacterStatusComponent", "CurrentStatusValues", &off.current},
        {"UPrimalCharacterStatusComponent", "MaxStatusValues", &off.max},
        {"APrimalCharacter", "MyInventoryComponent", &off.inventory},
        {"APrimalStructure", "OwningPlayerID", &off.ownerId},
        {"APrimalStructure", "OwningPlayerName", &off.ownerName},
        {"AShooterPlayerController", "LinkedPlayerID", &off.linkedId},
        {"UPrimalItem", "BaseCraftingResourceRequirements", &off.requirements},
        {"APrimalStructureItemContainer", "MyInventoryComponent", &off.boxInventory},
        {"APrimalStructureItemContainer", "ActiveRequiresFuelItems", &off.fuelTypes},
        {"APrimalStructureItemContainer", "BoxName", &off.boxName},
        {"UPrimalInventoryComponent", "InventoryItems", &off.items},
        {"UPrimalItem", "ItemQuantity", &off.quantity},
        {"UPrimalItem", "MaxItemQuantity", &off.maxQuantity},
        {"UPrimalItem", "DescriptiveNameBase", &off.itemName},
        {"UPrimalItem", "ItemID", &off.itemId},
        {"APrimalDinoCharacter", "FollowStoppingDistance", &off.followDistance},
        {"APrimalStructureSeating", "NumSeats", &off.seats},
        {"APrimalStructureSeating", "CharacterPerSeat", &off.perSeat},
        {"USceneComponent", "Bounds", &off.bounds},
        {"UInstancedStaticMeshComponent", "AttachedComponentClass", &off.attached},
        {"UInstancedStaticMeshComponent", "PerInstanceSMData", &off.instances},
        {"UPrimalHarvestingComponent", "HarvestResourceEntries", &off.harvest},
        {"UPrimalHarvestingComponent", "BaseHarvestResourceEntries", &off.baseHarvest},
    };
    bool ok = true;
    for (const auto& f : fields)
        if ((*f.out = pdb::Offset(f.type, f.field)) < 0) log::Error("crew: {}::{} not found", f.type, f.field), ok = false;
    auto find = [&](auto& fn, const char* name, int params) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(pdb::Address(name, params));
        if (!fn) log::Error("crew: {} not found", name), ok = false;
    };
    find(fnFree, "FMemory::Free", 1);
    find(fnOrder, "APrimalCharacter::ServerDinoOrder", 3);
    find(fnThrottle, "APrimalRaft::SetThrottleRatio", 2);
    find(fnLoadClass, "StaticLoadClass", 6);
    find(fnItemClass, "UPrimalItem::GetPrivateStaticClass", 1);
    find(fnMeets, "UPrimalItem::TestMeetsCraftingRequirementsPercent", 4);
    find(fnConsume, "UPrimalItem::ConsumeCraftingRequirementsPercent", 4);
    find(fnSerial, "FUObjectArray::AllocateSerialNumber", 1);
    g_objects = reinterpret_cast<void*>(pdb::Address("GUObjectArray"));
    if (!g_objects) log::Error("crew: GUObjectArray not found"), ok = false;
    find(fnRaft, "APrimalCharacter::GetBasedOnRaft", 2);
    find(fnMannedSails, "APrimalRaft::GetMannedSailsCount", 0);
    find(fnLevel, "APrimalCharacter::GetCharacterLevel", 0);
    find(fnOverlap, "UVictoryCore::ServerOctreeOverlapActors", 5);
    find(fnTransferTo, "AShooterPlayerController::ServerTransferToRemoteInventory", 5);
    find(fnTransferFrom, "AShooterPlayerController::ServerTransferFromRemoteInventory", 6);
    find(fnCollision, "AActor::SetActorEnableCollision", 2);
    find(fnAddNewItem, "UPrimalItem::AddNewItem", 12);
    find(fnArrived, "APrimalStructure::NPC_OnArrivedAtStructure", 1);
    addrRelease = pdb::Address("APrimalStructureSeating::Release", 1);
    if (!addrRelease) log::Error("crew: APrimalStructureSeating::Release not found"), ok = false;
    addrSetActive = pdb::Address("APrimalStructureItemContainer::SetContainerActive", 1);
    addrHide = pdb::Address("AActor::SetActorHiddenInGame", 1);
    if (!addrSetActive || !addrHide) log::Error("crew: SetContainerActive or SetActorHiddenInGame not found"), ok = false;
    if (!ok) return fnOverlap = nullptr, false;
    // Containers: a sailor reaches what the captain couldn't from where they stand.
    const uintptr_t viewing = pdb::Address("UPrimalInventoryComponent::RemoteInventoryAllowViewing", 2);
    if (!viewing || !hooks::Install("UPrimalInventoryComponent::RemoteInventoryAllowViewing", viewing, &AllowViewingDetour, &origAllowViewing))
        log::Error("crew: sailors can't use containers"), origAllowViewing = nullptr;
    talk::Start(&Send);
    return true;
}

void Update() {
    if (!fnOverlap) return;
    RunErrands();
    Trips();
    const double now = talk::Now();
    if (now < g_next) return;
    g_next = now + kEvery;
    if (!config::GetBool("talk:enabled", true) || !talk::Missing().empty()) return talk::SetScene({});
    LookAround();
}

}  // namespace af::crew
