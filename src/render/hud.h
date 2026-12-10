#pragma once

namespace af::state {
struct Snapshot;
}

namespace af::hud {

// Draws our replacement HUD into ImGui's background draw list. Called every frame,
// whether or not the overlay window is open.
void Draw(const state::Snapshot& s);

}  // namespace af::hud
