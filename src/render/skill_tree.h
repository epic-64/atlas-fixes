#pragma once

// How a discipline's skills become a tree, which the star chart bends around its middle: the
// ranks of a skill merged into one card, and the cards placed in columns (what needs what)
// and rows.

#include <functional>
#include <string>
#include <vector>

#include "game/state.h"

namespace af::skill_tree {

using List = std::vector<state::Skill>;

struct Edge {
    int from, to;  // cards
    int skill;     // the skill of `to` that needs something of `from`
};

struct Card {
    std::vector<int> ranks;  // skills, lowest first
    std::string name;        // without the rank word, if there are several on it
    int column = 0;
    float row = 0;
};

struct Tree {
    std::vector<Card> cards;
    std::vector<Edge> edges;
    int columns = 0;
    float rows = 0;
};

// The longest way to each of `count` nodes from one without parents. `eachParent` gets a node
// and a function to call with each of its parents. A loop in the data (some mod's) ends
// instead of recursing forever.
std::vector<int> Depths(int count, const std::function<void(int, const std::function<void(int)>&)>& eachParent);

Tree Build(const List& list, int discipline);

// Everything to learn for a skill, in order, itself last: the skills it needs and, if its
// discipline is still closed, the one that opens it. Empty if it's learned.
std::vector<int> PathTo(const List& list, const std::vector<state::Discipline>& disciplines, int skill);

}  // namespace af::skill_tree
