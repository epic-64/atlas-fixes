#pragma once

// The page of one of the player's ships: reads it into the snapshot while it's open, and runs
// its actions. Part of the inventory screen (game/inventory.h), which says which ship is open.

#include "game/inventory.h"
#include "game/state.h"

namespace af::ship {

void Init();  // resolve offsets and functions

// All on the game thread. `raft` is the ship whose page is open, `inventoryUi` the game's page
// (UUI_Inventory). False if the ship can't be read.
bool Read(void* raft, void* inventoryUi, void* controller, state::Ship& out);
bool Run(inventory::Op op, int slot, void* raft, void* controller);
void Update();  // every tick: opens a chest once the page has closed

}  // namespace af::ship
