#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "talk/spatial.h"

// Talking to the crew: the player speaks (while a key is held) or types, Claude plays the crew and
// gives their orders through tools, ElevenLabs lends them voices. Runs on a thread of its own.
// Knows nothing of the game: that tells it who's there and carries the orders out (game/crew.h).
namespace af::talk {

struct Sailor {
    int id = 0;  // stays the same as long as the game runs
    std::string name;
    bool female = false;
    int level = 0;
    std::string doing;   // "following the captain", "at the Handling Sail"
    std::string stance;  // "defends", "attacks on sight"...
    float distance = 0;  // m
    std::string gear;    // "wears and holds: Cloth Shirt, Spear; carries: 3 Stone"
};

struct Scene {
    bool ready = false;         // in a world where the crew can be talked to
    std::string where;          // "aboard the ..., with 2 manned sails", "ashore"
    std::string captain;        // how the player is doing
    int facing = 0;             // id of the sailor the player looks at, 0 if none
    std::string target;         // what else the player looks at, e.g. "Wolf, 20 m away"
    std::vector<Sailor> crew;   // within earshot, nearest first
    std::string progress;       // how far the captain has come and what's ahead, for advice
    struct Concern {
        std::string key;   // stays the same while it lasts: "captain:cold", "3:pay"
        std::string text;  // "The captain is freezing"
    };
    std::vector<Concern> concerns;  // what a sailor may bring up unasked; empty: they don't
    std::string containers;         // numbered, one per line: "4: Campfire, 3 m away, not burning, holds ..."
    std::string bag;                // what the captain carries: "40 Wood, 12 Raw Meat, ..."
    std::string away;               // sailors off on an errand, out of earshot
    std::string stations;           // numbered, one per line: "7: Handling Sail, 4 m away, manned by Mary"
};

struct Order {
    std::string what;      // one of the tool's orders (see talk.cpp), "open_sails", "close_sails", "gather" or "use_container"
    std::vector<int> who;  // sailors; empty for the sails
    std::string gather;    // gather: what to bring back; craft: what to make; fetch_ship: the ship's name; in the captain's words ("wood", "spear")
    int container = 0;     // use_container, man_station: its number from the scene
    struct Move {
        std::string item;  // as the captain or the scene names it
        int amount = 0;    // 0: all of it
    };
    std::vector<Move> put, take;  // use_container: from the captain's bag into it, and back
    std::string fire;             // use_container: "light", "put_out" or "" to leave it
    int amount = 0;               // craft: how many
    bool forSelf = false;         // craft: the sailor keeps what they make
    bool thenMake = false;        // get_supplies: `gather` is made once there's all it takes; `put` is what else to get
    std::vector<std::string> items;  // equip: what to put on or take in hand; hand_over: what to take off or give
    bool everything = false;         // hand_over: all they wear, hold and carry
    bool toCaptain = false;          // hand_over: into the captain's bag, not only off them
};
struct Outcome {
    bool ok = false;
    std::string text;  // for the crew to know
    bool more = false; // it made something the next step needs (a campfire): Claude goes on with the order
};

// Carries an order out and waits for that; called on the talk thread.
using Command = std::function<Outcome(const Order&)>;

// The addresses are the services' own unless a test gives others.
void Start(Command command, std::string claudeAddress = {}, std::string voicesAddress = {});
void SetScene(Scene scene);
// Where the sailors are right now, by id: their voices come from there. Every frame; those left
// out stay where they were last.
void SetPlaces(const std::map<int, Place>& places);
Scene CurrentScene();

// What's missing before it can be used ("" if nothing is). Cheap enough for every frame.
std::string Missing();

void StartListening();
void StopListening(bool send);  // send: what was said goes to the crew
void Say(std::string text);     // typed
// Something just happened that the crew react to at once, e.g. a fight won. Any thread.
void Happened(std::string what);

enum class Phase { Idle, Listening, Understanding, Thinking, Speaking };
struct Line {
    std::string speaker;  // empty: the player
    std::string text;
    double at = 0;  // seconds, by Now()
};
struct View {
    Phase phase = Phase::Idle;
    float level = 0;          // of the microphone
    std::vector<Line> lines;  // the latest ones
    std::string problem;      // how the last thing went wrong
    double problemAt = 0;
    double dollars = 0;       // Claude, since the game started
    long long spoken = 0;     // characters, and
    double listened = 0;      // seconds, for ElevenLabs
};
View Look();
double Now();

}  // namespace af::talk
