#pragma once

// Our start screen, over the game's single player menu: the last world and a button to go on
// with it, on the sea chart of where it was left; its rules, its mods and hosting it for friends
// open beside it on demand.

#include "game/state.h"

namespace af::start_screen {

void Draw(const state::Snapshot& s);  // render thread

// For the window procedure: while it's up it has the whole screen, the mouse and the keyboard.
bool Active();
bool WantsKey(unsigned int vk);

// For the offline preview: "rules", "changed", "mods", "backups", "host" or "delete"; a search in it; a
// category of rules.
void Open(const char* what);
void Search(const char* text);
void ShowCategory(int category);

}  // namespace af::start_screen
