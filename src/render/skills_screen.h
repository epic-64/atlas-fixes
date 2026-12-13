#pragma once

// Our skills screen, in two styles the player can switch between: trees (one tree of named
// cards per discipline, with the ranks of a skill on one card) and a star chart with every
// skill on it. Both have a search and a button that learns the selected skill with
// everything it needs. Drawn while the game's skill page is open and ours replaces it.

#include "game/state.h"

namespace af::skills_screen {

void Draw(const state::Snapshot& s);  // render thread

// For the window procedure: whether the screen is up, and what it takes from the game.
bool Active();
bool WantsMouse(float x, float y);
bool WantsKey(unsigned int vk);

// For the offline preview: open this tree with this skill selected, or search.
void Show(int discipline, const void* skill);
void Search(const char* text);
void UseChart(bool on);

}  // namespace af::skills_screen
