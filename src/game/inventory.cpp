#include "game/inventory.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::inventory {
namespace {

struct {
    int32_t myHud = -1, openInventory = -1, openHub = -1;
    int32_t inventory = -1, inventoryItems = -1, equippedItems = -1, itemSlots = -1, maxItems = -1;
    int32_t currentWeapon = -1, weaponItem = -1;
    int32_t itemId = -1, itemIcon = -1, quantity = -1, maxQuantity = -1, name = -1, customName = -1;
    int32_t description = -1, category = -1, itemType = -1, equipType = -1, qualityIndex = -1, nextSpoil = -1;
} off;

// FItemNetID (two uint32) is passed by value in one register: checked in the disassembly
// of the RPC thunks below (`mov qword ptr [rsp+20h],rdx`).
uint64_t Pack(state::ItemId id) { return uint64_t(id.id1) | (uint64_t(id.id2) << 32); }

// RPC thunks: they run the _Implementation through ProcessEvent, as the game's UI does.
using EquipPawnItemFn = void(__fastcall*)(void* controller, uint64_t id);
using RemovePawnItemFn = void(__fastcall*)(void* controller, uint64_t id, bool secondaryAction, bool onlyIfEquipped);
using SplitItemStackFn = void(__fastcall*)(void* inventory, uint64_t id, int amount);
using AddItemToSlotFn = void(__fastcall*)(void* inventory, uint64_t id, int slot);
using RemoveItemFromSlotFn = void(__fastcall*)(void* inventory, uint64_t id);
// Item and controller queries.
using LocalUseFn = void(__fastcall*)(void* item, void* controller);
using IsViewingInventoryUIFn = bool(__fastcall*)(void* controller);
using GetItemWeightFn = float(__fastcall*)(void* item, bool justOneQuantity, bool forceNotBlueprintWeight);
using CanSpoilFn = bool(__fastcall*)(void* item);
using GetSpoilingTimeFn = float(__fastcall*)(void* item);
struct LinearColor {
    float r, g, b, a;
};
using GetItemQualityColorFn = LinearColor*(__fastcall*)(void* item, LinearColor* out);  // returned via rdx
using GetItemIconFn = void*(__fastcall*)(void* item, void* controller);
using GetDurabilityPercentageFn = float(__fastcall*)(void* item);

EquipPawnItemFn fnEquipPawnItem = nullptr;
RemovePawnItemFn fnRemovePawnItem = nullptr;
SplitItemStackFn fnSplitItemStack = nullptr;
AddItemToSlotFn fnAddItemToSlot = nullptr;
RemoveItemFromSlotFn fnRemoveItemFromSlot = nullptr;
uintptr_t addrLocalUse = 0, addrHubClose = 0;
IsViewingInventoryUIFn fnIsViewingInventoryUI = nullptr;
GetItemWeightFn fnGetItemWeight = nullptr;
CanSpoilFn fnCanSpoil = nullptr;
GetSpoilingTimeFn fnGetSpoilingTime = nullptr;
GetItemQualityColorFn fnGetItemQualityColor = nullptr;
GetItemIconFn fnGetItemIcon = nullptr;
GetDurabilityPercentageFn fnGetDurabilityPercentage = nullptr;

// The vtable slot of LocalUse and of the hub's CloseWithAnimation, found on the first live
// object whose vtable holds the function (-2 = searched, not there).
int g_localUseSlot = -1, g_hubCloseSlot = -1;

std::mutex g_mutex;
std::vector<Action> g_queue;  // guarded by g_mutex
std::atomic<bool> g_replacing{false};

// The anchor widget's geometry, from its own tick. UUserWidget::NativeTick(const FGeometry&,
// float) runs for every UMG user widget each frame with its arranged geometry; we watch one.
struct Geometry {  // the leading fields of FGeometry (checked against the PDB in Init)
    float sizeX, sizeY, scale, absX, absY;
};
using NativeTickFn = void(__fastcall*)(void* widget, const Geometry* geometry, float delta);
NativeTickFn origNativeTick = nullptr;
std::atomic<void*> g_anchor{nullptr};
std::mutex g_anchorMutex;
Geometry g_anchorGeometry{};  // guarded by g_anchorMutex
bool g_anchorSeen = false;    // guarded by g_anchorMutex

void __fastcall NativeTickDetour(void* widget, const Geometry* geometry, float delta) {
    if (widget && widget == g_anchor.load(std::memory_order_relaxed) && geometry) {
        Geometry copy;
        if (SafeCopy(&copy, geometry, sizeof(copy))) {
            std::lock_guard lock(g_anchorMutex);
            if (!g_anchorSeen)
                log::Info("inventory: anchor at ({:.0f}, {:.0f}), {:.0f} x {:.0f} at scale {:.2f}", copy.absX,
                          copy.absY, copy.sizeX * copy.scale, copy.sizeY * copy.scale, copy.scale);
            g_anchorGeometry = copy;
            g_anchorSeen = true;
        }
    }
    origNativeTick(widget, geometry, delta);
}

int FindVirtualSlot(const void* object, uintptr_t function) {
    void** vtable = nullptr;
    if (!function || !SafeRead(object, 0, vtable)) return -2;
    for (int i = 0; i < 1024; ++i) {
        uintptr_t entry = 0;
        if (!SafeRead(vtable, i * int32_t(sizeof(void*)), entry) || !entry) break;
        if (entry == function) return i;
    }
    return -2;
}

// --- Guarded calls (no C++ objects with destructors in here: __try needs that) ----------

bool CallIsViewingInventoryUI(void* controller) {
    __try {
        return fnIsViewingInventoryUI(controller);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

float CallGetItemWeight(void* item) {
    __try {
        return fnGetItemWeight(item, false, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

bool CallSpoil(void* item, float& total) {
    __try {
        if (!fnCanSpoil(item)) return false;
        total = fnGetSpoilingTime(item);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* CallGetItemIcon(void* item, void* controller) {
    __try {
        return fnGetItemIcon(item, controller);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

float CallGetDurability(void* item) {
    __try {
        return fnGetDurabilityPercentage(item);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

bool CallQualityColor(void* item, LinearColor& out) {
    __try {
        fnGetItemQualityColor(item, &out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallVirtual(void* object, int slot, void* arg) {
    __try {
        void** vtable = *static_cast<void***>(object);
        reinterpret_cast<void(__fastcall*)(void*, void*)>(vtable[slot])(object, arg);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallEquip(void* controller, uint64_t id) {
    __try {
        fnEquipPawnItem(controller, id);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallRemovePawnItem(void* controller, uint64_t id, bool onlyIfEquipped) {
    __try {
        fnRemovePawnItem(controller, id, false, onlyIfEquipped);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallSplit(void* inventory, uint64_t id, int amount) {
    __try {
        fnSplitItemStack(inventory, id, amount);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallSlot(void* inventory, uint64_t id, int slot) {
    __try {
        if (slot >= 0) fnAddItemToSlot(inventory, id, slot);
        else fnRemoveItemFromSlot(inventory, id);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// --- Reading -------------------------------------------------------------------------------

uint32_t Pack(const LinearColor& c) {
    auto b = [](float v) { return uint32_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return (b(c.a) << 24) | (b(c.r) << 16) | (b(c.g) << 8) | b(c.b);
}

bool Flag(const void* item, const char* property) {
    bool v = false;
    return ue::ReadBoolProperty(item, property, v) && v;
}

void* OwnInventory() {
    void* inventory = nullptr;
    SafeRead(ue::LocalPawn(), off.inventory, inventory);
    return inventory;
}

std::vector<void*> ReadItemArray(const void* inventory, int32_t offset, int limit) {
    std::vector<void*> out;
    ue::TArray<void*> items{};
    if (!SafeRead(inventory, offset, items) || items.num <= 0) return out;
    int n = std::min(items.num, limit);
    for (int i = 0; i < n; ++i) {
        void* item = nullptr;
        if (SafeRead(items.data, i * int32_t(sizeof(void*)), item)) out.push_back(item);
    }
    return out;
}

bool ReadItem(void* item, void* controller, double now, state::InventoryItem& it) {
    if (!SafeRead(item, off.itemId, it.id) || !it.id.Valid()) return false;
    if (Flag(item, "bIsEngram") || Flag(item, "bHideFromInventoryDisplay")) return false;

    // GetItemIcon handles broken and skinned icons; the raw field is the fallback.
    if (fnGetItemIcon) it.icon = CallGetItemIcon(item, controller);
    if (!it.icon) SafeRead(item, off.itemIcon, it.icon);
    SafeRead(item, off.quantity, it.quantity);
    SafeRead(item, off.maxQuantity, it.maxQuantity);
    it.name = ue::ReadFString(item, off.customName, 64);
    if (it.name.empty()) it.name = ue::ReadFString(item, off.name, 64);
    it.category = ue::ReadFString(item, off.category, 48);
    it.description = ue::ReadFString(item, off.description, 400);
    uint8_t type = 0, equip = 0, quality = 0;
    if (SafeRead(item, off.itemType, type) && type < uint8_t(state::ItemType::Count)) it.type = state::ItemType(type);
    if (it.type == state::ItemType::Equipment && SafeRead(item, off.equipType, equip) &&
        equip < uint8_t(state::EquipSlot::None))
        it.equipSlot = state::EquipSlot(equip);

    if (fnGetItemWeight) {
        float w = CallGetItemWeight(item);
        if (w >= 0) it.weight = w;
    }
    if (fnGetDurabilityPercentage && Flag(item, "bUseItemDurability")) {
        float d = CallGetDurability(item);
        if (d >= 0) it.durability = std::clamp(d, 0.0f, 1.0f);
    }
    it.canEquip = Flag(item, "bAllowEquppingItem");  // sic, the game's spelling
    it.canUse = Flag(item, "bAllowUseInInventory");
    it.canSlot = Flag(item, "bCanSlot");
    it.blueprint = Flag(item, "bIsBlueprint");

    float spoilTime = 0;
    double next = 0;
    if (fnCanSpoil && fnGetSpoilingTime && now >= 0 && CallSpoil(item, spoilTime) && spoilTime > 0 &&
        SafeRead(item, off.nextSpoil, next) && next > 0) {
        it.spoilTime = spoilTime;
        it.spoilLeft = std::clamp(float(next - now), 0.0f, spoilTime);
    }
    LinearColor qc{};
    if (fnGetItemQualityColor && SafeRead(item, off.qualityIndex, quality) && quality > 0 && CallQualityColor(item, qc))
        it.qualityColor = Pack(qc);
    return true;
}

}  // namespace

bool Init() {
    off.myHud = pdb::Offset("APlayerController", "MyHUD");
    off.openInventory = pdb::Offset("AShooterHUD", "CurrentOpenedInventory");
    off.openHub = pdb::Offset("AShooterHUD", "CurrentlyOpenedHubUI");
    off.inventory = pdb::Offset("APrimalCharacter", "MyInventoryComponent");
    off.inventoryItems = pdb::Offset("UPrimalInventoryComponent", "InventoryItems");
    off.equippedItems = pdb::Offset("UPrimalInventoryComponent", "EquippedItems");
    off.itemSlots = pdb::Offset("UPrimalInventoryComponent", "ItemSlots");
    off.maxItems = pdb::Offset("UPrimalInventoryComponent", "MaxInventoryItems");
    off.currentWeapon = pdb::Offset("APrimalCharacter", "CurrentWeapon");
    off.weaponItem = pdb::Offset("AShooterWeapon", "AssociatedPrimalItem");
    off.itemId = pdb::Offset("UPrimalItem", "ItemID");
    off.itemIcon = pdb::Offset("UPrimalItem", "ItemIcon");
    off.quantity = pdb::Offset("UPrimalItem", "ItemQuantity");
    off.maxQuantity = pdb::Offset("UPrimalItem", "MaxItemQuantity");
    off.name = pdb::Offset("UPrimalItem", "DescriptiveNameBase");
    off.customName = pdb::Offset("UPrimalItem", "CustomItemName");
    off.description = pdb::Offset("UPrimalItem", "ItemDescriptionNew");
    off.category = pdb::Offset("UPrimalItem", "ItemTypeCategoryString");
    off.itemType = pdb::Offset("UPrimalItem", "MyItemType");
    off.equipType = pdb::Offset("UPrimalItem", "MyEquipmentType");
    off.qualityIndex = pdb::Offset("UPrimalItem", "ItemQualityIndex");
    off.nextSpoil = pdb::Offset("UPrimalItem", "NextSpoilingTime");

    fnEquipPawnItem = reinterpret_cast<EquipPawnItemFn>(pdb::Address("AShooterPlayerController::ServerEquipPawnItem", 1));
    fnRemovePawnItem =
        reinterpret_cast<RemovePawnItemFn>(pdb::Address("AShooterPlayerController::ServerRemovePawnItem", 3));
    fnSplitItemStack =
        reinterpret_cast<SplitItemStackFn>(pdb::Address("UPrimalInventoryComponent::ServerSplitItemStack", 2));
    fnAddItemToSlot = reinterpret_cast<AddItemToSlotFn>(pdb::Address("UPrimalInventoryComponent::ServerAddItemToSlot", 2));
    fnRemoveItemFromSlot =
        reinterpret_cast<RemoveItemFromSlotFn>(pdb::Address("UPrimalInventoryComponent::ServerRemoveItemFromSlot", 1));
    addrLocalUse = pdb::Address("UPrimalItem::LocalUse", 1);
    addrHubClose = pdb::Address("UUI_Hub::CloseWithAnimation", 0);
    fnIsViewingInventoryUI =
        reinterpret_cast<IsViewingInventoryUIFn>(pdb::Address("AShooterPlayerController::IsViewingInventoryUI", 0));
    fnGetItemWeight = reinterpret_cast<GetItemWeightFn>(pdb::Address("UPrimalItem::GetItemWeight", 2));
    fnCanSpoil = reinterpret_cast<CanSpoilFn>(pdb::Address("UPrimalItem::CanSpoil", 0));
    fnGetSpoilingTime = reinterpret_cast<GetSpoilingTimeFn>(pdb::Address("UPrimalItem::GetSpoilingTime", 0));
    fnGetItemQualityColor =
        reinterpret_cast<GetItemQualityColorFn>(pdb::Address("UPrimalItem::GetItemQualityColor", 0));
    fnGetItemIcon = reinterpret_cast<GetItemIconFn>(pdb::Address("UPrimalItem::GetItemIcon", 1));
    fnGetDurabilityPercentage =
        reinterpret_cast<GetDurabilityPercentageFn>(pdb::Address("UPrimalItem::GetDurabilityPercentage", 0));

    // FGeometry: Size (FVector2D), Scale, AbsolutePosition, as Geometry above.
    uintptr_t nativeTick = pdb::Address("UUserWidget::NativeTick", 2);
    if (pdb::Offset("FGeometry", "Size") == 0 && pdb::Offset("FGeometry", "Scale") == 8 &&
        pdb::Offset("FGeometry", "AbsolutePosition") == 12 && nativeTick) {
        hooks::Install("UUserWidget::NativeTick", nativeTick, &NativeTickDetour, &origNativeTick);
    } else {
        log::Error("inventory: widget geometry unavailable; the screen uses its own place");
    }

    if (!fnEquipPawnItem || !fnRemovePawnItem || !fnSplitItemStack || !fnAddItemToSlot || !fnRemoveItemFromSlot ||
        !addrLocalUse)
        log::Error("inventory: some item actions unresolved");
    bool ok = off.myHud >= 0 && off.openInventory >= 0 && off.inventory >= 0 && off.inventoryItems >= 0 &&
              off.itemId >= 0 && fnIsViewingInventoryUI;
    if (!ok) log::Error("inventory: required offsets unresolved; no inventory screen");
    return ok;
}

void Read(state::Inventory& out) {
    g_replacing = false;
    if (!fnIsViewingInventoryUI || off.inventoryItems < 0) return;
    if (!config::UiEnabled() || !config::GetBool("inventory:enabled", false)) return;  // switched off
    void* controller = ue::LocalPlayerController();
    void *hud = nullptr, *widget = nullptr;
    if (!SafeRead(controller, off.myHud, hud) || !SafeRead(hud, off.openInventory, widget)) return;
    if (!CallIsViewingInventoryUI(controller)) return;
    out.open = true;
    out.remote = Flag(widget, "bHasRemoteInventory");
    if (out.remote) return;  // the game's screen handles that one
    g_replacing = true;
    out.ours = true;
    {
        std::lock_guard lock(g_anchorMutex);
        if (g_anchorSeen && g_anchor.load()) {
            out.anchorX = g_anchorGeometry.absX;
            out.anchorY = g_anchorGeometry.absY;
            out.anchorW = g_anchorGeometry.sizeX * g_anchorGeometry.scale;
            out.anchorH = g_anchorGeometry.sizeY * g_anchorGeometry.scale;
        }
    }

    void* inventory = OwnInventory();
    if (!inventory) return;
    SafeRead(inventory, off.maxItems, out.maxItems);
    void *weapon = nullptr, *held = nullptr;
    if (SafeRead(ue::LocalPawn(), off.currentWeapon, weapon)) SafeRead(weapon, off.weaponItem, held);
    double now = ue::WorldTime();

    // Hotbar slots keep their index: ReadItemArray drops empty ones, so look them up raw.
    ue::TArray<void*> slotArray{};
    SafeRead(inventory, off.itemSlots, slotArray);
    auto slotOf = [&](void* item) {
        int n = std::clamp(slotArray.num, 0, state::kHotbarSlots);
        for (int i = 0; i < n; ++i) {
            void* s = nullptr;
            if (SafeRead(slotArray.data, i * int32_t(sizeof(void*)), s) && s == item) return i;
        }
        return -1;
    };

    auto readList = [&](int32_t offset, bool equipped, std::vector<state::InventoryItem>& list) {
        for (void* item : ReadItemArray(inventory, offset, 1000)) {
            state::InventoryItem it;
            if (!ReadItem(item, controller, now, it)) continue;
            it.equipped = equipped;
            it.inHand = item == held;
            it.hotbarSlot = slotOf(item);
            list.push_back(std::move(it));
        }
    };
    readList(off.inventoryItems, false, out.items);
    if (off.equippedItems >= 0) readList(off.equippedItems, true, out.equipped);
}

bool Replacing() { return g_replacing; }

void SetAnchor(void* widget) {
    if (g_anchor.exchange(widget) == widget) return;
    std::lock_guard lock(g_anchorMutex);
    g_anchorSeen = false;  // a new widget: wait for its own geometry
}

void Request(const Action& action) {
    std::lock_guard lock(g_mutex);
    if (g_queue.size() < 64) g_queue.push_back(action);
}

void Update() {
    std::vector<Action> queue;
    {
        std::lock_guard lock(g_mutex);
        queue.swap(g_queue);
    }
    if (queue.empty()) return;
    void* controller = ue::LocalPlayerController();
    void* inventory = OwnInventory();
    if (!controller || !inventory) return;

    for (const Action& a : queue) {
        // Find the item again: it may have gone since the screen drew it.
        void* item = nullptr;
        for (int32_t list : {off.inventoryItems, off.equippedItems}) {
            for (void* candidate : ReadItemArray(inventory, list, 1000)) {
                state::ItemId id;
                if (SafeRead(candidate, off.itemId, id) && id == a.item) item = candidate;
            }
            if (item) break;
        }
        if (!item) continue;
        uint64_t id = Pack(a.item);
        int quantity = 0;
        SafeRead(item, off.quantity, quantity);

        bool ok = false;
        switch (a.op) {
        case Op::Use: {
            if (g_localUseSlot == -1) g_localUseSlot = FindVirtualSlot(item, addrLocalUse);
            if (g_localUseSlot < 0) break;
            uint8_t type = 0;
            SafeRead(item, off.itemType, type);
            ok = CallVirtual(item, g_localUseSlot, controller);
            // Placing a structure needs the world in view: the game's screen closes itself.
            void *hud = nullptr, *hub = nullptr;
            if (ok && type == uint8_t(state::ItemType::Structure) && SafeRead(controller, off.myHud, hud) &&
                SafeRead(hud, off.openHub, hub)) {
                if (g_hubCloseSlot == -1) g_hubCloseSlot = FindVirtualSlot(hub, addrHubClose);
                if (g_hubCloseSlot >= 0) CallVirtual(hub, g_hubCloseSlot, nullptr);
            }
            break;
        }
        case Op::Equip: ok = fnEquipPawnItem && CallEquip(controller, id); break;
        case Op::Unequip: ok = fnRemovePawnItem && CallRemovePawnItem(controller, id, true); break;
        case Op::Drop: ok = fnRemovePawnItem && CallRemovePawnItem(controller, id, false); break;
        case Op::SplitHalf:
            ok = fnSplitItemStack && quantity > 1 && CallSplit(inventory, id, quantity / 2);
            break;
        case Op::SplitOne: ok = fnSplitItemStack && quantity > 1 && CallSplit(inventory, id, 1); break;
        case Op::SetHotbar:
            ok = fnAddItemToSlot && a.slot >= 0 && a.slot < state::kHotbarSlots && CallSlot(inventory, id, a.slot);
            break;
        case Op::ClearHotbar: ok = fnRemoveItemFromSlot && CallSlot(inventory, id, -1); break;
        }
        if (!ok) log::Error("inventory: action {} on item {}/{} failed", int(a.op), a.item.id1, a.item.id2);
    }
}

}  // namespace af::inventory
