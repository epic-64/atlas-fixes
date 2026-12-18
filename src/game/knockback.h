#pragma once

// Gentler knockback: hits shove instead of throwing. In the game any hit that pushes even a
// little upwards takes its target off the ground, where nothing slows them down, so they fly.
// Here whoever stands stays on their feet, and the push is a part of the game's:
// "combat:knockbackYou" (percent, 15) for the player, "combat:knockbackOthers" (30) for crew,
// beasts and foes. At 100 it's the game's own, flying included.
namespace af::knockback {

// Installs the hooks. Call after hooks::Init(), with the PDB loaded.
bool Init();

}  // namespace af::knockback
