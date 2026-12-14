#pragma once

// A made-up bag and storage box for the preview's "storage" scenarios. With the environment
// variable ATLAS_ICONS set to a folder of the game's item icons as PNGs (named after the game's
// textures), items show those; without it, the first letter of their name.

#include <map>
#include <string>

#include "game/state.h"

namespace af::preview {

// "storage", "storage-full" (more items than slots on screen) or "storage-empty".
void LoadStorage(const std::string& scenario, state::Snapshot& out, std::map<const void*, std::string>& icons);

// "ship", "ship-new" (no chests, nothing damaged, no points) or "ship-worn" (too much of everything).
void LoadShip(const std::string& scenario, state::Snapshot& out, std::map<const void*, std::string>& icons);

}  // namespace af::preview
