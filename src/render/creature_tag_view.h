#pragma once

// Draws the tag over a crew member's or tame's head (game/creature_tag): name, health bar, what
// they're doing, and a warning in amber when something's wrong.

#include "game/creature_tag.h"

namespace af::creature_tag_view {

// `tag` in its own viewport pixels; drawn scaled to the ImGui display.
void Draw(const creature_tag::Tag& tag);

}  // namespace af::creature_tag_view
