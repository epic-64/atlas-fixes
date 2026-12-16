#pragma once

// Skeleton camps: a few small camps of the Army of the Damned on each island, something to do
// ashore. Each is a dead fire with bones around it and a handful of skeletons standing guard,
// weak ones (they drop gold, as the game's own do). They appear when the player comes near and go
// when the player is far away; one that's been cleared stays empty for a while (it's remembered
// across loads), then fills again.
//
// Where: the island the player is on (world_map's places), spots spread over it the same way
// every time, each moved to dry ground nearby and kept away from the player's own buildings.

namespace af::skeleton_camps {

bool Init();
void Update();  // game thread, every tick

}  // namespace af::skeleton_camps
