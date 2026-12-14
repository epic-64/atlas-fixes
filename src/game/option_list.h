#pragma once

// The game's options (its options menu, UUI_OptionsMenu) and our own, with names and
// explanations of our own. The names of the menu's fields, the ranges and the defaults are the
// game's (from its LoadSettings, SaveSettings and Set...ToDefaults).
//
// Left out, because the game's menu shows them but never saves them: effects and water quality,
// high quality materials and sub surface scattering. The buttons for VR headsets are too.

#include <string>
#include <vector>

namespace af::options {

enum class Category : int { Display, Graphics, Sound, Mouse, Keys, Gamepad, Camera, Hud, Chat, Mod, Count };
const char* CategoryName(Category c);

enum class Kind : int {
    Switch,
    Slider,
    Choice,  // one from a list; its value is the place in it
    Action,  // a button
};

// What keeps the value.
enum class Store : int {
    Widget,    // a check box, slider or list of the game's menu
    Inverted,  // a check box that's ticked when ours is off
    OnOff,     // a list with "On" and "Off", in that order
    Box,       // a text box with a number
    Setting,   // of atlas-fixes.ini: `field` is its key
};

enum class Unit : int {
    Percent,
    Share,  // 0..1, shown in percent
    X,
    Count,
};

struct Option {
    Category category;
    Kind kind;
    Store store;
    const char* name;
    const char* help;
    const char* field;         // of UUI_OptionsMenu, or the key in atlas-fixes.ini
    float low, high;           // a slider's ends
    float standard;            // the default; NaN if there's none worth going back to
    Unit unit;
    const char* group;         // heading within its category, or null
    const char* choices;       // our names for the game's, "Low|Medium", or null for its own
    bool preset = false;       // one of those the overall quality sets
    float least = -1;          // the lowest to offer, if that's not `low`
    const char* label = nullptr;  // an action's button
};

const std::vector<Option>& All();
int Find(const char* field);  // -1 if there's none

bool Changed(const Option& o, float value);
std::string Format(const Option& o, float value);

// What a key can be set for. The names of the widgets are the game's.
enum class KeyGroup : int { Move, Fight, Items, Screens, Camera, Talk, Crew, Ship, Orders, Feats, Submarine, Count };
const char* KeyGroupName(KeyGroup g);
struct KeyUse {
    KeyGroup group;
    const char* widget;
    const char* name;
};
const std::vector<KeyUse>& KeyUses();
std::string KeyName(const std::string& gameName);  // "SpaceBar" -> "Space"; "" if it's none

// The gamepad page's texts have pictures of buttons in them; this puts their names instead.
std::string PlainGamepadText(const std::string& text);

}  // namespace af::options
