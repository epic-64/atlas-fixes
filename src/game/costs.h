#pragma once

// Cheaper to build: lowers what some things cost to craft (so far the smithy), on the item's class
// and on every item of it already made (the blueprints you craft from), and puts it back when
// switched off. "gameplay:cheapSmithy" (on), "gameplay:smithyCost" (percent of the game's, 30).

namespace af::costs {

bool Init();    // after ue::Resolve()
void Update();  // game thread, every tick

}  // namespace af::costs
