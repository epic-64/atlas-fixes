#pragma once

#include <cstdint>

// Filling meals: what you eat and drink gives several times the food and vitamins. The extra
// vitamins stop where they're in balance, so a big meal doesn't give too much of one. Only for
// you, not for beasts and crew. Water, health and the rest stay the game's.
// Config: "gameplay:foodTimes" (6; 1 is the game's own).
namespace af::meals {

// Installs the hook. Call after hooks::Init(), with the PDB loaded.
bool Init();

// How many times the game's amount an item gives of a stat (EPrimalCharacterStatusValue), for
// showing it. 1 for what isn't changed.
float Times(int stat, float amount);

}  // namespace af::meals
