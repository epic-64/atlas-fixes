# Atlas screen

Our own world map, in place of the game's page on the hub's Atlas tab (`src/render/atlas_screen.cpp`, the game side in `src/game/atlas.cpp`). Switch it off under Insert > Inventory > "Our atlas".

- **Sea chart:** the wheel zooms from the whole world down to one island, dragging moves, and the small map at the top right jumps. The pictures are the game's own (`ServerGrid/*.jpg`), read on a thread of their own at the size needed (`src/render/map_tiles.cpp`); regions, discovery zones and trade winds come from `ServerGrid.json` (`src/game/world_map.cpp`). Where you haven't been is dimmed.
- **On it:** you, your ships and beds, your markers, treasure from the maps you carry, places to discover (a name once you've found something there, "Not discovered" before) and trade winds. Buttons on the left switch each on or off.
- **Course:** click anything for where it is, how far and the heading, and **Set course** to draw the way there. It follows a ship that moves, and lasts until cleared or the game is closed.
- **Markers:** right-click the map for a new one; click one to remove it. They're the game's own markers (`UPrimalLocalProfile::AddMapMarker`).
- **Logbook** (a button at the bottom): everything you have, nearest first, with distance and direction. Click one to go there.
- **Search:** your things, places you've discovered, and regions ("C8").
- If your region isn't on the world map, or `ServerGrid.json` can't be read, the game's page stays. The same goes for respawning and fast travel.
