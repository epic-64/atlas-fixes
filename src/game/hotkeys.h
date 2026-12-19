#pragma once

// Hotbar keys work however long they're pressed. The game uses food and the like as the key goes
// down, but weapons, tools and building pieces only as it comes up, and not at all if it was held
// for more than 0.3 s: an unhurried press did nothing.
// Config: "gameplay:hotkeys" (default on).
namespace af::hotkeys {

// Installs the hooks. Call after hooks::Init(), with the PDB loaded.
bool Init();

}  // namespace af::hotkeys
