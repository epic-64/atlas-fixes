#pragma once

// The crew for talking to (src/talk): who's within earshot and what they're doing, and the orders
// they're given. Only in the player's own world; on servers it stays out of the way.
#include <string>
#include <vector>

#include "game/footpath.h"

namespace af::crew {

bool Init();    // after ue::Resolve()
void Update();  // game thread, every tick

// What a sailor is busy with, sent off by an order ("gathering stone"), or empty. Game thread.
std::string Doing(const void* actor);

// Moves `ship` to deep water near `place` (an actor), with room all round and its bow out to sea,
// as when a sailor brings it round. Game thread. False if there's no such water within 450 m.
bool MoorNear(void* ship, const void* place);

// For climb.cpp, game thread: living sailors of the captain's who follow them, on foot and not on an
// errand, near a place; whether someone is aboard a ship; and sending sailors about.
std::vector<void*> FollowersNear(const footpath::Point& at, float radius);
bool Aboard(void* character);
bool WalkTo(void* actor, const footpath::Point& to);
bool OnFoot(void* actor);  // still on the way there
void Halt(void* actor);
void Follow(void* actor, bool follow);

}  // namespace af::crew
