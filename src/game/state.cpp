#include "game/state.h"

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
} off;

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
    p.valid = true;
}

}  // namespace

bool Init() {
    off.statusComponent = pdb::Offset("APrimalCharacter", "MyCharacterStatusComponent");
    off.current = pdb::Offset("UPrimalCharacterStatusComponent", "CurrentStatusValues");
    off.max = pdb::Offset("UPrimalCharacterStatusComponent", "MaxStatusValues");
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
