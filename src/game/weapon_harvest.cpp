#include "game/weapon_harvest.h"

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::weapon_harvest {
namespace {

// UPrimalHarvestingComponent::TryMultiUse (does the harvest) and GetMultiUseEntries (builds
// the "use" prompt) both require the held weapon to have AShooterWeapon::bAllowUseHarvesting
// (`test byte ptr [weapon+0E68h],2`). Fists have it, swords and tools don't. We set it on the
// held weapon for the duration of the call only, so nothing else sees the change.
using TryMultiUseFn = bool(__fastcall*)(void* self, void* controller, int useIndex, int extra);
using GetMultiUseEntriesFn = void(__fastcall*)(void* self, void* controller, void* entries, int extra);
TryMultiUseFn origTryMultiUse = nullptr;
GetMultiUseEntriesFn origGetMultiUseEntries = nullptr;

int32_t offCurrentWeapon = -1;  // APrimalCharacter::CurrentWeapon

// Grants the flag to the local character's weapon while alive; restores it after.
class Allow {
public:
    Allow() {
        if (!config::GetBool("gameplay:harvestWithWeapon", true)) return;
        void* pawn = ue::LocalPawn();
        if (!pawn || !ue::IsA(pawn, "ShooterCharacter")) return;
        if (!SafeRead(pawn, offCurrentWeapon, weapon_) || !weapon_) return;
        bool allowed = true;
        if (!ue::ReadBoolProperty(weapon_, "bAllowUseHarvesting", allowed) || allowed) {
            weapon_ = nullptr;
            return;
        }
        if (!ue::WriteBoolProperty(weapon_, "bAllowUseHarvesting", true)) weapon_ = nullptr;
    }
    ~Allow() {
        if (weapon_) ue::WriteBoolProperty(weapon_, "bAllowUseHarvesting", false);
    }
    Allow(const Allow&) = delete;
    Allow& operator=(const Allow&) = delete;

private:
    void* weapon_ = nullptr;
};

bool __fastcall TryMultiUseDetour(void* self, void* controller, int useIndex, int extra) {
    Allow allow;
    return origTryMultiUse(self, controller, useIndex, extra);
}

void __fastcall GetMultiUseEntriesDetour(void* self, void* controller, void* entries, int extra) {
    Allow allow;
    origGetMultiUseEntries(self, controller, entries, extra);
}

}  // namespace

bool Init() {
    offCurrentWeapon = pdb::Offset("APrimalCharacter", "CurrentWeapon");
    uintptr_t use = pdb::Address("UPrimalHarvestingComponent::TryMultiUse", 3);
    uintptr_t entries = pdb::Address("UPrimalHarvestingComponent::GetMultiUseEntries", 3);
    if (offCurrentWeapon < 0 || !use || !entries) {
        log::Error("weapon harvest: symbols missing");
        return false;
    }
    return hooks::Install("UPrimalHarvestingComponent::TryMultiUse", use, &TryMultiUseDetour, &origTryMultiUse) &&
           hooks::Install("UPrimalHarvestingComponent::GetMultiUseEntries", entries, &GetMultiUseEntriesDetour,
                          &origGetMultiUseEntries);
}

}  // namespace af::weapon_harvest
