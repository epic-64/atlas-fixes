#include "game/hotkeys.h"

#include <windows.h>

#include <cstdint>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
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

bool Ours(void* controller, int32_t slot) {
    return slot >= 0 && slot < kSlots && controller == ue::LocalPlayerController() && config::GetBool("gameplay:hotkeys", true);
}

void __fastcall PressDetour(void* controller, int32_t slot) {
    origPress(controller, slot);
    if (!Ours(controller, slot)) return;
    g_down[slot] = GetTickCount64();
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

bool Init() {
    offHeld = pdb::Offset("AShooterPlayerController", "HeldItemSlot");
    offUsed = pdb::Offset("AShooterPlayerController", "UsedItemSlot");
    offTime = pdb::Offset("AShooterPlayerController", "HeldItemSlotTime");
    fnCharacter = reinterpret_cast<CharacterFn>(pdb::Address("AShooterPlayerController::GetPlayerCharacter", 0));
    fnCanGiveOrders = reinterpret_cast<OrdersFn>(pdb::Address("AShooterCharacter::CanGiveCaptainOrders", 0));
    const uintptr_t press = pdb::Address("AShooterPlayerController::DoOnUseItemSlot", 1);
    const uintptr_t release = pdb::Address("AShooterPlayerController::DoOnReleaseItemSlot", 1);
    if (offHeld < 0 || offUsed < 0 || offTime < 0 || !fnCharacter || !fnCanGiveOrders || !press || !release) {
        log::Error("hotkeys: symbols missing");
        return false;
    }
    return hooks::Install("AShooterPlayerController::DoOnReleaseItemSlot", release, &ReleaseDetour, &origRelease) &&
           hooks::Install("AShooterPlayerController::DoOnUseItemSlot", press, &PressDetour, &origPress);
}

}  // namespace af::hotkeys
