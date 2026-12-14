#pragma once

// Where the two places of ship_spots.cpp are, apart from the game so it can be checked on its own.
//
// A hull's mesh (SM_*_Hull_Ribbing) has no bowsprit, rudder or the like: along x it ends at the
// stern rail and at the stem, on every size of ship. Its middle line is y = 0.

#include <algorithm>
#include <cmath>

#include "game/rigging_math.h"

namespace af::ship_spots {

using rigging::Transform;
using sway::Vec;

enum class Spot { None, Stern, Bow };

struct Hull {
    Transform world;      // the mesh component's ComponentToWorld
    Vec middle, extent;   // the mesh's bounds

    bool Plausible() const {
        const float length = Length();
        return std::isfinite(length + middle.x + world.t.x + world.t.y + world.t.z) && length > 200 && length < 20000;
    }
    float Length() const { return 2 * extent.x * std::fabs(world.s.x); }  // cm
    // From the rail's end to the middle of the body. Less on a raft, or the two would meet.
    float Reach() const { return std::min(350.0f, 0.3f * Length()); }
};

// The place someone is at: near that end of the ship, and looking out over it, down towards the
// water. Heights don't matter: the decks of big ships end at different ones.
inline Spot SpotAt(const Hull& hull, Vec body, Vec look) {
    const Vec up = rigging::Normal(rigging::Rotate(hull.world.q, {0, 0, 1}));
    const float down = sway::Dot(look, up);
    if (down > -0.05f) return Spot::None;
    const Vec ahead = rigging::Normal(look - up * down);
    for (Spot spot : {Spot::Stern, Spot::Bow}) {
        const float end = hull.middle.x + (spot == Spot::Bow ? hull.extent.x : -hull.extent.x);
        Vec to = rigging::Apply(hull.world, {end, 0, 0}) - body;
        to = to - up * sway::Dot(to, up);
        const float away = sway::Length(to);
        if (away > hull.Reach()) continue;
        // Right at the end, or past it, which way it lies says nothing: out from the ship does.
        const Vec out = rigging::Normal(rigging::Rotate(hull.world.q, {spot == Spot::Bow ? 1.0f : -1.0f, 0, 0}));
        const Vec way = rigging::Normal(to + out * 100);
        if (sway::Dot(ahead, way) > 0.75f) return spot;
    }
    return Spot::None;
}

}  // namespace af::ship_spots
