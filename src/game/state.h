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

// EPrimalCharacterStatusState::Type from the PDB (subset we use).
enum class StatusState : int {
    Starvation = 2, Dehydration = 3, Suffocation = 4, Encumbered = 5,
    Hypothermia = 6, Hyperthermia = 7, Injured = 8, Cold = 11, Hot = 12,
    Exhausted = 31, LowStamina = 32, CombatState = 33,
    Count = 39,
};

// Vitamin states: VitaminALowest = 14, then Low, High, Highest; B, C, D follow in blocks of 4.
inline int VitaminState(int vitamin /*0..3*/, int level /*0 lowest, 1 low, 2 high, 3 highest*/) {
    return 14 + vitamin * 4 + level;
}

struct Player {
    bool valid = false;
    std::string pawnClass;
    std::array<float, kStatusNames.size()> current{};
    std::array<float, kStatusNames.size()> max{};
    uint64_t states = 0;  // bit i = UPrimalCharacterStatusComponent::IsInStatusState(i)

    int level = 0;          // APrimalCharacter::GetCharacterLevel
    float xpFrac = 0;       // progress to the next level, 0..1 (1 at max level)
    int levelUpsAvailable = 0;
    float wetness = 0;      // AShooterCharacter::Wetness, 0..1
    bool indoors = false;   // AShooterCharacter::bIsIndoors

    bool In(StatusState s) const { return (states >> int(s)) & 1; }
    bool In(int state) const { return (states >> state) & 1; }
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
