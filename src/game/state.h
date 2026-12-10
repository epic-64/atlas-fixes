#pragma once

// Game-state snapshot. The game thread fills it every tick (Update); the render thread
// reads a copy (Get). Render code never touches game objects directly.

#include <array>
#include <cstdint>
#include <string>

namespace af::state {

// EPrimalCharacterStatusValue::Type from the PDB, in order.
inline constexpr std::array<const char*, 17> kStatusNames = {
    "Health",      "Stamina",         "Torpidity",      "Oxygen",
    "Food",        "Water",           "Temperature",    "Weight",
    "Melee",       "Speed",           "Fortitude",      "Crafting speed",
    "Vitamin A",   "Vitamin B",       "Vitamin C",      "Vitamin D",
    "Stamina recovery"};

struct Player {
    bool valid = false;
    std::string pawnClass;
    std::array<float, kStatusNames.size()> current{};
    std::array<float, kStatusNames.size()> max{};
};

struct Snapshot {
    uint64_t tick = 0;
    int32_t objectCount = 0;
    std::string controllerClass;
    Player player;
    // False while the game hides its HUD (toggled off, menus, inventory, map open...).
    bool showHud = false;
};

bool Init();               // resolves offsets; call after ue::Resolve()
void Update(float delta);  // game thread
Snapshot Get();            // any thread

}  // namespace af::state
