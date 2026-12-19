#pragma once

// Hotbar keys work however long they're pressed. The game uses food and the like as the key goes
// down, but weapons, tools and building pieces only as it comes up, and not at all if it was held
// for more than 0.3 s: an unhurried press did nothing.
// And something just put on the hotbar can't be used for a few seconds; the game drops a press in
// that time. A weapon or tool is taken in hand when the time is up instead.
// Config: "gameplay:hotkeys" (default on).
// In a world your own game runs there's no such wait at all.
// Config: "gameplay:noSlotWait" (default on).
namespace af::hotkeys {

// Installs the hooks. Call after hooks::Init(), with the PDB loaded.
bool Init();

// Game thread, every tick.
void Update();

// The slot (0..9) whose weapon will be taken in hand once it's ready, or -1.
int Wanted();

}  // namespace af::hotkeys
