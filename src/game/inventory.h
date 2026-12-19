#pragma once

// The player's own inventory, for our inventory screen: reads it into the snapshot while
// the game's inventory screen is open, and runs item actions (use, equip, drop...) through
// the same game calls the game's own screen makes.

#include "game/state.h"

namespace af::inventory {

bool Init();  // resolve offsets and functions; after ue::Resolve()

// Game thread, from state::Update: fills `out` while the game's inventory screen is open.
// out.craftQueue must hold this tick's queue already (ReadQueue).
void Read(state::Inventory& out);

// Game thread: what the player's own inventory is crafting and repairing, the job being done
// first. Read all the time: the HUD shows it too.
void ReadQueue(std::vector<state::CraftJob>& queue);

// Our screen replaces the game's right now: the inventory is open on something we show, and the
// replacement is switched on ("inventory:enabled" and the UI master switch). Any thread.
bool Replacing();

// Whether the crafting tab is showing, so recipes are read only then. Render thread.
void SetCraftingVisible(bool visible);

enum class Op {
    Use,          // eat, drink, place, read... (UPrimalItem::LocalUse)
    Equip,        // wear it
    Unequip,      // take it off, back into the inventory
    Drop,         // onto the ground
    SplitHalf,    // a new stack with half of this one
    SplitOne,     // a new stack of one
    SetHotbar,    // put it on hotbar slot `slot` (0..9)
    ClearHotbar,  // take it off the hotbar
    LevelUp,      // spend a level-up point on stat `slot` (EPrimalCharacterStatusValue)
    Craft,        // craft recipe `item`, `slot` times
    Repair,       // repair it with resources from the inventory
    ClearQueue,   // cancel everything in the craft queue
    // On the open ship's page:
    ShipLevelUp,    // spend one of its points on stat `slot`
    ShipBuyLevel,   // buy its next level with gold
    ShipRepairAll,  // start repairing every damaged part there are materials for
    ShipOpenBox,    // close the page and open chest `slot` (of Ship::boxes) on board
    // At the open crafting station; putting in and taking out also work at a storage box:
    StationToggle,      // light it or put it out; with an item, puts `slot` of that fuel in and lights it
    StationPut,         // move `slot` of carried stack `item` into it
    StationTake,        // move `slot` of its stack `item` to the player
    StationTakeAll,     // take all its products
    StationCraft,       // make its recipe `item`, `slot` times, putting in what's missing first
    StationClearQueue,  // cancel everything in its craft queue
    // On a creature's page:
    CreatureOrder,    // give it order `slot` (EDinoTamedOrder: 0..3 how to fight, 5 follow me, 6 stay)
    CreatureLevelUp,  // spend one of its points on stat `slot`
};

struct Action {
    Op op;
    state::ItemId item;  // unused for LevelUp
    int slot = -1;
};

// Any thread: queues the action for the game thread's next tick.
void Request(const Action& action);

// Game thread, every tick: runs the queued actions.
void Update();

// Game thread. A bonus of one of the game's stat groups (an FName) in words: "Fortitude +30",
// "Speed +10%". Empty for a group the game has no name for, and for no bonus.
std::string GroupBonus(uint64_t group, float value);

}  // namespace af::inventory
