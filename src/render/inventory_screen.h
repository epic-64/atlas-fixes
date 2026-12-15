#pragma once

// Our inventory screen: the player's own items, worn equipment and hotbar, drawn while the
// game's inventory screen is open on the player's own inventory (its pieces we replace are
// hidden through vanilla_hud). Actions go to the game thread through game/inventory.

namespace af::state {
struct Snapshot;
}

namespace af::inventory_screen {

// Render thread, every frame inside the ImGui frame.
void Draw(const state::Snapshot& s);

// Opens the screen's Character tab (the next time it shows). Render thread.
void ShowCharacter();
void ShowCrafting();  // likewise, its Crafting tab
void ShowStationInventory();  // likewise, a crafting station's Inventory tab
void ShowCreatureItems();     // likewise, a creature's Items tab

// For the window procedure (game thread), from what the last frame drew:
bool Active();                         // the screen is up
bool WantsMouse(float x, float y);     // a mouse event at client (x, y) is ours, not the game's
bool WantsKey(unsigned int virtualKey);  // a key event is ours (typing in search, 1-0 on an item)

}  // namespace af::inventory_screen
