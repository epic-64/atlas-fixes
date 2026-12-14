#pragma once

// The rigging nets of small masts (the ramshackle sloop's) can be climbed, up to the crow's nest
// and down again. In the plain game they're only for show.
//
// Use at the net climbs on, forward and back go up and down, left and right across it, jump lets
// go. At the top and bottom you step off by yourself.
//
// Config: "gameplay:climbRigging" (default on).

namespace af::rigging {

bool Init();    // after hooks::Init()
void Update();  // game thread, every tick, before canvas_text::EndFrame

// The walking keys, before the game acts on them. True if they were for climbing.
bool OnMoveForward(void* character, float value);
bool OnMoveRight(void* character, float value);

// The Use key is hooked here, for ship_spots.cpp too: whether that worked, and whether the key is
// for the rigging just now.
bool HasUseKey();
bool WantsUse();

}  // namespace af::rigging
