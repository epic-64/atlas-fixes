#pragma once

// The player's own inventory, for our inventory screen: reads it into the snapshot while
// the game's inventory screen is open, and runs item actions (use, equip, drop...) through
// the same game calls the game's own screen makes.

#include "game/state.h"

namespace af::inventory {

bool Init();  // resolve offsets and functions, hook widget ticks; after hooks::Init()

// Game thread, from state::Update: fills `out` while the game's inventory screen is open.
void Read(state::Inventory& out);

// Our screen replaces the game's right now: it's open on the player's own inventory, and
// the replacement is switched on ("inventory:enabled" and the UI master switch). Any thread.
bool Replacing();

// The game widget whose place our screen takes (vanilla_hud finds it in the widget tree),
// or null. Game thread. Its on-screen rectangle goes into the snapshot.
void SetAnchor(void* widget);

enum class Op {
    Use,          // eat, drink, place, read... (UPrimalItem::LocalUse)
    Equip,        // wear it
    Unequip,      // take it off, back into the inventory
    Drop,         // onto the ground
    SplitHalf,    // a new stack with half of this one
    SplitOne,     // a new stack of one
    SetHotbar,    // put it on hotbar slot `slot` (0..9)
    ClearHotbar,  // take it off the hotbar
};

struct Action {
    Op op;
    state::ItemId item;
    int slot = -1;
};

// Any thread: queues the action for the game thread's next tick.
void Request(const Action& action);

// Game thread, every tick: runs the queued actions.
void Update();

}  // namespace af::inventory
