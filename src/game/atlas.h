#pragma once

// The world map page: reads where the player and their things are into the snapshot (the world
// itself comes from world_map.h), hides the game's own page while ours replaces it, and adds
// and removes map markers the way that page does.

#include <cstdint>
#include <string>

#include "game/state.h"

namespace af::atlas {

bool Init();  // resolve offsets and functions; after ue::Resolve()

// Game thread: fills the snapshot while the hub is open on the Atlas tab.
void Read(state::Atlas& out);

// Any thread; run on the game thread by Update().
void AddMarker(float x, float y, std::string name, uint32_t color);  // 0xAARRGGBB
void RemoveMarker(const state::AtlasThing& marker);
void Update();

// Game thread, at any time: where the player is, their ships, beds, markers, treasure maps and
// discoveries, as in Read() but without the page (nothing of the fog). For the crew's advice.
bool Brief(state::Atlas& out);

// Game thread: only where the player is on the world map (out.here, x, y, yaw). Cheap.
bool Here(state::Atlas& out);

}  // namespace af::atlas
