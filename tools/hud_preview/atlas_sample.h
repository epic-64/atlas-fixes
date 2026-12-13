#pragma once

#include <string>

#include "game/state.h"

namespace af::preview {

// A player in region B8 with a few ships, beds and markers, on the installed game's world map
// (ATLAS_GAME names its ShooterGame folder). False if that's not there.
bool LoadAtlas(const std::string& scenario, state::Snapshot& s);
// Carries out what the screen asked for, on the sample.
void ApplyMarkers(state::Atlas& a);

}  // namespace af::preview
