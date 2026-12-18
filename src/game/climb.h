#pragma once

#include <string>

// The crew climbs after you. When you climb a wall with climbing picks, sailors who follow you walk
// to where you began and climb it too, one behind the other: each repeats your own way up, with the
// same animations, a move behind whoever is ahead. At the top they step aside and follow you again.
// Config: "crew:climbAfterYou" (default on). Only in a world your own game runs.
namespace af::climb {

bool Init();    // after hooks::Init() and ue::Resolve()
void Update();  // game thread, every tick, after crew::Update

// What a sailor is doing about a climb ("climbing a wall after the captain"), or empty.
std::string Doing(const void* actor);
bool OnWall(const void* actor);

// They've been told something else. Not on the wall yet: they don't climb. On it: they climb on, as
// there's nowhere else to go, and `follow` is whether they follow the captain from the top.
void LetGo(void* actor, bool follow);

// Off the wall, wherever they are, to be put somewhere else right away.
void Drop(void* actor);

}  // namespace af::climb
