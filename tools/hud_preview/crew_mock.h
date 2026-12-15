#pragma once

// Mock-ups of the crew member's HUD panel and page, to choose from (not the real thing yet).
//
//   crew-hud-a, crew-hud-b        looking at Mary: a card under the crosshair / a tag over her head
//   cow-hud-a, cow-hud-b          the same for a tame that's hungry
//   crew-page-a, crew-page-b      her page: one page with everything / a page about her, items on a tab

#include <map>
#include <string>

#include "game/state.h"

namespace af::preview {

void LoadCrew(const std::string& scenario, state::Snapshot& out, std::map<const void*, std::string>& icons);
void DrawCrew(const std::string& scenario);

}  // namespace af::preview
