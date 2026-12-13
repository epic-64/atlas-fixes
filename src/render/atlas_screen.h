#pragma once

// Our atlas: a sea chart of the whole world that zooms and drags, with the player's ships, beds,
// markers, treasure and discoveries on it, a course to any of them, and a logbook that lists
// them on demand. Drawn while the game's map page is open and ours replaces it.

#include "game/state.h"

namespace af::atlas_screen {

void Draw(const state::Snapshot& s);  // render thread

// For the window procedure: whether the screen is up, and what it takes from the game.
bool Active();
bool WantsMouse(float x, float y);
bool WantsKey(unsigned int vk);

// For the offline preview: the logbook, a search, a thing of this name with a course to it, and
// the zoom (pixels per region at 1080p; 0 the whole world).
void ShowLogbook(bool show);
void Search(const char* text);
void Select(const state::AtlasThing& thing, bool course);
void Zoom(float scale);

}  // namespace af::atlas_screen
