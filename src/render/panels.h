#pragma once

namespace af::state {
struct Snapshot;
}

namespace af::panels {

// Draws the Insert overlay's windows (only called while the overlay is open).
void Draw(const state::Snapshot& s);

}  // namespace af::panels
