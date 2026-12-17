#pragma once

// The crew for talking to (src/talk): who's within earshot and what they're doing, and the orders
// they're given. Only in the player's own world; on servers it stays out of the way.
#include <string>

namespace af::crew {

bool Init();    // after ue::Resolve()
void Update();  // game thread, every tick

// What a sailor is busy with, sent off by an order ("gathering stone"), or empty. Game thread.
std::string Doing(const void* actor);

// Moves `ship` to deep water near `place` (an actor), with room all round and its bow out to sea,
// as when a sailor brings it round. Game thread. False if there's no such water within 450 m.
bool MoorNear(void* ship, const void* place);

}  // namespace af::crew
