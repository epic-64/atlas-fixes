#include "game/vanilla_hud.h"

#include <cstdint>
#include <string>
#include <unordered_map>

#include "core/config.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::vanilla_hud {
namespace {

// ESlateVisibility::Type
constexpr uint8_t kCollapsed = 1;

Element g_elements[] = {
    {"TutorialUI", Owner::Hud, "Tutorial hint text (top left)", true},
    {"PrimaryStatusBarsWidget", Owner::PlayerHud, "Status bars (primary)", true},
    {"SecondaryStatusBarsWidget", Owner::PlayerHud, "Status bars (secondary)", true},
    {"ElementBarWidget", Owner::PlayerHud, "Element bar", false},
    {"CompassBarWidget", Owner::PlayerHud, "Compass bar", false},
    {"SlotItemPanel", Owner::PlayerHud, "Hotbar", false},
    {"RightSideTopAnchor", Owner::PlayerHud, "Right side, top", false},
    {"RightSideBottomAnchor", Owner::PlayerHud, "Right side, bottom", false},
    {"LeftSideAnchor", Owner::PlayerHud, "Left side", false},
    {"CurrentTimeLabel", Owner::PlayerHud, "Time label", false},
    {"CurrentDayLabel", Owner::PlayerHud, "Day label", false},
    {"CurrentTemperatureLabel", Owner::PlayerHud, "Temperature label", false},
    {"PlayerNameLabel", Owner::PlayerHud, "Player name label", false},
    {"LockOnPanel", Owner::PlayerHud, "Lock-on panel", false},
    {"ReloadingPanel", Owner::PlayerHud, "Reloading panel", false},
    {"ShipRowingBarPanel", Owner::PlayerHud, "Ship rowing bar", false},
};

using SetVisibilityFn = void(__fastcall*)(void* widget, uint8_t visibility);
SetVisibilityFn fnSetVisibility = nullptr;
int32_t offMyHud = -1, offPlayerHud = -1, offVisibility = -1;

// Visibility each widget had before we collapsed it, so unticking restores it exactly.
std::unordered_map<void*, uint8_t> g_original;

std::string ConfigKey(const Element& e) { return std::string("hide.") + e.field; }

void Apply(Element& e, void* widget) {
    uint8_t vis = 0;
    if (!SafeRead(widget, offVisibility, vis)) return;
    auto it = g_original.find(widget);
    if (e.hide) {
        if (vis == kCollapsed) return;
        // The game may change visibility itself; remember its latest wish.
        g_original[widget] = vis;
        fnSetVisibility(widget, kCollapsed);
    } else if (it != g_original.end()) {
        fnSetVisibility(widget, it->second);
        g_original.erase(it);
    }
}

}  // namespace

std::span<Element> Elements() { return g_elements; }

bool Init() {
    fnSetVisibility = reinterpret_cast<SetVisibilityFn>(pdb::Address("UWidget::SetVisibility", 1));
    offMyHud = pdb::Offset("APlayerController", "MyHUD");
    offPlayerHud = pdb::Offset("AShooterHUD", "MyPlayerHUD");
    offVisibility = pdb::Offset("UWidget", "Visiblity");  // sic, the engine's spelling
    bool ok = fnSetVisibility && offMyHud >= 0 && offPlayerHud >= 0 && offVisibility >= 0;
    for (Element& e : g_elements) {
        e.offset = pdb::Offset(e.owner == Owner::Hud ? "AShooterHUD" : "UPlayerHUDUI", e.field);
        if (e.offset < 0) log::Error("vanilla_hud: field {} not found", e.field);
        e.hide = config::GetBool(ConfigKey(e), e.hideByDefault);
    }
    if (!ok) log::Error("vanilla_hud: required symbols missing");
    return ok;
}

void SaveChoice(Element& e) { config::SetBool(ConfigKey(e), e.hide); }

void Update() {
    void* hud = nullptr;
    void* playerHud = nullptr;
    if (SafeRead(ue::LocalPlayerController(), offMyHud, hud) && ue::IsA(hud, "ShooterHUD"))
        SafeRead(hud, offPlayerHud, playerHud);

    for (Element& e : g_elements) {
        void* owner = e.owner == Owner::Hud ? hud : playerHud;
        void* widget = nullptr;
        bool present = owner && SafeRead(owner, e.offset, widget);
        e.present = present;
        if (present) Apply(e, widget);
    }
    // Forget widgets that no longer exist (HUD recreated on respawn / level change).
    if (!hud) g_original.clear();
}

}  // namespace af::vanilla_hud
