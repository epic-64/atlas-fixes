#pragma once

// The game's hub (the screen with the Inventory / Skills / Company / ... tabs): reads which
// tab is up into the snapshot, hides the game's tab bar while ours replaces it, and switches
// tabs or closes the hub through the hub's own calls.

#include <vector>

#include "game/state.h"

namespace af::hub {

bool Init();  // resolve offsets and functions; after ue::Resolve()

// Game thread: fills the snapshot's hub state, and hides the game's tab bar while ours
// replaces it (and shows it again when ours is switched off).
void Read(state::Hub& out);

// Game thread: the game's widget for a tab's page (a UPrimalSubMenuUI), or null unless the hub
// is open on that tab.
void* OpenPage(state::HubTab tab);

// Game thread: the hub is still showing, also while its closing animation plays.
bool OnScreen();

// Any thread: switch the hub to a tab (EHubSubMenu, 0..6), or close it. Run on the game
// thread by Update().
void ShowTab(int tab);
void Close();
void Update();

}  // namespace af::hub
