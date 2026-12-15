#pragma once

// Grass and other ground cover show up after loading a game, without switching the graphics
// quality down and up again.
//
// The game's ground cover is drawn by UGroundClutterComponents. After loading, they can be left
// with nothing to draw; switching the graphics quality down and up again in the menu fixes that.
// The menu's Apply (UShooterGameUserSettings::ApplySettings) rebuilds the ground cover only when
// the grass density differs from the one in use, so this does what that switch does, by itself,
// a few seconds after a world loads: every graphics category but textures one step off and the
// grass density a hair off, Apply, then the player's exact values back, Apply again.
namespace af::grass {

bool Init();
void Update();  // on the game thread, every tick

}  // namespace af::grass
