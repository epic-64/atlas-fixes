#include "game/shipyards.h"

#include <windows.h>

#include <cmath>
#include <cstring>
#include <algorithm>
#include <string>
#include <vector>
#include <type_traits>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/camps.h"
#include "game/crew.h"
#include "game/preload.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::shipyards {
namespace {

using MallocFn = void*(__fastcall*)(size_t size, uint32_t alignment);
using FreeFn = void(__fastcall*)(void* block);
// void UPrimalInventoryComponent::CheckRefreshDefaultInventoryItems(): if the inventory doesn't
// hold as many of its own recipes as its lists say, it throws them out and makes them anew.
using RefreshFn = void(__fastcall*)(void* inventory);
MallocFn fnMalloc = nullptr;
FreeFn fnFree = nullptr;
RefreshFn fnRefresh = nullptr;
// void APrimalRaft::PostInitializeComponents(): every ship coming into the world, also from a save.
// Watched for the ships the Tiny Shipyard makes, to move them out to deep water.
using PostInitFn = void(__fastcall*)(void* raft);
PostInitFn origPostInit = nullptr;

struct {
    int32_t role = -1;
    int32_t items = -1;    // TArray<class>: what it starts with...
    int32_t engrams = -1;  // ...and TArray<bool>: which of these are recipes
    int32_t queue = -1;
    int32_t spawns = -1;   // UPrimalItem::UseSpawnActorClass: the ship an item becomes
    int32_t inside = -1;   // UPrimalInventoryComponent::InventoryItems: the recipes among them
    int32_t outer = -1;    // UObjectBase::Outer: a component's actor
} off;

constexpr char kTiny[] = "PrimalInventoryComponent_ShipyardTiny_C";
// What the Tiny Shipyard builds besides its own. The ramshackle sloop is the sloop with planks,
// decks, sails and wheel built on at once (its ship class has bAutoFullyBuildInShipYard and
// bReleaseImmediatelyFromShipyard, the hull's BuildFullShip does the rest); the real ships are
// switched to the same here. Not the modular ships (carrack, cog...): they're built otherwise.
struct Extra {
    const wchar_t* path;
    const char *className, *enabled, *label;
    bool prebuilt;  // switch its ship to come fully built and released at once
};
const Extra kExtras[] = {
    {L"/Game/Atlas/Vehicles/Ships/Sloop/PrimalItem_Ship_Sloop_FromNPC.PrimalItem_Ship_Sloop_FromNPC_C",
     "PrimalItem_Ship_Sloop_FromNPC_C", "gameplay:tinyShipyardSloop", "the ramshackle sloop", false},
    {L"/Game/Atlas/Vehicles/Ships/Sloop/PrimalItem_Ship_Sloop.PrimalItem_Ship_Sloop_C", "PrimalItem_Ship_Sloop_C",
     "gameplay:tinyShipyardShips", "the sloop", true},
    {L"/Game/Atlas/Vehicles/Ships/Schooner/PrimalItem_Ship_Schooner.PrimalItem_Ship_Schooner_C", "PrimalItem_Ship_Schooner_C",
     "gameplay:tinyShipyardShips", "the schooner", true},
    {L"/Game/Atlas/Vehicles/Ships/Brigantine/PrimalItem_Ship_Brigantine.PrimalItem_Ship_Brigantine_C",
     "PrimalItem_Ship_Brigantine_C", "gameplay:tinyShipyardShips", "the brigantine", true},
    {L"/Game/Atlas/Vehicles/Ships/Galleon/PrimalItem_Ship_Galleon.PrimalItem_Ship_Galleon_C", "PrimalItem_Ship_Galleon_C",
     "gameplay:tinyShipyardShips", "the galleon", true},
};
constexpr uint8_t kAuthority = 3;  // ENetRole: this game runs the world
constexpr int kMost = 64;          // recipes; more than that isn't the list we know

void* g_gaveUp = nullptr;  // the inventory where it didn't work, not to try every tick

// --- Guarded calls (no C++ objects with destructors in here: __try needs that) ----------

// Adds to one of the engine's arrays, with memory from the engine's allocator: it frees the
// array itself when the shipyard goes.
template <typename T>
bool Append(void* object, int32_t offset, T value) {
    __try {
        auto* list = reinterpret_cast<ue::TArray<T>*>(static_cast<uint8_t*>(object) + offset);
        const int32_t num = list->num;
        T* grown = static_cast<T*>(fnMalloc(size_t(num + 1) * sizeof(T), 0));
        if (!grown) return false;
        if (num > 0) std::memcpy(grown, list->data, size_t(num) * sizeof(T));
        grown[num] = value;
        T* old = list->data;
        list->data = grown;
        list->num = list->max = num + 1;
        if (old) fnFree(old);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Refresh(void* inventory) {
    __try {
        fnRefresh(inventory);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ----------------------------------------------------------------------------------------

// The ship comes fully built and leaves the shipyard at once, like the ramshackle sloop. On the
// ship class's default object, so from any shipyard.
void Prebuild(void* item, bool on) {
    void* ship = nullptr;
    if (!SafeRead(ue::DefaultObject(item), off.spawns, ship) || !ship) return;
    void* cdo = ue::DefaultObject(ship);
    bool now = false;
    if (!cdo || (ue::ReadBoolProperty(cdo, "bAutoFullyBuildInShipYard", now) && now == on)) return;
    if (ue::WriteBoolProperty(cdo, "bAutoFullyBuildInShipYard", on) && ue::WriteBoolProperty(cdo, "bReleaseImmediatelyFromShipyard", on))
        log::Info("shipyards: {} comes {}", ue::ObjectName(ship), on ? "fully built" : "as a bare hull again");
}

// Adds the recipes, and makes the inventory make its items anew.
bool Add(void* inventory, void* const* classes, int count) {
    ue::TArray<void*> items{};
    ue::TArray<uint8_t> engrams{};
    if (!SafeRead(inventory, off.items, items) || !SafeRead(inventory, off.engrams, engrams) || items.num < 1 ||
        items.num > kMost || engrams.num < 0 || engrams.num > items.num) {
        log::Error("shipyards: unexpected recipe lists ({} items, {} marks)", items.num, engrams.num);
        return false;
    }
    // The marks first: a mark without an item is ignored, an item without one isn't a recipe.
    for (int i = engrams.num; i < items.num; ++i)
        if (!Append<uint8_t>(inventory, off.engrams, 0)) return false;
    for (int i = 0; i < count; ++i) {
        if (!Append<uint8_t>(inventory, off.engrams, 1) || !Append<void*>(inventory, off.items, classes[i])) {
            log::Error("shipyards: adding {} failed", ue::ObjectName(classes[i]));
            return false;
        }
        log::Info("shipyards: {} builds {} now ({} recipes before)", ue::ObjectName(inventory), ue::ObjectName(classes[i]), items.num);
    }
    return Refresh(inventory);
}

bool IsPrebuilt(const void* itemClass) {
    const std::string name = itemClass ? ue::ObjectName(itemClass) : std::string();
    for (const Extra& e : kExtras)
        if (e.prebuilt && name == e.className) return true;
    return false;
}

// The ship items' blueprint checks (BPAllowCrafting: "Not enough resources!", "Water is not deep
// enough", "Shipyard is not clear!", the ship limit; and BPCanCraft) go by the shipyards they're
// meant for, and refused ours at the Tiny Shipyard. The game asks them only with
// bCheckBPAllowCrafting (ServerCraftItem) and bBPCanCraft (UPrimalItem::CanCraft) set: both
// cleared on our recipes there. The game's own check of the materials still applies, and the ship
// is moved out to deep water once made.
void SkipBlueprintCheck(void* inventory) {
    ue::TArray<void*> items{};
    if (!SafeRead(inventory, off.inside, items) || items.num <= 0 || items.num > 4000) return;
    for (int i = 0; i < items.num; ++i) {
        void* item = nullptr;
        if (!SafeRead(items.data, i * int32_t(sizeof(void*)), item) || !item || !IsPrebuilt(ue::ClassOf(item))) continue;
        for (const char* flag : {"bCheckBPAllowCrafting", "bBPCanCraft"}) {
            bool check = false;
            if (ue::ReadBoolProperty(item, flag, check) && check && ue::WriteBoolProperty(item, flag, false))
                log::Info("shipyards: {} at {} skips the blueprint's {} now", ue::ClassName(item), ue::ObjectName(inventory), flag);
        }
    }
}

// The Tiny Shipyard's own settings, for the ships.
void Adjust(void* inventory) {
    // Lets things be taken out again; and builds the ships without the player having learned
    // them (UPrimalItem::CanCraft asks AShooterPlayerState::HasEngram otherwise; the ramshackle
    // sloop is always learned, the real ships aren't), as the Freeport shops sell them.
    for (const char* flag : {"bRemoteInventoryAllowRemoveItems", "bForceIgnoreItemBlueprintCraftingRequiresEngram"}) {
        bool on = false;
        if (ue::ReadBoolProperty(inventory, flag, on) && !on && ue::WriteBoolProperty(inventory, flag, true))
            log::Info("shipyards: {} has {} now", ue::ObjectName(inventory), flag);
    }
}

// --- The shipyard's own lists ----------------------------------------------------------------

// A shipyard makes the ships in its ShipItemClasses, with the scaffolding and offset at the same
// index in the lists beside it (blueprint variables of ShipyardBase_BP); a ship not in there is
// made of the materials and then nothing (NotifyShipCrafted finds no index). The Tiny Shipyard
// lists the raft and the dinghy: ours get the Small and Large Shipyards' entries for them, the
// ramshackle sloop the sloop's.
constexpr wchar_t kSmallYard[] = L"/Game/Atlas/Structures/Shipyards/ShipyardSmall_BP.ShipyardSmall_BP_C";
constexpr wchar_t kLargeYard[] = L"/Game/Atlas/Structures/Shipyards/ShipyardLarge_BP.ShipyardLarge_BP_C";
constexpr const char* kLists[] = {"ShipItemClasses", "ShipScaffoldingMeshes", "ShipScaffoldingCollisionMeshes", "ScaffoldingMeshOffsets"};

struct RawArray {
    uint8_t* data;
    int32_t num, max;
};

bool AppendBytes(void* object, int32_t offset, const void* element, int32_t size) {
    __try {
        auto* list = reinterpret_cast<RawArray*>(static_cast<uint8_t*>(object) + offset);
        const int32_t num = list->num;
        auto* grown = static_cast<uint8_t*>(fnMalloc(size_t(num + 1) * size, 0));
        if (!grown) return false;
        if (num > 0) std::memcpy(grown, list->data, size_t(num) * size);
        std::memcpy(grown + size_t(num) * size, element, size_t(size));
        uint8_t* old = list->data;
        list->data = grown;
        list->num = list->max = num + 1;
        if (old) fnFree(old);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ReadList(const void* object, const char* name, RawArray& out, int32_t& size) {
    const int32_t at = ue::PropertyOffset(object, name);
    size = ue::ArrayElementSize(object, name);
    return at >= 0 && size > 0 && SafeRead(object, at, out) && out.num >= 0 && out.num < 256;
}

// The index of `cls` (or of a class it derives from) in a shipyard's ShipItemClasses, or -1.
int IndexIn(const void* yard, void* cls) {
    RawArray classes{};
    int32_t size = 0;
    if (!ReadList(yard, "ShipItemClasses", classes, size) || size != int32_t(sizeof(void*))) return -1;
    int parent = -1;
    for (int i = 0; i < classes.num; ++i) {
        void* c = nullptr;
        if (!SafeRead(classes.data, i * size, c) || !c) continue;
        if (c == cls) return i;
        if (parent < 0 && ue::IsChildOf(cls, c)) parent = i;
    }
    return parent;
}

// Whether `cls` itself is in the shipyard's ShipItemClasses.
bool Lists(const void* yard, void* cls) {
    RawArray classes{};
    int32_t size = 0;
    if (!ReadList(yard, "ShipItemClasses", classes, size) || size != int32_t(sizeof(void*))) return false;
    for (int i = 0; i < classes.num; ++i) {
        void* c = nullptr;
        if (SafeRead(classes.data, i * size, c) && c == cls) return true;
    }
    return false;
}

void Extend(void* yard) {
    void* sources[2] = {preload::Class(kSmallYard), preload::Class(kLargeYard)};
    for (const Extra& e : kExtras) {
        if (!config::GetBool(e.enabled, true)) continue;
        void* cls = preload::Class(e.path);
        if (!cls || Lists(yard, cls)) continue;
        const void* from = nullptr;
        int index = -1;
        for (void* src : sources)
            if (src && index < 0) {
                from = ue::DefaultObject(src);
                index = from ? IndexIn(from, cls) : -1;
            }
        if (index < 0) continue;  // the other shipyards aren't loaded yet, or don't make it
        RawArray mine{};
        int32_t classSize = 0;
        if (!ReadList(yard, "ShipItemClasses", mine, classSize)) return;
        const int32_t count = mine.num;
        std::string done;
        for (const char* name : kLists) {
            RawArray to{}, src{};
            int32_t toSize = 0, srcSize = 0;
            if (!ReadList(yard, name, to, toSize) || !ReadList(from, name, src, srcSize) || toSize != srcSize) continue;
            if (to.num != count || index >= src.num) {
                log::Error("shipyards: {} has {} of {}, {} ships listed; left alone", ue::ObjectName(yard), to.num, name, count);
                continue;
            }
            std::vector<uint8_t> element(static_cast<size_t>(toSize));
            if (std::string_view(name) == "ShipItemClasses") std::memcpy(element.data(), &cls, sizeof(cls));
            else if (!SafeCopy(element.data(), src.data + size_t(index) * srcSize, size_t(srcSize))) continue;
            if (AppendBytes(yard, ue::PropertyOffset(yard, name), element.data(), toSize)) done += std::string(done.empty() ? "" : ", ") + name;
        }
        log::Info("shipyards: {} makes {} now, as {} does ({})", ue::ObjectName(yard), ue::ObjectName(cls), ue::ObjectName(from), done);
    }
}

// --- Out to deep water ---------------------------------------------------------------------

void* g_lastYard = nullptr;  // the Tiny Shipyard last opened
struct NewShip {
    void* ship;
    double at;
};
std::vector<NewShip> g_new;

double Now() { return double(GetTickCount64()) / 1000; }

// The ships the Tiny Shipyard makes with us.
constexpr std::string_view kOurShips[] = {"Ship_BP_Sloop_FromNPC_C", "Ship_BP_Sloop_C", "Ship_BP_Schooner_C",
                                          "BrigantineShipBuildingTest_BP_C", "Ship_BP_Galleon_C"};

void __fastcall PostInitDetour(void* raft) {
    origPostInit(raft);
    // Only once a Tiny Shipyard was opened in this world: ships loaded from the save come in here
    // too, before that. Update checks that it came into the world beside the shipyard.
    if (!raft || !g_lastYard) return;
    const std::string cls = ue::ClassName(raft);
    if (std::find(std::begin(kOurShips), std::end(kOurShips), cls) != std::end(kOurShips)) {
        log::Info("shipyards: a new {} came into the world", cls);
        g_new.push_back({raft, Now()});
    }
}

// The shipyard makes it where a dinghy floats, in its own walls: the ship is knocked about there
// before it's moved. Mended: the ship and every part of it to full health.
using HealthFn = float(__fastcall*)(void* actor);
using SetHealthFn = float(__fastcall*)(void* actor, float health, bool replicate);
using StructuresFn = RawArray*(__fastcall*)(void* raft, RawArray* out);
HealthFn fnShipMax = nullptr, fnPartMax = nullptr;
SetHealthFn fnShipSet = nullptr, fnPartSet = nullptr;
StructuresFn fnParts = nullptr;

void Mend(void* ship) {
    if (!fnShipMax || !fnShipSet || !fnPartMax || !fnPartSet || !fnParts) return;
    __try {
        fnShipSet(ship, fnShipMax(ship), true);
        RawArray parts{};
        fnParts(ship, &parts);
        for (int i = 0; i < parts.num; ++i) {
            void* part = reinterpret_cast<void**>(parts.data)[i];
            if (part) fnPartSet(part, fnPartMax(part), true);
        }
        if (parts.data) fnFree(parts.data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log::Error("shipyards: mending {} failed", static_cast<const void*>(ship));
    }
}

struct Mending {
    void* ship;
    double at;
};
std::vector<Mending> g_mend;

}  // namespace

bool Init() {
    struct {
        const char *type, *field;
        int32_t* out;
    } const fields[] = {
        {"AActor", "Role", &off.role},
        {"UPrimalInventoryComponent", "DefaultInventoryItems", &off.items},
        {"UPrimalInventoryComponent", "DefaultEngrams", &off.engrams},
        {"UPrimalInventoryComponent", "ItemCraftQueueEntries", &off.queue},
        {"UPrimalItem", "UseSpawnActorClass", &off.spawns},
        {"UPrimalInventoryComponent", "InventoryItems", &off.inside},
        {"UObjectBase", "Outer", &off.outer},
    };
    bool ok = true;
    for (const auto& f : fields)
        if ((*f.out = pdb::Offset(f.type, f.field)) < 0) log::Error("shipyards: {}::{} not found", f.type, f.field), ok = false;
    auto find = [&](auto& fn, const char* name, int params) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(pdb::Address(name, params));
        if (!fn) log::Error("shipyards: {} not found", name), ok = false;
    };
    find(fnMalloc, "FMemory::Malloc", 2);
    find(fnFree, "FMemory::Free", 1);
    find(fnRefresh, "UPrimalInventoryComponent::CheckRefreshDefaultInventoryItems", 0);
    find(fnShipMax, "APrimalCharacter::GetMaxHealth", 0);
    find(fnShipSet, "APrimalCharacter::SetHealth", 2);
    find(fnPartMax, "APrimalTargetableActor::GetMaxHealth", 0);
    find(fnPartSet, "APrimalTargetableActor::SetHealth", 2);
    find(fnParts, "APrimalRaft::GetShipStructures", 0);
    if (!ok) fnRefresh = nullptr;
    if (const uintptr_t post = pdb::Address("APrimalRaft::PostInitializeComponents", 0))
        hooks::Install("APrimalRaft::PostInitializeComponents", post, &PostInitDetour, &origPostInit);
    preload::Want(kSmallYard);
    preload::Want(kLargeYard);
    for (const Extra& e : kExtras)
        if (config::GetBool(e.enabled, true)) preload::Want(e.path);
    return ok;
}

void Opened(void* structure, void* inventory) {
    if (!fnRefresh || inventory == g_gaveUp || !ue::IsA(inventory, kTiny)) return;
    uint8_t role = 0;
    if (!SafeRead(structure, off.role, role) || role != kAuthority) return;  // someone else's server decides

    g_lastYard = structure;
    Extend(structure);
    if (config::GetBool("gameplay:tinyShipyardShips", true)) SkipBlueprintCheck(inventory);
    if (config::GetBool("gameplay:tinyShipyardShips", true) || config::GetBool("gameplay:tinyShipyardSloop", true)) Adjust(inventory);
    ue::TArray<void*> items{};
    if (!SafeRead(inventory, off.items, items)) return;
    void* add[std::size(kExtras)] = {};
    int count = 0;
    for (const Extra& e : kExtras) {
        const bool on = config::GetBool(e.enabled, true);
        // Loaded in the background (preload): a ship's item pulls in the whole ship, which took
        // seconds. Until it's there the shipyard goes without; it's asked again every tick.
        void* cls = e.prebuilt || on ? preload::Class(e.path) : nullptr;
        if (!cls) continue;
        if (e.prebuilt) Prebuild(cls, on);
        if (!on) continue;
        bool there = false;
        for (int i = 0; i < items.num && i < kMost && !there; ++i) {
            void* have = nullptr;
            there = SafeRead(items.data, i * int32_t(sizeof(void*)), have) && ue::ObjectName(have) == e.className;
        }
        if (!there) add[count++] = cls;
    }
    if (count == 0) return;
    ue::TArray<uint8_t> queue{};
    if (!SafeRead(inventory, off.queue, queue) || queue.num > 0) return;  // making something: its recipe must stay

    // Ships ask for a Small or Large Shipyard. The shops that sell the ramshackle sloop ignore that the same way.
    if (!ue::WriteBoolProperty(inventory, "bForceIgnoreCraftingRequiresInventoryComponent", true) || !Add(inventory, add, count))
        g_gaveUp = inventory;
}

// A few seconds after a ship came into the world beside the Tiny Shipyard (built on by then),
// it's moved out to deep water: the shipyard puts it where a dinghy floats.
void Update() {
    const double now = Now();
    for (auto it = g_mend.begin(); it != g_mend.end();) {
        if (now < it->at) {
            ++it;
            continue;
        }
        if (ue::IsLive(it->ship)) Mend(it->ship);
        it = g_mend.erase(it);
    }
    for (auto it = g_new.begin(); it != g_new.end();) {
        if (now - it->at < 0.2) {  // its place set, a tick on
            ++it;
            continue;
        }
        void* ship = it->ship;
        it = g_new.erase(it);
        if (!ue::IsLive(ship) || !ue::IsLive(g_lastYard)) continue;
        float a[3], b[3], ea[3], eb[3];
        if (!camps::Bounds(ship, a, ea) || !camps::Bounds(g_lastYard, b, eb)) {
            log::Error("shipyards: where {} is can't be read", ue::ObjectName(ship));
            continue;
        }
        const float d = std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]));
        if (d > 10000) {  // not the shipyard's
            log::Info("shipyards: {} came into the world {:.0f} m from {}; left alone", ue::ObjectName(ship), d / 100, ue::ObjectName(g_lastYard));
            continue;
        }
        if (!crew::MoorNear(ship, g_lastYard)) log::Error("shipyards: no deep water near {} for {}", ue::ObjectName(g_lastYard), ue::ObjectName(ship));
        Mend(ship);
        for (double later : {1.0, 3.0, 8.0}) g_mend.push_back({ship, now + later});  // still being built on
        log::Info("shipyards: {} came out of {}; mended", ue::ObjectName(ship), ue::ObjectName(g_lastYard));
    }
}

}  // namespace af::shipyards
