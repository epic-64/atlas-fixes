#pragma once

// Cheaper to build: lowers what some things cost to craft (the smithy; the sloop, schooner,
// brigantine and galleon, not the ramshackle sloop; the pieces buildings are made of: walls,
// ceilings, floors, roofs, pillars, doors, gates, stairs and the like), on the item's class and on every item of it
// already made (the blueprints you craft from), and puts it back when switched off.
// "gameplay:cheapSmithy" (on), "gameplay:smithyCost" (percent of the game's, 30);
// "gameplay:cheapShips" (on), "gameplay:shipCost" (30);
// "gameplay:cheapBuilding" (on), "gameplay:buildingCost" (30).

namespace af::costs {

bool Init();    // after ue::Resolve()
void Update();  // game thread, every tick

}  // namespace af::costs
