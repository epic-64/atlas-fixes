#pragma once

#include <windows.h>

#include "talk/talk.h"

// Talking to the crew on the screen: what's said, as subtitles, and the line to type into.
// Hold B to talk, Enter to write: the game's keys for voice and chat with other players, which do
// nothing in a world of one's own.
namespace af::talk_view {

// Window thread. `ready`: the crew can be talked to now, and no menu is open. True if the message
// is ours and the game shouldn't get it; `forImGui` says whether ImGui needs it for typing.
bool TakeKey(UINT msg, WPARAM wp, LPARAM lp, bool ready, bool& forImGui);
bool Typing();

void Draw(const talk::View& view);  // render thread
void Preview(const char* typed);    // for hud_preview: as if the player was typing this

}  // namespace af::talk_view
