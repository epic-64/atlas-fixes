#pragma once

// Our tab bar for the game's hub (Inventory, Skills, Company, Tame Groups, Discoveries,
// Tutorials, Atlas, and close), in place of the game's while the hub is open.

#include "game/state.h"

namespace af::hub_bar {

void Draw(const state::Snapshot& snapshot);  // render thread, inside an ImGui frame

// For the window procedure: whether the bar is up, and whether a mouse event at (x, y)
// (client pixels) is ours.
bool Active();
bool WantsMouse(float x, float y);

}  // namespace af::hub_bar
