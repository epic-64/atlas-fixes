#pragma once

// The rules of a single player world: every setting of the game's host menu (UUI_HostSession),
// with a name and an explanation of our own. The names of the menu's fields, the ranges and the
// defaults are the game's (from its RefreshSettings and ResetSettings).

#include <string>
#include <vector>

namespace af::rules {

enum class Category : int {
    Essentials,  // a pick of the others; no rule has this one itself
    Combat, Survival, DayNight, Gathering, Creatures, Breeding, Stats, Building, Online, Display,
    Count
};
const char* CategoryName(Category c);

enum class Kind : int { Number, Whole, Switch };  // a slider and a box, a box for whole numbers, a checkbox
enum class Unit : int { X, Count, Seconds, Clock };

struct Rule {
    Category category;
    Kind kind;
    const char* name;
    const char* help;    // one line, may be empty
    const char* field;   // of UUI_HostSession: the text box, or the checkbox
    const char* slider;  // ... and its slider, or null
    float low, high;     // the slider's ends; the box takes more
    float standard;      // the game's default; a switch is 0 or 1
    Unit unit;
    bool essential;
    const char* group;  // heading within its category, or null
};

const std::vector<Rule>& All();

bool Changed(const Rule& r, float value);
std::string Format(const Rule& r, float value);  // as shown in its box: "1.5", "180 s", "06:30"
bool Parse(const Rule& r, const std::string& text, float& value);
std::string GameText(const Rule& r, float value);  // as the game writes it

}  // namespace af::rules
