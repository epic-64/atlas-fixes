#pragma once

// What ATLAS's world looks like, which never changes while playing: its regions, the places to
// discover and the trade winds, read from the game's own ServerGrid.json. The pictures beside
// it (ServerGrid/CellImg_x-y.jpg, MapImg.jpg) are drawn by render/map_tiles.h.
//
// Positions everywhere on our map are in regions from the world's top left corner: x 1.5, y 7.5
// is the middle of region B8. A region is 14 km wide.

#include <memory>
#include <string>
#include <vector>

namespace af::world_map {

struct Point {
    float x = 0, y = 0;
};

struct Region {
    int x = 0, y = 0;
    std::string id;    // "B8"
    std::string name;  // "Freeport", or its climate: "Western Tropical"
};

// One or more discovery zones at the same spot: an island, or a ruin with several things in it.
struct Place {
    std::string name;        // of the biggest zone
    std::vector<int> zones;  // ids, as in the player's list of discoveries
    Point at;
    float size = 0;  // across, in regions
};

struct Wind {
    std::vector<Point> path;
    float width = 0;
};

struct World {
    int columns = 0, rows = 0;
    float regionMetres = 0;
    std::vector<Region> regions;  // row by row, columns * rows of them
    std::vector<Place> places;
    std::vector<Wind> winds;
    std::wstring pictures;  // the folder with the map's pictures, ends with a backslash

    const Region* At(Point p) const;  // null outside the world
};

// `folder`: ShooterGame, where ServerGrid.json is. Null if it can't be used. Takes a moment (5 MB).
std::shared_ptr<const World> Load(const std::wstring& folder);

// Loads it on a thread of its own; Get() is null until that's done. Any thread.
void Start(const std::wstring& folder);
std::shared_ptr<const World> Get();

}  // namespace af::world_map
