#pragma once

// Our skills screen: a star chart with every skill on it (laid out in skill_chart.h), a search,
// and a button that learns the selected skill with everything it needs. Drawn while the
// game's skill page is open and ours replaces it.

#include "game/state.h"

namespace af::skills_screen {

void Draw(const state::Snapshot& s);  // render thread

// For the window procedure: whether the screen is up, and what it takes from the game.
bool Active();
bool WantsMouse(float x, float y);
bool WantsKey(unsigned int vk);

// For the offline preview: select this skill, or search.
void Select(const void* skill);
void Search(const char* text);

}  // namespace af::skills_screen
