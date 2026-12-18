#pragma once

#include <vector>

// Ways on foot around boulders, campfires and the like, for the crew: the game's own AI walks
// straight at where it's going and stops at whatever is in the way.
//
// A* over a grid of one-metre cells around the walker, each looked at only when the search gets
// there: where the ground is (a step of more than 90 cm is a wall), and whether anything stands
// between two cells at knee and at chest height.

namespace af::footpath {

struct Point {
    float x = 0, y = 0, z = 0;
};

bool Init();

// Game thread. From where someone stands to `to`: points on the ground, each in a straight line
// from the one before, the last `to` itself or, if it can't be reached within the search, the
// nearest place to it the search found. Empty if there's no way at all. `ignore` is the walker.
std::vector<Point> Find(void* world, const Point& from, const Point& to, void* ignore);

// Whether one can step from a place (the middle of someone standing there) to (x, y), and the ground there.
bool Stand(void* world, const Point& from, float x, float y, void* ignore, Point& ground);

// Places a few metres on from where someone is stuck, towards `to`, with ground at about their
// height and room to stand, the nearest first: for getting past what there's no way round.
std::vector<Point> Past(void* world, const Point& from, const Point& to, void* ignore);

// Whether nothing stands between two places at knee and chest height (on the ground, both).
bool Clear(void* world, const Point& a, const Point& b, void* ignore);

}  // namespace af::footpath
