#pragma once

// What shipyards offer. The Tiny Shipyard builds the ramshackle sloop too, which the plain game
// only sells in Freeports: beside the raft and the dinghy, for the same materials as there.

namespace af::shipyards {

bool Init();

// Game thread, while a structure's inventory is open: completes its recipes if it's a Tiny
// Shipyard that lacks the sloop. Shipyards placed before get it as well.
void Opened(void* structure, void* inventory);

}  // namespace af::shipyards
