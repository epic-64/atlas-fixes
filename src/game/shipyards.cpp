#include "game/shipyards.h"

#include <windows.h>

#include <cstring>
#include <type_traits>

#include "core/config.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::shipyards {
namespace {

// UClass* StaticLoadClass(base, outer, name, file, flags, sandbox)
using LoadClassFn = void*(__fastcall*)(void* base, void* outer, const wchar_t* name, const wchar_t* file, uint32_t flags,
                                       void* sandbox);
using StaticClassFn = void*(__fastcall*)(const wchar_t* package);
using MallocFn = void*(__fastcall*)(size_t size, uint32_t alignment);
using FreeFn = void(__fastcall*)(void* block);
// void UPrimalInventoryComponent::CheckRefreshDefaultInventoryItems(): if the inventory doesn't
// hold as many of its own recipes as its lists say, it throws them out and makes them anew.
using RefreshFn = void(__fastcall*)(void* inventory);
LoadClassFn fnLoadClass = nullptr;
StaticClassFn fnItemClass = nullptr;
MallocFn fnMalloc = nullptr;
FreeFn fnFree = nullptr;
RefreshFn fnRefresh = nullptr;

struct {
    int32_t role = -1;
    int32_t items = -1;    // TArray<class>: what it starts with...
    int32_t engrams = -1;  // ...and TArray<bool>: which of these are recipes
    int32_t queue = -1;
} off;

constexpr char kTiny[] = "PrimalInventoryComponent_ShipyardTiny_C";
constexpr wchar_t kSloop[] = L"/Game/Atlas/Vehicles/Ships/Sloop/PrimalItem_Ship_Sloop_FromNPC.PrimalItem_Ship_Sloop_FromNPC_C";
constexpr uint8_t kAuthority = 3;  // ENetRole: this game runs the world
constexpr int kMost = 64;          // recipes; more than that isn't the list we know

void* g_gaveUp = nullptr;  // the inventory where it didn't work, not to try every tick

// --- Guarded calls (no C++ objects with destructors in here: __try needs that) ----------

void* LoadSloop() {
    __try {
        void* base = fnItemClass(nullptr);
        return base ? fnLoadClass(base, nullptr, kSloop, nullptr, 0, nullptr) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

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

bool AddSloop(void* inventory) {
    ue::TArray<void*> items{};
    ue::TArray<uint8_t> engrams{};
    if (!SafeRead(inventory, off.items, items) || !SafeRead(inventory, off.engrams, engrams) || items.num < 1 ||
        items.num > kMost || engrams.num < 0 || engrams.num > items.num) {
        log::Error("shipyards: unexpected recipe lists ({} items, {} marks)", items.num, engrams.num);
        return false;
    }
    void* sloop = LoadSloop();
    if (!sloop) {
        log::Error("shipyards: the ramshackle sloop couldn't be loaded");
        return false;
    }
    // The marks first: a mark without an item is ignored, an item without one isn't a recipe.
    for (int i = engrams.num; i < items.num; ++i)
        if (!Append<uint8_t>(inventory, off.engrams, 0)) return false;
    if (!Append<uint8_t>(inventory, off.engrams, 1) || !Append<void*>(inventory, off.items, sloop) || !Refresh(inventory)) {
        log::Error("shipyards: adding the ramshackle sloop failed");
        return false;
    }
    log::Info("shipyards: {} builds the ramshackle sloop now ({} recipes before)", ue::ObjectName(inventory), items.num);
    return true;
}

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
    };
    bool ok = true;
    for (const auto& f : fields)
        if ((*f.out = pdb::Offset(f.type, f.field)) < 0) log::Error("shipyards: {}::{} not found", f.type, f.field), ok = false;
    auto find = [&](auto& fn, const char* name, int params) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(pdb::Address(name, params));
        if (!fn) log::Error("shipyards: {} not found", name), ok = false;
    };
    find(fnLoadClass, "StaticLoadClass", 6);
    find(fnItemClass, "UPrimalItem::GetPrivateStaticClass", 1);
    find(fnMalloc, "FMemory::Malloc", 2);
    find(fnFree, "FMemory::Free", 1);
    find(fnRefresh, "UPrimalInventoryComponent::CheckRefreshDefaultInventoryItems", 0);
    if (!ok) fnRefresh = nullptr;
    return ok;
}

void Opened(void* structure, void* inventory) {
    if (!fnRefresh || inventory == g_gaveUp || !ue::IsA(inventory, kTiny)) return;
    if (!config::GetBool("gameplay:tinyShipyardSloop", true)) return;
    uint8_t role = 0;
    if (!SafeRead(structure, off.role, role) || role != kAuthority) return;  // someone else's server decides

    ue::TArray<void*> items{};
    if (!SafeRead(inventory, off.items, items)) return;
    for (int i = 0; i < items.num && i < kMost; ++i) {
        void* cls = nullptr;
        if (SafeRead(items.data, i * int32_t(sizeof(void*)), cls) && ue::ObjectName(cls) == "PrimalItem_Ship_Sloop_FromNPC_C") return;
    }
    ue::TArray<uint8_t> queue{};
    if (!SafeRead(inventory, off.queue, queue) || queue.num > 0) return;  // making something: its recipe must stay

    // Sloops ask for a Small Shipyard. The shops that sell this one ignore that the same way.
    if (!ue::WriteBoolProperty(inventory, "bForceIgnoreCraftingRequiresInventoryComponent", true) || !AddSloop(inventory))
        g_gaveUp = inventory;
}

}  // namespace af::shipyards
