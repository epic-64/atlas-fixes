#pragma once

#include <string>

#include "game/state.h"

namespace af::preview {

// The single player menu with a saved Ocean, a few changed rules and some mods, on the installed
// game's world map (ATLAS_GAME names its ShooterGame folder). False if that's not there.
bool LoadStart(const std::string& scenario, state::Snapshot& s);
// Carries out what the screen asked for, on the sample.
void ApplyStart(state::Start& s);

}  // namespace af::preview
