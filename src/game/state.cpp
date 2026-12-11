#include "game/state.h"

#include <windows.h>

#include <mutex>

#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::state {
namespace {

std::mutex g_mutex;
Snapshot g_snapshot;

struct {
    int32_t statusComponent = -1, current = -1, max = -1;
    int32_t myHud = -1;
    int32_t hudHidden[4] = {-1, -1, -1, -1};  // AShooterHUD bool flags
    int32_t openInventory = -1, openHub = -1, showMap = -1;
    int32_t wetness = -1, indoorsWord = -1;
} off;

// bool UPrimalCharacterStatusComponent::IsInStatusState(EPrimalCharacterStatusState::Type) const.
// Plain enum, passed by value in edx (checked in the disassembly); read-only.
using IsInStatusStateFn = bool(__fastcall*)(const void* statusComponent, int state);
IsInStatusStateFn fnIsInStatusState = nullptr;

// It looks the state up in the game's data tables via GEngine; guard against those not
// being ready rather than trust timing. (No C++ objects here: __try needs that.)
uint64_t ReadStatusStates(const void* status) {
    uint64_t bits = 0;
    __try {
        for (int i = 0; i < int(StatusState::Count); ++i)
            if (fnIsInStatusState(status, i)) bits |= uint64_t(1) << i;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return bits;
}

// Level / XP. All take only `this` (checked in the disassembly). GetExperiencePercent
// clamps to 0..1 itself and returns 1 at max level.
using GetCharacterLevelFn = int(__fastcall*)(const void* character);
using GetExperiencePercentFn = float(__fastcall*)(void* statusComponent);
using GetNumLevelUpsAvailableFn = int(__fastcall*)(void* statusComponent);
GetCharacterLevelFn fnGetCharacterLevel = nullptr;
GetExperiencePercentFn fnGetExperiencePercent = nullptr;
GetNumLevelUpsAvailableFn fnGetNumLevelUpsAvailable = nullptr;

// GetNumLevelUpsAvailable reads the game's level ramp data; guard like ReadStatusStates.
bool ReadLevel(const void* pawn, void* status, Player& p) {
    __try {
        if (fnGetCharacterLevel) p.level = fnGetCharacterLevel(pawn);
        if (fnGetExperiencePercent) p.xpFrac = fnGetExperiencePercent(status);
        if (fnGetNumLevelUpsAvailable) p.levelUpsAvailable = fnGetNumLevelUpsAvailable(status);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

constexpr const char* kHudHiddenFlags[] = {"bHudHidden", "bForceHUDHidden", "bExtraHideHUD",
                                           "bExtraConsoleHideHUD"};

bool ReadShowHud() {
    void* hud = nullptr;
    if (!SafeRead(ue::LocalPlayerController(), off.myHud, hud) || !ue::IsA(hud, "ShooterHUD")) return false;
    for (int32_t o : off.hudHidden) {
        bool hidden = false;
        if (o >= 0 && SafeRead(hud, o, hidden) && hidden) return false;
    }
    void* ui = nullptr;
    if (SafeRead(hud, off.openInventory, ui) || SafeRead(hud, off.openHub, ui)) return false;
    bool map = false;
    if (SafeRead(hud, off.showMap, map) && map) return false;
    return true;
}

void ReadPlayer(Player& p) {
    void* pawn = ue::LocalPawn();
    if (!pawn) return;
    p.pawnClass = ue::ClassName(pawn);
    if (!ue::IsA(pawn, "PrimalCharacter")) return;  // e.g. piloting something else

    void* status = nullptr;
    if (!SafeRead(pawn, off.statusComponent, status)) return;
    if (!SafeRead(status, off.current, p.current)) return;
    if (!SafeRead(status, off.max, p.max)) return;
    if (fnIsInStatusState) p.states = ReadStatusStates(status);
    ReadLevel(pawn, status, p);
    if (ue::IsA(pawn, "ShooterCharacter")) {
        SafeRead(pawn, off.wetness, p.wetness);
        // bIsIndoors is bit 1 of a 32-bit bitfield word; DbgHelp doesn't report bit
        // positions, so this one is from the game's own read (`shr eax,1; and al,1`).
        uint32_t bits = 0;
        if (SafeRead(pawn, off.indoorsWord, bits)) p.indoors = (bits >> 1) & 1;
    }
    p.valid = true;
}

}  // namespace

bool Init() {
    off.statusComponent = pdb::Offset("APrimalCharacter", "MyCharacterStatusComponent");
    off.current = pdb::Offset("UPrimalCharacterStatusComponent", "CurrentStatusValues");
    off.max = pdb::Offset("UPrimalCharacterStatusComponent", "MaxStatusValues");
    fnIsInStatusState = reinterpret_cast<IsInStatusStateFn>(
        pdb::Address("UPrimalCharacterStatusComponent::IsInStatusState", 1));
    if (!fnIsInStatusState) log::Error("state: IsInStatusState not found; no status pills");
    fnGetCharacterLevel = reinterpret_cast<GetCharacterLevelFn>(pdb::Address("APrimalCharacter::GetCharacterLevel", 0));
    fnGetExperiencePercent = reinterpret_cast<GetExperiencePercentFn>(
        pdb::Address("UPrimalCharacterStatusComponent::GetExperiencePercent", 0));
    fnGetNumLevelUpsAvailable = reinterpret_cast<GetNumLevelUpsAvailableFn>(
        pdb::Address("UPrimalCharacterStatusComponent::GetNumLevelUpsAvailable", 0));
    off.wetness = pdb::Offset("AShooterCharacter", "Wetness");
    off.indoorsWord = pdb::Offset("AShooterCharacter", "bIsIndoors");
    off.myHud = pdb::Offset("APlayerController", "MyHUD");
    for (int i = 0; i < 4; ++i) off.hudHidden[i] = pdb::Offset("AShooterHUD", kHudHiddenFlags[i]);
    off.openInventory = pdb::Offset("AShooterHUD", "CurrentOpenedInventory");
    off.openHub = pdb::Offset("AShooterHUD", "CurrentlyOpenedHubUI");
    off.showMap = pdb::Offset("AShooterHUD", "bShowMap");
    bool ok = off.statusComponent >= 0 && off.current >= 0 && off.max >= 0 && off.myHud >= 0;
    if (!ok) log::Error("state: status component offsets unresolved");
    return ok;
}

void Update(float) {
    Snapshot s;
    s.objectCount = ue::ObjectCount();
    s.controllerClass = ue::ClassName(ue::LocalPlayerController());
    ReadPlayer(s.player);
    s.showHud = s.player.valid && ReadShowHud();

    std::lock_guard lock(g_mutex);
    s.tick = g_snapshot.tick + 1;
    g_snapshot = std::move(s);
}

Snapshot Get() {
    std::lock_guard lock(g_mutex);
    return g_snapshot;
}

}  // namespace af::state
