#pragma once

// What shipyards offer. The Tiny Shipyard builds the ramshackle sloop too, which the plain game
// only sells in Freeports: beside the raft and the dinghy, for the same materials as there. And
// the sloop, schooner, brigantine and galleon, which then come fully built (planks, decks, sails,
// wheel) from any shipyard. "gameplay:tinyShipyardSloop", "gameplay:tinyShipyardShips" (both on).

namespace af::shipyards {

bool Init();

// Game thread, while a structure's inventory is open: completes its recipes if it's a Tiny
// Shipyard that lacks the sloops. Shipyards placed before get them as well.
void Opened(void* structure, void* inventory);
void Update();  // game thread, every tick: moves the ships it made out to deep water

}  // namespace af::shipyards
