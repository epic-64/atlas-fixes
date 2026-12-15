#pragma once

// Getting onto a ladder from outside a ship no longer puts you inside the hull.
//
// APrimalStructureLadder::StartClimbingLadder decides between getting on at the bottom and at the
// top by which end you're nearer in height. Nearer the top, it puts you at the ladder's "enter
// from the top" point, which is on the deck side. Swimming at a ship's stern ladder while the ship
// rides low or rocks, you can be nearer the top: the game then puts you through the ladder into
// the hull, where you're stuck. After the game's own placement, someone who reached for the
// ladder from outside and was put on the inside goes back outside, at the same height.
namespace af::ladders {

bool Init();

}  // namespace af::ladders
