#pragma once

// Wild creatures without random levels: every creature of a species spawns at the same,
// typical strength (the average of what the game would have rolled), wherever it spawns.
// Tames still level up as before. Config: "gameplay:fixedWildLevels" (default on).
namespace af::wild_levels {

// Installs the hook. Call after hooks::Init(), with the PDB loaded.
bool Init();

}  // namespace af::wild_levels
