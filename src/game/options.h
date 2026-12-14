#pragma once

// The game's options menu (UUI_OptionsMenu, from the title screen and in game): reads what it
// shows into the snapshot and sets it through its own widgets and calls, while our options
// screen covers it. What's changed is applied and saved by the menu's own "Apply".

#include <string>
#include <string_view>

#include "game/state.h"

namespace af::options {

bool Init();  // resolve offsets and functions, hook the menu's tick; after hooks::Init()

void Read(state::Options& out);  // game thread

// Any thread; run on the game thread by Update().
void Set(int option, float value);  // index into All(); not for the mod's own settings
void Press(int option);             // an Action
void KeepPicture(bool keep);        // the answer to state::Options::pictureAsk
// What SetKey takes: a virtual key code (left and right of shift, ctrl and alt apart; the mouse
// buttons have them too), or one of these.
constexpr int kWheelUp = 0x100, kWheelDown = 0x101;
void SetKey(int use, int key);  // index into KeyUses()
void ResetKeys();
// The key or mouse button set for one of the game's actions ("Use", "Jump"), as we write it; "" if
// there's none. Game thread.
std::string KeyOf(std::string_view action);
void Close();
void Update();

}  // namespace af::options
