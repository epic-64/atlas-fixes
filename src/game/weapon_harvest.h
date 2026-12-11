#pragma once

// Harvest with anything in hand: picking berries, fibre, thatch and the like with "use"
// works with a weapon held too, instead of "unequip your weapon to harvest".
// Config: "gameplay:harvestWithWeapon" (default on).
namespace af::weapon_harvest {

// Installs the hooks. Call after hooks::Init(), with the PDB loaded.
bool Init();

}  // namespace af::weapon_harvest
