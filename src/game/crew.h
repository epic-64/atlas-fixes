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

// For party.cpp, game thread.
bool Here(void* pawn);                // the captain is alive, in a world this game runs
std::vector<void*> CrewNear(const footpath::Point& at, float radius);  // living sailors of the captain's
void* ShipOf(void* character);        // the ship they're aboard, or null
void* OwnShip(void* pawn);            // the same, if it's the captain's own
bool PutAboard(void* actor, void* ship);
bool Posted(const void* actor);       // at a sail, the wheel, a gun...
bool OnErrand(const void* actor);     // sent off, or on a wall
bool Fighting(void* actor);
bool Release(void* actor);            // from what they were sent to do; false: bringing a ship round, which they finish
int StanceOf(const void* actor);
void SetStance(void* actor, int stance);  // 0 peaceful to 3, as StanceOf gives it
std::string Name(const void* character);
bool IsOwnShip(void* ship);           // a live ship of the captain's
bool Telling();                       // the mod itself is giving a sailor an order

}  // namespace af::crew
