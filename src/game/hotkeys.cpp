#include "game/hotkeys.h"

#include <windows.h>

#include <cstdint>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/state.h"
#include "game/ue.h"

namespace af::hotkeys {
namespace {

// AShooterPlayerController::DoOnUseItemSlot(slot): the key went down. Consumables are used, and the
// slot marked as used; for anything else the time is noted.
// DoOnReleaseItemSlot(slot): it came up. If the slot is held and not used yet, and the time noted
// is no more than 0.3 s ago, it's used now (UPrimalInventoryComponent::LocalUseItemSlot).
using SlotFn = void(__fastcall*)(void* controller, int32_t slot);
SlotFn origPress = nullptr, origRelease = nullptr;

using CharacterFn = void*(__fastcall*)(void* controller);
using OrdersFn = bool(__fastcall*)(void* character);
CharacterFn fnCharacter = nullptr;
OrdersFn fnCanGiveOrders = nullptr;

int32_t offHeld = -1, offUsed = -1, offTime = -1;  // a bool, a bool and a double per slot
constexpr int kSlots = 10;
constexpr ULONGLONG kTap = 600;  // ms; with orders to give, longer is picking a group
ULONGLONG g_down[kSlots]{};

bool Waiting(void* controller, int32_t slot) {  // held, and what's in it not used yet
    uint8_t held = 0, used = 1;
    return SafeRead(controller, offHeld + slot, held) && SafeRead(controller, offUsed + slot, used) && held && !used;
}

// Aboard their ship a captain holds a number to pick a group of the crew.
bool GivesOrders(void* controller) {
    __try {
        void* character = fnCharacter(controller);
        return !character || fnCanGiveOrders(character);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

// A weapon or tool whose key was pressed before the game lets it be used.
struct Wish {
    int slot = -1;
    void *item = nullptr, *pawn = nullptr;
};
Wish g_wish;
int g_granted = -1;  // the last one fulfilled, and when
ULONGLONG g_grantedAt = 0;
int32_t offInventory = -1, offSlots = -1, offRequires = -1, offRemaining = -1, offTemplate = -1;

void* ItemIn(void* pawn, int slot) {
    void *inventory = nullptr, *item = nullptr;
    ue::TArray<void*> slots{};
    if (!pawn || !SafeRead(pawn, offInventory, inventory) || !inventory || !SafeRead(inventory, offSlots, slots) || slot >= slots.num) return nullptr;
    return SafeRead(slots.data, slot * int32_t(sizeof(void*)), item) ? item : nullptr;
}

float SlotWait(void* item) {  // as UPrimalItem::CanUse has it
    float required = 0, remaining = 0;
    if (!SafeRead(item, offRequires, required) || !SafeRead(item, offRemaining, remaining)) return 0;
    return required > 0 && remaining > 0 ? remaining : 0;
}

void Wishing(int slot) {  // pressing any key replaces the wish
    g_wish = {};
    void *pawn = ue::LocalPawn(), *weapon = nullptr;
    void* item = ItemIn(pawn, slot);
    if (item && SafeRead(item, offTemplate, weapon) && weapon && SlotWait(item) > 0) g_wish = {slot, item, pawn};
}

// UPrimalItem::GetNewSlotRequiresTime(): the seconds an item has to wait after it was put on the
// hotbar. Only UPrimalItem::AddToSlot asks, and 0 is what it uses itself for a character just loaded.
using SlotTimeFn = float(__fastcall*)(void* item);
SlotTimeFn origSlotTime = nullptr;
int32_t offOwner = -1, offRole = -1;  // UPrimalItem::OwnerInventory (weak), AActor::Role
constexpr uint8_t kAuthority = 3;

float __fastcall SlotTimeDetour(void* item) {
    const float time = origSlotTime(item);
    if (time <= 0 || !config::GetBool("gameplay:noSlotWait", true)) return time;
    void *pawn = ue::LocalPawn(), *inventory = nullptr;
    uint8_t role = 0;
    const bool ours = pawn && SafeRead(pawn, offRole, role) && role == kAuthority && SafeRead(pawn, offInventory, inventory) &&
                      inventory && ue::ReadWeakObject(item, offOwner) == inventory;
    return ours ? 0 : time;
}

bool Ours(void* controller, int32_t slot) {
    return slot >= 0 && slot < kSlots && controller == ue::LocalPlayerController() && config::GetBool("gameplay:hotkeys", true);
}

void __fastcall PressDetour(void* controller, int32_t slot) {
    // Still tapping the key as the weapon comes out: that would put it away again.
    if (slot == g_granted && GetTickCount64() - g_grantedAt < 500 && Ours(controller, slot)) return;
    origPress(controller, slot);
    if (!Ours(controller, slot)) return;
    g_down[slot] = GetTickCount64();
    Wishing(slot);
    // As if it was let go at once; the key really coming up does nothing then.
    if (Waiting(controller, slot) && !GivesOrders(controller)) origRelease(controller, slot);
}

void __fastcall ReleaseDetour(void* controller, int32_t slot) {
    double noted = 0;
    if (!Ours(controller, slot) || !Waiting(controller, slot) || GetTickCount64() - g_down[slot] > kTap ||
        !SafeRead(controller, offTime + slot * 8, noted))
        return origRelease(controller, slot);
    auto* time = reinterpret_cast<double*>(static_cast<uint8_t*>(controller) + offTime) + slot;
    *time = 1e15;  // not long ago, whatever the time is
    origRelease(controller, slot);
    *time = noted;
}

}  // namespace

int Wanted() { return g_wish.slot; }

void Update() {
    if (g_wish.slot < 0) return;
    void* controller = ue::LocalPlayerController();
    const Wish wish = g_wish;
    if (!Ours(controller, wish.slot) || ue::LocalPawn() != wish.pawn || ItemIn(wish.pawn, wish.slot) != wish.item) {
        g_wish = {};
        return;
    }
    if (SlotWait(wish.item) > 0) return;
    g_wish = {};
    if (!state::Get().showHud || GivesOrders(controller)) return;  // a screen is open, or the key would give an order
    log::Info("hotkeys: slot {} is ready, using it as asked", (wish.slot + 1) % 10);
    g_granted = wish.slot;
    g_grantedAt = GetTickCount64();
    origPress(controller, wish.slot);
    if (Waiting(controller, wish.slot)) origRelease(controller, wish.slot);
}

bool Init() {
    offInventory = pdb::Offset("APrimalCharacter", "MyInventoryComponent");
    offSlots = pdb::Offset("UPrimalInventoryComponent", "ItemSlots");
    offRequires = pdb::Offset("UPrimalItem", "UseRequiresItemSlotTime");
    offRemaining = pdb::Offset("UPrimalItem", "UseItemSlotTimeRemaining");
    offTemplate = pdb::Offset("UPrimalItem", "WeaponTemplate");
    offOwner = pdb::Offset("UPrimalItem", "OwnerInventory");
    offRole = pdb::Offset("AActor", "Role");
    const uintptr_t slotTime = pdb::Address("UPrimalItem::GetNewSlotRequiresTime", 0);
    if (offInventory < 0 || offOwner < 0 || offRole < 0 || !slotTime ||
        !hooks::Install("UPrimalItem::GetNewSlotRequiresTime", slotTime, &SlotTimeDetour, &origSlotTime))
        log::Error("hotkeys: the wait after putting something on the hotbar stays");
    offHeld = pdb::Offset("AShooterPlayerController", "HeldItemSlot");
    offUsed = pdb::Offset("AShooterPlayerController", "UsedItemSlot");
    offTime = pdb::Offset("AShooterPlayerController", "HeldItemSlotTime");
    fnCharacter = reinterpret_cast<CharacterFn>(pdb::Address("AShooterPlayerController::GetPlayerCharacter", 0));
    fnCanGiveOrders = reinterpret_cast<OrdersFn>(pdb::Address("AShooterCharacter::CanGiveCaptainOrders", 0));
    const uintptr_t press = pdb::Address("AShooterPlayerController::DoOnUseItemSlot", 1);
    const uintptr_t release = pdb::Address("AShooterPlayerController::DoOnReleaseItemSlot", 1);
    if (offInventory < 0 || offSlots < 0 || offRequires < 0 || offRemaining < 0 || offTemplate < 0 || offHeld < 0 || offUsed < 0 || offTime < 0 || !fnCharacter || !fnCanGiveOrders || !press || !release) {
        log::Error("hotkeys: symbols missing");
        return false;
    }
    return hooks::Install("AShooterPlayerController::DoOnReleaseItemSlot", release, &ReleaseDetour, &origRelease) &&
           hooks::Install("AShooterPlayerController::DoOnUseItemSlot", press, &PressDetour, &origPress);
}

}  // namespace af::hotkeys
