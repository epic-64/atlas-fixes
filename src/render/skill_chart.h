#pragma once

// How all the skills together become one star chart, with a star for each card of the trees:
// the discipline that opens the others (Survivalism) on a circle in the middle, the rest
// fanned out around it, each next to the skill that opens it, growing outwards from what's needed first.

#include <vector>

#include "game/state.h"
#include "render/skill_tree.h"

namespace af::skill_chart {

// Positions are relative to the middle, and stars stay within this ellipse. These are
// pixels at 1080p with the whole chart on screen.
inline constexpr float kRadiusX = 890, kRadiusY = 455;
inline constexpr float kRing = 155;  // the circle in the middle

struct Point {
    float x = 0, y = 0;
};

// A card of the trees: all ranks of a skill.
struct Star {
    skill_tree::Card card;
    int discipline = 0;
    Point at;
    bool middle = false;  // in the middle discipline
};

struct Link {
    int from, to;  // stars
    int skill;     // the one of `to` that needs something of `from`
    bool opens;    // from the skill that opens a discipline to that one's first skills
    bool round = false;  // follows the circle in the middle
};

struct Label {
    int discipline;
    Point at;
};

struct Chart {
    std::vector<Star> stars;
    std::vector<int> starOf;  // per skill, -1 if its discipline isn't shown
    std::vector<Link> links;
    std::vector<Label> labels;
};

Chart Build(const skill_tree::List& list, const std::vector<state::Discipline>& disciplines);

}  // namespace af::skill_chart
