#pragma once

// Free third-person camera outside combat mode: the character turns to face where it
// walks instead of where the camera looks, so the camera orbits freely, also while walking
// (S walks toward the camera, facing it: never backwards). Swinging a weapon or fists turns
// the character to the camera so the hit lands on the crosshair. In combat mode (with or
// without a weapon), in first person, riding, seated or on a ladder, the game's own
// behaviour applies.
// Config: "gameplay:freeCamera" (default on).
namespace af::free_camera {

bool Init();                 // resolves symbols and hooks movement input; call after hooks::Init()
void Update(double delta);   // game thread, every tick

}  // namespace af::free_camera
