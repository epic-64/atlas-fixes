#include "game/field_repair.h"

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::field_repair {
namespace {

// UPrimalItem::CanRepair(anywhere): everything that decides on a repair asks it (the screens,
// the craft queue, RepairItem). With `anywhere` false it also wants the item's inventory to be
// one of its CraftingRequiresInventoryComponent, a smithy for instance; nothing else differs.
using CanRepairFn = bool(__fastcall*)(void* self, bool anywhere);
CanRepairFn origCanRepair = nullptr;

int32_t offOwner = -1;      // UPrimalItem::OwnerInventory, a weak pointer
int32_t offInventory = -1;  // APrimalCharacter::MyInventoryComponent
int32_t offRole = -1;       // AActor::Role
constexpr uint8_t kAuthority = 3;

// Carried by the local player, in a world this game runs: a server would refuse it.
bool Ours(void* item) {
    void *pawn = ue::LocalPawn(), *inventory = nullptr;
    uint8_t role = 0;
    return pawn && ue::IsA(pawn, "ShooterCharacter") && SafeRead(pawn, offRole, role) && role == kAuthority &&
           SafeRead(pawn, offInventory, inventory) && inventory && ue::ReadWeakObject(item, offOwner) == inventory;
}

bool __fastcall CanRepairDetour(void* self, bool anywhere) {
    if (!anywhere && config::GetBool("gameplay:repairAnywhere", true) && Ours(self)) anywhere = true;
    return origCanRepair(self, anywhere);
}

}  // namespace

bool Init() {
    offOwner = pdb::Offset("UPrimalItem", "OwnerInventory");
    offInventory = pdb::Offset("APrimalCharacter", "MyInventoryComponent");
    offRole = pdb::Offset("AActor", "Role");
    const uintptr_t canRepair = pdb::Address("UPrimalItem::CanRepair", 1);
    if (offOwner < 0 || offInventory < 0 || offRole < 0 || !canRepair) {
        log::Error("field repair: symbols missing");
        return false;
    }
    return hooks::Install("UPrimalItem::CanRepair", canRepair, &CanRepairDetour, &origCanRepair);
}

}  // namespace af::field_repair
