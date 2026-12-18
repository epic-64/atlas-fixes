#pragma once

// Nobody gets left behind. Sailors you have follow you are your party until you tell them otherwise:
// one who falls far behind or gets stuck turns up behind you, out of sight; when you go aboard your
// ship they're put on deck; and when the game lets them forget whom they follow, they're told again.
// Config: "crew:stayTogether" (default on). Only in a world your own game runs.
//
// One who would die is knocked out instead ("crew:knockedOut", default on): they lie there a while,
// wake up on your ship, weak, rest for five minutes and are with you again once you're back aboard
// or call them. Those at a post (sails, wheel, guns) aren't in the party and die as ever.
//
// "Everyone to me", on the game's whistle wheel and by voice, brings them at once (also when it's off).
#include <string>
#include <vector>

namespace af::party {

bool Init();    // after hooks::Init() and ue::Resolve()
void Update();  // game thread, every tick, after climb::Update

// Game thread, as all of these. A sailor the captain takes along, or leaves somewhere.
void Join(void* actor);
void Leave(void* actor);
std::vector<void*> Members();
bool OutCold(const void* actor);
std::string Doing(const void* actor);  // "resting from their wounds", or empty

// Brings one sailor, or everyone, to the captain: as soon as there's firm ground under them, for up
// to a minute. Everyone: the party, or if there is none, those standing by within 100 m.
// Returns how many that is.
int Call(void* actor);
int CallEveryone();

}  // namespace af::party
