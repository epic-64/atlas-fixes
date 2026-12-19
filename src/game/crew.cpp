#include "game/crew.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstring>
#include <condition_variable>
#include <format>
#include <map>
#include <set>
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
#include "game/preload.h"
#include "game/climb.h"
#include "game/footpath.h"
#include "game/party.h"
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
int __fastcall SailManned(void* sail);
CountFn fnSailManned = &SailManned;
bool(__fastcall* fnIsManned)(void* sail) = nullptr;  // APrimalStructureSail::IsManned
int __fastcall SailManned(void* sail) { return fnIsManned(sail) ? 1 : 0; }
LevelFn fnLevel = nullptr;
// bool AActor::Destroy(bool bNetForce, bool bShouldModifyLevel)
using DestroyFn = bool(__fastcall*)(void* actor, bool netForce, bool modifyLevel);
DestroyFn fnDestroy = nullptr;
// FRotator AHumanDinoCharacter::GetAimOffsets(float DeltaTime, FRotator& RootRotOffset, float& RootYawSpeed,
// float MaxYawAimClamp, FVector& RootLocOffset): the FRotator comes back through a hidden pointer
using AimFn = float*(__fastcall*)(void* self, float* out, float dt, float* rootRot, float* yawSpeed, float maxYaw, float* rootLoc);
AimFn origAim = nullptr;

