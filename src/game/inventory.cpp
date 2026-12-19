#include "game/inventory.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <functional>
#include <mutex>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/config.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/meals.h"
#include "game/safe_read.h"
#include "game/ship.h"
#include "game/shipyards.h"
#include "game/ue.h"

namespace af::inventory {
namespace {

struct {
    int32_t myHud = -1, openInventory = -1, openHub = -1;
    int32_t inventory = -1, inventoryItems = -1, equippedItems = -1, itemSlots = -1, maxItems = -1;
    int32_t currentWeapon = -1, weaponItem = -1;
    int32_t itemId = -1, itemIcon = -1, quantity = -1, maxQuantity = -1, name = -1, customName = -1;
    int32_t statInfos = -1, statGroups = -1, wornDecrease = -1, singleton = -1, gameData = -1, gameDataOverride = -1, groupDefs = -1, moreGroupDefs = -1;
    int32_t description = -1, category = -1, itemType = -1, equipType = -1, qualityIndex = -1, nextSpoil = -1;
    // Effects of use: UPrimalItem::UseItemAddCharacterStatusValues (FUseItemAddCharacterStatusValue) and its buff
    int32_t useValues = -1, useSize = -1, useAmount = -1, useFlags = -1, useSpeed = -1, useType = -1;
    int32_t useBuff = -1, buffDescription = -1, buffName = -1, buffAbout = -1, buffHide = -1, buffLasts = -1;
    // Levelling (UPrimalCharacterStatusComponent arrays, one entry per status value)
    int32_t status = -1, pointsApplied = -1, gainPerPoint = -1, gainIsPercent = -1, baseMax = -1;
    int32_t canLevelValue = -1, dontUseValue = -1, hideValue = -1, experience = -1;
    int32_t authorityGameMode = -1, statMultiplier = -1;  // UWorld, AShooterGameMode
    // Crafting
    int32_t slotTypeName = -1;  // UPrimalItem::ItemSlotTypeName (FName)
    int32_t craftAmounts = -1, repairRequirements = -1, repairMultiplier = -1, repairingWord = -1;
    int32_t craftRequirements = -1, itemCraftQueue = -1, craftingItems = -1, craftQueueEntries = -1;
    // The game's own stats panel: UUI_Inventory -> UInventoryStatsPanel -> character panel,
    // which has one UStatWidget per stat it offers (null or collapsed for the others).
    // Crafting stations: the opened screen's remote panel, and the structure
    int32_t remotePanel = -1, panelInventory = -1, panelTrading = -1;
    int32_t viewing = -1;  // UUI_Inventory::ViewingInventoryComp: whose page it is
    int32_t structureName = -1, boxName = -1, fuelTypes = -1, fuelIntervals = -1, fuelPerInterval = -1;
    int32_t fuelMultiplier = -1, fuelGives = -1, fuelTimeCache = -1, stationEngram = -1, itemEngram = -1, playerState = -1;
    int32_t placedFrom = -1;  // APrimalStructure::ConsumesPrimalItem
    int32_t uiStatsPanel = -1, playerStatsPanel = -1, statWidgets = -1, widgetVisibility = -1;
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
// float GetItemStatModifier(EPrimalItemStat::Type) and BPGetItemStatGroupModifier(FName, bool, bool)
using StatModifierFn = float(__fastcall*)(void* item, int32_t stat);
using GroupModifierFn = float(__fastcall*)(void* item, uint64_t group, bool upgradeOnly, bool withoutUpgrade);

// Levelling. The request's RPC thunk is inlined in this build, so we call its handler; it
// checks that the status component is the caller's own, then applies the point.
using RequestLevelUpFn = void(__fastcall*)(void* controller, void* status, int stat);
using CanLevelUpFn = bool(__fastcall*)(void* status, int stat);
using ExperienceForNextFn = float(__fastcall*)(void* status);
RequestLevelUpFn fnRequestLevelUp = nullptr;
// Creatures: APrimalCharacter::GetCharacterLevel (a float), GetNumLevelUpsAvailable, and
// APrimalCharacter::ServerDinoOrder(APrimalDinoCharacter*, EDinoTamedOrder::Type, AActor* target)
using CharacterLevelFn = float(__fastcall*)(void* character);
using LevelUpsFn = int(__fastcall*)(void* status);
using DinoOrderFn = void(__fastcall*)(void* pawn, void* dino, uint8_t order, void* target);
CharacterLevelFn fnCharacterLevel = nullptr;
LevelUpsFn fnLevelUps = nullptr;
DinoOrderFn fnDinoOrder = nullptr;
struct {
    int32_t tamedName = -1, describedAs = -1, aggression = -1, following = -1, pointsTamed = -1, gainTamed = -1;
    int32_t team = -1, dinoMultiplier = -1, goldCost = -1, seat = -1, seatName = -1, current = -1, max = -1;
} cre;
CanLevelUpFn fnCanLevelUp = nullptr;
ExperienceForNextFn fnExperienceForNext = nullptr;

// Crafting. ServerCraftItem is the controller's RPC (one craft per call); the queue clear's
// thunk is inlined, so we call its handler.
using CraftItemFn = void(__fastcall*)(void* controller, void* inventory, uint64_t id);
using ClearCraftQueueFn = void(__fastcall*)(void* controller, void* inventory);
using MaxCraftsFn = int(__fastcall*)(void* item, void* inventory, void* controller);
using CraftInInventoryFn = bool(__fastcall*)(void* item, void* inventory);
using ItemFloatFn = float(__fastcall*)(void* item);
CraftItemFn fnCraftItem = nullptr;
// bool UPrimalItem::MeetBlueprintCraftingRequirements(int, UPrimalInventoryComponent*, int, AShooterPlayerController*, bool, bool, bool):
// the check ServerCraftItem quits on without a word. Only to say why a recipe wasn't queued.
using MeetFn = bool(__fastcall*)(void* item, int index, void* inventory, int amount, void* controller, bool, bool, bool);
MeetFn fnMeetCraft = nullptr;
// bool UPrimalItem::CanFullyCraft(AShooterPlayerController*, bool): what AddToCraftQueue asks first
using FullyFn = bool(__fastcall*)(void* item, void* controller, bool);
FullyFn fnFullyCraft = nullptr;
// Repairing: the controller's RPC takes the same arguments as crafting. The server queues it
// in the craft queue, and only looks among the carried items, not the worn ones.
CraftItemFn fnRepairItem = nullptr;
// UPrimalItem::MeetRepairingRequirements(inventory, bool, percent): null inventory = the
// item's own, 0 = a full repair, as the game's screen asks.
using MeetRepairFn = bool(__fastcall*)(void* item, void* inventory, bool countQueued, float percent);
MeetRepairFn fnMeetRepair = nullptr;
ClearCraftQueueFn fnClearCraftQueue = nullptr;
MaxCraftsFn fnMaxCrafts = nullptr;
CraftInInventoryFn fnCraftInInventory = nullptr;
CraftInInventoryFn fnCraftingAllowed = nullptr;  // here the inventory is `this`, and the item the argument
ItemFloatFn fnTimeToCraft = nullptr, fnCraftingPercent = nullptr, fnRepairingPercent = nullptr;
std::atomic<bool> g_craftVisible{false};

// Crafting stations. The transfer thunks take an amount, which the server clamps to 1..stack.
using GetOwnerFn = void*(__fastcall*)(void* component);
using HasEngramFn = bool(__fastcall*)(void* playerState, void* itemClass);
using MultiUseFn = void(__fastcall*)(void* controller, void* object, int index);
using TransferToFn = void(__fastcall*)(void* controller, void* remote, uint64_t id, bool altAction, int amount, const ue::FString* folder);
using TransferFromFn = void(__fastcall*)(void* controller, void* remote, uint64_t id, int amount, int toIndex, bool equip, bool altAction);
GetOwnerFn fnGetOwner = nullptr;
HasEngramFn fnHasEngram = nullptr;
MultiUseFn fnMultiUse = nullptr;
TransferToFn fnTransferTo = nullptr;
TransferFromFn fnTransferFrom = nullptr;
// UPrimalInventoryComponent::RemoteInventoryAllowAddItems(controller, item, int* amount,
// requested by the player, as fuel): what the server asks before it puts an item in.
using AllowAddFn = bool(__fastcall*)(void* inventory, void* controller, void* item, int* amount, bool byPlayer, bool equip);
AllowAddFn fnAllowAdd = nullptr;
constexpr int kUseToggleActivation = 0x258;  // APrimalStructureItemContainer::TryMultiUse

EquipPawnItemFn fnEquipPawnItem = nullptr;
RemovePawnItemFn fnRemovePawnItem = nullptr;
SplitItemStackFn fnSplitItemStack = nullptr;
AddItemToSlotFn fnAddItemToSlot = nullptr;
RemoveItemFromSlotFn fnRemoveItemFromSlot = nullptr;
uintptr_t addrLocalUse = 0, addrHubClose = 0, addrAllowSlotting = 0, addrCanRepair = 0;
IsViewingInventoryUIFn fnIsViewingInventoryUI = nullptr;
GetItemWeightFn fnGetItemWeight = nullptr;
CanSpoilFn fnCanSpoil = nullptr;
GetSpoilingTimeFn fnGetSpoilingTime = nullptr;
GetItemQualityColorFn fnGetItemQualityColor = nullptr;
GetItemIconFn fnGetItemIcon = nullptr;
GetDurabilityPercentageFn fnGetDurabilityPercentage = nullptr;
StatModifierFn fnStatModifier = nullptr;
GroupModifierFn fnGroupModifier = nullptr;

// The vtable slot of LocalUse and of the hub's CloseWithAnimation, found on the first live
// object whose vtable holds the function (-2 = searched, not there).
int g_localUseSlot = -1, g_hubCloseSlot = -1;

std::mutex g_mutex;
std::vector<Action> g_queue;  // guarded by g_mutex
std::atomic<bool> g_replacing{false};

int g_allowSlottingSlot = -1;  // vtable slot of UPrimalItem::AllowSlotting

using ue::FindVirtualSlot;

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

bool CallCanLevelUp(void* status, int stat) {
    __try {
        return fnCanLevelUp(status, stat);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

float CallExperienceForNext(void* status) {
    __try {
        return fnExperienceForNext(status);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

float CallCharacterLevel(void* character) {
    __try {
        return fnCharacterLevel(character);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int CallLevelUps(void* status) {
    __try {
        return fnLevelUps(status);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool CallDinoOrder(void* pawn, void* dino, int order) {
    __try {
        fnDinoOrder(pawn, dino, uint8_t(order), nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallLevelUp(void* controller, void* status, int stat) {
    __try {
        fnRequestLevelUp(controller, status, stat);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int CallMeetCraft(void* item, void* inventory, void* controller) {  // 1 meets, 0 doesn't, -1 unknown
    if (!fnMeetCraft) return -1;
    __try {
        return fnMeetCraft(item, 0, inventory, 0, controller, false, false, false) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

int CallFullyCraft(void* item, void* controller) {  // 1 can, 0 can't, -1 unknown
    if (!fnFullyCraft) return -1;
    __try {
        return fnFullyCraft(item, controller, false) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

bool CallCraft(void* controller, void* inventory, uint64_t id) {
    __try {
        fnCraftItem(controller, inventory, id);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallRepair(void* controller, void* inventory, uint64_t id) {
    __try {
        fnRepairItem(controller, inventory, id);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// UPrimalItem::CanRepair(anywhere): damaged and repairable. With `anywhere` false, also that
// its inventory may do it (some items need a crafting station).
bool CallCanRepair(void* item, int slot, bool anywhere) {
    __try {
        void** vtable = *static_cast<void***>(item);
        return reinterpret_cast<bool(__fastcall*)(void*, bool)>(vtable[slot])(item, anywhere);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallMeetRepair(void* item) {
    __try {
        return fnMeetRepair(item, nullptr, true, 0.0f);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallClearCraftQueue(void* controller, void* inventory) {
    __try {
        fnClearCraftQueue(controller, inventory);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int CallMaxCrafts(void* item, void* inventory, void* controller) {
    __try {
        return fnMaxCrafts(item, inventory, controller);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Whether the inventory is of a kind the recipe can be made in. Some take any recipe they hold
// (the Shipyardsman); UPrimalItem::CanCraft, which decides in the end, knows, but
// CanCraftInInventory doesn't.
bool CallCraftInInventory(void* item, void* inventory, bool anyKind) {
    __try {
        if (anyKind && fnCraftingAllowed) return fnCraftingAllowed(inventory, item);
        return fnCraftInInventory(item, inventory);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

float CallItemFloat(ItemFloatFn fn, void* item) {
    __try {
        return fn(item);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void* CallGetOwner(void* component) {
    __try {
        return fnGetOwner(component);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool CallHasEngram(void* playerState, void* cls) {
    __try {
        return fnHasEngram(playerState, cls);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallMultiUse(void* controller, void* object, int index) {
    __try {
        fnMultiUse(controller, object, index);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallTransfer(void* controller, void* remote, uint64_t id, int amount, bool in) {
    static const ue::FString kNoFolder{};
    __try {
        if (in) fnTransferTo(controller, remote, id, false, amount, &kNoFolder);
        else fnTransferFrom(controller, remote, id, amount, -1, false, false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Whether the open container would take the item. Unknown counts as yes: the server decides anyway.
bool CallAllowAdd(void* container, void* controller, void* item, int amount) {
    __try {
        return !fnAllowAdd || fnAllowAdd(container, controller, item, &amount, true, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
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

// UPrimalItem::AllowSlotting(inventory, bool, ignoreSlot): what the game's screen asks
// before putting an item on the hotbar (bCanSlot, and the per-kind limit, not counting
// ignoreSlot). The server doesn't ask, it just doesn't slot it.
bool CallAllowSlotting(void* item, int slot, void* inventory, int ignoreSlot, bool& allowed) {
    __try {
        void** vtable = *static_cast<void***>(item);
        allowed = reinterpret_cast<bool(__fastcall*)(void*, void*, bool, int)>(vtable[slot])(item, inventory, false, ignoreSlot);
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

// A recipe, not an item: learned ones, blueprints, and what a station makes by itself.
bool IsRecipe(const void* item) { return Flag(item, "bIsBlueprint") || Flag(item, "bIsEngram"); }

// A recipe a station makes by itself. The flag alone isn't enough: what comes out is an item
// of the recipe's own class, and has it too.
bool IsAutomaticRecipe(const void* item) { return Flag(item, "bAutoCraftBlueprint") && IsRecipe(item); }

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

std::vector<state::ItemEffect> Effects(void* item);
std::vector<state::ItemEffect> Worn(void* item);

bool ReadItem(void* item, void* controller, double now, state::InventoryItem& it) {
    if (!SafeRead(item, off.itemId, it.id) || !it.id.Valid()) return false;
    if (Flag(item, "bIsEngram") || Flag(item, "bHideFromInventoryDisplay")) return false;  // recipes: ReadRecipes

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
    it.cls = ue::ClassOf(item);
    if (it.type == state::ItemType::Consumable) it.effects = Effects(item);
    if (it.type == state::ItemType::Equipment) it.worn = Worn(item);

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

constexpr int kStats = int(state::kStatusNames.size());

std::string Number(float v) {
    const float a = std::fabs(v);
    return a >= 10 || a == std::floor(a) ? std::format("{:.0f}", v) : std::format("{:.1f}", v);
}

std::string Lasting(float seconds) {
    if (seconds >= 3600) return std::format("{} h {:02} min", int(seconds / 3600), int(seconds / 60) % 60);
    if (seconds >= 120) return std::format("{} min", int(std::round(seconds / 60)));
    return std::format("{:.0f} s", seconds);
}

// What eating or drinking it does, read off the item (the class's defaults; the same for every
// item of a kind, so kept per class).
std::vector<state::ItemEffect> Effects(void* item) {
    static std::unordered_map<const void*, std::vector<state::ItemEffect>> known;
    static float knownTimes = 1;
    if (const float times = meals::Times(4, 1); times != knownTimes) known.clear(), knownTimes = times;
    const void* cls = ue::ClassOf(item);
    if (auto k = known.find(cls); k != known.end()) return k->second;
    std::vector<state::ItemEffect> out;
    ue::TArray<uint8_t> values{};
    if (off.useValues >= 0 && off.useSize > 0 && SafeRead(item, off.useValues, values) && values.data && values.num > 0 && values.num < 32)
        for (int i = 0; i < values.num; ++i) {
            const uint8_t* v = values.data + ptrdiff_t(i) * off.useSize;
            float amount = 0, speed = 0;
            uint32_t flags = 0;
            uint8_t type = 0xFF;
            if (!SafeRead(v, off.useAmount, amount) || !SafeRead(v, off.useFlags, flags) || !SafeRead(v, off.useSpeed, speed) ||
                !SafeRead(v, off.useType, type) || type >= state::kStatusNames.size() || amount == 0 || !std::isfinite(amount))
                continue;
            // The bits in order: percent of max, percent of current, item quality, don't require
            // less than max, over time, over time speed in seconds, continue unchanged, set value.
            const bool ofMax = flags & 1, ofNow = flags & 2, overTime = flags & 16, inSeconds = flags & 32, set = flags & 128;
            const float times = ofMax || ofNow || set || !overTime ? 1.0f : meals::Times(type, amount);
            amount *= times, speed *= inSeconds ? 1.0f : times;
            state::ItemEffect e;
            e.what = state::kStatusNames[type];
            if (set) e.amount = "to " + Number(amount);
            else if (ofMax || ofNow) e.amount = std::format("{}{}% of {}", amount > 0 ? "+" : "", Number(amount * 100), ofMax ? "max" : "now");
            else e.amount = (amount > 0 ? "+" : "") + Number(amount);
            const float over = !overTime || speed <= 0 ? 0 : inSeconds ? speed : std::fabs(amount) / speed;
            if (over >= 1) e.amount += " over " + Lasting(over);
            const bool bad = type == 2 || type == 7;  // torpidity, weight: more is worse
            e.good = set ? 0 : (amount > 0) != bad ? 1 : -1;
            out.push_back(std::move(e));
        }
    void* buff = nullptr;
    if (off.useBuff >= 0 && SafeRead(item, off.useBuff, buff) && buff && off.buffDescription >= 0)
        if (const uint8_t* cdo = static_cast<const uint8_t*>(ue::DefaultObject(buff))) {
            const uint8_t* d = cdo + off.buffDescription;
            bool hidden = false;
            SafeRead(d, off.buffHide, hidden);
            state::ItemEffect e;
            e.what = ue::ReadFString(d, off.buffName, 64);
            e.about = ue::ReadFString(d, off.buffAbout, 300);
            float lasts = 0;
            if (SafeRead(cdo, off.buffLasts, lasts) && lasts > 0 && std::isfinite(lasts)) e.amount = "for " + Lasting(lasts);
            e.good = 0;
            if (e.what.empty()) e.what = ue::ObjectName(buff);  // unnamed: at least say which
            if (!hidden || !e.about.empty()) out.push_back(std::move(e));
        }
    if (!out.empty()) {
        std::string line;
        for (const auto& e : out) line += std::format("{} {}{}; ", e.what, e.amount, e.about.empty() ? "" : " (" + e.about + ")");
        log::Info("inventory: {} does {}", ue::ObjectName(cls), line);
    }
    return known.emplace(cls, out).first->second;
}

float CallStat(void* item, int stat) {
    __try {
        return fnStatModifier(item, stat);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

float CallGroup(void* item, uint64_t group) {
    __try {
        return fnGroupModifier(item, group, false, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The game's name for a group of bonuses ("TemperatureFortitude_ADD": Fortitude) and how it's shown.
struct Group {
    std::string name;
    bool hidden = false, percent = false, multiplies = false;
};
const Group* GroupOf(uint64_t id) {
    struct Definition {  // FPrimalStatGroupDefinition
        void* icon;
        uint64_t name;
        uint8_t text[16];
        bool hideFromCharacter, hideFromItem, percent, absolutePercent, multiplicativePercent;
    };
    static_assert(sizeof(Definition) == 0x28);
    static std::unordered_map<uint64_t, Group> groups;
    if (groups.empty() && off.groupDefs >= 0 && off.singleton >= 0) {
        void *singleton = nullptr, *data = nullptr;
        if (SafeRead(ue::Engine(), off.singleton, singleton))
            if (!SafeRead(singleton, off.gameDataOverride, data) || !data) SafeRead(singleton, off.gameData, data);
        for (const int32_t list : {off.groupDefs, off.moreGroupDefs}) {
            ue::TArray<uint8_t> defs{};
            if (!data || list < 0 || !SafeRead(data, list, defs) || !defs.data) continue;
            for (int i = 0; i < std::clamp(defs.num, 0, 500); ++i) {
                const uint8_t* at = defs.data + ptrdiff_t(i) * sizeof(Definition);
                Definition d{};
                if (!SafeCopy(&d, at, sizeof(d))) break;
                std::string name = ue::ReadFString(at, offsetof(Definition, text), 60);
                while (!name.empty() && (name.front() == '+' || name.front() == ' ')) name.erase(0, 1);
                groups[d.name] = {name, d.hideFromItem, d.percent || d.absolutePercent || d.multiplicativePercent, d.multiplicativePercent};
            }
        }
    }
    const auto it = groups.find(id);
    return it == groups.end() ? nullptr : &it->second;
}

// What wearing it does: armour, protection from cold and heat (the game adds these two up over all
// that's worn, RefreshInsulation), and the bonuses of better pieces, fortitude among them.
std::vector<state::ItemEffect> Worn(void* item) {
    std::vector<state::ItemEffect> out;
    if (off.statInfos < 0 || !fnStatModifier) return out;
    constexpr int kInfo = 0x60;  // FItemStatInfo
    std::string raw;
    for (const auto& [stat, what] : {std::pair{1, "Armour"}, std::pair{5, "Cold protection"}, std::pair{7, "Heat protection"}}) {  // EPrimalItemStat
        uint8_t flags = 0;
        if (!SafeRead(item, off.statInfos + stat * kInfo, flags) || !(flags & 1)) continue;
        const float v = CallStat(item, stat);
        raw += std::format("{} {:.2f}; ", what, v);
        if (!std::isfinite(v) || std::fabs(v) < 0.05f) continue;
        out.push_back({what, (v < 0 ? "" : "+") + Number(v), {}, v > 0 ? 1 : -1});
    }
    struct Value {  // FItemStatGroupValue
        uint32_t name[2];
        uint32_t value;
    };
    ue::TArray<Value> values{};
    if (fnGroupModifier && off.statGroups >= 0 && SafeRead(item, off.statGroups, values) && values.data)
        for (int i = 0; i < std::clamp(values.num, 0, 32); ++i) {
            Value g{};
            if (!SafeRead(values.data, i * int32_t(sizeof(Value)), g)) break;
            uint64_t id = 0;
            std::memcpy(&id, g.name, sizeof(id));
            const Group* group = GroupOf(id);
            float v = CallGroup(item, id);
            raw += std::format("{} {:.3f}; ", group ? group->name : "?", v);
            if (!group || group->hidden || group->name.empty() || !std::isfinite(v)) continue;
            if (group->multiplies) v -= 1;
            if (group->percent) v *= 100;
            if (std::fabs(v) < 0.05f) continue;
            out.push_back({group->name, (v < 0 ? "" : "+") + Number(v) + (group->percent ? "%" : ""), {}, 0});
        }
    static std::set<const void*> told;  // to check against the game's own numbers
    if (const void* cls = ue::ClassOf(item); told.insert(cls).second) log::Info("inventory: wearing {}: {}", ue::ObjectName(cls), raw);
    return out;
}

// What a point adds, as ServerApplyLevelUp computes it for a player: the per-level amount
// (a fraction of the base value for "percent" stats), times the game's per-stat multiplier.
// Which stats the game's own character panel offers. The status component's flags allow
// more than the panel shows (its Blueprint only has widgets for some stats), so the panel
// decides. False when it can't be read; then the flags alone decide.
bool ReadOfferedStats(void* inventoryUi, bool (&offered)[kStats]) {
    void *statsPanel = nullptr, *playerPanel = nullptr;
    void* widgets[kStats] = {};
    if (!SafeRead(inventoryUi, off.uiStatsPanel, statsPanel) || !SafeRead(statsPanel, off.playerStatsPanel, playerPanel) ||
        !SafeRead(playerPanel, off.statWidgets, widgets))
        return false;
    bool any = false;
    for (int i = 0; i < kStats; ++i) {
        uint8_t vis = 1;  // ESlateVisibility: 1 Collapsed, 2 Hidden
        offered[i] = widgets[i] && SafeRead(widgets[i], off.widgetVisibility, vis) && vis != 1 && vis != 2;
        any |= offered[i];
    }
    return any;
}

void ReadLevelling(void* pawn, void* inventoryUi, state::Inventory& out) {
    void* status = nullptr;
    if (!SafeRead(pawn, off.status, status)) return;
    uint8_t points[kStats] = {}, isPercent[kStats] = {}, canValue[kStats] = {}, dontUse[kStats] = {}, hide[kStats] = {};
    float gain[kStats] = {}, base[kStats] = {}, mult[kStats] = {};
    if (!SafeRead(status, off.pointsApplied, points) || !SafeRead(status, off.gainPerPoint, gain)) return;
    SafeRead(status, off.gainIsPercent, isPercent);
    SafeRead(status, off.baseMax, base);
    SafeRead(status, off.canLevelValue, canValue);
    SafeRead(status, off.dontUseValue, dontUse);
    SafeRead(status, off.hideValue, hide);
    void* mode = nullptr;
    bool haveMult = SafeRead(ue::World(), off.authorityGameMode, mode) && ue::IsA(mode, "ShooterGameMode") &&
                    SafeRead(mode, off.statMultiplier, mult);
    bool offered[kStats] = {};
    bool panel = ReadOfferedStats(inventoryUi, offered);
    for (int i = 0; i < kStats; ++i) {
        state::StatLevel& st = out.stats[i];
        st.shown = !dontUse[i] && !hide[i];
        st.points = points[i];
        float m = haveMult && mult[i] != 0 ? mult[i] : 1.0f;
        float per = isPercent[i] ? gain[i] * std::max(base[i], 1.0f) : gain[i];
        st.gain = per * m;
        st.levelable = canValue[i] != 0 && (!panel || offered[i]);
        st.canLevel = st.levelable && fnCanLevelUp && CallCanLevelUp(status, i);
    }
    SafeRead(status, off.experience, out.xp);
    if (fnExperienceForNext) out.xpNext = CallExperienceForNext(status);

    static bool logged = false;  // the raw numbers once, to check the "+X" against the game
    if (!logged) {
        logged = true;
        for (int i = 0; i < kStats; ++i)
            log::Info("level stat {} {}: points {} amount {} percent {} base {} mult {} -> +{} flag {} panel {} can {}", i,
                      state::kStatusNames[i], points[i], gain[i], isPercent[i], base[i], haveMult ? mult[i] : -1.0f,
                      out.stats[i].gain, canValue[i], panel ? int(offered[i]) : -1, int(out.stats[i].canLevel));
    }
}

}  // namespace

std::string GroupBonus(uint64_t id, float v) {
    const Group* group = GroupOf(id);
    if (!group || group->name.empty() || !std::isfinite(v)) return {};
    if (group->multiplies) v -= 1;
    if (group->percent) v *= 100;
    if (std::fabs(v) < 0.05f) return {};
    return group->name + (v < 0 ? " " : " +") + Number(v) + (group->percent ? "%" : "");
}

bool StationsResolved() {
    return off.remotePanel >= 0 && off.panelInventory >= 0 && off.fuelTypes >= 0 && off.craftRequirements >= 0 && fnGetOwner &&
           fnHasEngram && fnMultiUse && fnTransferTo && fnTransferFrom && fnCraftItem;
}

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
    off.statInfos = pdb::Offset("UPrimalItem", "ItemStatInfos");
    off.statGroups = pdb::Offset("UPrimalItem", "ItemStatGroupValues");
    off.singleton = pdb::Offset("UEngine", "GameSingleton");
    off.gameData = pdb::Offset("UPrimalGlobals", "PrimalGameData");
    off.gameDataOverride = pdb::Offset("UPrimalGlobals", "PrimalGameDataOverride");
    off.groupDefs = pdb::Offset("UPrimalGameData", "StatGroupDefinitions");
    off.moreGroupDefs = pdb::Offset("UPrimalGameData", "AdditionalStatGroupDefinitions");
    fnStatModifier = reinterpret_cast<StatModifierFn>(pdb::Address("UPrimalItem::GetItemStatModifier", 1));
    fnGroupModifier = reinterpret_cast<GroupModifierFn>(pdb::Address("UPrimalItem::BPGetItemStatGroupModifier", 3));
    if (off.statInfos < 0 || !fnStatModifier) log::Error("inventory: what armour does can't be read");
    off.useValues = pdb::Offset("UPrimalItem", "UseItemAddCharacterStatusValues");
    off.useSize = pdb::SizeOf("FUseItemAddCharacterStatusValue");
    off.useAmount = pdb::Offset("FUseItemAddCharacterStatusValue", "BaseAmountToAdd");
    off.useFlags = pdb::Offset("FUseItemAddCharacterStatusValue", "bPercentOfMaxStatusValue");
    off.useSpeed = pdb::Offset("FUseItemAddCharacterStatusValue", "AddOverTimeSpeed");
    off.useType = pdb::Offset("FUseItemAddCharacterStatusValue", "StatusValueType");
    off.useBuff = pdb::Offset("UPrimalItem", "BuffToGiveOwnerCharacter");
    off.buffDescription = pdb::Offset("APrimalBuff", "BuffDescription");
    off.buffName = pdb::Offset("FStatusValueModifierDescription", "ModifierName");
    off.buffAbout = pdb::Offset("FStatusValueModifierDescription", "ModifierDescription");
    off.buffHide = pdb::Offset("FStatusValueModifierDescription", "bPreventDrawingBuffDescription");
    off.buffLasts = pdb::Offset("APrimalBuff", "DeactivateAfterTime");

    off.uiStatsPanel = pdb::Offset("UUI_Inventory", "StatsPanel");
    off.playerStatsPanel = pdb::Offset("UInventoryStatsPanel", "PlayerStatsPanel");
    off.statWidgets = pdb::Offset("UStatsPanelWidget_Character", "Stats");
    off.widgetVisibility = pdb::Offset("UWidget", "Visiblity");  // sic, the engine's spelling
    off.craftRequirements = pdb::Offset("UPrimalItem", "BaseCraftingResourceRequirements");
    off.itemCraftQueue = pdb::Offset("UPrimalItem", "CraftQueue");
    off.craftingItems = pdb::Offset("UPrimalInventoryComponent", "CraftingItems");
    off.craftQueueEntries = pdb::Offset("UPrimalInventoryComponent", "ItemCraftQueueEntries");
    fnCraftItem = reinterpret_cast<CraftItemFn>(pdb::Address("AShooterPlayerController::ServerCraftItem", 2));
    fnMeetCraft = reinterpret_cast<MeetFn>(pdb::Address("UPrimalItem::MeetBlueprintCraftingRequirements", 7));
    fnFullyCraft = reinterpret_cast<FullyFn>(pdb::Address("UPrimalItem::CanFullyCraft", 2));
    fnClearCraftQueue = reinterpret_cast<ClearCraftQueueFn>(
        pdb::Address("AShooterPlayerController::ServerInventoryClearCraftQueue_Implementation", 1));
    fnMaxCrafts = reinterpret_cast<MaxCraftsFn>(pdb::Address("UPrimalItem::GetMaximumAdditionalCrafting", 2));
    fnCraftInInventory = reinterpret_cast<CraftInInventoryFn>(pdb::Address("UPrimalItem::CanCraftInInventory", 1));
    fnCraftingAllowed = reinterpret_cast<CraftInInventoryFn>(pdb::Address("UPrimalInventoryComponent::IsCraftingAllowed", 1));
    fnTimeToCraft = reinterpret_cast<ItemFloatFn>(pdb::Address("UPrimalItem::GetTimeToCraftBlueprint", 0));
    fnCraftingPercent = reinterpret_cast<ItemFloatFn>(pdb::Address("UPrimalItem::GetCraftingPercent", 0));
    fnRepairItem = reinterpret_cast<CraftItemFn>(pdb::Address("AShooterPlayerController::ServerRepairItem", 2));
    fnMeetRepair = reinterpret_cast<MeetRepairFn>(pdb::Address("UPrimalItem::MeetRepairingRequirements", 3));
    fnRepairingPercent = reinterpret_cast<ItemFloatFn>(pdb::Address("UPrimalItem::GetRepairingPercent", 0));
    addrCanRepair = pdb::Address("UPrimalItem::CanRepair", 1);
    off.craftAmounts = pdb::Offset("UPrimalItem", "CraftingResourceRequirements");
    off.repairRequirements = pdb::Offset("UPrimalItem", "OverrideRepairingRequirements");
    off.repairMultiplier = pdb::Offset("UPrimalItem", "RepairResourceRequirementMultiplier");
    off.repairingWord = pdb::Offset("UPrimalItem", "bIsRepairing");
    if (!fnRepairItem || !fnMeetRepair || !addrCanRepair) log::Error("inventory: repairing unresolved");
    if (!fnCraftItem || !fnMaxCrafts || off.craftRequirements < 0) log::Error("inventory: crafting unresolved");

    off.remotePanel = pdb::Offset("UUI_Inventory", "RemoteInventoryPanel");
    off.panelInventory = pdb::Offset("UInventoryPanelWidget", "InventoryComp");
    off.viewing = pdb::Offset("UUI_Inventory", "ViewingInventoryComp");
    ship::Init();
    off.panelTrading = pdb::Offset("UInventoryPanelWidget", "bIsTradingInventory");
    off.structureName = pdb::Offset("APrimalTargetableActor", "DescriptiveName");
    off.boxName = pdb::Offset("APrimalStructureItemContainer", "BoxName");
    off.fuelTypes = pdb::Offset("APrimalStructureItemContainer", "ActiveRequiresFuelItems");
    off.fuelIntervals = pdb::Offset("APrimalStructureItemContainer", "FuelItemsConsumeInterval");
    off.fuelPerInterval = pdb::Offset("APrimalStructureItemContainer", "FuelConsumptionAmountAtEachInterval");
    off.fuelMultiplier = pdb::Offset("APrimalStructureItemContainer", "FuelConsumptionIntervalsMultiplier");
    off.fuelGives = pdb::Offset("APrimalStructureItemContainer", "FuelItemsConsumedGiveItems");
    off.fuelTimeCache = pdb::Offset("APrimalStructureItemContainer", "CurrentFuelTimeCache");
    off.stationEngram = pdb::Offset("APrimalStructureItemContainer", "EngramRequirementClassOverride");
    off.itemEngram = pdb::Offset("UPrimalItem", "EngramRequirementItemClassOverride");
    off.playerState = pdb::Offset("AController", "PlayerState");
    off.placedFrom = pdb::Offset("APrimalStructure", "ConsumesPrimalItem");
    fnAllowAdd = reinterpret_cast<AllowAddFn>(pdb::Address("UPrimalInventoryComponent::RemoteInventoryAllowAddItems", 5));
    fnGetOwner = reinterpret_cast<GetOwnerFn>(pdb::Address("UActorComponent::GetOwner", 0));
    fnHasEngram = reinterpret_cast<HasEngramFn>(pdb::Address("AShooterPlayerState::HasEngram", 1));
    fnMultiUse = reinterpret_cast<MultiUseFn>(pdb::Address("AShooterPlayerController::ServerMultiUse", 2));
    fnTransferTo = reinterpret_cast<TransferToFn>(
        pdb::Address("AShooterPlayerController::ServerTransferToRemoteInventory", 5));
    fnTransferFrom = reinterpret_cast<TransferFromFn>(
        pdb::Address("AShooterPlayerController::ServerTransferFromRemoteInventory", 6));
    if (!StationsResolved()) log::Error("inventory: crafting stations unresolved; they keep the game's screen");

    off.status = pdb::Offset("APrimalCharacter", "MyCharacterStatusComponent");
    off.pointsApplied = pdb::Offset("UPrimalCharacterStatusComponent", "NumberOfLevelUpPointsApplied");
    off.gainPerPoint = pdb::Offset("UPrimalCharacterStatusComponent", "AmountMaxGainedPerLevelUpValue");
    off.gainIsPercent = pdb::Offset("UPrimalCharacterStatusComponent", "MaxGainedPerLevelUpValueIsPercent");
    off.baseMax = pdb::Offset("UPrimalCharacterStatusComponent", "BaseLevelMaxStatusValues");
    off.canLevelValue = pdb::Offset("UPrimalCharacterStatusComponent", "CanLevelUpValue");
    off.dontUseValue = pdb::Offset("UPrimalCharacterStatusComponent", "DontUseValue");
    off.hideValue = pdb::Offset("UPrimalCharacterStatusComponent", "HideValue");
    off.experience = pdb::Offset("UPrimalCharacterStatusComponent", "ExperiencePoints");
    off.authorityGameMode = pdb::Offset("UWorld", "AuthorityGameMode");
    off.statMultiplier = pdb::Offset("AShooterGameMode", "PerLevelStatsMultiplier_Player");
    fnRequestLevelUp = reinterpret_cast<RequestLevelUpFn>(
        pdb::Address("AShooterPlayerController::ServerRequestLevelUp_Implementation", 2));
    fnCanLevelUp = reinterpret_cast<CanLevelUpFn>(pdb::Address("UPrimalCharacterStatusComponent::CanLevelUp", 1));
    fnExperienceForNext = reinterpret_cast<ExperienceForNextFn>(
        pdb::Address("UPrimalCharacterStatusComponent::GetExperienceRequiredForNextLevelUp", 0));
    if (!fnRequestLevelUp || off.pointsApplied < 0 || off.gainPerPoint < 0) log::Error("inventory: levelling unresolved");
    cre.team = pdb::Offset("AActor", "TargetingTeam");
    cre.tamedName = pdb::Offset("APrimalDinoCharacter", "TamedName");
    cre.describedAs = pdb::Offset("APrimalCharacter", "DescriptiveName");
    cre.aggression = pdb::Offset("APrimalDinoCharacter", "TamedAggressionLevel");
    cre.following = pdb::Offset("APrimalDinoCharacter", "TamedFollowTarget");
    cre.gainTamed = pdb::Offset("UPrimalCharacterStatusComponent", "AmountMaxGainedPerLevelUpValueTamed");
    cre.dinoMultiplier = pdb::Offset("AShooterGameMode", "PerLevelStatsMultiplier_DinoTamed");
    cre.goldCost = pdb::Offset("AHumanDinoCharacter", "TamedGoldCostPerInterval");
    cre.seat = pdb::Offset("APrimalCharacter", "SeatingStructure");
    cre.seatName = pdb::Offset("APrimalTargetableActor", "DescriptiveName");
    cre.current = pdb::Offset("UPrimalCharacterStatusComponent", "CurrentStatusValues");
    cre.max = pdb::Offset("UPrimalCharacterStatusComponent", "MaxStatusValues");
    fnCharacterLevel = reinterpret_cast<CharacterLevelFn>(pdb::Address("APrimalCharacter::GetCharacterLevel", 0));
    fnLevelUps = reinterpret_cast<LevelUpsFn>(pdb::Address("UPrimalCharacterStatusComponent::GetNumLevelUpsAvailable", 0));
    fnDinoOrder = reinterpret_cast<DinoOrderFn>(pdb::Address("APrimalCharacter::ServerDinoOrder", 3));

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
    addrAllowSlotting = pdb::Address("UPrimalItem::AllowSlotting", 3);
    off.slotTypeName = pdb::Offset("UPrimalItem", "ItemSlotTypeName");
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

    if (!fnEquipPawnItem || !fnRemovePawnItem || !fnSplitItemStack || !fnAddItemToSlot || !fnRemoveItemFromSlot ||
        !addrLocalUse)
        log::Error("inventory: some item actions unresolved");
    bool ok = off.myHud >= 0 && off.openInventory >= 0 && off.inventory >= 0 && off.inventoryItems >= 0 &&
              off.itemId >= 0 && fnIsViewingInventoryUI;
    if (!ok) log::Error("inventory: required offsets unresolved; no inventory screen");
    return ok;
}

// --- Crafting ------------------------------------------------------------------------------

struct CraftRequirement {  // FCraftingResourceRequirement
    float amount;
    int32_t pad0;
    void* type;  // TSubclassOf<UPrimalItem>
    uint8_t exact;
    uint8_t pad1[3];
    int32_t forceMultiple, groupId, visible;
};
static_assert(sizeof(CraftRequirement) == 0x20);

// Name and icon of an item type, from its class defaults. Cached: types don't change.
struct TypeInfo {
    std::string name;
    const void* icon = nullptr;
};
const TypeInfo& InfoOf(void* cls) {
    static std::unordered_map<void*, TypeInfo> cache;
    if (auto it = cache.find(cls); it != cache.end()) return it->second;
    TypeInfo info;
    if (void* cdo = ue::DefaultObject(cls)) {
        info.name = ue::ReadFString(cdo, off.name, 64);
        SafeRead(cdo, off.itemIcon, info.icon);
    }
    if (info.name.empty()) info.name = ue::ObjectName(cls);
    return cache.emplace(cls, std::move(info)).first->second;
}

// Reading recipes costs a few game calls each, so it only happens when something changed:
// - what a recipe is (name, icon, ingredients, time, station-only) when the set of learned
//   recipes changes;
// - what it can make and the "have" counts when the inventory's contents change (a cheap
//   fingerprint of its items and quantities, taken every tick);
// - everything every few seconds anyway, for whatever the fingerprints miss.
// The craft queue is read every tick: it's short and its progress bar moves.
// UPrimalInventoryComponent::ItemCraftQueueEntries element (FItemCraftQueueEntry, 0x20).
struct CraftQueueEntry {
    state::ItemId id;       // +0x00 the recipe (engram item), or the item to repair
    int32_t quantity;       // +0x08
    uint8_t isRepair;       // +0x0C
    int32_t groupId;        // +0x10
    uint8_t ignoreInventory;  // +0x14
    float repairPercentage;   // +0x18
    float repairSpeed;        // +0x1C
};
static_assert(sizeof(CraftQueueEntry) == 0x20);

struct CachedRecipe {
    void* item = nullptr;  // the engram
    state::Recipe recipe;
    std::vector<std::pair<void*, bool>> ingredientTypes;  // class, exact type only
};

uint64_t Mix64(uint64_t h, uint64_t v) {  // FNV-1a over the value's bytes
    for (int i = 0; i < 8; ++i) h = (h ^ ((v >> (i * 8)) & 0xFF)) * 0x100000001B3ull;
    return h;
}

// bIsRepairing is bit 3 of its bitfield word; DbgHelp doesn't report bit positions, so this
// one is from the game's own reads (`test byte ptr [rcx+50h],8`).
bool IsRepairing(void* item) {
    uint8_t bits = 0;
    return off.repairingWord >= 0 && SafeRead(item, off.repairingWord, bits) && (bits & 8);
}

// The craft queue, the job being made first. The game keeps it in two places
// (UPrimalInventoryComponent::TickCraftQueue): ItemCraftQueueEntries has one entry per
// recipe with how many still wait. When an entry's turn comes, its whole count moves to the
// item (CraftQueue) and the item to CraftingItems, while the entry stays with quantity 0
// until they are made; ordering more of it meanwhile counts up the entry again.
void ReadCraftQueue(void* inventory, void* controller, std::vector<state::CraftJob>& queue) {
    std::string seen;  // the raw numbers, for the log
    for (void* item : ReadItemArray(inventory, off.craftingItems, 64)) {
        state::CraftJob job;
        uint16_t count = 0;
        if (!SafeRead(item, off.itemId, job.id) || !SafeRead(item, off.itemCraftQueue, count)) continue;
        seen += std::format(" making {}x{}", job.id.id1, count);
        job.repair = IsRepairing(item);
        if (job.repair) seen += "(repair)";
        if (count == 0 && !job.repair) continue;
        job.count = job.repair ? 1 : count;
        job.running = true;
        if (fnGetItemIcon) job.icon = CallGetItemIcon(item, controller);
        if (!job.icon) SafeRead(item, off.itemIcon, job.icon);
        job.name = ue::ReadFString(item, off.name, 64);
        if (ItemFloatFn percent = job.repair ? fnRepairingPercent : fnCraftingPercent; percent) {
            float p = CallItemFloat(percent, item);
            job.progress = std::clamp(p > 1.0f ? p / 100.0f : p, 0.0f, 1.0f);
        }
        queue.push_back(std::move(job));
    }
    ue::TArray<CraftQueueEntry> entries{};
    if (off.craftQueueEntries >= 0) SafeRead(inventory, off.craftQueueEntries, entries);
    for (int i = 0; i < std::min(entries.num, 64); ++i) {
        CraftQueueEntry e{};
        if (!SafeRead(entries.data, i * int32_t(sizeof(CraftQueueEntry)), e)) break;
        seen += std::format(" waiting {}x{}{}", e.id.id1, e.quantity, e.isRepair ? " (repair)" : "");
        if (e.quantity <= 0 && !e.isRepair) continue;  // all of it is being made (repairs have no count)
        auto it = std::find_if(queue.begin(), queue.end(), [&](const state::CraftJob& j) { return j.id == e.id; });
        if (it != queue.end()) {
            if (!e.isRepair) it->count += e.quantity;
            continue;
        }
        state::CraftJob job;  // its name and icon: below
        job.id = e.id;
        job.repair = e.isRepair != 0;
        job.count = job.repair ? 1 : e.quantity;
        queue.push_back(std::move(job));
    }
    // Waiting jobs only have an id; recipes (engrams) and items are both in the inventory.
    size_t unnamed = std::count_if(queue.begin(), queue.end(), [](const state::CraftJob& j) { return j.name.empty(); });
    if (unnamed > 0) {
        for (void* item : ReadItemArray(inventory, off.inventoryItems, 4000)) {
            state::ItemId id;
            if (!SafeRead(item, off.itemId, id)) continue;
            for (state::CraftJob& job : queue) {
                if (!job.name.empty() || !(job.id == id)) continue;
                if (fnGetItemIcon) job.icon = CallGetItemIcon(item, controller);
                if (!job.icon) SafeRead(item, off.itemIcon, job.icon);
                job.name = ue::ReadFString(item, off.name, 64);
                --unnamed;
            }
            if (unnamed == 0) break;
        }
    }
    static std::string last;
    static int logged = 0;  // the first changes, to check this against the game
    if (seen != last && logged < 30) {
        ++logged;
        log::Info("craft queue:{}", seen.empty() ? " empty" : seen);
    }
    last = std::move(seen);
}

struct RecipeCache {
    std::vector<CachedRecipe> recipes;
    uint64_t engramSig = 0, stockSig = 0;
    double lastFull = -1;
};

// What reading a station's recipes needs besides its inventory.
struct StationContext {
    void* structure;
    void* bag;  // the player's inventory
    bool active;
};

// Whether a station's recipe shows, as the game's own list decides it
// (UPrimalInventoryComponent::GetDataListEntries): the player has learned it. What the
// station makes by itself, and blueprints put inside, always show.
bool StationRecipeKnown(void* item, void* structure, void* controller) {
    if (!Flag(item, "bIsEngram") || IsAutomaticRecipe(item)) return true;
    void *cls = nullptr, *state = nullptr;
    if (!SafeRead(structure, off.stationEngram, cls) || !cls) SafeRead(item, off.itemEngram, cls);
    if (!cls) cls = ue::ClassOf(item);
    return SafeRead(controller, off.playerState, state) && state && CallHasEngram(state, cls);
}

int CountOf(const std::vector<std::pair<void*, int>>& stock, void* type, bool exact) {
    int n = 0;
    for (auto& [cls, q] : stock)
        if (exact ? cls == type : ue::IsChildOf(cls, type)) n += q;
    return n;
}

void ReadCrafting(void* inventory, void* controller, RecipeCache& rc, const StationContext* station,
                  const std::vector<state::CraftJob>& craftQueue, std::vector<state::Recipe>& out) {
    auto& [cache, engramSig, stockSig, lastFull] = rc;
    constexpr double kFullRefresh = 5.0;

    // Fingerprints: the learned recipes, and what the inventory holds.
    std::vector<void*> engrams;
    std::vector<std::pair<void*, int>> stock;  // class, quantity
    uint64_t newEngramSig = 0xCBF29CE484222325ull, newStockSig = 0xCBF29CE484222325ull;
    for (void* item : ReadItemArray(inventory, off.inventoryItems, 4000)) {
        const bool engram = Flag(item, "bIsEngram"), automatic = station && IsAutomaticRecipe(item);
        if (engram || automatic || (station && Flag(item, "bIsBlueprint"))) {
            if (!automatic && Flag(item, "bHideFromInventoryDisplay")) continue;
            engrams.push_back(item);
            newEngramSig = Mix64(newEngramSig, uint64_t(uintptr_t(item)));
            continue;
        }
        int q = 0;
        SafeRead(item, off.quantity, q);
        stock.emplace_back(ue::ClassOf(item), std::max(q, 1));
        newStockSig = Mix64(Mix64(newStockSig, uint64_t(uintptr_t(item))), uint64_t(uint32_t(q)));
    }
    std::vector<std::pair<void*, int>> carried;
    if (station) {
        newStockSig = Mix64(newStockSig, station->active);  // some only work while lit
        for (void* item : ReadItemArray(station->bag, off.inventoryItems, 4000)) {
            if (Flag(item, "bIsEngram")) continue;
            int q = 0;
            SafeRead(item, off.quantity, q);
            carried.emplace_back(ue::ClassOf(item), std::max(q, 1));
            newStockSig = Mix64(Mix64(newStockSig, uint64_t(uintptr_t(item))), uint64_t(uint32_t(q)));
        }
    }

    double now = ue::WorldTime();
    bool full = lastFull < 0 || now < lastFull || now - lastFull > kFullRefresh;
    bool rebuild = full || newEngramSig != engramSig;
    bool refresh = rebuild || newStockSig != stockSig;
    LARGE_INTEGER t0, t1, freq;
    QueryPerformanceCounter(&t0);

    if (rebuild) {  // what each recipe is
        if (full) lastFull = now;
        engramSig = newEngramSig;
        cache.clear();
        for (void* item : engrams) {
            if (station && !StationRecipeKnown(item, station->structure, controller)) continue;
            CachedRecipe c;
            c.item = item;
            state::Recipe& r = c.recipe;
            if (!SafeRead(item, off.itemId, r.id) || !r.id.Valid()) continue;
            if (fnGetItemIcon) r.icon = CallGetItemIcon(item, controller);
            if (!r.icon) SafeRead(item, off.itemIcon, r.icon);
            r.name = ue::ReadFString(item, off.name, 64);
            r.category = ue::ReadFString(item, off.category, 48);
            r.description = ue::ReadFString(item, off.description, 400);
            uint8_t type = 0;
            if (SafeRead(item, off.itemType, type) && type < uint8_t(state::ItemType::Count)) r.type = state::ItemType(type);
            if (r.type == state::ItemType::Equipment) r.worn = Worn(item);
            if (fnTimeToCraft) r.craftTime = CallItemFloat(fnTimeToCraft, item);
            r.automatic = station && IsAutomaticRecipe(item);
            ue::TArray<CraftRequirement> reqs{};
            if (SafeRead(item, off.craftRequirements, reqs) && reqs.num > 0 && reqs.num < 32) {
                for (int i = 0; i < reqs.num; ++i) {
                    CraftRequirement req{};
                    if (!SafeRead(reqs.data, i * int32_t(sizeof(CraftRequirement)), req) || !req.type) continue;
                    if (!req.visible && req.groupId != 0) continue;  // a hidden alternative
                    state::Ingredient ing;
                    const TypeInfo& info = InfoOf(req.type);
                    ing.name = info.name;
                    ing.icon = info.icon;
                    ing.need = std::max(1, int(req.amount + 0.5f));
                    r.ingredients.push_back(std::move(ing));
                    c.ingredientTypes.emplace_back(req.type, req.exact != 0);
                }
            }
            cache.push_back(std::move(c));
        }
    }
    if (refresh) {  // what the inventory allows
        stockSig = newStockSig;
        for (CachedRecipe& c : cache) {
            if (fnMaxCrafts) c.recipe.canMake = std::max(0, CallMaxCrafts(c.item, inventory, controller));
            if (fnCraftInInventory)
                c.recipe.needsStation = !CallCraftInInventory(c.item, inventory, Flag(inventory, "bForceIgnoreCraftingRequiresInventoryComponent"));
            int both = 1 << 20;  // crafts that what's inside and what's carried allow together
            for (size_t i = 0; i < c.ingredientTypes.size(); ++i) {
                auto [type, exact] = c.ingredientTypes[i];
                state::Ingredient& ing = c.recipe.ingredients[i];
                ing.have = CountOf(stock, type, exact);
                ing.carried = CountOf(carried, type, exact);
                // What's inside already cooks by itself: only the carried ones are up for adding.
                both = std::min(both, (ing.carried + (c.recipe.automatic ? 0 : ing.have)) / ing.need);
            }
            if (station && !c.ingredientTypes.empty())
                c.recipe.canMake = c.recipe.automatic ? both : std::max(both, c.recipe.canMake);
        }
    }
    if (refresh) {
        QueryPerformanceCounter(&t1);
        QueryPerformanceFrequency(&freq);
        static int logged = 0;  // the first few, to see what they cost
        if (logged < 6) {
            ++logged;
            log::Info("crafting: {} of {} recipes in {:.2f} ms", rebuild ? "read" : "refreshed counts", cache.size(),
                      double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(freq.QuadPart));
        }
    }


    out.reserve(cache.size());
    for (const CachedRecipe& c : cache) {
        out.push_back(c.recipe);
        state::Recipe& r = out.back();
        for (const state::CraftJob& job : craftQueue)
            if (job.id == r.id) r.queued += job.count;
    }
}

// Which hotbar slots `item` may go on now, as the game's own screen decides it.
void HotbarSlots(void* item, void* inventory, const ue::TArray<void*>& slotArray, state::InventoryItem& it) {
    constexpr uint16_t kAll = (1u << state::kHotbarSlots) - 1;
    if (!it.canSlot) return;
    if (it.hotbarSlot >= 0) {  // moving it along the hotbar
        it.hotbarSlots = kAll;
        return;
    }
    if (g_allowSlottingSlot == -1) g_allowSlottingSlot = FindVirtualSlot(item, "PrimalItem", addrAllowSlotting);
    bool allowed = true;
    if (g_allowSlottingSlot < 0 || !CallAllowSlotting(item, g_allowSlottingSlot, inventory, -1, allowed) || allowed) {
        it.hotbarSlots = kAll;  // (unknown: let the server decide)
        return;
    }
    // At its kind's limit: only in place of something, where that frees a place for it.
    int n = std::clamp(slotArray.num, 0, state::kHotbarSlots);
    for (int i = 0; i < n; ++i) {
        void* s = nullptr;
        if (!SafeRead(slotArray.data, i * int32_t(sizeof(void*)), s) || !s) continue;
        if (CallAllowSlotting(item, g_allowSlottingSlot, inventory, i, allowed) && allowed) it.hotbarSlots |= uint16_t(1u << i);
    }
    ue::FName type{};
    if (off.slotTypeName >= 0 && SafeRead(item, off.slotTypeName, type)) it.slotType = ue::NameToString(type);
    if (it.slotType == "None") it.slotType.clear();
}

// Whether a damaged item can be repaired here and now, and what it takes. The amounts are the
// game's (UPrimalItem::IterateRepairingRequirements): what making it costs, or its own repair
// cost if it has one, times its multiplier and the share of durability that's gone.
void ReadRepair(void* item, const std::vector<std::pair<void*, int>>& stock, state::InventoryItem& it) {
    if (it.durability < 0 || it.durability >= 1 || !fnRepairItem || !fnMeetRepair || !addrCanRepair) return;
    static int slot = -1;
    if (slot == -1) slot = FindVirtualSlot(item, "PrimalItem", addrCanRepair);
    if (slot < 0) return;
    if (IsRepairing(item)) {
        it.repair = state::Repair::Queued;
        return;
    }
    if (!CallCanRepair(item, slot, true)) return;
    if (it.equipped) {
        it.repair = state::Repair::Worn;
        return;
    }
    if (!CallCanRepair(item, slot, false)) {
        it.repair = state::Repair::Station;
        return;
    }
    it.repair = CallMeetRepair(item) ? state::Repair::Ready : state::Repair::Missing;

    bool own = Flag(item, "bOverrideRepairingRequirements");
    float multiplier = 1;
    ue::TArray<CraftRequirement> reqs{};
    ue::TArray<int32_t> amounts{};
    SafeRead(item, off.repairMultiplier, multiplier);
    if (!SafeRead(item, own ? off.repairRequirements : off.craftRequirements, reqs) || reqs.num <= 0 || reqs.num >= 32) return;
    if (!own && !SafeRead(item, off.craftAmounts, amounts)) return;
    for (int i = 0; i < reqs.num; ++i) {
        CraftRequirement req{};
        if (!SafeRead(reqs.data, i * int32_t(sizeof(CraftRequirement)), req) || !req.type) continue;
        if (!req.visible && req.groupId != 0) continue;  // a hidden alternative
        float base = req.amount;
        if (!own) {
            int32_t amount = 0;
            if (i >= amounts.num || !SafeRead(amounts.data, i * int32_t(sizeof(int32_t)), amount)) continue;
            base = float(amount);
        }
        state::Ingredient ing;
        ing.need = int(std::ceil(base * multiplier * (1 - it.durability)));
        if (ing.need <= 0) continue;
        const TypeInfo& info = InfoOf(req.type);
        ing.name = info.name;
        ing.icon = info.icon;
        for (auto& [cls, q] : stock)
            if (req.exact ? cls == req.type : ue::IsChildOf(cls, req.type)) ing.have += q;
        it.repairNeeds.push_back(std::move(ing));
    }
}

// The structure whose inventory is open next to the player's, if it's one we show.
// A living tame or crew member of the player's: its inventory gets our page.
bool IsOwnCreature(void* actor) {
    if (!ue::IsA(actor, "PrimalDinoCharacter") || ue::IsA(actor, "PrimalRaft") || Flag(actor, "bIsDead")) return false;
    void* pawn = ue::LocalPawn();
    int32_t mine = 0, its = 0;
    return pawn && cre.team >= 0 && SafeRead(pawn, cre.team, mine) && SafeRead(actor, cre.team, its) && mine == its;
}

struct OpenStation {
    void *inventory = nullptr, *structure = nullptr;
};
OpenStation FindOpenStation(void* widget) {
    OpenStation s;
    void* panel = nullptr;
    bool trading = false;
    if (!StationsResolved() || !SafeRead(widget, off.remotePanel, panel)) return {};
    if (off.panelTrading >= 0 && SafeRead(panel, off.panelTrading, trading) && trading) return {};
    s.inventory = ue::ReadWeakObject(panel, off.panelInventory);
    if (!s.inventory || !ue::IsA(s.inventory, "PrimalInventoryComponent")) return {};
    s.structure = CallGetOwner(s.inventory);
    if (s.structure && IsOwnCreature(s.structure)) return s;  // a tame or crew member: its page
    if (!s.structure || !ue::IsA(s.structure, "PrimalStructureItemContainer")) return {};
    // Shops, and stations with a separate fuel slot, keep the game's screen.
    if (Flag(s.structure, "bIsPlayerShopStruct") || Flag(s.structure, "bMustEquipFuel")) return {};
    return s;
}

// The ship whose page is open, or null.
void* FindOpenShip(void* widget) {
    void* inventory = off.viewing >= 0 ? ue::ReadWeakObject(widget, off.viewing) : nullptr;
    if (!inventory || !fnGetOwner || !ue::IsA(inventory, "PrimalInventoryComponent")) return nullptr;
    void* owner = CallGetOwner(inventory);
    return owner && ue::IsA(owner, "PrimalRaft") ? owner : nullptr;
}

void* OpenedInventoryWidget(void* controller) {
    void *hud = nullptr, *widget = nullptr;
    if (!SafeRead(controller, off.myHud, hud) || !SafeRead(hud, off.openInventory, widget)) return nullptr;
    return widget;
}

// Floating, sunken and other loot crates. Their blueprints are loot.
bool IsLootCrate(const OpenStation& open) {
    return ue::IsA(open.structure, "PrimalStructureItemContainer_SupplyCrate") ||
           ue::IsA(open.inventory, "PrimalInventoryBP_SupplyCrate_C");  // flotsam kept on a cargo rack
}

// Reads the station; false if it isn't one (a chest: no fuel and nothing to make).
bool ReadStation(const OpenStation& open, void* bag, void* controller, double now, state::Station& out,
                 std::function<state::StationRole(void*)>* roleOf = nullptr) {
    if (IsLootCrate(open)) return false;
    static RecipeCache cache;
    static std::unordered_map<void*, state::StationRole> roles;  // by item class, for this station's recipes
    static double rolesFor = -1;
    static const void* cachedFor = nullptr;
    if (cachedFor != open.inventory) {
        cache = {};
        roles.clear();
    }
    out.key = cachedFor = open.inventory;
    ue::TArray<void*> fuels{};
    ue::TArray<float> intervals{};
    SafeRead(open.structure, off.fuelTypes, fuels);
    SafeRead(open.structure, off.fuelIntervals, intervals);
    const int fuelCount = std::clamp(fuels.num, 0, 32);
    out.usesFuel = fuelCount > 0;
    out.active = Flag(open.structure, "bContainerActivated");
    out.canToggle = Flag(open.structure, "bCanToggleActivation") && !Flag(open.structure, "bPreventToggleActivation");

    ReadCraftQueue(open.inventory, controller, out.queue);
    StationContext context{open.structure, bag, out.active};
    ReadCrafting(open.inventory, controller, cache, &context, out.queue, out.recipes);
    // Blueprints lying in a chest don't make it a station, but some stations (shipyards, the
    // Shipyardsman) hold their own recipes as blueprints, and say so. So do cargo racks and
    // other plain containers, but those can't craft. (A station that's switched off can't either.)
    const bool ownBlueprints = Flag(open.inventory, "bForceInventoryBlueprints") &&
                               (Flag(open.inventory, "bCraftingEnabled") || out.canToggle);
    bool makes = false;
    for (const CachedRecipe& c : cache.recipes) makes |= c.recipe.automatic || ownBlueprints || Flag(c.item, "bIsEngram");
    if (!out.usesFuel && !makes) return false;
    out.shop = Flag(open.inventory, "bUseViewerInventoryForCraftingResources");

    out.name = ue::ReadFString(open.structure, off.boxName, 64);
    if (out.name.empty()) out.name = ue::ReadFString(open.structure, off.structureName, 64);
    if (out.name.empty()) out.name = "Crafting station";
    SafeRead(open.inventory, off.maxItems, out.maxItems);

    // Fuel: the time left on the piece burning now, plus what's inside.
    float multiplier = 1, perInterval = 1;
    double burning = 0;
    SafeRead(open.structure, off.fuelMultiplier, multiplier);
    SafeRead(open.structure, off.fuelPerInterval, perInterval);
    if (out.active && SafeRead(open.structure, off.fuelTimeCache, burning) && burning > 0 && burning < 1e6) out.fuelLeft = float(burning);
    auto fuelIndex = [=](void* cls) {
        for (int i = 0; i < fuelCount; ++i) {
            void* type = nullptr;
            if (SafeRead(fuels.data, i * int32_t(sizeof(void*)), type) && type && ue::IsChildOf(cls, type)) return i;
        }
        return -1;
    };
    // Remembered per class until the recipes are read again: with a smithy's many recipes,
    // working it out for every carried item every tick would add up.
    if (rolesFor != cache.lastFull) roles.clear();
    rolesFor = cache.lastFull;
    ue::TArray<void*> byproducts{};  // what burning its fuel leaves, e.g. charcoal
    SafeRead(open.structure, off.fuelGives, byproducts);
    auto role = [=](void* item) {
        void* cls = ue::ClassOf(item);
        if (Flag(item, "bIsBlueprint")) return state::StationRole::Other;
        if (auto it = roles.find(cls); it != roles.end()) return it->second;
        bool ingredient = false, product = false;
        for (const CachedRecipe& c : cache.recipes) {
            product |= ue::ClassOf(c.item) == cls;  // a recipe is an item of the class it makes
            for (auto& [type, exact] : c.ingredientTypes) ingredient |= exact ? cls == type : ue::IsChildOf(cls, type);
        }
        for (int i = 0; i < std::clamp(byproducts.num, 0, 32); ++i) {
            void* type = nullptr;
            product |= SafeRead(byproducts.data, i * int32_t(sizeof(void*)), type) && type && cls == type;
        }
        return roles[cls] = fuelIndex(cls) >= 0 ? state::StationRole::Fuel
                            : ingredient        ? state::StationRole::Ingredient
                            : product           ? state::StationRole::Product
                                                : state::StationRole::Other;
    };
    if (roleOf) *roleOf = role;
    for (void* item : ReadItemArray(open.inventory, off.inventoryItems, 4000)) {
        if (IsAutomaticRecipe(item)) continue;
        state::InventoryItem it;
        if (!ReadItem(item, controller, now, it)) continue;
        void* cls = ue::ClassOf(item);
        int fuel = fuelIndex(cls);
        float interval = 0;
        if (fuel >= 0 && fuel < intervals.num && SafeRead(intervals.data, fuel * int32_t(sizeof(float)), interval))
            out.fuelLeft += float(std::max(it.quantity, 1)) / std::max(perInterval, 1.0f) * interval * multiplier;
        it.role = role(item);
        it.fixed = !Flag(item, "bAllowRemovalFromInventory") || (it.blueprint && Flag(item, "bIsInitialItem"));
        out.items.push_back(std::move(it));
    }
    // The fuel to offer, of what's carried: wood first and thatch last, else in the structure's order.
    std::vector<int> ranks(fuelCount);
    for (int i = 0; i < fuelCount; ++i) {
        void* type = nullptr;
        SafeRead(fuels.data, i * int32_t(sizeof(void*)), type);
        const std::string name = type ? ue::ObjectName(type) : "";
        ranks[i] = name.find("Wood") != std::string::npos ? i - 100 : name.find("Thatch") != std::string::npos ? i + 100 : i;
    }
    int best = INT_MAX;
    for (void* item : out.usesFuel ? ReadItemArray(bag, off.inventoryItems, 4000) : std::vector<void*>{}) {
        if (Flag(item, "bIsEngram")) continue;
        int fuel = fuelIndex(ue::ClassOf(item));
        if (fuel < 0 || ranks[fuel] >= best) continue;
        best = ranks[fuel];
        SafeRead(item, off.itemId, out.fuelItem);
        SafeRead(item, off.quantity, out.fuelCarried);
        out.fuelName = ue::ReadFString(item, off.name, 64);
    }

    static const void* logged = nullptr;
    if (logged != open.inventory) {  // once per opened station, to check this against the game
        logged = open.inventory;
        int engrams = 0, automatic = 0;
        for (const CachedRecipe& c : cache.recipes) ++(c.recipe.automatic ? automatic : engrams);
        const auto fixed = std::count_if(out.items.begin(), out.items.end(), [](const state::InventoryItem& it) { return it.fixed; });
        log::Info("station {} \"{}\": {} recipes, {} automatic, {} items ({} fixed), fuel kinds {} ({:.0f}s left), lit {}, can toggle {}, shop {}",
                  ue::ClassName(open.structure), out.name, engrams, automatic, out.items.size(), fixed, fuelCount, out.fuelLeft, out.active,
                  out.canToggle, out.shop);
    }
    return true;
}

// The page about a creature: who, how it is, its levels, orders, wages and what it wears.
void ReadCreature(void* dino, void* bag, void* controller, double now, state::Creature& out) {
    out.key = dino;
    out.crew = ue::IsA(dino, "HumanDinoCharacter");
    out.name = ue::ReadFString(dino, cre.tamedName, 64);
    const std::string kind = ue::ReadFString(dino, cre.describedAs, 64);
    if (out.name.empty()) out.name = kind.empty() ? "Your creature" : kind;
    out.kind = out.crew ? "Crew member" : kind;
    if (fnCharacterLevel) out.level = int(CallCharacterLevel(dino) + 0.5f);
    void* pawn = ue::LocalPawn();
    void* leader = ue::ReadWeakObject(dino, cre.following);
    out.followingYou = leader && leader == pawn;
    SafeRead(dino, cre.aggression, out.stance);
    if (void* seat = cre.seat >= 0 ? ue::ReadWeakObject(dino, cre.seat) : nullptr; seat && ue::IsA(seat, "PrimalStructureSeating"))
        out.doing = "At the " + ue::ReadFString(seat, cre.seatName, 64);
    else if (out.followingYou) out.doing = "Following you";
    else if (leader) out.doing = "Following someone else";
    else out.doing = "Staying here";
    if (out.crew && cre.goldCost >= 0) {
        float cost = 0;
        SafeRead(dino, cre.goldCost, cost);
        out.wageCoins = std::max(1, int(cost + 0.5f));
        out.wages = cost > 0;
        out.unpaid = Flag(dino, "bNeedsGoldPayment");
    }

    void* status = nullptr;
    float current[kStats] = {}, max[kStats] = {};
    if (!SafeRead(dino, off.status, status) || !SafeRead(status, cre.current, current) || !SafeRead(status, cre.max, max)) return;
    out.health = current[0], out.healthMax = max[0];
    out.food = current[4], out.foodMax = max[4];
    out.weight = current[7], out.weightMax = max[7];
    if (fnLevelUps) out.points = CallLevelUps(status);
    SafeRead(status, off.experience, out.xp);
    if (fnExperienceForNext) out.xpNext = CallExperienceForNext(status);

    // Levels: the stats a point can go into, and what one adds (the tamed values and multipliers).
    uint8_t canValue[kStats] = {}, dontUse[kStats] = {}, hide[kStats] = {}, isPercent[kStats] = {};
    float gain[kStats] = {}, mult[kStats] = {};
    SafeRead(status, off.canLevelValue, canValue);
    SafeRead(status, off.dontUseValue, dontUse);
    SafeRead(status, off.hideValue, hide);
    SafeRead(status, off.gainIsPercent, isPercent);
    SafeRead(status, cre.gainTamed >= 0 ? cre.gainTamed : off.gainPerPoint, gain);
    void* mode = nullptr;
    const bool haveMult = SafeRead(ue::World(), off.authorityGameMode, mode) && ue::IsA(mode, "ShooterGameMode") && cre.dinoMultiplier >= 0 &&
                          SafeRead(mode, cre.dinoMultiplier, mult);
    for (const int i : {0, 1, 4, 7, 8, 9, 10, 3}) {
        if (!canValue[i] || dontUse[i] || hide[i]) continue;
        state::CreatureStat st;
        st.stat = i;
        st.percent = isPercent[i] != 0;
        st.value = st.percent ? max[i] + 1 : max[i];  // percentages count from 0 = 100%
        const float m = haveMult && mult[i] != 0 ? mult[i] : 1.0f;
        st.gain = gain[i] * m;
        st.canLevel = out.points > 0 && fnCanLevelUp && CallCanLevelUp(status, i);
        out.stats.push_back(st);
    }

    for (void* item : ReadItemArray(bag, off.equippedItems, 64)) {
        state::InventoryItem it;
        if (!ReadItem(item, controller, now, it)) continue;
        it.equipped = true;
        out.equipped.push_back(std::move(it));
    }
    static const void* logged = nullptr;
    if (logged != dino) {
        logged = dino;
        log::Info("creature page: {} ({}), level {}, {} points, {} stats, {} worn, stance {}, {}", out.name, ue::ClassName(dino), out.level,
                  out.points, out.stats.size(), out.equipped.size(), out.stance, out.doing);
    }
}

void ReadStorage(const OpenStation& open, void* controller, double now, state::Storage& out) {
    out.key = open.inventory;
    if (ue::IsA(open.structure, "PrimalDinoCharacter")) {
        out.name = ue::ReadFString(open.structure, cre.tamedName, 64);
        if (out.name.empty()) out.name = ue::ReadFString(open.structure, cre.describedAs, 64);
    } else {
        out.name = ue::ReadFString(open.structure, off.boxName, 64);
    }
    if (out.name.empty()) out.name = ue::ReadFString(open.structure, off.structureName, 64);
    if (out.name.empty()) out.name = "Storage";
    void* item = nullptr;
    if (!ue::IsA(open.structure, "PrimalDinoCharacter") && SafeRead(open.structure, off.placedFrom, item) && item) out.icon = InfoOf(item).icon;
    SafeRead(open.inventory, off.maxItems, out.maxItems);
    for (void* inside : ReadItemArray(open.inventory, off.inventoryItems, 4000)) {
        state::InventoryItem it;
        if (ReadItem(inside, controller, now, it)) out.items.push_back(std::move(it));
    }
    static const void* logged = nullptr;
    if (logged != open.inventory) {  // once per opened box, to check this against the game
        logged = open.inventory;
        log::Info("storage {} \"{}\": {} items, {} slots", ue::ClassName(open.structure), out.name, out.items.size(), out.maxItems);
    }
}

// Which carried items the open box takes: there are boxes for some kinds only, and full ones
// only top up stacks. Asked again when either side changes, and every second besides.
void ReadAccepted(const OpenStation& open, void* bag, void* controller, double now, const state::Storage& box,
                  std::vector<state::InventoryItem>& items) {
    static std::unordered_map<uint64_t, bool> accepted;  // by item ID
    static uint64_t signature = 0;
    static double asked = -1;
    uint64_t sig = Mix64(0xCBF29CE484222325ull, uint64_t(uintptr_t(open.inventory)));
    for (const auto* list : {&box.items, &std::as_const(items)})
        for (const state::InventoryItem& it : *list) sig = Mix64(Mix64(sig, Pack(it.id)), uint64_t(uint32_t(it.quantity)));
    if (sig != signature || now < asked || now - asked > 1) {
        signature = sig;
        asked = now;
        accepted.clear();
        for (void* item : ReadItemArray(bag, off.inventoryItems, 4000)) {
            state::ItemId id;
            int quantity = 1;
            if (Flag(item, "bIsEngram") || !SafeRead(item, off.itemId, id)) continue;
            SafeRead(item, off.quantity, quantity);
            accepted[Pack(id)] = CallAllowAdd(open.inventory, controller, item, std::max(quantity, 1));
        }
    }
    for (state::InventoryItem& it : items)
        if (auto found = accepted.find(Pack(it.id)); found != accepted.end()) it.accepted = found->second;
}

// Makes a station's recipe: puts in what's missing from the player's inventory, then queues
// it. What the station makes by itself only needs the putting in.
bool StationCraft(const OpenStation& station, void* bag, void* controller, state::ItemId id, int count) {
    void* recipe = nullptr;
    for (void* item : ReadItemArray(station.inventory, off.inventoryItems, 4000)) {
        state::ItemId other;
        if (SafeRead(item, off.itemId, other) && other == id) recipe = item;
    }
    if (!recipe) return false;
    const bool automatic = IsAutomaticRecipe(recipe), shop = Flag(station.inventory, "bUseViewerInventoryForCraftingResources");
    count = std::clamp(count, 1, automatic ? 10000 : 100);  // by itself, it's only items moving, not a call for each
    struct Stack {
        state::ItemId id;
        void* cls;
        int quantity;
    };
    auto stacks = [](void* inventory) {
        std::vector<Stack> out;
        for (void* item : ReadItemArray(inventory, off.inventoryItems, 4000)) {
            Stack s{{}, ue::ClassOf(item), 0};
            if (IsRecipe(item)) continue;
            if (!SafeRead(item, off.itemId, s.id) || !SafeRead(item, off.quantity, s.quantity)) continue;
            s.quantity = std::max(s.quantity, 1);
            out.push_back(s);
        }
        return out;
    };
    std::vector<Stack> inside = stacks(station.inventory), carried = stacks(bag);
    ue::TArray<CraftRequirement> reqs{};
    if (!SafeRead(recipe, off.craftRequirements, reqs) || reqs.num < 0 || reqs.num >= 32) return false;
    bool ok = true;
    int moved = 0;
    for (int i = 0; i < reqs.num && !shop; ++i) {  // a shop takes it from the player itself
        CraftRequirement req{};
        if (!SafeRead(reqs.data, i * int32_t(sizeof(CraftRequirement)), req) || !req.type) continue;
        if (!req.visible && req.groupId != 0) continue;  // a hidden alternative
        auto fits = [&](const Stack& s) { return req.exact ? s.cls == req.type : ue::IsChildOf(s.cls, req.type); };
        int missing = std::max(1, int(req.amount + 0.5f)) * count;
        for (const Stack& s : inside)
            if (!automatic && fits(s)) missing -= s.quantity;
        for (Stack& s : carried) {
            if (missing <= 0) break;
            if (s.quantity <= 0 || !fits(s)) continue;
            int n = std::min(missing, s.quantity);
            ok &= CallTransfer(controller, station.inventory, Pack(s.id), n, true);
            missing -= n;
            s.quantity -= n;
            moved += n;
        }
    }
    for (int i = 0; ok && !automatic && i < count; ++i) ok = CallCraft(controller, station.inventory, Pack(id));
    ue::TArray<uint8_t> queue{};
    const int queued = off.craftQueueEntries >= 0 && SafeRead(station.inventory, off.craftQueueEntries, queue) ? queue.num : -1;
    log::Info("station: make recipe {} ({}) x{}: put in {} items{}, {} in the queue", id.id1, ue::ClassName(recipe), count, moved,
              ok ? "" : " (a call failed)", queued);
    if (!automatic && queued == 0) {  // refused without a word: say what the game's check sees
        std::string list;
        for (int i = 0; i < reqs.num; ++i) {
            CraftRequirement req{};
            if (!SafeRead(reqs.data, i * int32_t(sizeof(CraftRequirement)), req)) continue;
            int have = 0;
            for (const Stack& s : stacks(station.inventory))
                if (req.type && (req.exact ? s.cls == req.type : ue::IsChildOf(s.cls, req.type))) have += s.quantity;
            list += std::format("{}{:.1f} {} (have {}{}{}{})", list.empty() ? "" : ", ", req.amount,
                                req.type ? ue::ObjectName(req.type) : std::string("?"), have, req.exact ? ", exact" : "",
                                req.visible ? "" : ", hidden", req.groupId ? std::format(", group {}", req.groupId) : std::string());
        }
        // It also wants the player's level (base + extra) at least CraftingMinLevelRequirement.
        static const int32_t minLevelAt = pdb::Offset("UPrimalItem", "CraftingMinLevelRequirement"),
                             statusAt = pdb::Offset("APrimalCharacter", "MyCharacterStatusComponent"),
                             baseAt = pdb::Offset("UPrimalCharacterStatusComponent", "BaseCharacterLevel"),
                             extraAt = pdb::Offset("UPrimalCharacterStatusComponent", "ExtraCharacterLevel");
        int32_t minLevel = -1, base = -1;
        uint16_t extra = 0;
        void* status = nullptr;
        SafeRead(recipe, minLevelAt, minLevel);
        if (SafeRead(ue::LocalPawn(), statusAt, status) && status) SafeRead(status, baseAt, base), SafeRead(status, extraAt, extra);
        log::Info("station: not queued; the game's check of the materials says {}, CanFullyCraft {}; level {} needed, the player's {}; needs {}",
                  CallMeetCraft(recipe, station.inventory, controller), CallFullyCraft(recipe, controller), minLevel, base + extra, list);
    }
    return ok;
}

void ReadQueue(std::vector<state::CraftJob>& queue) {
    void *controller = ue::LocalPlayerController(), *inventory = OwnInventory();
    if (controller && inventory && off.craftingItems >= 0) ReadCraftQueue(inventory, controller, queue);
}

void Read(state::Inventory& out) {
    g_replacing = false;
    if (!fnIsViewingInventoryUI || off.inventoryItems < 0) return;
    if (!config::UiEnabled() || !config::GetBool("inventory:enabled", false)) return;  // switched off
    void* controller = ue::LocalPlayerController();
    void* widget = OpenedInventoryWidget(controller);
    if (!widget) return;
    if (!CallIsViewingInventoryUI(controller)) return;
    out.open = true;
    out.remote = Flag(widget, "bHasRemoteInventory");
    void* inventory = OwnInventory();
    double now = ue::WorldTime();
    std::function<state::StationRole(void*)> roleOf;
    OpenStation other;
    if (void* raft = out.remote && inventory ? FindOpenShip(widget) : nullptr) {
        if (!ship::Read(raft, widget, controller, out.ship)) return;  // the game's page then
        out.ours = true;
        g_replacing = true;
        return;  // nothing of the player's own shows on it
    }
    if (out.remote) {
        other = FindOpenStation(widget);
        if (!other.inventory || !inventory) return;  // a creature, a shop...: the game's screen handles that one
        shipyards::Opened(other.structure, other.inventory);
        if (ue::IsA(other.structure, "PrimalDinoCharacter")) {
            out.creature.open = true;
            ReadCreature(other.structure, other.inventory, controller, now, out.creature);
            out.storage.open = true;
            ReadStorage(other, controller, now, out.storage);
        } else if (ReadStation(other, inventory, controller, now, out.station, &roleOf)) {
            out.station.open = true;
        } else {
            out.station = {};
            roleOf = nullptr;
            out.storage.open = true;
            ReadStorage(other, controller, now, out.storage);
        }
    }
    out.ours = true;
    g_replacing = true;

    ReadLevelling(ue::LocalPawn(), widget, out);
    if (!inventory) return;
    SafeRead(inventory, off.maxItems, out.maxItems);
    void *weapon = nullptr, *held = nullptr;
    if (SafeRead(ue::LocalPawn(), off.currentWeapon, weapon)) SafeRead(weapon, off.weaponItem, held);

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

    // What's carried, by class, for the repair costs.
    std::vector<std::pair<void*, int>> stock;
    for (void* item : ReadItemArray(inventory, off.inventoryItems, 4000)) {
        if (Flag(item, "bIsEngram")) continue;
        int q = 0;
        SafeRead(item, off.quantity, q);
        void* cls = ue::ClassOf(item);
        auto entry = std::find_if(stock.begin(), stock.end(), [&](const auto& s) { return s.first == cls; });
        if (entry == stock.end()) stock.emplace_back(cls, std::max(q, 1));
        else entry->second += std::max(q, 1);
    }

    auto readList = [&](int32_t offset, bool equipped, std::vector<state::InventoryItem>& list) {
        for (void* item : ReadItemArray(inventory, offset, 4000)) {
            state::InventoryItem it;
            if (!ReadItem(item, controller, now, it)) continue;
            it.equipped = equipped;
            it.inHand = item == held;
            it.hotbarSlot = slotOf(item);
            if (roleOf && !equipped) it.role = roleOf(item);
            ReadRepair(item, stock, it);
            for (const state::CraftJob& job : out.craftQueue)
                if (job.repair && job.id == it.id) it.repair = state::Repair::Queued;
            if (!equipped) HotbarSlots(item, inventory, slotArray, it);
            list.push_back(std::move(it));
        }
    };
    readList(off.inventoryItems, false, out.items);
    if (out.storage.open) ReadAccepted(other, inventory, controller, now, out.storage, out.items);
    static RecipeCache ownRecipes;
    if (g_craftVisible && !out.remote) ReadCrafting(inventory, controller, ownRecipes, nullptr, out.craftQueue, out.recipes);
    if (off.equippedItems >= 0) readList(off.equippedItems, true, out.equipped);
}

bool Replacing() { return g_replacing; }

void SetCraftingVisible(bool visible) { g_craftVisible = visible; }

void Request(const Action& action) {
    std::lock_guard lock(g_mutex);
    if (g_queue.size() < 1024) g_queue.push_back(action);  // emptying a big box is one for each stack
}

// Lighting a station right after putting fuel in. The game may need a moment to notice the
// fuel, so this tries again for a second. Only ever lights: if it's burning already, it's done.
void* g_lighting = nullptr;  // the structure
double g_lightUntil = 0, g_lightNext = 0;

void ContinueLighting(void* controller) {
    if (!g_lighting) return;
    const double now = ue::WorldTime();
    if (now < g_lightNext) return;
    OpenStation station = FindOpenStation(OpenedInventoryWidget(controller));
    if (station.structure != g_lighting || !CallIsViewingInventoryUI(controller)) {  // closed meanwhile
        g_lighting = nullptr;
        return;
    }
    bool ok = Flag(station.structure, "bContainerActivated") || CallMultiUse(controller, station.structure, kUseToggleActivation);
    if (ok && Flag(station.structure, "bContainerActivated")) {
        log::Info("station: fuel put in and lit");
        g_lighting = nullptr;
    } else if (!ok || now >= g_lightUntil) {
        log::Error("inventory: the station didn't light after putting fuel in");
        g_lighting = nullptr;
    }
    g_lightNext = now + 0.2;
}

void Update() {
    ship::Update();
    if (g_lighting) {
        if (void* controller = ue::LocalPlayerController()) ContinueLighting(controller);
        else g_lighting = nullptr;
    }
    std::vector<Action> queue;
    {
        std::lock_guard lock(g_mutex);
        queue.swap(g_queue);
    }
    if (queue.empty()) return;
    void* controller = ue::LocalPlayerController();
    void* inventory = OwnInventory();
    if (!controller || !inventory) return;

    // Each transfer makes the game update both inventories, so a big move is spread over a few ticks.
    constexpr int kTransfersPerTick = 24;
    int transfers = 0;
    for (size_t next = 0; next < queue.size(); ++next) {
        const Action& a = queue[next];
        if ((a.op == Op::StationPut || a.op == Op::StationTake) && ++transfers > kTransfersPerTick) {
            std::lock_guard lock(g_mutex);
            g_queue.insert(g_queue.begin(), queue.begin() + std::ptrdiff_t(next), queue.end());
            break;
        }
        if (a.op == Op::CreatureOrder || a.op == Op::CreatureLevelUp) {
            OpenStation open = FindOpenStation(OpenedInventoryWidget(controller));
            void* dino = open.structure;
            if (!dino || !ue::IsA(dino, "PrimalDinoCharacter") || !CallIsViewingInventoryUI(controller)) continue;
            void* status = nullptr;
            const bool ok = a.op == Op::CreatureOrder
                                ? fnDinoOrder && CallDinoOrder(ue::LocalPawn(), dino, a.slot)
                                : fnRequestLevelUp && SafeRead(dino, off.status, status) && CallLevelUp(controller, status, a.slot);
            if (!ok) log::Error("inventory: creature {} {} failed", a.op == Op::CreatureOrder ? "order" : "level-up", a.slot);
            continue;
        }
        if (a.op >= Op::StationToggle) {
            OpenStation station = FindOpenStation(OpenedInventoryWidget(controller));
            if (!station.inventory || !CallIsViewingInventoryUI(controller)) continue;  // closed meanwhile
            bool ok = false;
            switch (a.op) {
            case Op::StationToggle:
                if (a.slot > 0) {
                    ok = CallTransfer(controller, station.inventory, Pack(a.item), a.slot, true);
                    if (!ok) break;
                    g_lighting = station.structure;
                    g_lightNext = 0;
                    g_lightUntil = ue::WorldTime() + 1;
                    ContinueLighting(controller);
                } else if (!g_lighting) {
                    ok = CallMultiUse(controller, station.structure, kUseToggleActivation);
                } else ok = true;  // being lit already
                break;
            case Op::StationPut:
            case Op::StationTake:
                ok = a.slot > 0 && CallTransfer(controller, station.inventory, Pack(a.item), a.slot, a.op == Op::StationPut);
                break;
            case Op::StationTakeAll: {
                state::Station now;
                ok = ReadStation(station, inventory, controller, ue::WorldTime(), now);
                for (const state::InventoryItem& it : now.items)
                    if (ok && it.role == state::StationRole::Product) ok = CallTransfer(controller, station.inventory, Pack(it.id), std::max(it.quantity, 1), false);
                break;
            }
            case Op::StationCraft: ok = StationCraft(station, inventory, controller, a.item, a.slot); break;
            case Op::StationClearQueue: ok = fnClearCraftQueue && CallClearCraftQueue(controller, station.inventory); break;
            default: break;
            }
            if (!ok) log::Error("inventory: station action {} on item {}/{} failed", int(a.op), a.item.id1, a.item.id2);
            continue;
        }
        if (a.op >= Op::ShipLevelUp && a.op <= Op::ShipOpenBox) {
            void* raft = CallIsViewingInventoryUI(controller) ? FindOpenShip(OpenedInventoryWidget(controller)) : nullptr;
            if (raft && !ship::Run(a.op, a.slot, raft, controller)) log::Error("ship: action {} ({}) failed", int(a.op), a.slot);
            continue;
        }
        if (a.op == Op::ClearQueue) {
            if (!fnClearCraftQueue || !CallClearCraftQueue(controller, inventory)) log::Error("inventory: clearing the craft queue failed");
            continue;
        }
        if (a.op == Op::Craft) {  // the recipe is an engram: not among the items looked up below
            bool ok = fnCraftItem != nullptr;
            for (int i = 0; ok && i < std::clamp(a.slot, 1, 100); ++i) ok = CallCraft(controller, inventory, Pack(a.item));
            if (!ok) log::Error("inventory: crafting {}/{} failed", a.item.id1, a.item.id2);
            continue;
        }
        if (a.op == Op::LevelUp) {
            void* status = nullptr;
            if (!fnRequestLevelUp || a.slot < 0 || a.slot >= kStats || !SafeRead(ue::LocalPawn(), off.status, status) ||
                !CallLevelUp(controller, status, a.slot))
                log::Error("inventory: level-up of stat {} failed", a.slot);
            continue;
        }
        // Find the item again: it may have gone since the screen drew it.
        void* item = nullptr;
        for (int32_t list : {off.inventoryItems, off.equippedItems}) {
            for (void* candidate : ReadItemArray(inventory, list, 4000)) {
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
            if (g_localUseSlot == -1) g_localUseSlot = FindVirtualSlot(item, "PrimalItem", addrLocalUse);
            if (g_localUseSlot < 0) break;
            uint8_t type = 0;
            SafeRead(item, off.itemType, type);
            ok = CallVirtual(item, g_localUseSlot, controller);
            // Placing a structure needs the world in view: the game's screen closes itself.
            void *hud = nullptr, *hub = nullptr;
            if (ok && type == uint8_t(state::ItemType::Structure) && SafeRead(controller, off.myHud, hud) &&
                SafeRead(hud, off.openHub, hub)) {
                if (g_hubCloseSlot == -1) g_hubCloseSlot = FindVirtualSlot(hub, "UI_Hub", addrHubClose);
                if (g_hubCloseSlot >= 0) CallVirtual(hub, g_hubCloseSlot, nullptr);
            }
            break;
        }
        case Op::Repair: ok = fnRepairItem && CallRepair(controller, inventory, id); break;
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
        default: break;
        }
        if (!ok) log::Error("inventory: action {} on item {}/{} failed", int(a.op), a.item.id1, a.item.id2);
    }
}

}  // namespace af::inventory
