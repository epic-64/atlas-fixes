#pragma once

namespace af::state {
struct Snapshot;
}

namespace af::hud {

enum class Layout {
    Classic,    // vitals stacked at the bottom centre, vitamins in their own card
    SingleRow,  // everything about you in one capsule along the bottom centre
};
void SetLayout(Layout layout);

// Draws our replacement HUD into ImGui's background draw list. Called every frame,
// whether or not the overlay window is open.
void Draw(const state::Snapshot& s);

}  // namespace af::hud
