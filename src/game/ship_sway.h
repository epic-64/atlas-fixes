#pragma once

// The camera takes on part of a ship's sway while you're aboard, on foot or at the wheel. In
// vanilla it stays level with the horizon and only the deck moves.
//
// Config: "gameplay:shipSway", percent (default 50, 0 turns it off): how much of the sway the
// line of sight takes on. The horizon tilts by four fifths of that.
namespace af::ship_sway {

bool Init();

}  // namespace af::ship_sway
