#pragma once

// How the ramshackle sloop answers the helm. In vanilla it spins round on the spot when the
// rudder is put over while it stands still, and keeps turning long after the rudder is back.
// Here it turns slower from a standstill (the stand-still steering force is scaled down below
// walking pace, back to the game's at 0.5 m/s), and its spin dies away once the rudder is back
// in the middle.
//
// Config: "gameplay:sloopHelm" (on).
namespace af::helm {

bool Init();

}  // namespace af::helm
