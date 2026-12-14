#pragma once

// Our options screen, over the game's options menu (title screen and in game): everything in it
// sorted into categories with an explanation each, the keys, what the gamepad does, and the
// mod's own settings; one search over all of it, and what differs from the default marked.

#include <windows.h>

#include "game/state.h"

namespace af::options_screen {

void Draw(const state::Snapshot& s);  // render thread

// For the window procedure: while it's up it has the whole screen, the mouse and the keyboard.
bool Active();
bool WantsKey(unsigned int vk);
// While it waits for a new key: true if it took the message.
bool TakeKey(UINT msg, WPARAM wp, LPARAM lp);

// For the offline preview.
void ShowCategory(int category);
void Search(const char* text);
void WaitForKey(int use);

}  // namespace af::options_screen
