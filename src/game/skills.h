#pragma once

// The game's skill trees: reads every skill and what the player has learned into the
// snapshot, hides the game's own page while ours replaces it, and learns skills through the
// request that page sends, AShooterPlayerState::ServerRequestApplyEngramPoints. The server
// side checks the requirements and the points again itself.

#include <vector>

#include "game/state.h"

namespace af::skills {

bool Init();  // resolve offsets and functions; after ue::Resolve()

// Game thread: fills the snapshot while the hub is open on the Skills tab.
void Read(state::Skills& out);

// Any thread: learn these skills (by class) one after the other, each before those that
// need it. Stops at the first one that can't be learned. Run on the game thread by Update().
void Learn(std::vector<const void*> classes);
void Update();

}  // namespace af::skills
