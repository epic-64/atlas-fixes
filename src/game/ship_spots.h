#pragma once

// Aboard your own ship, only what has a use of its own answers to Use. In the plain game every
// plank, deck and wall offers the ship's menu, so there's a prompt wherever you look. Instead there
// are two places for it: the anchor at the stern, where it hangs, and the ship's page at the bow.
//
// With a repair hammer in hand every part has the game's own menu again (repair, demolish, ...).
//
// Config: "gameplay:shipSpots" (default on). Off with the rest of our UI too (F8).

namespace af::ship_spots {

bool Init();    // after rigging::Init(), whose hooks on the Use key it shares
void Update();  // game thread, every tick, after rigging::Update() and before canvas_text::EndFrame

// The Use key, before the game acts on it. True if it was for one of the two places.
bool OnUse(void* controller);

}  // namespace af::ship_spots
