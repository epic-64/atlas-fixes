#pragma once

// Hides individual pieces of the game's own HUD (UMG widgets) so ours can replace them.
// The user picks pieces in the overlay's HUD inspector; choices persist in the config.

#include <atomic>
#include <span>

namespace af::vanilla_hud {

enum class Owner { Hud, PlayerHud };  // AShooterHUD field, or UPlayerHUDUI field

struct Element {
    const char* field;   // pointer field holding the widget
    Owner owner;
    const char* label;   // shown in the inspector
    bool hideByDefault;  // replaced by our HUD

    // Runtime state.
    std::atomic<bool> hide{false};     // desired (render thread writes)
    std::atomic<bool> present{false};  // widget exists right now (game thread writes)
    int32_t offset = -1;
};

std::span<Element> Elements();

bool Init();    // resolve offsets, load choices from config
void Update();  // game thread, every tick
void SaveChoice(Element& e);

}  // namespace af::vanilla_hud