struct {
    int32_t root = -1, componentToWorld = -1, controlRotation = -1, role = -1, team = -1;
    int32_t name = -1, tamedName = -1, following = -1, aggression = -1, seat = -1, seatName = -1;
    int32_t controller = -1, forcedTarget = -1, forcedTeam = -1, forcedTeamTime = -1, throttle = -1, index = -1;
    int32_t worldTime = -1, playerState = -1, skillPoints = -1, learned = -1, madeAt = -1, itemType = -1, status = -1, current = -1, max = -1;
    int32_t inventory = -1, ownerId = -1, ownerName = -1, linkedId = -1, requirements = -1;
    int32_t equippedItems = -1, weaponTemplate = -1, currentWeapon = -1, weaponItem = -1;
    int32_t boxInventory = -1, fuelTypes = -1, items = -1, quantity = -1, maxQuantity = -1, itemName = -1, itemId = -1, boxName = -1;
    int32_t seats = -1, perSeat = -1, followDistance = -1, pathStatus = -1, bounds = -1, attached = -1, instances = -1, harvest = -1, baseHarvest = -1;
    int32_t foliageType = -1, typeAttached = -1, staticMesh = -1, outer = -1, overrides = -1;
    int32_t dinoTarget = -1, aiTarget = -1;
    int32_t sails = -1, sailAngle = -1, sailsMost = -1, sailMost = -1, sailWidth = -1, sailPower = -1, sailWind = -1;
    int32_t movement = -1, mode = -1, velocity = -1, acceleration = -1, requested = -1, hasRequested = -1;
    int32_t deathHarvest = -1, deathHarvestClass = -1, harvestHealth = -1, giveInterval = -1;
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

bool g_telling = false;

bool Tell(void* pawn, void* sailor, uint8_t order, void* target) {
    bool ok = true;
    g_telling = true;
    __try {
        fnOrder(pawn, sailor, order, target);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    g_telling = false;
    return ok;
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

// bool UPrimalItem::TestMeetsCraftingRequirementsPercent(int, UPrimalInventoryComponent*, float, UPrimalInventoryComponent*)
using MeetsFn = bool(__fastcall*)(void* item, int index, void* inventory, float percent, void* second);
using ConsumeFn = void(__fastcall*)(void* item, int index, void* inventory, float percent, void* second);
MeetsFn fnMeets = nullptr;
ConsumeFn fnConsume = nullptr;
// float UPrimalItem::GetTimeToCraftBlueprint(); bool UPrimalItem::CanCraftInInventory(UPrimalInventoryComponent*)
using CraftTimeFn = float(__fastcall*)(void* item);
using ByHandFn = bool(__fastcall*)(void* item, void* inventory);
CraftTimeFn fnTimeToCraft = nullptr;
ByHandFn fnCraftInInventory = nullptr;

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
// EPathFollowingRequestResult::Type AAIController::MoveToLocation(const FVector&, float acceptance, bool stopOnOverlap,
//     bool usePathfinding, bool projectToNavigation, bool canStrafe, TSubclassOf<UNavigationQueryFilter>, bool allowPartialPath)
// The filter class goes by value (a null one is the default).
using MoveToFn = int(__fastcall*)(void* ai, const void* dest, float acceptance, bool stopOnOverlap, bool usePathfinding,
                                  bool project, bool strafe, void* filter, bool partial);
// UPrimalItem* UPrimalItem::AddNewItem(TSubclassOf<UPrimalItem>, UPrimalInventoryComponent*, bool equip, bool dontStack,
//     float quality, bool forceNoBlueprint, int quantity, bool forceBlueprint, float clamp, bool onClient, TSubclassOf, bool)
using AddNewItemFn = void*(__fastcall*)(void* cls, void* inventory, bool equip, bool dontStack, float quality, bool noBlueprint,
                                         int quantity, bool blueprint, float clamp, bool onClient, void* approved, bool);
TransferToFn fnTransferTo = nullptr;
// AShooterPlayerController::ServerEquipToRemoteInventory(inventory, FItemNetID, bool, FString folder): an
// item in someone else's inventory onto them, as the game's own inventory screen does.
using EquipRemoteFn = void(__fastcall*)(void* controller, void* remote, uint64_t id, bool alt, const ue::FString* folder);
EquipRemoteFn fnEquipRemote = nullptr;
// Weapons and tools aren't worn but held: the item's own Use gives its owner the weapon, as it
// does a player from the hotbar; failing that, the character is handed it directly.
using UseFn = void(__fastcall*)(void* item, bool overridePlayerInput);
using GiveWeaponFn = void(__fastcall*)(void* character, void* item);
using UnequipWeaponFn = void(__fastcall*)(void* item, bool delayedUnequip);
UnequipWeaponFn fnUnequipWeapon = nullptr;
// Taking off what's worn, as UPrimalInventoryComponent::ServerEquipItemEx puts it on: the item out of
// the inventory, then its net info back in, this time not equipped. Same item, quality and all.
using RemoveItemFn = bool(__fastcall*)(void* inventory, const uint64_t* id, bool drop, bool secondary, bool force, bool showHud);
using NetInfoFn = void*(__fastcall*)(void* item, void* out, bool forSending);
using NetInfoDtorFn = void(__fastcall*)(void* info);
using AddItemFn = void*(__fastcall*)(void* inventory, const void* info, bool equip, bool addToSlot, bool dontStack, const uint64_t* insertAfter,
                                     bool showHud, bool dontRecalcSpoiling, bool forceIncompleteStacking, void* ownerPlayer,
                                     bool ignoreAbsoluteMax, bool insertAtIndex, const ue::FString* folder);
RemoveItemFn fnRemoveItem = nullptr;
NetInfoFn fnNetInfo = nullptr;
NetInfoDtorFn fnNetInfoDtor = nullptr;
AddItemFn fnAddItem = nullptr;
uint32_t g_netInfoSize = 0;
UseFn fnUseItem = nullptr;
GiveWeaponFn fnGiveWeapon = nullptr;
TransferFromFn fnTransferFrom = nullptr;
AllowViewingFn origAllowViewing = nullptr;
uintptr_t addrSetActive = 0;
MoveToFn fnMoveTo = nullptr;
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

bool EquipOn(void* controller, void* remote, uint64_t id) {
    static const ue::FString kNoFolder{};
    __try {
        fnEquipRemote(controller, remote, id, false, &kNoFolder);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool UseItem(void* item) {
    __try {
        fnUseItem(item, true);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The steps of taking it off; 1 done, 0 refused, -1 failed. `info`: room for an FItemNetInfo.
int RemoveAndAddBack(void* inventory, void* item, uint64_t id, void* info) {
    static const ue::FString kNoFolder{};
    __try {
        if (!fnRemoveItem(inventory, &id, false, false, false, false)) return 0;
        fnNetInfo(item, info, false);
        void* back = fnAddItem(inventory, info, false, false, false, nullptr, false, false, false, nullptr, false, false, &kNoFolder);
        fnNetInfoDtor(info);
        return back ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

bool PutAwayWeapon(void* item) {
    __try {
        fnUnequipWeapon(item, false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool GiveWeapon(void* character, void* item) {
    __try {
        fnGiveWeapon(character, item);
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

// What the game's own crews do to get aboard: a free place on the ship's highest deck, then there,
// standing on it so they sail with it.
using FindTeleportFn = bool(__fastcall*)(void* character, void* out, void* raft, const void* target);  // target: zero for any
using TeleportFn = void(__fastcall*)(void* character, const void* at, void* raft, bool);
FindTeleportFn fnFindTeleport = nullptr;
TeleportFn fnTeleport = nullptr;

bool Board(void* character, void* raft) {
    if (!fnFindTeleport || !fnTeleport) return false;
    __try {
        const float zero[3] = {};
        float at[3] = {};
        if (!fnFindTeleport(character, at, raft, zero)) return false;
        fnTeleport(character, at, raft, false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// 0 no way there, 1 there already, 2 on the way; -1 failed. A path to the walkable ground nearest
// the place first, else a path to the place itself (as far as it goes), else straight there.
// `straight`: no path, straight there (a leg of our own footpath).
int WalkTo(void* ai, const void* dest, float acceptance, bool straight = false) {
    __try {
        int r = 0;
        if (!straight) r = fnMoveTo(ai, dest, acceptance, false, true, true, false, nullptr, true);
        if (r == 0 && !straight) r = fnMoveTo(ai, dest, acceptance, false, true, false, false, nullptr, true);
        if (r == 0) r = fnMoveTo(ai, dest, acceptance, false, false, false, false, nullptr, true);
        return r;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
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
            if (share(4) < 0.2f) worries.push_back({"captain:food", "the captain hasn't eaten in a long while"});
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
constexpr wchar_t kFireItem[] = L"/Game/Atlas/Structures/Containers/Campfire/PrimalItemStructure_Campfire.PrimalItemStructure_Campfire_C";
constexpr wchar_t kFire[] = L"/Game/Atlas/Structures/Containers/Campfire/StructureBP_Campfire.StructureBP_Campfire_C";

talk::Outcome MakeFire(void* pawn, void* sailor) {
    // Loaded in the background from the start (preload): loading them here froze the game.
    void *item = preload::Class(kFireItem), *structure = preload::Class(kFire);
    if (!item || !structure) return {false, "The things for a fire are still being fetched; ask again in a few seconds."};
    void* recipe = ue::DefaultObject(item);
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
    // It's a container from now on, for the next step of the order (meat in to roast).
    int& id = g_boxIds[fire];
    if (!id) id = ++g_lastBox;
    g_boxes.push_back({fire, id});
    const std::string which = std::format(" It's container {}: things to roast go in with use_container.", id);
    if (fuel.empty() || !inside) return {true, "A campfire stands beside them, but the captain has nothing left that burns, so it isn't lit." + which, true};
    const Moved m = Move(bag, inside, fuel, rank == 0 ? 20 : 30, true);
    const std::string lit = Fire(fire, true);
    log::Info("crew: campfire fed {} {}: {}", m.moved, m.name, lit);
    if (!m.moved) return {true, "A campfire stands beside them, but the fuel wouldn't go in, so it isn't lit." + which, true};
    return {true, std::format("A campfire stands beside them with {} {} from the captain's bag in it; {}.{}", m.moved, m.name, lit, which), true};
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
struct Patch {  // one kind of thing to gather
    float weight = 0;  // how much of it grows around
    Vec3 nearest;      // the plant or rock nearest to where the search began
    float d2 = FLT_MAX;
};

std::map<void*, Patch> Growing(const Vec3& at, float radius) {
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
    std::map<void*, Patch> out;
    std::map<void*, bool> foliage, harvests;  // by class
    int meshes = 0, nearby = 0;
    const int32_t count = ue::ObjectCount();

    // Islands swap what their plants give: an override volume in the island's level gives a foliage
    // type (by name) another harvesting component, so the same palm gives fir on one island and oak
    // on another. As AFoliageAttachmentOverrideVolume::GetOverridenFoliageAttachment(level, type).
    struct Override {  // FFoliageAttachmentOverride
        ue::FName type;
        void* component;
    };
    static_assert(sizeof(Override) == 0x10);
    std::map<std::pair<void*, std::string>, void*> swaps;  // (level, foliage type name) -> component class
    std::map<std::string, std::set<void*>> swapsAnywhere;   // the same, for any level
    {
        std::map<void*, bool> volumes;  // by class
        for (int32_t i = 0; i < count; ++i) {
            void* object = ue::ObjectAt(i);
            void* cls = object ? ue::ClassOf(object) : nullptr;
            if (!cls) continue;
            auto v = volumes.find(cls);
            if (v == volumes.end()) v = volumes.emplace(cls, ue::IsA(object, "FoliageAttachmentOverrideVolume")).first;
            if (!v->second || ue::DefaultObject(cls) == object) continue;
            ue::TArray<Override> list{};
            if (!SafeRead(object, off.overrides, list) || !list.data) continue;
            void* level = Value<void*>(object, off.outer);
            for (int k = 0; k < std::clamp(list.num, 0, 512); ++k) {
                Override o{};
                if (!SafeRead(list.data, k * int32_t(sizeof(Override)), o) || !o.component) continue;
                const std::string name = ue::NameToString(o.type);
                swaps[{level, name}] = o.component;
                swapsAnywhere[name].insert(o.component);
            }
        }
        static size_t logged = SIZE_MAX;
        if (swaps.size() != logged) log::Info("crew: islands swap {} kinds of plants", swaps.size()), logged = swaps.size();
    }
    for (int32_t i = 0; i < count; ++i) {
        void* object = ue::ObjectAt(i);
        void* cls = object ? ue::ClassOf(object) : nullptr;
        if (!cls) continue;
        auto f = foliage.find(cls);
        if (f == foliage.end()) f = foliage.emplace(cls, ue::IsA(object, "InstancedStaticMeshComponent")).first;
        if (!f->second) continue;
        ++meshes;
        Bounds b{};
        if (!SafeRead(object, off.bounds, b) || b.sphere <= 0) continue;
        const float dx = b.origin.x - at.x, dy = b.origin.y - at.y, dz = b.origin.z - at.z;
        if (dx * dx + dy * dy + dz * dz > (radius + b.sphere) * (radius + b.sphere)) continue;
        void* attached = Value<void*>(object, off.attached);
        void* type = Value<void*>(object, off.foliageType);
        if (!attached) attached = Value<void*>(type, off.typeAttached);  // trees: set on their foliage type
        if (type && !swaps.empty()) {  // this island's swap, if it has one
            const std::string typeName = ue::ObjectName(type);
            void* level = Value<void*>(Value<void*>(object, off.outer), off.outer);  // component -> foliage actor -> level
            auto s = swaps.find({level, typeName});
            void* swapped = s != swaps.end() ? s->second : nullptr;
            if (!swapped) {  // not by level: only if every island swaps it the same way
                auto any = swapsAnywhere.find(typeName);
                if (any != swapsAnywhere.end() && any->second.size() == 1) swapped = *any->second.begin();
            }
            if (swapped && swapped != attached) {
                if (nearby < 120)
                    log::Info("crew: near:   {} ({}) gives {} on this island, not {}", typeName, s != swaps.end() ? "this level" : "every island",
                              ue::ObjectName(swapped), attached ? ue::ObjectName(attached) : "-");
                attached = swapped;
            }
        }        ue::TArray<uint8_t> instances{};
        SafeRead(object, off.instances, instances);
        bool harvest = false;
        if (attached) {
            auto h = harvests.find(attached);
            if (h == harvests.end()) h = harvests.emplace(attached, ue::IsA(ue::DefaultObject(attached), "PrimalHarvestingComponent")).first;
            harvest = h->second;
        }
        // What's around, for finding out why some things aren't found. Only when a sailor is sent.
        if (++nearby <= 120)
            log::Info("crew: near: {} ({}), harvests {} ({}), {} instances, bounds {:.0f} m", ue::ObjectName(object), ue::ClassName(object),
                      attached ? ue::ObjectName(attached) : "-", harvest, instances.num, b.sphere / 100);
        if (!harvest && nearby <= 120) {  // what it is, to tell trees from grass
            void* mesh = Value<void*>(object, off.staticMesh);
            log::Info("crew: near:   not harvested: {}", mesh ? ue::ObjectName(mesh) : "no mesh");
        }
        if (!harvest || !instances.data) continue;
        // Instances are relative to the component: its whole transform (rotation, offset, scale) puts
        // them in the world. FTransform: rotation quaternion (x, y, z, w), translation, scale.
        float xf[12] = {0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 1, 0};
        SafeRead(object, off.componentToWorld, xf);
        const float qx = xf[0], qy = xf[1], qz = xf[2], qw = xf[3];
        const Vec3 base{xf[4], xf[5], xf[6]};
        const float sx = xf[8], sy = xf[9], sz = xf[10];
        auto world = [&](const float* p) {  // q * (s * p) + base
            const float vx = p[0] * sx, vy = p[1] * sy, vz = p[2] * sz;
            const float tx = 2 * (qy * vz - qz * vy), ty = 2 * (qz * vx - qx * vz), tz = 2 * (qx * vy - qy * vx);
            return Vec3{base.x + vx + qw * tx + (qy * tz - qz * ty), base.y + vy + qw * ty + (qz * tx - qx * tz),
                        base.z + vz + qw * tz + (qx * ty - qy * tx)};
        };
        int close = 0;
        Vec3 nearest{};
        float nearestD2 = FLT_MAX, anyD2 = FLT_MAX;
        // A whole island's bushes of one kind can be one component, so read them all, a block at a time.
        constexpr int kBlock = 512;
        static float block[kBlock * 16];
        const int total = std::clamp(instances.num, 0, 2000000);
        for (int from = 0; from < total; from += kBlock) {
            const int n = std::min(kBlock, total - from);
            if (!SafeCopy(block, instances.data + size_t(from) * 0x40, size_t(n) * 0x40)) break;
            for (int k = 0; k < n; ++k) {
                const Vec3 w = world(block + k * 16 + 12);  // the instance matrix's translation, in the world
                const float ix = w.x - at.x, iy = w.y - at.y, d2 = ix * ix + iy * iy;
                anyD2 = std::min(anyD2, d2);
                if (d2 >= radius * radius) continue;
                ++close;
                if (d2 < nearestD2) nearestD2 = d2, nearest = w;
            }
        }
        std::string gives;
        if (close) {
            void* cdo = ue::DefaultObject(attached);
            for (const int32_t list : {off.harvest, off.baseHarvest}) {
                ue::TArray<Entry> entries{};
                if (!SafeRead(cdo, list, entries) || !entries.data) continue;
                for (int k = 0; k < std::clamp(entries.num, 0, 16); ++k) {
                    Entry e{};
                    if (!SafeRead(entries.data, k * int32_t(sizeof(Entry)), e) || !e.item) continue;
                    Patch& p = out[e.item];
                    p.weight += close * std::max(e.weight, 0.01f);
                    if (nearestD2 < p.d2) p.d2 = nearestD2, p.nearest = nearest;
                    gives += (gives.empty() ? "" : ", ") + ue::ObjectName(e.item);
                }
            }
        }
        if (nearby <= 120) {
            log::Info("crew: near:   {} within {:.0f} m, nearest of all {:.0f} m, gives {}", close, radius / 100,
                      anyD2 < FLT_MAX ? std::sqrt(anyD2) / 100 : -1.0f, gives);
            if (!close)  // where the component itself is, to see what's off
                log::Info("crew: near:   component at {:.0f}, {:.0f}, {:.0f}, turned ({:.2f}, {:.2f}, {:.2f}, {:.2f}), scale {:.2f}; bounds centre {:.0f}, {:.0f}; you {:.0f}, {:.0f}",
                          base.x, base.y, base.z, qx, qy, qz, qw, sx, b.origin.x, b.origin.y, at.x, at.y);
        }
    }
    log::Info("crew: {} instanced meshes, {} near, {} kinds to gather", meshes, nearby, out.size());
    return out;
}

// A sailor sent gathering walks to the nearest plant or rock of the kind, works there a while
// and walks back: to the captain if they were following, else to where they stood.
constexpr double kWalkSeconds = 90;  // to get there before they give up, game time
constexpr double kWorkSeconds = 20;  // at work there
constexpr double kLookEvery = 3;     // seconds between checks that they're still getting somewhere
constexpr float kThere = 300;        // cm from where they were sent: arrived
constexpr float kNearEnough = 1500;  // cm from the plant or rock: where they work if they can't get closer
constexpr float kHandOver = 1500;    // cm, the captain's this close and they hand it over

struct Trip {
    enum Stage { kGoing, kWorking, kReturning };
    void* actor;
    std::string name, what;
    Vec3 home, goal;  // where they stood, and where they gather
    bool following;
    std::vector<std::pair<void*, int>> haul;
    Stage stage = kGoing;
    double until = 0;  // going: when they give up; working: when they're done
    double look = 0;
    Vec3 last;  // where they were at the last look
    int stuck = 0;
    bool reached = true;
    void* body = nullptr;  // fetching: the dead beast to butcher
    int plan = 0, goal_ = -1;  // part of getting a list of things (Plan), or not
};
std::vector<Trip> g_trips;
void* g_tripWorld = nullptr;

float Flat(const Vec3& a, const Vec3& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y)); }

Trip* TripOf(const void* actor) {
    const auto it = std::find_if(g_trips.begin(), g_trips.end(), [&](const Trip& t) { return t.actor == actor; });
    return it == g_trips.end() ? nullptr : &*it;
}

// A sailor lost ashore, far from the captain, on their way back to their ship.
constexpr float kLost = 15000;          // cm from the captain, ashore, for one who should be with them
constexpr float kAtShip = 3000;         // cm from the ship: near enough to climb aboard
constexpr double kReturnSeconds = 120;  // walking back before they're put aboard anyway

struct Return {
    void* actor;
    void* ship;
    double until, look;
    Vec3 last;
    int stuck = 0;
};
std::vector<Return> g_returns;
std::map<void*, void*> g_shipOf;  // the ship each sailor was last aboard
void* g_captainShip = nullptr;

std::string TripText(const Trip& t);
std::string PlanText(const void* actor);
void LeavePlan(void* actor);
bool PlanGot(const Trip& t, int given);

// Something a sailor makes by hand, one piece after the other, while doing whatever else they do.
struct Work {
    void* actor;
    std::string sailor, item;
    void* cls;  // what's made
    int wanted, made = 0;
    bool forSelf;
    float each;   // seconds a piece
    double next;  // world time the next piece is done
    bool quiet = false;  // a step of a plan: only worth a word if it goes wrong
};
std::vector<Work> g_works;
void* g_workWorld = nullptr;

// A sailor off to bring a ship to the captain: they run off, and once out of sight a while the
// ship is moved to deep water near the captain, with them aboard.
struct ShipRun {
    void* actor;
    void* ship;
    std::string name, shipName;
    bool following;
    double until;  // world time it's there
};
std::vector<ShipRun> g_shipRuns;

// What keeps a sailor busy, if anything.
std::string Busy(const void* actor) {
    const std::string plan = PlanText(actor);
    if (const Trip* t = TripOf(actor)) return TripText(*t) + (plan.empty() ? "" : " (" + plan + ")");
    int queued = 0;
    const Work* first = nullptr;
    for (const Work& w : g_works) {
        if (w.actor != actor) continue;
        if (first) ++queued;
        else first = &w;
    }
    if (first) return std::format("making {} {} ({} done so far){}", first->wanted, first->item, first->made,
                                  queued ? std::format(", then {} more order{}", queued, queued > 1 ? "s" : "") : "");
    if (std::any_of(g_returns.begin(), g_returns.end(), [&](const Return& r) { return r.actor == actor; }))
        return "lost ashore, making their way back to the ship";
    if (std::string climbing = climb::Doing(actor); !climbing.empty()) return climbing;
    if (std::string hurt = party::Doing(actor); !hurt.empty()) return hurt;
    for (const ShipRun& r : g_shipRuns)
        if (r.actor == actor) return "off to bring the " + r.shipName + " round to the captain";
    return plan;
}

bool Away(const void* actor) { return !Busy(actor).empty(); }

// bool APrimalCharacter::TeleportTo(FVector*, FRotator*, bool bIsATest, bool bNoCheck, bool)
using TeleportToFn = bool(__fastcall*)(void* actor, const Vec3* at, const Vec3* rotation, bool test, bool noCheck, bool);
TeleportToFn fnTeleportTo = nullptr;

// --- Walking ---------------------------------------------------------------------------------

// A way on foot that a sailor is on: straight legs around what's in the way (footpath), one
// after the other, planned again when they stop getting anywhere.
constexpr float kLegDone = 120;  // cm from the end of a leg: on to the next
constexpr int kMostPlans = 10, kMostPlansFollowing = 2;  // a follower who's stuck has other ways out (Unstick)

struct Route {
    std::vector<footpath::Point> legs;
    size_t next = 0;
    Vec3 goal;
    double look = 0;
    Vec3 last;
    int stuck = 0, plans = 0;
    bool refollow = false;  // follow the captain again once there
};
std::map<void*, Route> g_routes;

footpath::Point P(const Vec3& v) { return {v.x, v.y, v.z}; }
Vec3 V(const footpath::Point& p) { return {p.x, p.y, p.z}; }

bool Walking(void* actor) { return g_routes.contains(actor); }

// 0 no way there, 1 there already, 2 on the way; -1 failed.
int Walk(void* sailor, const Vec3& to) {
    void* ai = Value<void*>(sailor, off.controller);
    Vec3 at;
    if (!ai || !ue::IsLive(ai) || !Where(sailor, at)) return -1;
    const auto old = g_routes.find(sailor);
    const int plans = old == g_routes.end() ? 0 : old->second.plans + 1;
    const bool refollow = old != g_routes.end() && old->second.refollow;
    std::vector<footpath::Point> legs = footpath::Find(ue::World(), P(at), P(to), sailor);
    // A way that ends where they stand is none.
    if (!legs.empty() && Flat(at, V(legs.back())) < kLegDone + 60 && Flat(at, to) > 300) legs.clear();
    if (legs.empty()) {  // no way found: the game's own
        g_routes.erase(sailor);
        return WalkTo(ai, &to, 100);
    }
    const Vec3 first = V(legs.front());
    const int r = WalkTo(ai, &first, 50, true);
    if (r < 0) return r;
    Route& route = g_routes[sailor];
    route = Route{std::move(legs), 0, to, ue::WorldTime() + 2, at, 0, plans, refollow};
    return 2;
}

void Stop(void* sailor) {
    g_routes.erase(sailor);
    void* ai = Value<void*>(sailor, off.controller);
    Vec3 at;
    if (ai && ue::IsLive(ai) && Where(sailor, at)) WalkTo(ai, &at, 50, true);
}

void EndRoute(void* pawn, void* actor) {
    const auto it = g_routes.find(actor);
    if (it == g_routes.end()) return;
    const bool refollow = it->second.refollow;
    g_routes.erase(it);
    if (refollow && pawn) Tell(pawn, actor, kFollowMe, nullptr);
}

// Every tick: on to the next leg, or plan again.
void Steer(void* pawn) {
    const double now = ue::WorldTime();
    std::vector<void*> ended, replan;
    for (auto& [actor, r] : g_routes) {
        const int most = r.refollow ? kMostPlansFollowing : kMostPlans;
        Vec3 at;
        void* ai = ue::IsLive(actor) ? Value<void*>(actor, off.controller) : nullptr;
        if (!ai || !Alive(actor) || !Where(actor, at)) {
            ended.push_back(actor);
            continue;
        }
        if (Flat(at, V(r.legs[r.next])) < kLegDone) {
            if (++r.next < r.legs.size()) {
                const Vec3 leg = V(r.legs[r.next]);
                WalkTo(ai, &leg, 50, true);
            } else if (Flat(at, r.goal) > 300 && r.plans < most) {
                replan.push_back(actor);  // only as far as the search went: on from here
            } else {
                ended.push_back(actor);
            }
            continue;
        }
        if (now < r.look) continue;
        r.stuck = Flat(at, r.last) < 30 ? r.stuck + 1 : 0;
        r.last = at;
        r.look = now + 2;
        if (r.stuck >= 2) (r.plans < most ? replan : ended).push_back(actor);
    }
    for (void* actor : ended) EndRoute(pawn, actor);
    for (void* actor : replan) {
        const Vec3 goal = g_routes[actor].goal;
        const bool refollow = g_routes[actor].refollow;
        if (Walk(actor, goal) <= 0) EndRoute(pawn, actor);
        else if (refollow && !Walking(actor) && pawn) Tell(pawn, actor, kFollowMe, nullptr);  // no way of ours any more
    }
}

// Whether the game's AI is trying to walk somewhere right now.
bool Trying(void* actor) {
    void* ai = Value<void*>(actor, off.controller);
    return ai && ue::IsLive(ai) && Value<int32_t>(ai, off.pathStatus) == 3;  // EPathFollowingStatus::Moving
}

bool PutAt(void* actor, const Vec3& at, const Vec3& turn) {  // only where there's room
    __try {
        return fnTeleportTo(actor, &at, &turn, false, false, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// A few metres on, past whatever holds them.
bool Blink(void* actor, const Vec3& from, const Vec3& to) {
    if (!fnTeleportTo) return false;
    const Vec3 turn{0, std::atan2(to.y - from.y, to.x - from.x) * 57.29578f, 0};
    for (const footpath::Point& g : footpath::Past(ue::World(), P(from), P(to), actor)) {
        const Vec3 spot{g.x, g.y, g.z + 92};
        Vec3 at;
        if (PutAt(actor, spot, turn) && Where(actor, at) && Flat(at, to) < Flat(from, to) - 50) return true;
    }
    return false;
}

// Followers the game's AI has walked into something (a boulder, a campfire, a thin plant) and left
// standing or running there. First they go round it on a footpath, if there is one; else, or if they
// get stuck again, they're put a few metres on, past it; and if that doesn't help either, they're
// brought to the captain (party).
void Unstick(void* pawn, const Vec3& me) {
    static double next = 0;
    static std::map<void*, std::pair<Vec3, int>> still;  // where they were, and for how many looks
    static std::map<void*, std::pair<int, double>> tries;  // what was tried lately, and when
    const double now = ue::WorldTime();
    if (now < next && next < now + 5) return;
    next = now + 1;
    if (RaftOf(pawn)) return still.clear();
    std::map<void*, std::pair<Vec3, int>> seen;
    for (const Known& k : g_crew) {
        void* actor = k.actor;
        Vec3 at;
        if (!ue::IsLive(actor) || Walking(actor) || Away(actor) || ue::ReadWeakObject(actor, off.following) != pawn || RaftOf(actor) ||
            !Where(actor, at))
            continue;
        const auto before = still.find(actor);
        const int looks = before != still.end() && Flat(at, before->second.first) < 30 ? before->second.second + 1 : 0;
        seen[actor] = {at, looks};
        const float d = Flat(at, me);
        if (looks < 2 || d < 600 || Fighting(actor)) continue;
        // In the way? Up to a little short of the captain, or the captain is what's hit. What's too
        // thin for that look still shows: they try to walk and don't get anywhere.
        const float f = (d - 80) / d;
        const Vec3 end{at.x + (me.x - at.x) * f, at.y + (me.y - at.y) * f, me.z};
        const bool clear = footpath::Clear(ue::World(), {at.x, at.y, at.z - 90}, {end.x, end.y, end.z - 90}, actor);
        if (clear && (looks < 3 || !Trying(actor))) continue;

        auto& [tried, when] = tries[actor];
        if (now - when > 60 || now < when) tried = 0;
        when = now;
        ++tried;
        const std::string who = ue::ObjectName(actor);
        seen.erase(actor);
        if (tried == 1 && !clear) {
            Tell(pawn, actor, kStopFollowing, nullptr);
            if (Walk(actor, me) > 0 && Walking(actor)) {
                g_routes[actor].refollow = true;
                log::Info("crew: {} is stuck {:.0f} m behind; going round", who, d / 100);
                continue;
            }
            Tell(pawn, actor, kFollowMe, nullptr);
        }
        if (tried <= 4 && Blink(actor, at, me)) {
            Vec3 there;
            Where(actor, there);
            Tell(pawn, actor, kFollowMe, nullptr);
            log::Info("crew: {} is stuck {:.0f} m behind; put {:.1f} m on, past it", who, d / 100, Flat(at, there) / 100);
            continue;
        }
        log::Info("crew: {} is stuck {:.0f} m behind and can't be put past it; to the captain", who, d / 100);
        if (config::GetBool("crew:stayTogether", true)) party::Call(actor);
    }
    still = std::move(seen);
}

// Onto a jetty from the water. A swimmer at its edge leaps out of the water, but the game's leap
// (UShooterCharacterMovement::DoWaterJump) sets the speed sideways to zero: straight up, back into
// the water, and again, for ever. They're carried on in the direction they want to go, whatever for,
// while they're in the air. If that doesn't get them out in three leaps, they're put on what's there
// that way, or beside the captain if they follow and that's near.
void Ashore(void* pawn, const Vec3& me) {
    constexpr uint8_t kWalking = 1, kFalling = 2, kSwimming = 3;  // EMovementMode
    constexpr float kSpeed = 350;                                 // cm/s; a leap is in the air for about a second
    struct Swimmer {
        uint8_t mode = 0;
        bool leaping = false;
        int leaps = 0;
        double last = 0;  // when the last leap began
        float x = 0, y = 0;  // the way they want to go, a unit vector; 0, 0 if not known
    };
    static std::map<void*, Swimmer> swimmers;
    if (off.movement < 0 || off.mode < 0 || off.velocity < 0) return;
    const double now = ue::WorldTime();
    std::erase_if(swimmers, [&](const auto& e) { return now - e.second.last > 20 || now < e.second.last; });
    for (const Known& k : g_crew) {
        void* actor = k.actor;
        if (!ue::IsLive(actor)) continue;
        void* movement = Value<void*>(actor, off.movement);
        const uint8_t mode = movement ? Value<uint8_t>(movement, off.mode) : 0;
        if (mode != kSwimming && !swimmers.contains(actor)) continue;
        Swimmer& s = swimmers[actor];
        const uint8_t before = s.mode;
        s.mode = mode;
        if (mode == kWalking || !Alive(actor)) {
            if (s.leaps) log::Info("crew: {} is out of the water after {} leap(s)", ue::ObjectName(actor), s.leaps);
            swimmers.erase(actor);
            continue;
        }
        if (!s.leaping && mode == kSwimming) s.last = now;  // still about
        // Which way: what their AI steers for right now, else what it last did. Not their speed, as
        // they may be up against the jetty.
        // RequestedVelocity stays after it was carried out: only with bLast-/bHasRequestedVelocity (bits 0, 1).
        for (const int32_t wish : {off.acceleration, off.requested}) {
            if (wish == off.requested && !(Value<uint32_t>(movement, off.hasRequested) & 3)) continue;
            const Vec3 w = Value<Vec3>(movement, wish);
            const float length = std::hypot(w.x, w.y);
            if (std::isfinite(length) && length > 10) {
                s.x = w.x / length, s.y = w.y / length;
                break;
            }
        }
        if (mode == kFalling) {
            if (before == kSwimming) s.leaping = true, ++s.leaps, s.last = now;
            if (!s.leaping || (s.x == 0 && s.y == 0)) continue;
            Vec3 speed;
            uint8_t* v = static_cast<uint8_t*>(movement) + off.velocity;
            if (!SafeCopy(&speed, v, sizeof(speed))) continue;
            speed.x = s.x * kSpeed, speed.y = s.y * kSpeed;
            SafeCopy(v, &speed, sizeof(speed));
            continue;
        }
        if (mode != kSwimming || !s.leaping) continue;
        s.leaping = false;  // back in the water
        Vec3 at;
        if (s.leaps < 3 || !fnTeleportTo || !Where(actor, at)) continue;
        bool put = false;
        if (s.x != 0 || s.y != 0) {
            const footpath::Point ahead{at.x + s.x * 900, at.y + s.y * 900, at.z};
            for (const footpath::Point& g : footpath::Past(ue::World(), P(at), ahead, actor))
                if (g.z > at.z - 30 && PutAt(actor, {g.x, g.y, g.z + 92}, {0, std::atan2(s.y, s.x) * 57.29578f, 0})) {  // above the water, not the sea bed
                    put = true;
                    break;
                }
        }
        if (put) {
            log::Info("crew: {} can't get out of the water by leaping; put on what's ahead", ue::ObjectName(actor));
            s.leaps = 0;
            continue;
        }
        void* mine = Value<void*>(pawn, off.movement);
        if (ue::ReadWeakObject(actor, off.following) != pawn || Walking(actor) || Flat(at, me) > 2000 || RaftOf(pawn) || !mine ||
            Value<uint8_t>(mine, off.mode) != kWalking)
            continue;
        const float back = std::atan2(at.y - me.y, at.x - me.x);
        const Vec3 turn{0, (back + 3.14159f) * 57.29578f, 0};
        for (const float r : {150.0f, 220.0f})
            for (int i = 0; i < 8 && !put; ++i) {  // on their side of the captain first
                const float angle = back + (i + 1) / 2 * (i % 2 ? 0.785f : -0.785f);
                footpath::Point g;
                put = footpath::Stand(ue::World(), P(me), me.x + std::cos(angle) * r, me.y + std::sin(angle) * r, actor, g) &&
                      PutAt(actor, {g.x, g.y, g.z + 92}, turn);
            }
        log::Info("crew: {} can't get out of the water by leaping; {}", ue::ObjectName(actor), put ? "put beside the captain" : "no room beside the captain");
        s.leaps = 0;
    }
}

void GoBack(void* pawn, Trip& t) {
    t.stage = Trip::kReturning;
    if (t.following && pawn && Tell(pawn, t.actor, kFollowMe, nullptr)) return;
    Walk(t.actor, t.home);
}

// The captain gave them something else to do: the trip (or the way back) is off, and they stop
// where they are.
void CallOff(void* actor) {
    const bool busy = Away(actor);
    if (!busy && !Walking(actor)) return;
    LeavePlan(actor);
    std::erase_if(g_trips, [&](const Trip& t) { return t.actor == actor; });
    std::erase_if(g_returns, [&](const Return& r) { return r.actor == actor; });
    std::erase_if(g_works, [&](const Work& w) { return w.actor == actor; });
    std::erase_if(g_shipRuns, [&](const ShipRun& r) { return r.actor == actor; });
    climb::LetGo(actor, false);
    Stop(actor);
    if (busy) log::Info("crew: {}'s errand called off", ue::ObjectName(actor));
}

// --- Gear -------------------------------------------------------------------------------------

std::vector<std::string> Worn(void* inventory) {
    std::vector<std::string> out;
    ue::TArray<void*> items{};
    if (!inventory || off.equippedItems < 0 || !SafeRead(inventory, off.equippedItems, items) || !items.data) return out;
    for (int i = 0; i < std::clamp(items.num, 0, 32); ++i) {
        void* item = nullptr;
        if (SafeRead(items.data, i * int32_t(sizeof(void*)), item) && item)
            if (std::string n = ue::ReadFString(item, off.itemName, 64); !n.empty()) out.push_back(std::move(n));
    }
    return out;
}

// "wears Cloth Shirt, Spear; carries 3 Stone"
std::string Gear(void* sailor) {
    void* own = Value<void*>(sailor, off.inventory);
    std::string worn;
    for (const std::string& n : Worn(own)) worn += (worn.empty() ? "" : ", ") + n;
    const std::string carried = Summary(Stacks(own), 160);
    std::string out;
    if (!worn.empty()) out = "wears: " + worn;
    void* weapon = off.currentWeapon >= 0 ? Value<void*>(sailor, off.currentWeapon) : nullptr;
    void* held = weapon && ue::IsLive(weapon) ? Value<void*>(weapon, off.weaponItem) : nullptr;
    if (const std::string n = held ? ue::ReadFString(held, off.itemName, 64) : std::string(); !n.empty())
        out += (out.empty() ? "" : "; ") + std::string("holds: ") + n;
    if (!carried.empty()) out += (out.empty() ? "" : "; ") + std::string("carries: ") + carried;
    return out;
}

// Into the sailor's bag from the captain's, or from a container by way of the captain's: one of
// what's meant by `wanted`. Its name, or empty if there's none anywhere.
std::string Bring(void* pawn, void* sailor, const std::string& wanted) {
    void* own = Value<void*>(sailor, off.inventory);
    void* bag = Value<void*>(pawn, off.inventory);
    void* controller = ue::LocalPlayerController();
    if (!own || !bag || !controller) return {};
    if (std::string n = Meant(Stacks(own), wanted); !n.empty()) return n;
    const int32_t team = Value<int32_t>(pawn, off.team);
    std::string name = Meant(Stacks(bag), wanted);
    if (name.empty())
        for (const Box& b : g_boxes) {
            void* inside = ue::IsLive(b.actor) && Value<int32_t>(b.actor, off.team) == team ? Value<void*>(b.actor, off.boxInventory) : nullptr;
            if (!inside) continue;
            const std::vector<Stack> there = Stacks(inside);
            const std::string n = Meant(there, wanted);
            if (n.empty()) continue;
            for (const Stack& s : there)
                if (s.name == n) {
                    g_reach = inside;
                    Transfer(controller, inside, s.id, 1, false);
                    g_reach = nullptr;
                    break;
                }
            name = n;
            break;
        }
    if (name.empty()) return {};
    for (const Stack& s : Stacks(bag))
        if (s.name == name) {
            g_reach = own;
            Transfer(controller, own, s.id, 1, true);
            g_reach = nullptr;
            break;
        }
    return Total(own, name) > 0 ? name : std::string();
}

// Puts on or takes in hand the item called `name` from the sailor's own bag. How that went.
std::string PutOn(void* sailor, const std::string& name) {
    void* own = Value<void*>(sailor, off.inventory);
    void* controller = ue::LocalPlayerController();
    if (!own || !controller || !fnEquipRemote) return "can't be put on";
    const auto worn = [&] { const auto w = Worn(own); return std::count(w.begin(), w.end(), name); };
    const auto before = worn();
    for (const Stack& s : Stacks(own)) {
        if (s.name != name) continue;
        if (Value<void*>(s.item, off.weaponTemplate)) {  // a weapon or tool: held, not worn
            const auto holds = [&] {
                void* weapon = Value<void*>(sailor, off.currentWeapon);
                return weapon && ue::IsLive(weapon) && Value<void*>(weapon, off.weaponItem) == s.item;
            };
            if (holds()) return "";
            if (fnUseItem) UseItem(s.item);
            if (!holds() && fnGiveWeapon) {
                log::Info("crew: using {} didn't put it in {}'s hand; handing it over directly", name, ue::ObjectName(sailor));
                GiveWeapon(sailor, s.item);
            }
            void* weapon = Value<void*>(sailor, off.currentWeapon);
            log::Info("crew: {} now holds {}", ue::ObjectName(sailor), weapon ? ue::ObjectName(weapon) : std::string("nothing"));
            return holds() ? "" : "wouldn't go in their hand";
        }
        if (!Flag(s.item, "bAllowEquppingItem")) return "isn't something to wear or hold";  // sic
        g_reach = own;
        EquipOn(controller, own, s.id);
        g_reach = nullptr;
        return worn() > before ? "" : "wouldn't go on";
    }
    return "isn't in their bag";
}

talk::Outcome Equip(void* pawn, void* sailor, const talk::Order& order) {
    std::string done, failed, later;
    for (const std::string& wanted : order.items) {
        // Still being made for themselves: put on once it's done (see Works)
        const auto making = std::find_if(g_works.begin(), g_works.end(), [&](const Work& w) {
            return w.actor == sailor && w.forSelf && Lower(w.item).find(Lower(wanted)) != std::string::npos;
        });
        if (making != g_works.end() && Bring(pawn, sailor, wanted).empty()) {
            later += (later.empty() ? "" : ", ") + making->item;
            continue;
        }
        const std::string name = Bring(pawn, sailor, wanted);
        const std::string why = name.empty() ? "isn't in their bag, the captain's or the containers nearby" : PutOn(sailor, name);
        if (why.empty()) done += (done.empty() ? "" : ", ") + name;
        else failed += std::format("{}{} {}", failed.empty() ? "" : "; ", name.empty() ? wanted : name, why);
    }
    log::Info("crew: {} equip: {} | {} | later: {}", ue::ObjectName(sailor), done, failed, later);
    std::string text = done.empty() ? "Nothing was put on yet" : "Now wears or holds: " + done;
    if (!later.empty()) text += ". Still being made, put on as soon as it's done: " + later;
    if (!failed.empty()) text += ". Not done: " + failed;
    return {!done.empty() || !later.empty(), text + "."};
}

// What a sailor wears (in their equipped items) and what they hold (their weapon's item).
struct Piece {
    void* item;
    uint64_t id;
    std::string name;
    int quantity;
    bool worn, held;
};
std::vector<Piece> Belongings(void* sailor) {
    std::vector<Piece> out;
    void* own = Value<void*>(sailor, off.inventory);
    if (!own) return out;
    void* weapon = off.currentWeapon >= 0 ? Value<void*>(sailor, off.currentWeapon) : nullptr;
    void* held = weapon && ue::IsLive(weapon) ? Value<void*>(weapon, off.weaponItem) : nullptr;
    ue::TArray<void*> worn{};
    if (off.equippedItems >= 0 && SafeRead(own, off.equippedItems, worn) && worn.data)
        for (int i = 0; i < std::clamp(worn.num, 0, 32); ++i) {
            void* item = nullptr;
            uint64_t id = 0;
            if (!SafeRead(worn.data, i * int32_t(sizeof(void*)), item) || !item || !SafeRead(item, off.itemId, id)) continue;
            out.push_back({item, id, ue::ReadFString(item, off.itemName, 64), 1, true, false});
        }
    for (const Stack& s : Stacks(own)) out.push_back({s.item, s.id, s.name, s.quantity, false, s.item == held});
    return out;
}

// The pieces meant by `wanted` (by Meant's rule over their names), worn and held ones first.
std::vector<Piece> Matching(const std::vector<Piece>& all, const std::string& wanted) {
    std::vector<Stack> named;
    for (const Piece& p : all) named.push_back({p.item, nullptr, p.id, p.name, p.quantity});
    const std::string name = Meant(named, wanted);
    std::vector<Piece> out;
    for (const Piece& p : all)
        if (!name.empty() && p.name == name) out.push_back(p);
    std::stable_sort(out.begin(), out.end(), [](const Piece& a, const Piece& b) { return (a.worn || a.held) > (b.worn || b.held); });
    return out;
}

// Off them and into their own bag; empty if it worked, else why not.
std::string TakeOff(void* sailor, const Piece& p) {
    void* own = Value<void*>(sailor, off.inventory);
    if (p.held) {
        if (!fnUnequipWeapon || !PutAwayWeapon(p.item)) return "won't be put away";
        void* weapon = Value<void*>(sailor, off.currentWeapon);
        return weapon && ue::IsLive(weapon) && Value<void*>(weapon, off.weaponItem) == p.item ? "won't be put away" : "";
    }
    if (!p.worn) return "";
    // Worn: neither equipping it again nor the game's transfer takes it off. Out of their
    // inventory and back in, not worn (RemoveAndAddBack).
    if (!own || !fnAddItem) return "won't come off";
    std::vector<uint8_t> info(g_netInfoSize + 16);
    void* aligned = reinterpret_cast<void*>((reinterpret_cast<uintptr_t>(info.data()) + 15) & ~uintptr_t(15));
    ue::WriteBoolProperty(p.item, "bIsAboutToUnequip", true);  // as equipping marks it about to equip
    const int r = RemoveAndAddBack(own, p.item, p.id, aligned);
    if (ue::IsLive(p.item)) ue::WriteBoolProperty(p.item, "bIsAboutToUnequip", false);
    log::Info("crew: taking off {}: {}", p.name, r == 1 ? "done" : r == 0 ? "refused" : "failed");
    if (r < 0) return "won't come off (it went wrong)";
    for (const Piece& q : Belongings(sailor))
        if (q.name == p.name && q.worn) return "won't come off";
    if (Total(own, p.name) < 1) return "came off, but went missing";
    return "";
}

talk::Outcome HandOverGear(void* pawn, void* sailor, const talk::Order& order) {
    void* own = Value<void*>(sailor, off.inventory);
    void* bag = Value<void*>(pawn, off.inventory);
    void* controller = ue::LocalPlayerController();
    if (!own || !bag || !controller) return {false, "They can't get at their things."};
    std::vector<Piece> chosen;
    std::string missing;
    const std::vector<Piece> all = Belongings(sailor);
    if (order.everything) chosen = all;
    for (const std::string& w : order.items) {
        const std::vector<Piece> m = Matching(all, w);
        if (m.empty()) missing += (missing.empty() ? "" : ", ") + w;
        for (const Piece& p : m)
            if (std::none_of(chosen.begin(), chosen.end(), [&](const Piece& c) { return c.item == p.item; })) chosen.push_back(p);
    }
    std::string done, failed;
    for (const Piece& p : chosen) {
        std::string why = TakeOff(sailor, p);
        if (why.empty() && order.toCaptain) {
            const int before = Total(bag, p.name);
            uint64_t id = p.id;  // what was worn is back in their bag as a stack of its own
            if (p.worn)
                for (const Stack& st : Stacks(own))
                    if (st.name == p.name) id = st.id;
            g_reach = own;
            Transfer(controller, own, id, p.quantity, false);
            g_reach = nullptr;
            if (Total(bag, p.name) <= before) why = "won't go into the captain's bag (it may be too full or too heavy)";
        }
        const std::string what = p.quantity > 1 ? std::format("{} {}", p.quantity, p.name) : p.name;
        if (why.empty()) done += (done.empty() ? "" : ", ") + what;
        else failed += std::format("{}{} {}", failed.empty() ? "" : "; ", what, why);
    }
    log::Info("crew: {} hand over ({}): {} | {} | missing: {}", ue::ObjectName(sailor), order.toCaptain ? "to the captain" : "off", done, failed, missing);
    std::string text = done.empty() ? "Nothing changed hands"
                       : order.toCaptain ? "Given to the captain: " + done
                                         : "Taken off or put away, now in their bag: " + done;
    if (!failed.empty()) text += ". Not done: " + failed;
    if (!missing.empty()) text += ". They have no " + missing;
    return {!done.empty(), text + "."};
}

// --- Crafting by hand ----------------------------------------------------------------------

struct Need {  // one of a recipe's requirements
    void* type;
    int amount;
    bool exact;
};
struct Requirement {  // FCraftingResourceRequirement
    float amount;
    int32_t pad0;
    void* type;
    uint8_t exact, pad1[3];
    int32_t forceMultiple, groupId, visible;
};
static_assert(sizeof(Requirement) == 0x20);

std::vector<Need> NeedsOf(void* recipe) {
    std::vector<Need> out;
    ue::TArray<Requirement> reqs{};
    if (!SafeRead(recipe, off.requirements, reqs) || !reqs.data) return out;
    for (int i = 0; i < std::clamp(reqs.num, 0, 16); ++i) {
        Requirement r{};
        if (!SafeRead(reqs.data, i * int32_t(sizeof(r)), r) || !r.type) continue;
        if (!r.visible && r.groupId != 0) continue;  // a hidden alternative
        out.push_back({r.type, std::max(1, int(r.amount + 0.5f)), r.exact != 0});
    }
    return out;
}

bool Fits(const Stack& s, const Need& n) { return n.exact ? s.cls == n.type : ue::IsChildOf(s.cls, n.type); }

int CountFor(void* inventory, const Need& n) {
    int c = 0;
    for (const Stack& s : Stacks(inventory)) c += Fits(s, n) ? s.quantity : 0;
    return c;
}

// Where a sailor takes what a recipe needs from: their own bag, the captain's, then the captain's
// containers nearby.
std::vector<void*> Sources(void* pawn, void* sailor) {
    std::vector<void*> out;
    if (void* own = Value<void*>(sailor, off.inventory)) out.push_back(own);
    if (void* bag = Value<void*>(pawn, off.inventory)) out.push_back(bag);
    const int32_t team = Value<int32_t>(pawn, off.team);
    for (const Box& b : g_boxes)
        if (ue::IsLive(b.actor) && Value<int32_t>(b.actor, off.team) == team)
            if (void* inside = Value<void*>(b.actor, off.boxInventory)) out.push_back(inside);
    return out;
}

int Possible(const std::vector<void*>& sources, const std::vector<Need>& needs) {
    int most = 1 << 20;
    for (const Need& n : needs) {
        int have = 0;
        for (void* inv : sources) have += CountFor(inv, n);
        most = std::min(most, have / n.amount);
    }
    return needs.empty() ? 0 : most;
}

// One piece's worth into the sailor's bag: from the captain's straight over, from a container by
// way of the captain's bag. False if it isn't all there.
bool TakeFor(void* pawn, void* sailor, const std::vector<Need>& needs) {
    void* own = Value<void*>(sailor, off.inventory);
    void* bag = Value<void*>(pawn, off.inventory);
    void* controller = ue::LocalPlayerController();
    if (!own || !bag || !controller) return false;
    const std::vector<void*> sources = Sources(pawn, sailor);
    for (const Need& n : needs) {
        int short_ = n.amount - CountFor(own, n);
        for (size_t i = 1; i < sources.size() && short_ > 0; ++i) {
            void* from = sources[i];
            for (const Stack& s : Stacks(from)) {
                if (short_ <= 0) break;
                if (!Fits(s, n)) continue;
                const int k = std::min(short_, s.quantity);
                if (from != bag) {  // a container: into the captain's bag first
                    g_reach = from;
                    const bool ok = Transfer(controller, from, s.id, k, false);
                    g_reach = nullptr;
                    if (!ok) continue;
                }
                // The stack in the captain's bag now: the same one, or the one it went into
                for (const Stack& b : Stacks(bag)) {
                    if (short_ <= 0) break;
                    if (b.cls != s.cls) continue;
                    const int m = std::min(short_, b.quantity);
                    const int before = CountFor(own, n);
                    g_reach = own;
                    Transfer(controller, own, b.id, m, true);
                    g_reach = nullptr;
                    short_ -= std::max(0, CountFor(own, n) - before);
                }
            }
        }
        if (CountFor(own, n) < n.amount) return false;
    }
    return true;
}

std::string Plural(const std::string& name, int n) {
    if (n == 1 || name.empty() || name.back() == 's') return name;
    return name + "s";
}

// The captain's learned recipe meant by `wanted`: the same name, else one that has all its words
// (a plural's too), the shortest of those.
struct Learned {
    void* engram;
    std::string name;
};

// The item classes the captain has learned to make: AShooterPlayerState's TSet of them, a sparse
// array of 16-byte elements (the class first) with a bit for each that's in use.
std::vector<void*> LearnedClasses() {
    std::vector<void*> out;
    void* state = Value<void*>(ue::LocalPlayerController(), off.playerState);
    if (!state || off.learned < 0) return out;
    ue::TArray<uint8_t> elements{};
    uint32_t inlineBits[4]{};
    const uint32_t* bits = nullptr;
    int32_t count = 0;
    if (!SafeRead(state, off.learned, elements) || !elements.data || !SafeRead(state, off.learned + 0x10, inlineBits) ||
        !SafeRead(state, off.learned + 0x20, bits) || !SafeRead(state, off.learned + 0x28, count))
        return out;
    for (int i = 0; i < std::clamp(std::min(elements.num, count), 0, 4000); ++i) {
        uint32_t word = 0;
        if (bits) SafeRead(bits, i / 32 * 4, word);
        else if (i < 128) word = inlineBits[i / 32];
        void* cls = nullptr;
        if ((word >> (i % 32) & 1) && SafeRead(elements.data, i * 16, cls) && cls) out.push_back(cls);
    }
    return out;
}

// The bag only holds the recipes made by hand; those made at a station are in the station. All
// that's learned is with the player; `engram` is the class's default item then.
std::vector<Learned> LearnedRecipes(void* bag) {
    std::vector<Learned> out;
    std::set<void*> seen;
    ue::TArray<void*> items{};
    if (bag && SafeRead(bag, off.items, items) && items.data)
        for (int i = 0; i < std::clamp(items.num, 0, 4000); ++i) {
            void* item = nullptr;
            if (!SafeRead(items.data, i * int32_t(sizeof(void*)), item) || !item || !Flag(item, "bIsEngram")) continue;
            std::string name = ue::ReadFString(item, off.itemName, 64);
            if (!name.empty() && seen.insert(ue::ClassOf(item)).second) out.push_back({item, std::move(name)});
        }
    const size_t inBag = out.size();
    for (void* cls : LearnedClasses()) {
        if (!seen.insert(cls).second) continue;
        void* item = ue::DefaultObject(cls);
        std::string name = item ? ue::ReadFString(item, off.itemName, 64) : std::string();
        if (!name.empty()) out.push_back({item, std::move(name)});
    }
    static size_t told = 0;
    if (out.size() != told) {
        told = out.size();
        std::string others;
        for (size_t i = inBag; i < out.size() && others.size() < 1500; ++i) others += (others.empty() ? "" : ", ") + out[i].name;
        log::Info("crew: {} recipes learned, {} of them in the bag; the others: {}", out.size(), inBag, others);
    }
    return out;
}

std::vector<std::string> RecipeWords(const std::string& text) {
    std::vector<std::string> out;
    std::string w;
    for (char c : Lower(text) + " ") {
        if (std::isalnum(static_cast<unsigned char>(c))) w += c;
        else if (!w.empty()) {
            if (w.size() > 3 && w.back() == 's' && w[w.size() - 2] != 's') w.pop_back();  // spears: spear
            out.push_back(std::move(w));
            w.clear();
        }
    }
    return out;
}

const Learned* MeantRecipe(const std::vector<Learned>& known, const std::string& wanted) {
    const std::vector<std::string> want = RecipeWords(wanted);
    const Learned* best = nullptr;
    for (const Learned& l : known) {
        const std::vector<std::string> has = RecipeWords(l.name);
        if (has == want) return &l;
        const bool all = !want.empty() && std::all_of(want.begin(), want.end(), [&](const std::string& w) {
            return std::any_of(has.begin(), has.end(), [&](const std::string& h) { return h.starts_with(w); });
        });
        if (all && (!best || l.name.size() < best->name.size())) best = &l;
    }
    return best;
}

float CraftSeconds(void* engram) {
    __try {
        return fnTimeToCraft ? fnTimeToCraft(engram) : 0.0f;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0.0f;
    }
}

// "hide armour": no recipe, but a set of them. What's worn and has the other words in its name.
std::vector<const Learned*> MeantRecipes(const std::vector<Learned>& known, const std::string& wanted) {
    if (const Learned* one = MeantRecipe(known, wanted)) return {one};
    static const std::set<std::string> kSet = {"armor", "armour", "set", "outfit", "clothes", "clothe", "clothing", "gear", "suit", "full", "complete", "whole", "a", "of", "the"};
    std::vector<std::string> want = RecipeWords(wanted);
    std::vector<const Learned*> out;
    if (!std::erase_if(want, [](const std::string& w) { return kSet.contains(w); }) || want.empty()) return out;
    for (const Learned& l : known) {
        const std::vector<std::string> has = RecipeWords(l.name);
        const bool all = std::all_of(want.begin(), want.end(), [&](const std::string& w) {
            return std::any_of(has.begin(), has.end(), [&](const std::string& h) { return h.starts_with(w); });
        });
        if (all && out.size() < 6 && Value<uint8_t>(l.engram, off.itemType) == 1) out.push_back(&l);  // EPrimalItemType::Equipment
    }
    return out;
}

// Learned recipes that sound like it, for when none is meant.
std::string AlikeRecipes(const std::vector<Learned>& known, const std::string& wanted) {
    std::string close;
    for (const std::string& w : RecipeWords(wanted))
        for (const Learned& k : known)
            if (Lower(k.name).find(w.substr(0, 5)) != std::string::npos && close.size() < 300 && close.find(k.name) == std::string::npos)
                close += (close.empty() ? "" : ", ") + k.name;
    log::Info("crew: no learned recipe of {} is meant by \"{}\"; alike: {}", known.size(), wanted, close);
    return close.empty() ? "" : " Learned, and alike: " + close + ".";
}

bool MadeIn(void* engram, void* inventory) {
    __try {
        return !fnCraftInInventory || fnCraftInInventory(engram, inventory);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// By hand, or at a station of the captain's near them.
bool CanMake(void* pawn, void* sailor, void* engram) {
    if (MadeIn(engram, Value<void*>(pawn, off.inventory))) return true;
    Vec3 me, them, at;
    if (!Where(pawn, me) || !Where(sailor, them)) return false;
    const int32_t team = Value<int32_t>(pawn, off.team);
    for (const Box& b : g_boxes) {
        if (!ue::IsLive(b.actor) || Value<int32_t>(b.actor, off.team) != team || !Where(b.actor, at)) continue;
        if (std::min(Flat(at, me), Flat(at, them)) > 3000) continue;
        if (void* inside = Value<void*>(b.actor, off.boxInventory); inside && MadeIn(engram, inside)) return true;
    }
    return false;
}

// What it's made at: the kinds of inventory its recipe asks for ("PrimalInventoryBP_Loom_C").
std::string Workshop(void* engram) {
    ue::TArray<void*> kinds{};
    std::string out;
    if (off.madeAt < 0 || !SafeRead(engram, off.madeAt, kinds) || !kinds.data) return "a workshop";
    for (int i = 0; i < std::clamp(kinds.num, 0, 4); ++i) {
        void* cls = nullptr;
        if (!SafeRead(kinds.data, i * int32_t(sizeof(void*)), cls) || !cls) continue;
        std::string name = ue::ObjectName(cls);
        if (name.ends_with("_C")) name.resize(name.size() - 2);
        if (const size_t p = name.find("BP_"); p != std::string::npos) name.erase(0, p + 3);
        std::replace(name.begin(), name.end(), '_', ' ');
        out += (out.empty() ? "" : " or ") + name;
    }
    return out.empty() ? "a workshop" : "a workshop (" + out + ")";
}

talk::Outcome CraftOne(void* pawn, void* sailor, const Learned* l, const talk::Order& order) {
    void* bag = Value<void*>(pawn, off.inventory);
    if (!bag || !Value<void*>(sailor, off.inventory)) return {false, "They have nowhere to put what they'd make."};
    if (!CanMake(pawn, sailor, l->engram)) return {false, l->name + " can't be made by hand; it takes " + Workshop(l->engram) + " of the captain's, and there's none nearby."};
    void* cls = ue::ClassOf(l->engram);
    void* recipe = cls ? ue::DefaultObject(cls) : nullptr;
    const std::vector<Need> needs = recipe ? NeedsOf(recipe) : std::vector<Need>{};
    if (needs.empty()) return {false, l->name + " can't be made: its recipe can't be read."};
    const int can = Possible(Sources(pawn, sailor), needs);
    if (can < 1) return {false, "There isn't enough for even one " + l->name + ", in the sailor's bag, the captain's or the containers nearby. It takes " + Needs(recipe) + "."};
    const int n = std::min(order.amount, can);
    const float each = std::max(2.0f, CraftSeconds(l->engram));
    Work w{sailor, NameOf(sailor), l->name, cls, n, 0, order.forSelf, each, ue::WorldTime() + each};
    g_works.push_back(w);
    log::Info("crew: {} makes {} {} ({:.0f} s each){}", ue::ObjectName(sailor), n, l->name, each, order.forSelf ? ", for themselves" : "");
    std::string text = std::format("Making {} {}, about {:.0f} seconds each{}.", n, Plural(l->name, n), each,
                                   order.forSelf ? ", to keep" : ", for the captain's bag");
    if (n < order.amount) text += std::format(" There's only enough for {}, not {}; it takes {} each.", n, order.amount, Needs(recipe));
    return {true, text};
}

talk::Outcome Craft(void* pawn, void* sailor, const talk::Order& order) {
    const std::vector<Learned> known = LearnedRecipes(Value<void*>(pawn, off.inventory));
    const std::vector<const Learned*> meant = MeantRecipes(known, order.gather);
    if (meant.empty()) return {false, "None of the captain's recipes is called " + order.gather + "." + AlikeRecipes(known, order.gather)};
    talk::Outcome all{false, ""};
    for (const Learned* l : meant) {
        const talk::Outcome one = CraftOne(pawn, sailor, l, order);
        all.ok |= one.ok;
        all.text += (all.text.empty() ? "" : " ") + one.text;
    }
    return all;
}

void Works() {
    void* world = ue::World();
    if (world != g_workWorld) g_works.clear(), g_workWorld = world;
    void* pawn = ue::LocalPawn();
    if (!pawn || g_works.empty()) return;
    const double now = ue::WorldTime();
    std::set<void*> working;  // one order at a time each; the rest wait their turn
    for (auto it = g_works.begin(); it != g_works.end();) {
        Work& w = *it;
        if (!ue::IsLive(w.actor) || !Alive(w.actor)) {
            it = g_works.erase(it);
            continue;
        }
        if (!working.insert(w.actor).second) {  // waiting: its first piece takes its time once it's up
            w.next = now + w.each;
            ++it;
            continue;
        }
        if (now < w.next) {
            ++it;
            continue;
        }
        void* recipe = ue::DefaultObject(w.cls);
        const std::vector<Need> needs = recipe ? NeedsOf(recipe) : std::vector<Need>{};
        void* own = Value<void*>(w.actor, off.inventory);
        void* bag = Value<void*>(pawn, off.inventory);
        bool ok = !needs.empty() && own && bag && TakeFor(pawn, w.actor, needs) && Recipe(recipe, own, true) == 1;
        if (ok) ok = AddItems(w.cls, w.forSelf ? own : bag, 1);
        if (ok) ++w.made, w.next = now + w.each;
        const std::string what = std::format("{} {}", w.made, Plural(w.item, w.made));
        if (!ok) {
            log::Info("crew: {} stopped making {} after {}", ue::ObjectName(w.actor), w.item, w.made);
            talk::Happened(std::format("{} stopped making {} after {}: what it takes ran out ({})", w.sailor, Plural(w.item, 2), what,
                                       recipe ? Needs(recipe) : std::string("?")));
        } else if (w.made >= w.wanted) {
            log::Info("crew: {} made {}", ue::ObjectName(w.actor), what);
            std::string on;  // what's made for oneself is put on or taken in hand at once
            if (w.forSelf && PutOn(w.actor, w.item).empty()) on = std::format(", and put on or took in hand a {}", w.item);
            if (!w.quiet) talk::Happened(w.forSelf ? std::format("{} finished making {} and kept them{}", w.sailor, what, on)
                                     : std::format("{} finished making {} and put them in the captain's bag", w.sailor, what));
        } else {
            ++it;
            continue;
        }
        it = g_works.erase(it);
    }
}

std::string TripText(const Trip& t) {
    if (t.body) switch (t.stage) {
            case Trip::kGoing: return "walking off to the dead " + t.what;
            case Trip::kWorking: return "butchering the " + t.what;
            default: return std::string(t.reached ? "coming back with what the " : "coming back empty-handed from the ") + t.what + (t.reached ? " gave" : "");
        }
    switch (t.stage) {
        case Trip::kGoing: return "walking off to gather " + t.what;
        case Trip::kWorking: return "gathering " + t.what;
        default: return std::string(t.reached ? "coming back from gathering " : "coming back empty-handed from gathering ") + t.what;
    }
}

// What's asked for: words of three letters and more, plurals cut ("berries" finds "Berry").
std::vector<std::string> Words(const std::string& what) {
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
    return words;
}

// Sends them off on the trip: they stop following and walk. The order's answer.
talk::Outcome SetOff(void* pawn, void* sailor, Trip trip, float distance, const std::string& doing) {
    const double now = ue::WorldTime();
    if (trip.following) Tell(pawn, sailor, kStopFollowing, nullptr);
    const int walk = Walk(sailor, trip.goal);
    if (walk <= 0) {
        if (trip.following) Tell(pawn, sailor, kFollowMe, nullptr);
        log::Info("crew: {} can't walk off {} ({})", ue::ObjectName(sailor), doing, walk);
        return {false, walk < 0 ? "They can't get away just now." : "They can't find a way there."};
    }
    trip.stage = walk == 1 ? Trip::kWorking : Trip::kGoing;
    trip.until = now + (walk == 1 ? kWorkSeconds : kWalkSeconds);
    trip.look = now + kLookEvery;
    trip.last = trip.home;
    log::Info("crew: {} off {}, {:.0f} m away", ue::ObjectName(sailor), doing, distance / 100);
    g_trips.push_back(std::move(trip));
    return {true, std::format("They walk off {}, {:.0f} m away, and will be back shortly.", doing, distance / 100)};
}

// Whether one of `words` is what a thing is called. Resources are named by sort ("Reeds",
// "Sandstone"); what sort of thing they are (`kind`) is in the classes they derive from ("Thatch",
// "Stone"), so those names count as well.
bool Called(void* cls, const std::vector<std::string>& words, std::string* kind = nullptr) {
    const std::string name = NameOfClass(cls);
    std::string all = Lower(name + " " + ue::ObjectName(cls));
    int depth = 0;
    for (void* c = ue::SuperOf(cls); c && depth < 8; c = ue::SuperOf(c), ++depth) {
        const std::string object = ue::ObjectName(c);
        if (object == "PrimalItem" || object == "PrimalItemResource" || object == "PrimalItemResource_C") break;
        const std::string generic = NameOfClass(c);
        all += " " + Lower(generic + " " + object);
        if (kind && kind->empty() && !generic.empty() && generic != name) *kind = generic;
    }
    // A word counts at the start of one of theirs: "fur" isn't "sulfur".
    return std::any_of(words.begin(), words.end(), [&](const std::string& x) {
        for (size_t p = all.find(x); p != std::string::npos; p = all.find(x, p + 1))
            if (p == 0 || !std::isalpha(static_cast<unsigned char>(all[p - 1]))) return true;
        return false;
    });
}

// Off to the nearest plant or rock of those kinds (class and how much of it grows). `most`: what
// they bring back, all together; `plan`, `goal`: what it's for, if it's part of a list.
talk::Outcome GatherThese(void* pawn, void* sailor, const std::string& what, const std::map<void*, Patch>& growing,
                          std::vector<std::pair<float, void*>> kinds, int most = kHaul, int plan = 0, int goal = -1) {
    Vec3 at;
    if (!Where(sailor, at)) return {false, "The sailor can't be found."};
    std::sort(kinds.begin(), kinds.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    kinds.resize(std::min<size_t>(kinds.size(), 3));

    // Where: the nearest plant or rock of those kinds, and there a step short of it, on their side.
    Vec3 spot{};
    float best = FLT_MAX;
    for (const auto& [weight, cls] : kinds)
        if (const Patch& p = growing.at(cls); p.d2 < best) best = p.d2, spot = p.nearest;
    const float dx = at.x - spot.x, dy = at.y - spot.y, d = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
    const float step = std::min(150.0f, d);
    const Vec3 spotBy{spot.x + dx / d * step, spot.y + dy / d * step, spot.z};

    Trip trip{sailor, NameOf(sailor), what, at, spotBy, ue::ReadWeakObject(sailor, off.following) == pawn, {}};
    float sum = 0;
    for (const auto& k : kinds) sum += k.first;
    std::string list;
    for (const auto& [weight, cls] : kinds) {
        trip.haul.push_back({cls, std::max(plan ? 1 : 5, int(most * weight / sum))});
        list += (list.empty() ? "" : ", ") + NameOfClass(cls);
    }
    trip.plan = plan, trip.goal_ = goal;
    return SetOff(pawn, sailor, std::move(trip), d, "to gather " + list);
}

talk::Outcome Gather(void* pawn, void* sailor, const std::string& what) {
    Vec3 at;
    if (!Where(sailor, at)) return {false, "The sailor can't be found."};
    if (RaftOf(sailor)) return {false, "There's nothing to gather on a ship; they'd have to be ashore."};
    const std::map<void*, Patch> growing = Growing(at, 6000);
    if (growing.empty()) return {false, "Nothing grows around here to gather."};
    const std::vector<std::string> words = Words(what);
    std::vector<std::pair<float, void*>> kinds;
    std::string there;
    for (const auto& [cls, patch] : growing) {
        const std::string name = NameOfClass(cls);
        if (name.empty()) continue;
        std::string kind;
        const bool called = Called(cls, words, &kind);
        if (there.size() < 400) there += (there.empty() ? "" : ", ") + name + (kind.empty() ? "" : " (" + kind + ")");
        if (words.empty() || called) kinds.push_back({patch.weight, cls});
    }
    if (kinds.empty()) {
        log::Info("crew: nothing like '{}' around; there is: {}", what, there);
        return {false, "None of that grows around here. There is: " + there + "."};
    }
    return GatherThese(pawn, sailor, what, growing, std::move(kinds));
}

talk::Outcome ToBody(void* pawn, void* sailor, void* body, int plan = 0, int goal = -1) {
    Vec3 at, b;
    if (!Where(sailor, at) || !Where(body, b)) return {false, "The sailor can't be found."};
    const std::string name = Lower(NameOf(body));
    const float dx = at.x - b.x, dy = at.y - b.y, d = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
    const float step = std::min(120.0f, d);
    const Vec3 spot{b.x + dx / d * step, b.y + dy / d * step, b.z};
    Trip trip{sailor, NameOf(sailor), name, at, spot, ue::ReadWeakObject(sailor, off.following) == pawn, {}};
    trip.body = body;
    trip.plan = plan, trip.goal_ = goal;
    return SetOff(pawn, sailor, std::move(trip), d, "to the dead " + name);
}

// A dead beast near the captain, fetched: they walk to it, butcher it and bring back what it
// gives, as the captain would get with a knife.
talk::Outcome Fetch(void* pawn, void* sailor, const std::string& what) {
    Vec3 at, me;
    if (!Where(sailor, at) || !Where(pawn, me)) return {false, "The sailor can't be found."};
    std::vector<std::string> words = Words(what);
    static const char* const kAnything[] = {"body", "kill", "carcass", "corpse", "dead", "that", "this", "meat", "catch", "thing", "beast", "animal", "one", "over", "there", "here"};
    std::erase_if(words, [](const std::string& w) { return std::find(std::begin(kAnything), std::end(kAnything), w) != std::end(kAnything); });
    void* best = nullptr;
    float bestD = FLT_MAX;
    std::string there, bestName;
    for (void* actor : PawnsAround(ue::World(), me, 6000)) {
        if (!ue::IsA(actor, "PrimalCharacter") || ue::IsA(actor, "ShooterCharacter") || ue::IsA(actor, "PrimalRaft") || Alive(actor)) continue;
        if (std::any_of(g_trips.begin(), g_trips.end(), [&](const Trip& t) { return t.body == actor; })) continue;  // somebody's at it
        Vec3 b;
        if (!Where(actor, b)) continue;
        const std::string name = NameOf(actor);
        if (there.size() < 300 && there.find(name) == std::string::npos) there += (there.empty() ? "" : ", ") + name;
        const std::string all = Lower(name + " " + ue::ClassName(actor));
        if (!words.empty() && std::none_of(words.begin(), words.end(), [&](const std::string& x) { return all.find(x) != std::string::npos; })) continue;
        const float d = Flat(b, me);
        if (d < bestD) bestD = d, best = actor, bestName = name;
    }
    if (!best) {
        log::Info("crew: no dead '{}' around; there is: {}", what, there);
        return {false, there.empty() ? "There's no dead beast anywhere near the captain." : "Nothing like that lies dead near the captain. There is: " + there + "."};
    }
    return ToBody(pawn, sailor, best);
}

void Destroy(void* actor) {
    if (!fnDestroy) return;
    __try {
        fnDestroy(actor, false, true);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// What cutting up a dead beast is done by, and what that gives: (class, weight).
void* HarvestOf(void* body) {
    void* harvest = Value<void*>(body, off.deathHarvest);
    return harvest ? harvest : ue::DefaultObject(Value<void*>(body, off.deathHarvestClass));
}

std::vector<std::pair<void*, float>> GivesOf(void* harvest) {
    struct Entry {  // FHarvestResourceEntry
        uint8_t head[0xC];
        float weight;
        uint8_t pad[8];
        void* item;
        uint8_t rest[0x58];
    };
    static_assert(sizeof(Entry) == 0x78);
    std::vector<std::pair<void*, float>> gives;
    for (const int32_t list : {off.harvest, off.baseHarvest}) {
        ue::TArray<Entry> entries{};
        if (!harvest || !SafeRead(harvest, list, entries) || !entries.data) continue;
        for (int k = 0; k < std::clamp(entries.num, 0, 8); ++k) {
            Entry e{};
            if (SafeRead(entries.data, k * int32_t(sizeof(Entry)), e) && e.item && e.weight > 0 &&
                std::none_of(gives.begin(), gives.end(), [&](const auto& g) { return g.first == e.item; }))
                gives.push_back({e.item, e.weight});
        }
        if (!gives.empty()) break;
    }
    return gives;
}

// What the dead beast gives, cut up: as many as its harvesting would give, by the weights of its
// entries. The body's gone after.
void Butcher(Trip& t) {
    void* harvest = ue::IsLive(t.body) && !Alive(t.body) ? HarvestOf(t.body) : nullptr;
    if (!harvest) {
        t.reached = false;
        return;
    }
    const std::vector<std::pair<void*, float>> gives = GivesOf(harvest);
    const float health = Value<float>(harvest, off.harvestHealth, 100), interval = std::max(1.0f, Value<float>(harvest, off.giveInterval, 10));
    const int total = std::clamp(int(std::lround(health / interval * 2)), 3, 80);
    float sum = 0;
    for (const auto& g : gives) sum += g.second;
    std::string list;
    for (const auto& [cls, weight] : gives) {
        t.haul.push_back({cls, std::max(1, int(std::lround(total * weight / sum)))});
        list += std::format("{}{} {}", list.empty() ? "" : ", ", t.haul.back().second, ue::ObjectName(cls));
    }
    log::Info("crew: {} butchered the {}: harvest health {:.0f} every {:.0f}, {}", ue::ObjectName(t.actor), t.what, health, interval, list);
    Destroy(t.body);
    t.body = reinterpret_cast<void*>(1);  // still a fetch, but nothing to look at any more
}

void HandOver(void* pawn, const Trip& t) {
    void* bag = Value<void*>(pawn, off.inventory);
    std::string got;
    int total = 0;
    if (t.reached)
        for (const auto& [cls, amount] : t.haul) {
            const int most = std::max(1, Value<int32_t>(ue::DefaultObject(cls), off.maxQuantity, 100));
            int given = 0;
            for (int left = amount; left > 0 && bag;) {
                const int n = std::min(left, most);
                if (!AddItems(cls, bag, n)) break;
                left -= n, given += n;
            }
            total += given;
            if (given) got += std::format("{}{} {}", got.empty() ? "" : ", ", given, NameOfClass(cls));
        }
    const std::string errand = t.body ? "fetching the " + t.what : "gathering " + t.what;
    log::Info("crew: {} back from {}: {}", ue::ObjectName(t.actor), errand, got);
    if (PlanGot(t, total)) return;  // told once it's all there
    if (!t.reached) talk::Happened(std::format("{} came back from {} empty-handed: they couldn't get to it", t.name, errand));
    else if (got.empty() && t.haul.empty()) talk::Happened(std::format("{} came back from {} empty-handed: there was nothing on it worth taking", t.name, errand));
    else if (got.empty()) talk::Happened(std::format("{} came back from {}, empty-handed: the captain's bag was full", t.name, errand));
    else talk::Happened(std::format("{} came back from {} and put {} in the captain's bag", t.name, errand, got));
}

// --- Getting a list of things -------------------------------------------------------------------

// "Get everything for a grappling hook", "I need more wood and metal": a list that one or more
// sailors work off, trip after trip, until it's all in the captain's bag; parts made by hand are
// made then, and the thing itself if it's wanted. What the captain puts in the bag meanwhile counts.
constexpr int kAFullHaul = 100;        // of a thing, when the captain doesn't say how much
constexpr float kPlanReach = 12000;    // cm around a sailor where they look for it
constexpr double kPlanWaits = 300;     // s nobody can go on before it's given up

struct Goal {
    std::string name;
    void* type = nullptr;              // a recipe's need; null: by `words`
    bool exact = false;
    std::vector<std::string> words;
    int want = 0;                      // more than there was at the start
    int base = 0;                      // what there was (type)
    int got = 0;                       // brought so far (words)
    int fails = 0;
    bool done = false;                 // all there once: what the making uses up isn't fetched again
    std::string cant;                  // why it's not to be had
};
struct Step {
    std::string item;
    int amount;
    bool forSelf = false;
};
struct Plan {
    int id = 0;
    std::vector<void*> who;
    std::vector<Goal> goals;
    std::vector<Step> steps;           // to make, in order, once the goals are met
    size_t step = 0;
    std::string forWhat, note;         // "a Grappling Hook"; what's left for the captain to do
    int trips = 0;
    double next = 0, waitingSince = 0;
};
std::vector<Plan> g_plans;
void* g_planWorld = nullptr;
int g_lastPlan = 0;

// Looking over all that grows takes a moment: once a minute is enough while they stay around.
const std::map<void*, Patch>& GrowingNear(const Vec3& at) {
    static std::map<void*, Patch> cached;
    static Vec3 where;
    static void* world = nullptr;
    static double when = 0;
    const double now = ue::WorldTime();
    if (world != ue::World() || now < when || now > when + 60 || Flat(at, where) > 2000)
        cached = Growing(at, kPlanReach), where = at, world = ue::World(), when = now;
    return cached;
}

bool IsFor(void* cls, const Goal& g) {
    if (g.type) return g.exact ? cls == g.type : ue::IsChildOf(cls, g.type);
    return Called(cls, g.words);
}

std::string NeedName(void* type) {
    std::string name = NameOfClass(type);
    if (!name.empty()) return name;
    name = ue::ObjectName(type);
    if (const size_t p = name.rfind("PrimalItemResource_", 0); p == 0) name.erase(0, 19);
    for (const char* tail : {"_C", "_BASE"})
        if (name.ends_with(tail)) name.resize(name.size() - std::strlen(tail));
    return name;
}

// What the captain has of it, in the bag and the containers nearby, and the first sailor.
int HaveOf(void* pawn, const Plan& p, void* type, bool exact) {
    int have = 0;
    for (void* inv : Sources(pawn, p.who.front())) have += CountFor(inv, {type, 1, exact});
    return have;
}

int LeftOf(void* pawn, const Plan& p, const Goal& g) {
    if (g.done) return 0;
    return std::max(0, g.type ? g.base + g.want - HaveOf(pawn, p, g.type, g.exact) : g.want - g.got);
}

// On its way already.
int Coming(const Plan& p, int goal) {
    int n = 0;
    for (const Trip& t : g_trips)
        if (t.plan == p.id && t.goal_ == goal) {
            int carried = 0;
            for (const auto& [cls, amount] : t.haul) carried += amount;
            n += carried ? carried : kAFullHaul / 4;  // a beast: not known until it's cut up
        }
    return n;
}

// The nearest dead beast that gives it and nobody is at yet.
void* BodyFor(void* pawn, const Goal& g) {
    Vec3 me, b;
    void* best = nullptr;
    float bestD = FLT_MAX;
    if (!Where(pawn, me)) return nullptr;
    for (void* actor : PawnsAround(ue::World(), me, 6000)) {
        if (!ue::IsA(actor, "PrimalCharacter") || ue::IsA(actor, "ShooterCharacter") || ue::IsA(actor, "HumanDinoCharacter") ||
            ue::IsA(actor, "PrimalRaft") || Alive(actor) || !Where(actor, b))
            continue;
        if (std::any_of(g_trips.begin(), g_trips.end(), [&](const Trip& t) { return t.body == actor; })) continue;
        const auto gives = GivesOf(HarvestOf(actor));
        if (std::none_of(gives.begin(), gives.end(), [&](const auto& x) { return IsFor(x.first, g); })) continue;
        if (const float d = Flat(b, me); d < bestD) bestD = d, best = actor;
    }
    return best;
}

bool Grows(const Vec3& at, const Goal& g) {
    const auto& growing = GrowingNear(at);
    return std::any_of(growing.begin(), growing.end(), [&](const auto& k) { return IsFor(k.first, g); });
}

// One sailor off for the part of the list that needs it most. False if there's nothing for them.
bool NextTrip(void* pawn, Plan& p, void* sailor) {
    Vec3 at;
    if (!Where(sailor, at)) return false;
    int best = -1, bestLeft = 0, bestOn = 1 << 20;
    for (int i = 0; i < int(p.goals.size()); ++i) {
        if (!p.goals[i].cant.empty()) continue;
        const int left = LeftOf(pawn, p, p.goals[i]) - Coming(p, i);
        const int on = int(std::count_if(g_trips.begin(), g_trips.end(), [&](const Trip& t) { return t.plan == p.id && t.goal_ == i; }));
        if (left > 0 && (on < bestOn || (on == bestOn && left > bestLeft))) best = i, bestLeft = left, bestOn = on;
    }
    if (best < 0) return false;
    Goal& g = p.goals[best];
    talk::Outcome outcome;
    std::vector<std::pair<float, void*>> kinds;
    const auto& growing = GrowingNear(at);
    for (const auto& [cls, patch] : growing)
        if (IsFor(cls, g)) kinds.push_back({patch.weight, cls});
    if (!kinds.empty()) {
        outcome = GatherThese(pawn, sailor, Lower(g.name), growing, std::move(kinds), std::clamp(bestLeft, 5, kHaul), p.id, best);
    } else if (void* body = BodyFor(pawn, g)) {
        outcome = ToBody(pawn, sailor, body, p.id, best);
    } else {
        g.cant = "there's none around here";
        return false;
    }
    if (outcome.ok) ++p.trips;
    else if (++g.fails >= 3) g.cant = "they can't get to it";
    return outcome.ok;
}

// A trip of a plan's is over: `given` went into the captain's bag. False if it's no plan's.
bool PlanGot(const Trip& t, int given) {
    if (!t.plan) return false;
    const auto p = std::find_if(g_plans.begin(), g_plans.end(), [&](const Plan& x) { return x.id == t.plan; });
    if (p == g_plans.end() || t.goal_ < 0 || t.goal_ >= int(p->goals.size())) return false;
    Goal& g = p->goals[t.goal_];
    if (!t.reached || t.haul.empty()) {
        if (++g.fails >= 3) g.cant = "they can't get to it";
    } else if (!given) {
        for (Goal& any : p->goals) any.cant = "the captain's bag is full";
    } else if (!g.type) {
        for (const auto& [cls, amount] : t.haul) g.got += IsFor(cls, g) ? amount : 0;
    }
    return true;
}

void LeavePlan(void* actor) {
    for (Plan& p : g_plans) std::erase(p.who, actor);
    if (std::erase_if(g_plans, [](const Plan& p) { return p.who.empty(); })) log::Info("crew: a plan is off, nobody's left for it");
}

std::string PlanText(const void* actor) {
    void* pawn = ue::LocalPawn();
    for (const Plan& p : g_plans) {
        if (!pawn || std::find(p.who.begin(), p.who.end(), actor) == p.who.end()) continue;
        std::string left;
        for (const Goal& g : p.goals)
            if (const int n = LeftOf(pawn, p, g); n > 0 && g.cant.empty()) left += std::format("{}{} {}", left.empty() ? "" : ", ", n, g.name);
        return std::format("getting what's needed{}{}", p.forWhat.empty() ? "" : " for " + p.forWhat, left.empty() ? "" : ", still to come: " + left);
    }
    return {};
}

// Adds `amount` of a thing to the list: what's there already counts (once), parts that are made by
// hand become their own ingredients and a step.
void Want(void* pawn, Plan& p, const std::vector<Learned>& known, std::map<void*, int>& used, const Need& n, int amount, int depth) {
    int& taken = used[n.type];
    const int there = std::clamp(HaveOf(pawn, p, n.type, n.exact) - taken, 0, amount);
    taken += there;
    const int missing = amount - there;
    if (missing <= 0) return;
    Goal g;
    g.name = NeedName(n.type), g.type = n.type, g.exact = n.exact, g.want = missing, g.base = HaveOf(pawn, p, n.type, n.exact);
    Vec3 at;
    if (depth < 3 && Where(p.who.front(), at) && !Grows(at, g))
        for (const Learned& l : known) {
            void* cls = ue::ClassOf(l.engram);
            if (!cls || !IsFor(cls, g) || !CanMake(pawn, p.who.front(), l.engram)) continue;
            const std::vector<Need> needs = NeedsOf(ue::DefaultObject(cls));
            if (needs.empty()) continue;
            for (const Need& part : needs) Want(pawn, p, known, used, part, part.amount * missing, depth + 1);
            p.steps.push_back({l.name, missing});
            return;
        }
    if (Lower(g.name).find("ingot") != std::string::npos) {  // smelted from ore, two for one
        p.note = std::format("the {} still have to be smelted from the ore, in a forge", Plural(g.name, 2));
        g = {};
        g.name = "Metal", g.words = {"metal"}, g.want = missing * 2;
        for (void* inv : Sources(pawn, p.who.front()))  // ore that's there counts
            for (const Stack& s : Stacks(inv))
                if (Called(s.cls, g.words) && Lower(s.name).find("ingot") == std::string::npos) g.want -= s.quantity;
        if (g.want <= 0) return;
    }
    for (Goal& other : p.goals)
        if (other.type == g.type && other.exact == g.exact && other.words == g.words) {
            other.want += g.want;
            return;
        }
    p.goals.push_back(std::move(g));
}

talk::Outcome GetSupplies(void* pawn, const talk::Order& order) {
    Plan p;
    p.id = ++g_lastPlan;
    std::string cannot;
    for (int id : order.who) {
        const auto known = std::find_if(g_crew.begin(), g_crew.end(), [id](const Known& k) { return k.id == id; });
        if (known == g_crew.end() || !ue::IsLive(known->actor) || !Alive(known->actor)) continue;
        if (party::OutCold(known->actor)) cannot = "They're out cold and can't hear it.";
        else if (climb::OnWall(known->actor)) cannot = "They're climbing a wall after the captain. Once they're up.";
        else if (Posted(known->actor)) cannot = "They're at a station and would have to leave it first.";
        else if (RaftOf(known->actor)) cannot = "They're aboard a ship; they have to be ashore to get things.";
        else p.who.push_back(known->actor);
    }
    if (p.who.empty()) return {false, cannot.empty() ? "That sailor isn't here." : cannot};
    void* bag = Value<void*>(pawn, off.inventory);
    if (!bag) return {false, "The captain has no bag."};
    const std::vector<Learned> known = LearnedRecipes(bag);
    std::map<void*, int> used;

    if (!order.gather.empty()) {
        const std::vector<const Learned*> meant = MeantRecipes(known, order.gather);
        if (meant.empty())
            return {false, "None of the captain's recipes is called " + order.gather + ", so nobody knows what it takes." + AlikeRecipes(known, order.gather)};
        const int n = std::max(1, order.amount);
        std::vector<Step> last;
        for (const Learned* l : meant) {
            void* cls = ue::ClassOf(l->engram);
            const std::vector<Need> needs = cls ? NeedsOf(ue::DefaultObject(cls)) : std::vector<Need>{};
            if (needs.empty()) return {false, l->name + ": its recipe can't be read."};
            p.forWhat += std::format("{}{} {}", p.forWhat.empty() ? "" : ", ", n, Plural(l->name, n));
            for (const Need& need : needs) Want(pawn, p, known, used, need, need.amount * n, 0);
            if (!order.thenMake) continue;
            if (CanMake(pawn, p.who.front(), l->engram)) last.push_back({l->name, n, order.forSelf});
            else p.note += std::format("{}the {} itself is made at {}, and there's none nearby", p.note.empty() ? "" : ", and ", l->name, Workshop(l->engram));
        }
        if (p.note.empty()) p.steps.insert(p.steps.end(), last.begin(), last.end());
    }
    Vec3 at;
    Where(p.who.front(), at);
    for (const auto& m : order.put) {
        Goal g;
        g.name = m.item, g.words = Words(m.item), g.want = m.amount > 0 ? m.amount : kAFullHaul;
        if (g.words.empty()) continue;
        if (!Grows(at, g) && !BodyFor(pawn, g))  // something that's made?
            if (const Learned* l = MeantRecipe(known, m.item); l && CanMake(pawn, p.who.front(), l->engram)) {
                const int n = std::max(1, m.amount);
                for (const Need& need : NeedsOf(ue::DefaultObject(ue::ClassOf(l->engram)))) Want(pawn, p, known, used, need, need.amount * n, 1);
                p.steps.push_back({l->name, n});
                continue;
            }
        p.goals.push_back(std::move(g));
    }
    if (p.goals.empty() && p.steps.empty())
        return p.forWhat.empty() ? talk::Outcome{false, "Get what?"}
                                 : talk::Outcome{true, "Everything for " + p.forWhat + " is there already" + (p.note.empty() ? "." : "; " + p.note + ".")};

    // What can't be had is said right away; the rest is set about.
    std::string get, cant;
    for (Goal& g : p.goals) {
        if (!Grows(at, g) && !BodyFor(pawn, g)) g.cant = "there's none around here";
        std::string& list = g.cant.empty() ? get : cant;
        list += std::format("{}{} {}", list.empty() ? "" : ", ", g.want, g.name);
    }
    if (get.empty() && !cant.empty()) {
        std::string there;
        for (const auto& [cls, patch] : GrowingNear(at))
            if (const std::string name = NameOfClass(cls); !name.empty() && there.size() < 300) there += (there.empty() ? "" : ", ") + name;
        return {false, "Still missing: " + cant + ", and none of it grows or lies dead around here. There is: " + there + "."};
    }
    std::string make;
    for (const Step& s : p.steps) make += std::format("{}{} {}", make.empty() ? "" : ", then ", s.amount, Plural(s.item, s.amount));
    std::string text = std::format("{} {} at it", p.who.size(), p.who.size() > 1 ? "sailors are" : "sailor is");
    if (!get.empty()) text += ", trip after trip until it's all there. To get: " + get;
    if (!cant.empty()) text += ". Not to be had around here: " + cant;
    if (!make.empty()) text += (cant.empty() ? ". Then they make: " : ". Without it they can't make: ") + make;
    if (!p.note.empty()) text += ". Left over: " + p.note;
    log::Info("crew: plan {}: {}", p.id, text);
    for (void* actor : p.who) CallOff(actor);
    g_plans.push_back(std::move(p));
    return {true, text + "."};
}

void Plans() {
    if (ue::World() != g_planWorld) g_plans.clear(), g_planWorld = ue::World();
    void* pawn = ue::LocalPawn();
    if (g_plans.empty() || !pawn || !Alive(pawn) || Value<uint8_t>(pawn, off.role) != kAuthority) return;
    const double now = ue::WorldTime();
    for (size_t i = 0; i < g_plans.size(); ++i) {
        Plan& p = g_plans[i];
        if (now < p.next) continue;
        p.next = now + 1;
        std::erase_if(p.who, [](void* a) { return !ue::IsLive(a) || !Alive(a); });
        const auto out = [&] { return std::any_of(g_trips.begin(), g_trips.end(), [&](const Trip& t) { return t.plan == p.id; }); };
        std::string end;  // how it came out, once it's over
        if (p.who.empty()) {
            if (out()) continue;
            log::Info("crew: plan {}: nobody's left", p.id);
            g_plans.erase(g_plans.begin() + ptrdiff_t(i--));
            continue;
        }
        int sumWant = 0;
        bool open = false, missing = false;
        for (Goal& g : p.goals) {
            sumWant += g.want;
            if (LeftOf(pawn, p, g) <= 0) continue;
            if (g.cant.empty() && p.trips > 6 + sumWant / 10) g.cant = "it took too many trips";
            open |= g.cant.empty();
            missing |= !g.cant.empty();
        }
        bool waits = false;
        if (open) {
            bool sent = false;
            for (void* actor : p.who) {
                if (TripOf(actor)) continue;
                if (RaftOf(actor) || Posted(actor) || party::OutCold(actor) || !climb::Doing(actor).empty() || Fighting(actor)) continue;
                if (NextTrip(pawn, p, actor)) {
                    sent = true;
                    break;  // the next one a second later
                }
            }
            waits = !sent && !out();
        } else if (out()) {
            continue;
        } else if (!missing && p.step < p.steps.size()) {
            void* maker = p.who.front();
            if (std::any_of(g_works.begin(), g_works.end(), [&](const Work& w) { return w.actor == maker; })) continue;
            for (Goal& g : p.goals) g.done = true;
            const Step s = p.steps[p.step++];
            const bool last = p.step == p.steps.size();
            talk::Order make;
            make.gather = s.item, make.amount = s.amount, make.forSelf = s.forSelf;
            const talk::Outcome outcome = Craft(pawn, maker, make);
            if (!outcome.ok) end = std::format("but {} can't be made: {}", s.item, outcome.text);
            else g_works.back().quiet = !last;
            if (outcome.ok && !last) continue;
            if (outcome.ok && p.note.empty()) {  // its maker tells when it's done
                log::Info("crew: plan {}: making the last of it", p.id);
                g_plans.erase(g_plans.begin() + ptrdiff_t(i--));
                continue;
            }
        }
        if (waits) {
            if (!p.waitingSince) p.waitingSince = now;
            if (now - p.waitingSince < kPlanWaits) continue;
            for (Goal& g : p.goals)
                if (g.cant.empty() && LeftOf(pawn, p, g) > 0) g.cant = "they couldn't go on";
        } else {
            p.waitingSince = 0;
            if (open) continue;
        }

        std::string names, got, cant;
        for (void* a : p.who) names += (names.empty() ? "" : " and ") + NameOf(a);
        for (const Goal& g : p.goals) {
            const int left = LeftOf(pawn, p, g);
            if (g.want > left) got += std::format("{}{} {}", got.empty() ? "" : ", ", g.want - left, g.name);
            if (left > 0) cant += std::format("{}{} {} ({})", cant.empty() ? "" : ", ", left, g.name, g.cant);
        }
        std::string text = names + (cant.empty() ? " got everything the captain asked for" : " brought what they could");
        if (!p.forWhat.empty()) text += ", for " + p.forWhat;
        if (!got.empty()) text += ": " + got + " are in the captain's bag";
        if (!cant.empty()) text += "; still missing: " + cant;
        if (!end.empty()) text += ", " + end;
        if (!p.note.empty()) text += "; " + p.note;
        log::Info("crew: plan {} over: {}", p.id, text);
        g_plans.erase(g_plans.begin() + ptrdiff_t(i--));
        talk::Happened(text);
    }
}

// Moves the trips along: arrived, done working, back with the captain.
void Trips() {
    if (ue::World() != g_tripWorld) g_trips.clear(), g_returns.clear(), g_shipRuns.clear(), g_routes.clear(), g_shipOf.clear(), g_captainShip = nullptr, g_tripWorld = ue::World();
    if (g_trips.empty()) return;
    void* pawn = ue::LocalPawn();
    Vec3 me;
    const bool here = pawn && Where(pawn, me) && Alive(pawn) && Value<uint8_t>(pawn, off.role) == kAuthority;
    const double now = ue::WorldTime();
    for (auto it = g_trips.begin(); it != g_trips.end();) {
        Trip& t = *it;
        Vec3 at;
        if (!ue::IsLive(t.actor) || !Alive(t.actor) || !Where(t.actor, at)) {
            it = g_trips.erase(it);
            continue;
        }
        if (t.stage == Trip::kGoing) {
            const float left = Flat(at, t.goal);
            bool arrived = left < kThere;
            if (!arrived && now >= t.look) {  // still getting closer? Else ask again, and in the end make do
                t.stuck = Flat(at, t.last) < 50 ? t.stuck + 1 : 0;
                t.last = at;
                t.look = now + kLookEvery;
                if (t.stuck >= 2 && left < kNearEnough) arrived = true;
                else if (t.stuck && !Walking(t.actor)) Walk(t.actor, t.goal);
            }
            if (arrived) {
                t.stage = Trip::kWorking;
                t.until = now + kWorkSeconds;
                Stop(t.actor);  // and stay there
                log::Info("crew: {} at work gathering {}", ue::ObjectName(t.actor), t.what);
            } else if (now >= t.until || t.stuck >= 4) {
                t.reached = false;
                log::Info("crew: {} couldn't get to the {}, {:.0f} m short", ue::ObjectName(t.actor), t.what, left / 100);
                GoBack(pawn, t);
            }
        } else if (t.stage == Trip::kWorking) {
            if (now >= t.until) {
                if (t.body && t.body != reinterpret_cast<void*>(1)) Butcher(t);
                GoBack(pawn, t);
            }
        } else if (here) {
            const float toMe = Flat(at, me);
            if (toMe < kHandOver || (Flat(at, t.home) < kThere && toMe < kEarshot)) {
                HandOver(pawn, t);
                it = g_trips.erase(it);
                continue;
            }
        }
        ++it;
    }
}

// --- Bringing a ship round ---------------------------------------------------------------------

// Ships don't override TeleportTo; it ends in APrimalRaft::TeleportSucceeded, which moves those standing aboard along.
bool MoveShip(void* ship, const Vec3& at, float yaw) {
    const Vec3 rotation{0, yaw, 0};  // pitch, yaw, roll
    __try {
        return fnTeleportTo(ship, &at, &rotation, false, true, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The captain's ships in this region (the octree holds them all, however far).
std::vector<void*> Ships(void* pawn, const Vec3& me) {
    std::vector<void*> out;
    const int team = Value<int32_t>(pawn, off.team);
    for (void* actor : PawnsAround(ue::World(), me, 2.5e6f))
        if (ue::IsA(actor, "PrimalRaft") && Value<int32_t>(actor, off.team) == team && Alive(actor)) out.push_back(actor);
    return out;
}

// The half length of the ship, from its bounds (hull, masts and sails).
float HalfLength(void* ship) {
    float o[3], e[3];
    if (!camps::Bounds(ship, o, e)) return 1500;
    return std::clamp(std::max(e[0], e[1]), 500.0f, 5000.0f);
}

// Deep water as near the captain as there is, with room all round for the ship; its bow out to sea.
bool Mooring(void* ship, const Vec3& me, Vec3& at, float& yaw) {
    void* world = ue::World();
    const float half = HalfLength(ship);
    Vec3 now;
    float nowSurface = 0, nowDepth = 0;
    if (!Where(ship, now) || !camps::Sea(world, now.x, now.y, nowSurface, nowDepth)) return false;
    const float floating = now.z - nowSurface;  // where the ship's middle sits against the water
    const float keel = std::clamp(half * 0.35f, 400.0f, 1200.0f);
    for (float r = std::max(2500.0f, half + 1500); r <= 45000; r += 800) {
        const int steps = std::clamp(int(r / 400), 16, 64);
        const float turn = r * 0.37f;  // a different start each ring, so the first tried isn't always east
        for (int k = 0; k < steps; ++k) {
            const float a = (turn + k * 360.0f / steps) / 57.29578f;
            const float x = me.x + std::cos(a) * r, y = me.y + std::sin(a) * r;
            float surface = 0, depth = 0;
            if (!camps::Sea(world, x, y, surface, depth) || depth < keel) continue;
            bool room = true;
            for (int j = 0; j < 12 && room; ++j) {
                const float b = j * 30 / 57.29578f;
                float s2 = 0, d2 = 0;
                room = camps::Sea(world, x + std::cos(b) * (half + 400), y + std::sin(b) * (half + 400), s2, d2) && d2 >= keel * 0.6f;
            }
            if (!room) continue;
            at = {x, y, surface + floating};
            yaw = a * 57.29578f;
            return true;
        }
    }
    return false;
}

}  // namespace

bool MoorNear(void* ship, const void* place) {
    Vec3 at, spot, before;
    float yaw = 0;
    if (!fnTeleportTo || !Where(place, at) || !Where(ship, before) || !Mooring(ship, at, spot, yaw)) return false;
    if (!MoveShip(ship, spot, yaw)) return false;
    log::Info("crew: {} moored {:.0f} m out from {} ({:.0f} m from where it was)", ue::ObjectName(ship), Flat(spot, at) / 100,
              ue::ObjectName(place), Flat(spot, before) / 100);
    return true;
}

namespace {

talk::Outcome FetchShip(void* pawn, void* sailor, const std::string& which) {
    Vec3 me, at;
    if (!Where(pawn, me) || !Where(sailor, at)) return {false, "The sailor can't be found."};
    if (!fnTeleportTo) return {false, "Ships can't be moved."};
    const std::vector<void*> ships = Ships(pawn, me);
    if (ships.empty()) return {false, "The captain has no ship in these waters."};
    void* ship = nullptr;
    std::string names;
    const std::vector<std::string> words = Words(which);
    for (void* s : ships) {
        const std::string name = NameOf(s);
        names += (names.empty() ? "" : ", ") + name;
        const std::string all = Lower(name + " " + ue::ClassName(s));
        if (!words.empty() && std::any_of(words.begin(), words.end(), [&](const std::string& w) { return all.find(w) != std::string::npos; }))
            ship = ship ? ship : s;
    }
    if (!ship && !words.empty()) return {false, "No ship of the captain's by that name is in these waters. There is: " + names + "."};
    if (!ship && g_captainShip && std::find(ships.begin(), ships.end(), g_captainShip) != ships.end()) ship = g_captainShip;
    if (!ship) {
        float best = FLT_MAX;
        for (void* s : ships) {
            Vec3 w;
            if (Where(s, w) && Flat(w, me) < best) best = Flat(w, me), ship = s;
        }
    }
    if (!ship) return {false, "The ship can't be found."};
    const std::string shipName = NameOf(ship);
    if (RaftOf(pawn) == ship) return {false, "The captain is aboard the " + shipName + " already."};
    Vec3 where, spot;
    float yaw = 0;
    if (Where(ship, where) && Flat(where, me) < HalfLength(ship) + 6000) return {false, "The " + shipName + " is right here already."};
    if (!Mooring(ship, me, spot, yaw)) return {false, "There's no water deep enough for the " + shipName + " anywhere near the captain."};
    const bool following = ue::ReadWeakObject(sailor, off.following) == pawn;
    if (following) Tell(pawn, sailor, kStopFollowing, nullptr);
    // Off, away from the captain, out of sight.
    const float dx = at.x - me.x, dy = at.y - me.y, d = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
    Walk(sailor, {me.x + dx / d * 6000, me.y + dy / d * 6000, at.z});
    const float seconds = std::clamp(config::GetFloat("crew:shipFetchSeconds", 30), 3.0f, 600.0f);
    g_shipRuns.push_back({sailor, ship, NameOf(sailor), shipName, following, ue::WorldTime() + seconds});
    log::Info("crew: {} off to bring {} round, {:.0f} m away; a spot found {:.0f} m from the captain", ue::ObjectName(sailor),
              ue::ObjectName(ship), Flat(where, me) / 100, Flat(spot, me) / 100);
    return {true, std::format("They run off to bring the {} round; it's {:.0f} m away. It'll take a while.", shipName, Flat(where, me) / 100)};
}

void ShipRuns() {
    if (g_shipRuns.empty()) return;
    const double now = ue::WorldTime();
    void* pawn = ue::LocalPawn();
    for (auto it = g_shipRuns.begin(); it != g_shipRuns.end();) {
        ShipRun& r = *it;
        if (!ue::IsLive(r.actor) || !Alive(r.actor) || !ue::IsLive(r.ship)) {
            log::Info("crew: bringing the ship round given up: {}", ue::IsLive(r.ship) ? "the sailor's gone" : "the ship's gone");
            it = g_shipRuns.erase(it);
            continue;
        }
        Vec3 me;
        if (now < r.until || !pawn || !Alive(pawn) || !Where(pawn, me)) {
            ++it;
            continue;
        }
        const ShipRun run = r;
        it = g_shipRuns.erase(it);
        Stop(run.actor);
        Vec3 spot;
        float yaw = 0;
        if (RaftOf(pawn) == run.ship) {
            talk::Happened(std::format("{} came back: the captain went aboard the {} themselves", run.name, run.shipName));
        } else if (!Mooring(run.ship, me, spot, yaw)) {
            log::Info("crew: no water deep enough near the captain for {}", ue::ObjectName(run.ship));
            talk::Happened(std::format("{} couldn't bring the {} round: there's no water deep enough anywhere near the captain now", run.name, run.shipName));
        } else {
            Sails(run.ship, false);
            const bool moved = MoveShip(run.ship, spot, yaw);
            Vec3 there;
            const bool arrived = Where(run.ship, there) && Flat(there, spot) < 500;
            const bool aboard = arrived && Board(run.actor, run.ship);
            log::Info("crew: {} moved to {:.0f}, {:.0f}, {:.0f} ({}, {}), {:.0f} m from the captain; {} {}", ue::ObjectName(run.ship), spot.x, spot.y,
                      spot.z, moved ? "teleported" : "refused", arrived ? "there" : "not there", Flat(spot, me) / 100, ue::ObjectName(run.actor),
                      aboard ? "aboard" : "not aboard");
            if (arrived) {
                g_shipOf[run.actor] = run.ship;
                talk::Happened(std::format("{} brought the {} round: she lies at anchor {:.0f} m from the captain, sails furled{}", run.name,
                                           run.shipName, Flat(spot, me) / 100, aboard ? std::format(", {} aboard", run.name) : ""));
            } else {
                talk::Happened(std::format("{} couldn't bring the {} round: she wouldn't move", run.name, run.shipName));
            }
        }
        if (run.following && !RaftOf(run.actor)) Tell(pawn, run.actor, kFollowMe, nullptr);
    }
}

// --- Aiming low --------------------------------------------------------------------------------

// A sailor's swing sweeps their hands (and what's in them) through the air at chest height, so a
// beast lower than that (a turtle, a crab) passes under it. The upper body follows where they aim,
// so while they fight something low within reach, they aim down at its middle.
// What they're fighting: the creature's own Target, else its AI's.
void* FightingWhat(void* dino) {
    if (void* target = ue::ReadWeakObject(dino, off.dinoTarget)) return target;
    return Value<void*>(Value<void*>(dino, off.controller), off.aiTarget);
}

float* __fastcall AimDetour(void* self, float* out, float dt, float* rootRot, float* yawSpeed, float maxYaw, float* rootLoc) {
    float* aim = origAim(self, out, dt, rootRot, yawSpeed, maxYaw, rootLoc);
    static bool called = false;
    if (!called) log::Info("crew: aim offsets asked for ({}): pitch {:.0f} yaw {:.0f}", ue::ObjectName(self), aim ? aim[0] : 0, aim ? aim[1] : 0);
    called = true;
    if (!aim || !config::GetBool("crew:aimLow", true)) return aim;
    void* pawn = ue::LocalPawn();
    void* target = FightingWhat(self);
    if (!pawn || !target || Value<int32_t>(self, off.team) != Value<int32_t>(pawn, off.team) || !ue::IsLive(target) ||
        !ue::IsA(target, "PrimalCharacter"))
        return aim;
    Vec3 me, it;
    if (!Where(self, me) || !Where(target, it)) return aim;
    const float flat = std::max(30.0f, Flat(me, it));
    if (flat > 600) return aim;  // not in reach yet
    const float chest = me.z + 40;  // the capsule's middle is about the belly
    const float pitch = std::atan2(it.z - chest, flat) * 57.29578f;
    static int logged = 0;
    if (logged < 12 && ++logged)
        log::Info("crew: {} aims at {} {:.1f} m off, {:.0f} cm lower: the game's aim pitch {:.0f} yaw {:.0f}, ours {:.0f}", ue::ObjectName(self),
                  NameOf(target), flat / 100, chest - it.z, aim[0], aim[1], pitch);
    if (pitch < aim[0]) aim[0] = std::max(pitch, -75.0f);
    return aim;
}

// --- Lost sailors ------------------------------------------------------------------------------

// Sailors who should be with the captain (following, or out gathering) but are ashore far from
// them: they stop following and walk back to the ship they were last aboard, else the captain's.
// Every few seconds, over every sailor met since the world was loaded.
void LookForLost(void* pawn, const Vec3& me) {
    static double next = 0;
    if (talk::Now() < next) return;
    next = talk::Now() + 5;
    if (void* raft = RaftOf(pawn)) g_captainShip = raft;
    const int team = Value<int32_t>(pawn, off.team);
    const double now = ue::WorldTime();
    for (const auto& [actor, id] : g_ids) {
        if (!ue::IsLive(actor) || !ue::IsA(actor, "HumanDinoCharacter") || Value<int32_t>(actor, off.team) != team || !Alive(actor)) continue;
        if (void* raft = RaftOf(actor)) {
            g_shipOf[actor] = raft;
            continue;
        }
        void* seat = ue::ReadWeakObject(actor, off.seat);
        if ((seat && ue::IsA(seat, "PrimalStructureSeating")) ||
            std::any_of(g_returns.begin(), g_returns.end(), [&](const Return& r) { return r.actor == actor; }))
            continue;
        const bool following = ue::ReadWeakObject(actor, off.following) == pawn && !config::GetBool("crew:stayTogether", true);  // else party.cpp brings them
        Vec3 at;
        if ((!following && !TripOf(actor)) || !Where(actor, at) || Flat(at, me) < kLost) continue;
        void* ship = nullptr;
        for (void* s : {g_shipOf.contains(actor) ? g_shipOf[actor] : nullptr, g_captainShip})
            if (!ship && s && ue::IsLive(s) && Value<int32_t>(s, off.team) == team) ship = s;
        if (!ship) continue;
        if (const Trip* t = TripOf(actor); t && t->stage == Trip::kReturning) HandOver(pawn, *t);  // what they gathered isn't lost with them
        CallOff(actor);
        if (following) Tell(pawn, actor, kStopFollowing, nullptr);
        Vec3 to;
        const int walk = Where(ship, to) ? Walk(actor, to) : -1;
        log::Info("crew: {} is lost ashore, {:.0f} m from the captain; back to {} ({})", ue::ObjectName(actor), Flat(at, me) / 100,
                  ue::ObjectName(ship), walk);
        // No way there on foot (the ship at sea): aboard at once, at the next look.
        g_returns.push_back({actor, ship, walk > 0 ? now + kReturnSeconds : now, now + kLookEvery, at});
    }
}

// Moves those on their way back along, and puts them aboard once they're near the ship, stuck,
// or have been at it too long.
void Returns() {
    const double now = ue::WorldTime();
    for (auto it = g_returns.begin(); it != g_returns.end();) {
        Return& r = *it;
        Vec3 at, ship;
        if (!ue::IsLive(r.actor) || !Alive(r.actor) || !Where(r.actor, at)) {
            it = g_returns.erase(it);
            continue;
        }
        if (!ue::IsLive(r.ship) || !Where(r.ship, ship)) {
            log::Info("crew: {} has no ship to go back to", ue::ObjectName(r.actor));
            it = g_returns.erase(it);
            continue;
        }
        const std::string name = NameOf(r.actor), shipName = NameOf(r.ship);
        if (RaftOf(r.actor) == r.ship) {  // climbed aboard by themselves
            talk::Happened(std::format("{} got lost ashore, far from the captain, and walked back aboard the {}", name, shipName));
            it = g_returns.erase(it);
            continue;
        }
        bool board = Flat(at, ship) < kAtShip || now >= r.until;
        if (!board && now >= r.look) {  // still getting closer? The ship may have moved, so ask again either way
            r.stuck = Flat(at, r.last) < 50 ? r.stuck + 1 : 0;
            r.last = at;
            r.look = now + kLookEvery;
            if (r.stuck >= 3) board = true;
            else if (!Walking(r.actor)) Walk(r.actor, ship);
        }
        if (!board) {
            ++it;
            continue;
        }
        Stop(r.actor);  // or the path they were on would lead them off again
        if (Board(r.actor, r.ship)) {
            log::Info("crew: {} put aboard {}", ue::ObjectName(r.actor), ue::ObjectName(r.ship));
            talk::Happened(std::format("{} got lost ashore, far from the captain, and is back aboard the {}", name, shipName));
        } else {
            log::Info("crew: {} couldn't be put aboard {}", ue::ObjectName(r.actor), ue::ObjectName(r.ship));
            talk::Happened(std::format("{} is lost ashore, far from the captain, and can't get back aboard the {}", name, shipName));
        }
        it = g_returns.erase(it);
    }
}

// Sailors busy and out of earshot (the others are in the scene, saying what they do).
std::string AwayText() {
    std::string out;
    std::vector<const void*> busy;
    for (const Trip& t : g_trips) busy.push_back(t.actor);
    for (const Return& r : g_returns) busy.push_back(r.actor);
    for (const ShipRun& r : g_shipRuns) busy.push_back(r.actor);
    for (const void* actor : busy)
        if (std::none_of(g_crew.begin(), g_crew.end(), [&](const Known& k) { return k.actor == actor; }))
            out += std::format("{}{} ({})", out.empty() ? "" : "; ", NameOf(actor), Busy(actor));
    for (void* actor : party::Members())
        if (Busy(actor).empty() && std::none_of(g_crew.begin(), g_crew.end(), [&](const Known& k) { return k.actor == actor; }))
            out += std::format("{}{} (should be with the captain, but has fallen behind)", out.empty() ? "" : "; ", NameOf(actor));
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

// Off the sail, gun or helm they're at. False if it won't let go of them; true too if they're at none.
bool LeaveSeat(void* sailor) {
    void* seat = ue::ReadWeakObject(sailor, off.seat);
    if (!seat || !ue::IsA(seat, "PrimalStructureSeating")) return true;
    static int slot = -3;
    if (slot == -3) slot = ue::FindVirtualSlot(seat, "PrimalStructureSeating", addrRelease);
    CallWith(seat, slot, addrRelease, sailor);
    const bool left = ue::ReadWeakObject(sailor, off.seat) != seat;
    log::Info("crew: {} {} {}", ue::ObjectName(sailor), left ? "leaves" : "can't get loose from", ue::ObjectName(seat));
    return left;
}

talk::Outcome ManStation(void* sailor, int stationId) {
    const auto it = std::find_if(g_stations.begin(), g_stations.end(), [&](const Box& b) { return b.id == stationId; });
    if (it == g_stations.end() || !ue::IsLive(it->actor)) return {false, "That station isn't near the captain."};
    void* seat = ue::ReadWeakObject(sailor, off.seat);
    if (seat == it->actor) return {true, "They're at that station already."};
    LeaveSeat(sailor);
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
        if (!LeaveSeat(known->actor)) idle += (idle.empty() ? "" : ", ") + name + " (couldn't get loose)";
        else left += (left.empty() ? "" : ", ") + name;
    }
    if (left.empty()) return {false, idle.empty() ? "Those sailors aren't here." : idle + ": not at a station."};
    log::Info("crew: left their stations: {}", left);
    return {true, left + " left their station and stand by" + (idle.empty() ? "." : "; " + idle + " weren't at one.")};
}

// --- Trimming the sails ------------------------------------------------------------------------

// All sails with a sailor at them turn to one angle of the ship's, CurrentSailRotation; each as far as
// it goes (TickCriticalShipStructure). A sail catches all the wind when it points where the wind blows
// to, and less for every degree off that, down to nothing at MaxAcceptableAngleDiffToGatherWind
// (UpdateCapturedWindPercent). It's the same for all of them, so the best angle is the wind's
// direction less the ship's, or as near to it as they turn.
struct Trim {
    void* ship = nullptr;
    float set = 0;  // what they were last set to: anything else, and the captain has turned them
    double next = 0;
};
Trim g_trim;

struct Wind {
    float angle = 0;   // the best the sails can do
    float caught = 0;  // of the wind then, 0..1
    float beyond = 0;  // degrees the ship would have to turn for all of it: + to starboard
    bool open = false;
};

float Turned(float degrees) {  // -180..180
    return std::remainder(degrees, 360.0f);
}

bool BestAngle(void* ship, Wind& out) {
    ue::TArray<void*> sails{};
    void* root = Value<void*>(ship, off.root);
    struct Quat {
        float x, y, z, w;
    } q{};
    if (!root || !SafeRead(root, off.componentToWorld, q) || !SafeRead(ship, off.sails, sails) || !sails.data) return false;
    for (int i = 0; i < std::clamp(sails.num, 0, 64); ++i) {
        void* sail = nullptr;
        if (!SafeRead(sails.data, i * int32_t(sizeof(void*)), sail) || !ue::IsLive(sail) || !ue::IsA(sail, "PrimalStructureSail") || Count(fnSailManned, sail) < 1)
            continue;
        const float most = std::min(Value<float>(sail, off.sailMost), Value<float>(ship, off.sailsMost));
        const float width = Value<float>(sail, off.sailWidth), power = Value<float>(sail, off.sailPower);
        const Vec3 wind = Value<Vec3>(sail, off.sailWind);  // a rotator: pitch, yaw, roll
        if (!(most > 0) || !(width > 0) || !std::isfinite(wind.y)) continue;  // oars and the like
        const float ahead = std::atan2(2 * (q.w * q.z + q.x * q.y), 1 - 2 * (q.y * q.y + q.z * q.z)) * 57.29578f;
        const float want = Turned(wind.y - ahead);
        out.angle = std::clamp(want, -most, most);
        // With the wind from ahead both ends are about as good: not from one to the other all the time.
        const float now = Value<float>(ship, off.sailAngle);
        if (std::fabs(want) > most && now * want < 0 && std::fabs(Turned(want + out.angle)) < std::fabs(Turned(want - out.angle)) + 15) out.angle = -out.angle;
        const float left = std::fabs(Turned(want - out.angle));
        out.caught = std::pow(1 - std::clamp(left / width, 0.0f, 1.0f), power > 0 ? power : 1.0f);
        out.beyond = Turned(want - out.angle);
        out.open = Value<float>(ship, off.throttle) > 0.01f;
        return true;
    }
    return false;
}

talk::Outcome TrimSails(void* ship, bool straight) {
    Wind wind;
    if (!BestAngle(ship, wind)) return {false, "None of the manned sails can be turned."};
    const float was = Value<float>(ship, off.sailAngle), angle = straight ? 0 : wind.angle;
    Put(ship, off.sailAngle, angle);
    if (Value<float>(ship, off.sailAngle, 999) != angle) return {false, "The sails don't turn."};
    g_trim = straight ? Trim{} : Trim{ship, angle, ue::WorldTime() + 2};
    log::Info("crew: sails turned from {:.0f} to {:.0f} degrees, catching {:.0f}% of the wind, {:.0f} left over", was, angle, wind.caught * 100, wind.beyond);
    if (straight) return {true, "The sails are being turned straight ahead and stay like that."};
    std::string say = std::format("The sails are being turned to the best angle, {:.0f} degrees {}, and catch {:.0f}% of the wind there. The crew keeps them trimmed as the ship turns or the wind shifts, until the captain turns them.",
                                  std::fabs(angle), std::fabs(angle) < 1 ? "(straight)" : angle > 0 ? "to starboard" : "to port", wind.caught * 100);
    if (wind.caught < 0.9f) say += std::format(" The sails don't turn further; for all of the wind the ship would have to turn {:.0f} degrees to {}.", std::fabs(wind.beyond), wind.beyond > 0 ? "starboard" : "port");
    if (!wind.open) say += " The sails are still closed, so the ship doesn't move yet.";
    return {true, say};
}

// Every tick: after the wind and the ship.
void KeepTrim() {
    if (!g_trim.ship) return;
    const double now = ue::WorldTime();
    if (now < g_trim.next && g_trim.next < now + 5) return;
    g_trim.next = now + 2;
    if (!ue::IsLive(g_trim.ship) || Count(fnMannedSails, g_trim.ship) < 1 || Value<float>(g_trim.ship, off.sailAngle, 999) != g_trim.set) {
        log::Info("crew: no longer trimming the sails");
        g_trim = {};
        return;
    }
    Wind wind;
    if (!BestAngle(g_trim.ship, wind) || std::fabs(wind.angle - g_trim.set) < 3) return;
    Put(g_trim.ship, off.sailAngle, wind.angle);
    g_trim.set = wind.angle;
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
        bool crew;
    };
    std::vector<Seen> seen;
    for (void* actor : PawnsAround(world, me, kSight)) {
        Vec3 at;
        if (actor == pawn || !ue::IsA(actor, "PrimalCharacter") || ue::IsA(actor, "PrimalRaft") || !Where(actor, at) || !Alive(actor)) continue;
        const Vec3 d{at.x - me.x, at.y - me.y, at.z - me.z};
        const float distance = std::max(1.0f, std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z));
        const bool crew = Value<int32_t>(actor, off.team) == team;
        if (crew && (!ue::IsA(actor, "HumanDinoCharacter") || distance > kEarshot)) continue;
        seen.push_back({actor, distance, (d.x * forward.x + d.y * forward.y + d.z * forward.z) / distance, crew});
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
        sailor.stance = Stance(Value<int32_t>(s.actor, off.aggression));
        sailor.gear = Gear(s.actor);
        void* seat = ue::ReadWeakObject(s.actor, off.seat);
        if (const std::string busy = Busy(s.actor); !busy.empty())
            sailor.doing = busy;
        else if (seat && ue::IsA(seat, "PrimalStructureSeating"))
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

    if (order.what == "into_wind_sails" || order.what == "straight_sails") {
        void* raft = RaftOf(pawn);
        if (!raft) return {false, "The captain isn't aboard a ship."};
        if (Count(fnMannedSails, raft) < 1) return {false, "No sailor is stationed at a sail. One has to man it first."};
        return TrimSails(raft, order.what == "straight_sails");
    }

    if (order.what == "leave_station") return LeaveStation(order);
    if (order.what == "get_supplies") return GetSupplies(pawn, order);
    if (order.what == "make_fire" || order.what == "gather" || order.what == "fetch" || order.what == "use_container" || order.what == "man_station" ||
        order.what == "craft" || order.what == "equip" || order.what == "hand_over" || order.what == "fetch_ship") {
        const int id = order.who.empty() ? 0 : order.who.front();
        const auto known = std::find_if(g_crew.begin(), g_crew.end(), [id](const Known& k) { return k.id == id; });
        if (known == g_crew.end() || !ue::IsLive(known->actor)) return {false, "That sailor isn't here."};
        if (party::OutCold(known->actor)) return {false, "They're out cold and can't hear it."};
        if (climb::OnWall(known->actor)) return {false, "They're climbing a wall after the captain. Once they're up."};
        // A new order replaces whatever they were doing; putting something on is done in a moment,
        // beside whatever else, and doesn't.
        // Crafting queues up behind what they're making already.
        if (order.what != "equip" && order.what != "craft" && order.what != "hand_over") CallOff(known->actor);
        if (order.what == "gather") return Gather(pawn, known->actor, order.gather);
        if (order.what == "fetch") return Fetch(pawn, known->actor, order.gather);
        if (order.what == "fetch_ship") return FetchShip(pawn, known->actor, order.gather);
        if (order.what == "man_station") party::Leave(known->actor);
        if (order.what == "man_station") return ManStation(known->actor, order.container);
        if (order.what == "craft") return Craft(pawn, known->actor, order);
        if (order.what == "equip") return Equip(pawn, known->actor, order);
        if (order.what == "hand_over") return HandOverGear(pawn, known->actor, order);
        if (order.what == "use_container") {
            if (!origAllowViewing) return {false, "They can't get at containers."};
            return UseContainer(pawn, order);
        }
        return MakeFire(pawn, known->actor);
    }
    if (order.what == "come_closer" || order.what == "keep_distance") return Distance(order);

    if (order.what == "come_to_me") {
        int coming = 0;
        if (order.who.empty()) coming = party::CallEveryone();
        for (int id : order.who) {
            const auto known = std::find_if(g_crew.begin(), g_crew.end(), [id](const Known& k) { return k.id == id; });
            if (known != g_crew.end() && ue::IsLive(known->actor) && Alive(known->actor) && !party::OutCold(known->actor) && LeaveSeat(known->actor)) coming += party::Call(known->actor);
        }
        if (!coming) return {false, order.who.empty() ? "There's nobody with the captain to call." : "They're hurt and still resting, or can't get loose from their station."};
        return {true, std::format("{} on their way; they're with the captain in a moment.", coming)};
    }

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
        if (known != g_crew.end() && party::OutCold(known->actor)) {
            ++didnt;
            continue;
        }
        // On a wall they can only climb on; whether they follow or stay then is up to the captain.
        if (known != g_crew.end() && code > kAggressive && climb::OnWall(known->actor)) {
            if (code != kAttackTarget) climb::LetGo(known->actor, code == kFollowMe);
            if (code == kStopFollowing) party::Leave(known->actor);
            ++(code == kAttackTarget ? didnt : did);
            continue;
        }
        // Following, staying or attacking ends a gathering trip; a change of stance doesn't.
        if (known != g_crew.end() && (code == kFollowMe || code == kStopFollowing || code == kAttackTarget)) CallOff(known->actor);
        // Following means leaving the sail they're at: at a station the order is taken, but they stay put.
        const bool here = known != g_crew.end() && ue::IsLive(known->actor) && Alive(known->actor);
        if (!here || (code == kFollowMe && !LeaveSeat(known->actor)) || !Tell(pawn, known->actor, code, target)) {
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
        if (obeys && code == kFollowMe) party::Join(known->actor);
        if (code == kStopFollowing) party::Leave(known->actor);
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
        {"ACharacter", "CharacterMovement", &off.movement},
        {"UCharacterMovementComponent", "MovementMode", &off.mode},
        {"UCharacterMovementComponent", "Velocity", &off.velocity},
        {"UCharacterMovementComponent", "Acceleration", &off.acceleration},
        {"UCharacterMovementComponent", "RequestedVelocity", &off.requested},
        {"UCharacterMovementComponent", "bHasRequestedVelocity", &off.hasRequested},
        {"APrimalDinoCharacter", "TamedName", &off.tamedName},
        {"APrimalDinoCharacter", "TamedFollowTarget", &off.following},
        {"APrimalDinoCharacter", "TamedAggressionLevel", &off.aggression},
        {"APrimalTargetableActor", "DescriptiveName", &off.seatName},
        {"APawn", "Controller", &off.controller},
        {"APrimalDinoAIController", "ForcedAttackTarget", &off.forcedTarget},
        {"APrimalDinoAIController", "ForcedAttackEnemyTeam", &off.forcedTeam},
        {"APrimalDinoAIController", "LastForcedAttackEnemyTeamTime", &off.forcedTeamTime},
        {"APrimalRaft", "ThrottleRatio_Target", &off.throttle},
        {"APrimalRaft", "AttachedSails", &off.sails},
        {"APrimalRaft", "CurrentSailRotation", &off.sailAngle},
        {"APrimalRaft", "MaxSailRotation", &off.sailsMost},
        {"APrimalStructureSail", "MaxPossibleRotationAngle", &off.sailMost},
        {"APrimalStructureSail", "MaxAcceptableAngleDiffToGatherWind", &off.sailWidth},
        {"APrimalStructureSail", "PowMultipleForWindFalloff", &off.sailPower},
        {"APrimalStructureSail", "WindDirection", &off.sailWind},
        {"UObjectBase", "InternalIndex", &off.index},
        {"UWorld", "TimeSeconds", &off.worldTime},
        {"AController", "PlayerState", &off.playerState},
        {"AShooterPlayerState", "FreeEngramPoints", &off.skillPoints},
        {"AShooterPlayerState", "ServerEngramItemBlueprintsSet", &off.learned},
        {"UPrimalItem", "CraftingRequiresInventoryComponent", &off.madeAt},
        {"UPrimalItem", "MyItemType", &off.itemType},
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
        {"UPrimalInventoryComponent", "EquippedItems", &off.equippedItems},
        {"UPrimalItem", "WeaponTemplate", &off.weaponTemplate},
        {"APrimalCharacter", "CurrentWeapon", &off.currentWeapon},
        {"AShooterWeapon", "AssociatedPrimalItem", &off.weaponItem},
        {"UPrimalItem", "ItemQuantity", &off.quantity},
        {"UPrimalItem", "MaxItemQuantity", &off.maxQuantity},
        {"UPrimalItem", "DescriptiveNameBase", &off.itemName},
        {"UPrimalItem", "ItemID", &off.itemId},
        {"APrimalDinoCharacter", "FollowStoppingDistance", &off.followDistance},
        {"AAIController", "Status", &off.pathStatus},
        {"APrimalStructureSeating", "NumSeats", &off.seats},
        {"APrimalStructureSeating", "CharacterPerSeat", &off.perSeat},
        {"USceneComponent", "Bounds", &off.bounds},
        {"UInstancedStaticMeshComponent", "AttachedComponentClass", &off.attached},
        {"UInstancedStaticMeshComponent", "FoliageTypeReference", &off.foliageType},
        {"UFoliageType", "AttachedComponentClass", &off.typeAttached},
        {"UStaticMeshComponent", "StaticMesh", &off.staticMesh},
        {"UObjectBase", "Outer", &off.outer},
        {"AFoliageAttachmentOverrideVolume", "FoliageAttachmentOverrides", &off.overrides},
        {"UInstancedStaticMeshComponent", "PerInstanceSMData", &off.instances},
        {"UPrimalHarvestingComponent", "HarvestResourceEntries", &off.harvest},
        {"UPrimalHarvestingComponent", "BaseHarvestResourceEntries", &off.baseHarvest},
        {"APrimalDinoCharacter", "Target", &off.dinoTarget},
        {"APrimalDinoAIController", "Target", &off.aiTarget},
        {"APrimalCharacter", "MyDeathHarvestingComponent", &off.deathHarvest},
        {"APrimalCharacter", "DeathHarvestingComponent", &off.deathHarvestClass},
        {"UPrimalHarvestingComponent", "MaxHarvestHealth", &off.harvestHealth},
        {"UPrimalHarvestingComponent", "HarvestHealthGiveResourceInterval", &off.giveInterval},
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
    preload::Want(kFireItem);
    preload::Want(kFire);
    find(fnMeets, "UPrimalItem::TestMeetsCraftingRequirementsPercent", 4);
    find(fnConsume, "UPrimalItem::ConsumeCraftingRequirementsPercent", 4);
    fnTimeToCraft = reinterpret_cast<CraftTimeFn>(pdb::Address("UPrimalItem::GetTimeToCraftBlueprint", 0));
    fnCraftInInventory = reinterpret_cast<ByHandFn>(pdb::Address("UPrimalItem::CanCraftInInventory", 1));
    find(fnSerial, "FUObjectArray::AllocateSerialNumber", 1);
    g_objects = reinterpret_cast<void*>(pdb::Address("GUObjectArray"));
    if (!g_objects) log::Error("crew: GUObjectArray not found"), ok = false;
    find(fnRaft, "APrimalCharacter::GetBasedOnRaft", 2);
    find(fnMannedSails, "APrimalRaft::GetMannedSailsCount", 0);
    find(fnIsManned, "APrimalStructureSail::IsManned", 0);
    find(fnLevel, "APrimalCharacter::GetCharacterLevel", 0);
    find(fnOverlap, "UVictoryCore::ServerOctreeOverlapActors", 5);
    find(fnTransferTo, "AShooterPlayerController::ServerTransferToRemoteInventory", 5);
    fnEquipRemote = reinterpret_cast<EquipRemoteFn>(pdb::Address("AShooterPlayerController::ServerEquipToRemoteInventory", 4));
    fnUseItem = reinterpret_cast<UseFn>(pdb::Address("UPrimalItem::Use", 1));
    fnGiveWeapon = reinterpret_cast<GiveWeaponFn>(pdb::Address("APrimalCharacter::GivePrimalItemWeapon", 1));
    fnUnequipWeapon = reinterpret_cast<UnequipWeaponFn>(pdb::Address("UPrimalItem::UnequipWeapon", 1));
    fnRemoveItem = reinterpret_cast<RemoveItemFn>(pdb::Address("UPrimalInventoryComponent::RemoveItem", 5));
    fnNetInfo = reinterpret_cast<NetInfoFn>(pdb::Address("UPrimalItem::GetItemNetInfo", 1));
    fnNetInfoDtor = reinterpret_cast<NetInfoDtorFn>(pdb::Address("FItemNetInfo::~FItemNetInfo", 0));
    fnAddItem = reinterpret_cast<AddItemFn>(pdb::Address("UPrimalInventoryComponent::AddItem", 12));
    g_netInfoSize = pdb::SizeOf("FItemNetInfo");
    if (!fnRemoveItem || !fnNetInfo || !fnNetInfoDtor || !fnAddItem || g_netInfoSize != 0x218) {
        log::Error("crew: taking off worn things isn't possible (functions or FItemNetInfo changed)");
        fnAddItem = nullptr;
    }
    if (!fnEquipRemote) log::Error("crew: ServerEquipToRemoteInventory not found; sailors can't put things on");
    find(fnTransferFrom, "AShooterPlayerController::ServerTransferFromRemoteInventory", 6);
    find(fnMoveTo, "AAIController::MoveToLocation", 8);
    fnFindTeleport = reinterpret_cast<FindTeleportFn>(pdb::Address("APrimalCharacter::FindTeleportLocation", 3));
    fnTeleport = reinterpret_cast<TeleportFn>(pdb::Address("APrimalCharacter::TeleportToTargetLocation", 3));
    fnTeleportTo = reinterpret_cast<TeleportToFn>(pdb::Address("APrimalCharacter::TeleportTo", 5));
    if (!fnFindTeleport || !fnTeleport) log::Error("crew: lost sailors can only walk back, not be put aboard");
    find(fnAddNewItem, "UPrimalItem::AddNewItem", 12);
    find(fnArrived, "APrimalStructure::NPC_OnArrivedAtStructure", 1);
    addrRelease = pdb::Address("APrimalStructureSeating::Release", 1);
    if (!addrRelease) log::Error("crew: APrimalStructureSeating::Release not found"), ok = false;
    addrSetActive = pdb::Address("APrimalStructureItemContainer::SetContainerActive", 1);
    if (!addrSetActive) log::Error("crew: SetContainerActive not found"), ok = false;
    if (!ok) return fnOverlap = nullptr, false;
    fnDestroy = reinterpret_cast<DestroyFn>(pdb::Address("AActor::Destroy", 2));
    if (const uintptr_t aim = pdb::Address("AHumanDinoCharacter::GetAimOffsets", 5);
        !aim || !hooks::Install("AHumanDinoCharacter::GetAimOffsets", aim, &AimDetour, &origAim))
        log::Error("crew: sailors can't aim low");
    // Containers: a sailor reaches what the captain couldn't from where they stand.
    const uintptr_t viewing = pdb::Address("UPrimalInventoryComponent::RemoteInventoryAllowViewing", 2);
    if (!viewing || !hooks::Install("UPrimalInventoryComponent::RemoteInventoryAllowViewing", viewing, &AllowViewingDetour, &origAllowViewing))
        log::Error("crew: sailors can't use containers"), origAllowViewing = nullptr;
    talk::Start(&Send);
    return true;
}

// Where the crew's voices come from, as the camera is turned now. Every tick, so they stay put
// while the player turns or walks.
void PlaceVoices() {
    void *pawn = ue::LocalPawn(), *controller = ue::LocalPlayerController();
    Vec3 me, look, at;
    if (g_crew.empty() || !pawn || !Where(pawn, me) || !SafeRead(controller, off.controlRotation, look)) return;
    const float yaw = look.y / 57.29578f;
    std::map<int, talk::Place> places;
    for (const Known& k : g_crew) {
        if (!ue::IsLive(k.actor) || !Where(k.actor, at)) continue;
        const Vec3 d{at.x - me.x, at.y - me.y, at.z - me.z};
        const float flat = std::max(1.0f, std::sqrt(d.x * d.x + d.y * d.y));
        places[k.id] = {(-d.x * std::sin(yaw) + d.y * std::cos(yaw)) / flat, (d.x * std::cos(yaw) + d.y * std::sin(yaw)) / flat,
                        std::sqrt(flat * flat + d.z * d.z) / 100};
    }
    talk::SetPlaces(places);
}

void Update() {
    if (!fnOverlap) return;
    PlaceVoices();
    RunErrands();
    Trips();
    Plans();
    ShipRuns();
    Works();
    Returns();
    KeepTrim();
    if (void* pawn = ue::LocalPawn(); pawn && Value<uint8_t>(pawn, off.role) == kAuthority && Alive(pawn)) {
        Steer(pawn);
        Vec3 me;
        if (Where(pawn, me)) LookForLost(pawn, me), Unstick(pawn, me), Ashore(pawn, me);
    }
    const double now = talk::Now();
    if (now < g_next) return;
    g_next = now + kEvery;
    if (!config::GetBool("talk:enabled", true) || !talk::Missing().empty()) return talk::SetScene({});
    LookAround();
}

std::vector<void*> FollowersNear(const footpath::Point& at, float radius) {
    std::vector<void*> out;
    void *world = ue::World(), *pawn = ue::LocalPawn();
    if (!fnOverlap || !world || !pawn || Value<uint8_t>(pawn, off.role) != kAuthority) return out;
    const int team = Value<int32_t>(pawn, off.team);
    for (void* actor : PawnsAround(world, V(at), radius)) {
        if (actor == pawn || !ue::IsA(actor, "HumanDinoCharacter") || Value<int32_t>(actor, off.team) != team || !Alive(actor) ||
            ue::ReadWeakObject(actor, off.following) != pawn || ue::ReadWeakObject(actor, off.seat) || TripOf(actor) || RaftOf(actor))
            continue;
        out.push_back(actor);
    }
    return out;
}

bool Aboard(void* character) { return fnOverlap && RaftOf(character); }
bool WalkTo(void* actor, const footpath::Point& to) { return fnOverlap && Walk(actor, V(to)) > 0; }
bool OnFoot(void* actor) { return Walking(actor); }
void Halt(void* actor) {
    if (fnOverlap) Stop(actor);
}
void Follow(void* actor, bool follow) {
    void* pawn = ue::LocalPawn();
    if (fnOverlap && pawn) Tell(pawn, actor, follow ? kFollowMe : kStopFollowing, nullptr);
}

bool Here(void* pawn) { return fnOverlap && Value<uint8_t>(pawn, off.role) == kAuthority && Alive(pawn); }

std::vector<void*> CrewNear(const footpath::Point& at, float radius) {
    std::vector<void*> out;
    void *world = ue::World(), *pawn = ue::LocalPawn();
    if (!world || !pawn || !Here(pawn)) return out;
    const int team = Value<int32_t>(pawn, off.team);
    for (void* actor : PawnsAround(world, V(at), radius))
        if (actor != pawn && ue::IsA(actor, "HumanDinoCharacter") && Value<int32_t>(actor, off.team) == team && Alive(actor)) out.push_back(actor);
    return out;
}

void* ShipOf(void* character) { return fnOverlap ? RaftOf(character) : nullptr; }

void* OwnShip(void* pawn) {
    void* ship = ShipOf(pawn);
    return ship && ue::IsLive(ship) && Value<int32_t>(ship, off.team) == Value<int32_t>(pawn, off.team) ? ship : nullptr;
}

bool PutAboard(void* actor, void* ship) {
    Stop(actor);  // or the path they were on would lead them off again
    return Board(actor, ship);
}

bool Posted(const void* actor) {
    void* seat = ue::ReadWeakObject(actor, off.seat);
    return seat && ue::IsA(seat, "PrimalStructureSeating");
}

bool OnErrand(const void* actor) {
    return TripOf(actor) || !climb::Doing(actor).empty() ||
           std::any_of(g_returns.begin(), g_returns.end(), [&](const Return& r) { return r.actor == actor; }) ||
           std::any_of(g_shipRuns.begin(), g_shipRuns.end(), [&](const ShipRun& r) { return r.actor == actor; });
}

bool Fighting(void* actor) {
    void* target = FightingWhat(actor);
    return target && ue::IsLive(target) && ue::IsA(target, "PrimalCharacter") && Alive(target);
}

bool Release(void* actor) {
    if (std::any_of(g_shipRuns.begin(), g_shipRuns.end(), [&](const ShipRun& r) { return r.actor == actor; })) return false;
    if (const Trip* t = TripOf(actor); t && t->stage == Trip::kReturning) HandOver(ue::LocalPawn(), *t);  // what they gathered comes along
    LeavePlan(actor);
    std::erase_if(g_trips, [&](const Trip& t) { return t.actor == actor; });
    std::erase_if(g_returns, [&](const Return& r) { return r.actor == actor; });
    climb::Drop(actor);
    Stop(actor);
    return true;
}

int StanceOf(const void* actor) { return Value<int32_t>(actor, off.aggression, -1); }

// Straight into the field where there's no order for it: 3 is what sailors begin with (attack what
// the captain attacks), but as an order 3 is something else.
void SetStance(void* actor, int stance) {
    void* pawn = ue::LocalPawn();
    if (pawn && stance >= kPassive && stance <= kAggressive) Tell(pawn, actor, uint8_t(stance), nullptr);
    if (StanceOf(actor) != stance) Put(actor, off.aggression, int32_t(stance));
}

std::string Name(const void* character) { return NameOf(character); }

bool IsOwnShip(void* ship) {
    void* pawn = ue::LocalPawn();
    return pawn && ue::IsLive(ship) && ue::IsA(ship, "PrimalRaft") && !Flag(ship, "bIsDead") && Value<int32_t>(ship, off.team) == Value<int32_t>(pawn, off.team);
}

bool Telling() { return g_telling; }

std::string Doing(const void* actor) { return fnOverlap ? Busy(actor) : std::string(); }

}  // namespace af::crew
