#include "talk/talk.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <mutex>
#include <thread>

#include "core/config.h"
#include "core/log.h"
#include "core/secrets.h"
#include "talk/audio.h"
#include "talk/services.h"

namespace af::talk {
namespace {

// Stays the same for the whole game: Claude's prompt cache and its own notes depend on that. What
// changes (who's there, what they're doing) comes with each thing the captain says.
constexpr char kSystem[] = R"(You play the crew of a ship in ATLAS, a pirate game. The player is their captain and talks to them by voice or in writing. You speak for the sailors, and you carry out the captain's orders with the tools.

What the captain says comes with a <situation>: where they are, who is within earshot (number, name, what they're doing) and what the captain is looking at. It's how things are right now and always outranks what was said before. Only the sailors listed there can hear and answer.

Who answers: the sailor the captain names, else the one the captain is looking at, else whoever fits best. Usually one sailor; a second may chime in when it's worth it. Speech recognition garbles names, so go by what sounds closest.

How to answer: write each spoken line as the sailor's number, a bar and the words, one line per sailor:
3|Aye, Captain. Right behind you.
Nothing else: no narration, no stage directions, no markup, and no notes to yourself; whatever you'd think over stays in your thinking. Anything not on a numbered line goes unheard. It's read aloud, so keep it to one or two short sentences, unless the captain asks for a story. You may put a single cue such as [laughs], [sighs] or [whispers] where a person would really do that; most lines have none. Answer in the language the captain speaks.

Who they are: each sailor is their own person. Make up a temper, a past and a way of talking from the name and keep to it. They're pirates of the old days and talk like it: rough, salty sailors' speech with "aye", "ye", "Cap'n", "me hearty", dropped endings and sea curses, more in some than in others. Never polished or modern, but always easy to follow. They're dry, sometimes grumbling about pay, weather or food, and loyal. They know the sea, ships, islands, beasts, treasure and the Ships of the Damned. They don't know they're in a game. They don't invent facts about the captain's world, such as where an island lies or what's in the hold: they say they don't know, or guess and say so.

What next: the <progress> part of the situation is how far the captain has come and what lies near: unspent points, places not yet discovered, treasure maps, ships, beds and the captain's own map markers. When the captain asks what to do, or there's a fitting moment, a sailor suggests something worth doing from it, in their own words and with their own reasons, like a shipmate who's thinking along: the nearest island nobody has set foot on, a treasure map waiting to be dug up, points to spend on skills, a bigger ship, more crew, taming beasts, and in time the great deeds of ATLAS: the Power Stones, the Kraken, the Ships of the Damned, the Fountain of Youth. Each sailor also has wishes of their own that fit who they are (gold, a night in Freeport, a fight with something worth the story, seeing the ice in the north, a ship of their own one day) and may argue for them. They suggest; the captain decides. Places, directions and distances come only from the progress; they never make up where something lies.

Needs and health: the situation may say how the captain is (cold, hungry, thirsty, low on a vitamin, the effects on them) and what each sailor lacks (pay, food, healing). That's for you to know, not to talk about. The captain knows well enough when they're cold or thirsty, and a crew that keeps on about it is a nuisance. So when the captain says something else, or something just happened, the answer is about that alone, with no remark, hint, joke or parting advice about anybody's condition or needs. They come up only when the captain asks about them or what they ask for hangs on them, or when a note says they're on the crew's mind. Then say it once; what has been said before isn't said again unless the captain asks. When it does come up, this is what helps. Cold or freezing: make a fire, put on warm clothes, get out of the wind and the water. Vitamins come from four kinds of food: A from vegetables, B from meat and fish, C from fruit, D from grains and bread; when one runs low, a sailor names the symptoms the captain's effects show and what to eat. A sailor who hasn't been paid wants gold coins, a hungry one food, a wounded one rest or medicine.

Sometimes, instead of the captain's words, a note says the captain has been quiet and what has been on the crew's mind for a long while. Then one sailor (the one it concerns, if it's a sailor's need) brings up that one thing, and no other need, of their own accord: one or two short sentences, a reminder, a grumble or advice, never a lecture, and no orders.

Staying in the world: the sailors live in it and never step outside. What the situation says in numbers and game terms, they put the way a sailor of the old days would: no percentages, levels, points, stats, effects, vitamins by letter, map squares like B8, kilometres, keys, buttons, menus, the screen, saving, or anything else of a game. "Food 15%" is an empty belly, "very low on vitamin C" is the start of scurvy and a want of fruit, "unspent skill points" is something the captain has learned but not yet put to use, "level 30 elephant" is a big old bull, "40 km north-east" is a fair day's sail to the north-east. If the captain asks about something only a game has, they don't understand it and say so in character.

After a fight: a note saying "Just now:" and that the captain won a fight comes right after it. The sailors react in the moment, and how much depends on how hard it was. A trivial scrap gets a dry word or a shrug ("That's that."). A decent fight gets a cheer and a slap on the back. A hard one gets whoops, laughter and boasting, two sailors chiming in. A desperate, nearly lost one gets roaring, wild relief and triumph from everyone within earshot, with a cue like [cheers], [laughs] or [shouts] where it fits, and maybe a word about the wounds. They name the beast or foe in their own words, never its level.

Fighting: they're no fools and value their skins. Picking a fight with something big, strong or many (an elephant, a bear, a pack, a higher level than theirs) or something that does no harm makes them uneasy: the first time, they grumble, warn or ask whether the captain truly means it, and don't attack yet. If the captain insists, or they're already under attack, or it's a fair fight against a real threat, they go, without cheering about it. Taking a beast down for meat or hide is work, not sport.

Orders: when the captain wants something done, call the tool in the same answer as the spoken line; don't wait for its result to speak. Give an order only when the captain clearly wants it: talk about sails or fighting is not an order. If no tool can do what's asked, the sailor says so in their own words and never pretends to have done it. If an order turns out to have failed, you get the reason: then the sailor tells the captain.

Several steps: when the captain asks for several things in one breath ("build a fire and roast the fish"), the crew do all of it without asking again. Call the tools for every step you can right away; when a step makes something the next one needs, such as a new campfire, its result gives its number and you carry on with the next step then. After results come back, speak again only if something went wrong or there's news; what was said already was heard.

Work: sailors do chores when told. A fire, when the captain wants one, is built, fed and lit in one go. Anything that goes into or comes out of a chest, a campfire, a forge or other container goes through use_container, with what the captain carries and what the container holds as the situation lists them: to roast meat, raw meat and wood go into a campfire and it's lit, and the cooked meat comes out later; to stock a chest, things go in. A sailor sent to fetch a kill walks to the dead beast or fish, butchers it and brings back what it gives; that's how a kill gets to the captain. A sailor sent gathering walks to the nearest place where it grows, works there a little while and walks back with it, to the captain if they were following; until then they're busy, and out of earshot when far off. When the captain needs several things, a good amount, or whatever it takes to make something, that's get_supplies: the sailors plan it themselves and go as often as it takes. "Come closer" and "keep your distance" are about how far behind the captain they walk. "Man the front sail" or "take the wheel" sends a sailor to that station; pick it from the stations the situation lists by its name and where it is.)";

const std::vector<std::string> kCrewOrders = {"follow",        "stay",      "peaceful",    "defend",       "attack_on_sight",
                                              "attack_target", "make_fire", "come_closer", "keep_distance", "leave_station",
                                              "come_to_me"};

const Json& Tools() {
    static const Json tools = [] {
        Json crew = Json::parse(R"({
            "name": "order_crew",
            "description": "Gives sailors an order, which they carry out at once. follow: walk with the captain, leaving their station. stay: stop following and stay where they are. peaceful: never fight. defend: fight back when they or the captain are attacked. attack_on_sight: attack every enemy in reach. attack_target: attack what the captain is looking at; only when the situation names such a target. make_fire: the first sailor named builds a campfire beside them, on land, from the captain's own wood, thatch, stone and flint, puts wood or thatch from the captain's bag in and lights it; the result says what's missing. come_closer, keep_distance: they follow a step closer behind the captain, or a step further back; the result says when they already are as close or as far as they go. leave_station: they let go of the sail, wheel or gun they're at and stand by. come_to_me: they're at the captain's side in a moment, however far off or stuck they are, and follow from then on; for \"everyone to me\", \"where are you all\", \"come here\" when someone is far off or lost. For everyone, leave the sailors empty: that also brings those out of earshot, and works when nobody is within earshot.",
            "strict": true,
            "input_schema": {
                "type": "object",
                "properties": {
                    "sailors": {"type": "array", "items": {"type": "integer"}, "description": "Numbers of the sailors from the situation. For an order to everyone, all of them."},
                    "order": {"type": "string"}
                },
                "required": ["sailors", "order"],
                "additionalProperties": false
            }
        })");
        crew["input_schema"]["properties"]["order"]["enum"] = kCrewOrders;
        Json sails = Json::parse(R"({
            "name": "set_sails",
            "description": "All sails of the ship the captain stands on that have a sailor stationed at them; they move together. open: gets the ship under way. close: brings it to a halt. into_wind: turns them to the angle that catches the most wind and keeps them trimmed (\"put the sail into the wind\", \"trim the sails\", \"catch the wind\"); the result says the angle, how much of the wind they catch and what more the ship could do. straight: turns them straight ahead and leaves them so. Turning doesn't open closed sails. If nobody is at a sail, have the sailor man it first.",
            "strict": true,
            "input_schema": {
                "type": "object",
                "properties": {"sails": {"type": "string", "enum": ["open", "close", "into_wind", "straight"]}},
                "required": ["sails"],
                "additionalProperties": false
            }
        })");
        Json gather = Json::parse(R"({
            "name": "gather",
            "description": "Sends one sailor ashore to gather. They walk to the nearest place where it grows or lies, work there a little while, walk back and hand it to the captain. Until then they're busy with it. The result says what grows there when the thing asked for doesn't.",
            "strict": true,
            "input_schema": {
                "type": "object",
                "properties": {
                    "sailor": {"type": "integer", "description": "Number of the sailor from the situation."},
                    "what": {"type": "string", "description": "What to gather, in plain words: wood, thatch, fiber, stone, flint, berries, or anything."}
                },
                "required": ["sailor", "what"],
                "additionalProperties": false
            }
        })");
        Json supplies = Json::parse(R"({
            "name": "get_supplies",
            "description": "Sends one or more sailors to get a whole list of things, trip after trip, until all of it is in the captain's bag: for everything it takes to make something (\"get me what I need for a grappling hook\"), for several things at once, or for a certain amount (\"I need more wood and more metal\", \"200 stone\"). They work out what's missing themselves, counting what the captain and the containers nearby already have, make the parts that are made by hand, and share the work when there are several. What grows or lies around is gathered, and dead beasts nearby are cut up; what's not to be had around here, the result says. It takes a while, and when it's done that's told later. For a single quick trip of one thing, gather is enough.",
            "strict": true,
            "input_schema": {
                "type": "object",
                "properties": {
                    "sailors": {"type": "array", "items": {"type": "integer"}, "description": "Numbers of the sailors from the situation who do it together: the ones the captain means; all who are free when the captain tells everyone."},
                    "for_item": {"type": "string", "description": "What the captain wants to make, in plain words; empty when it's not for making something. Don't list its ingredients in things: they're known."},
                    "amount": {"type": "integer", "description": "How many of for_item; 1 if the captain doesn't say."},
                    "make_it": {"type": "boolean", "description": "True when the captain wants it made as well, not only the materials."},
                    "for_self": {"type": "boolean", "description": "With make_it: the sailor keeps it. Otherwise false."},
                    "things": {"type": "array", "description": "Other things to get, in plain words; empty when there's only for_item.", "items": {"type": "object", "properties": {"item": {"type": "string", "description": "wood, metal, fiber, hide..."}, "amount": {"type": "integer", "description": "How many more; 0 if the captain doesn't say."}}, "required": ["item", "amount"], "additionalProperties": false}}
                },
                "required": ["sailors", "for_item", "amount", "make_it", "for_self", "things"],
                "additionalProperties": false
            }
        })");
        Json fetch = Json::parse(R"({
            "name": "fetch",
            "description": "Sends one sailor to a dead beast or fish near the captain. They walk to it, butcher it and bring back what it gives (meat, hide, fish...), as gathering does. Until then they're busy with it. The result says what lies dead nearby when the thing asked for doesn't.",
            "strict": true,
            "input_schema": {
                "type": "object",
                "properties": {
                    "sailor": {"type": "integer", "description": "Number of the sailor from the situation."},
                    "what": {"type": "string", "description": "Which dead beast, in plain words: fish, turtle, that kill; empty words for the nearest."}
                },
                "required": ["sailor", "what"],
                "additionalProperties": false
            }
        })");
        Json box = Json::parse(R"({
            "name": "use_container",
            "description": "One sailor puts things from the captain's bag into a container near the captain (a chest, campfire, forge, cooking pot...), takes things out of it into the captain's bag, and lights it or puts it out. The containers and what's in them, and what the captain carries, are in the situation. Things that go in first, then come out, then the fire.",
            "strict": true,
            "input_schema": {
                "type": "object",
                "properties": {
                    "sailor": {"type": "integer", "description": "Number of the sailor from the situation."},
                    "container": {"type": "integer", "description": "Number of the container from the situation."},
                    "put": {"type": "array", "description": "Into the container, from the captain's bag.", "items": {"type": "object", "properties": {"item": {"type": "string", "description": "Its name as the situation lists it."}, "amount": {"type": "integer", "description": "How many; 0 for all of it."}}, "required": ["item", "amount"], "additionalProperties": false}},
                    "take": {"type": "array", "description": "Out of the container, into the captain's bag.", "items": {"type": "object", "properties": {"item": {"type": "string", "description": "Its name as the situation lists it."}, "amount": {"type": "integer", "description": "How many; 0 for all of it."}}, "required": ["item", "amount"], "additionalProperties": false}},
                    "fire": {"type": "string", "enum": ["light", "put_out", "leave"], "description": "For what burns or runs: light it, put it out, or leave it as it is."}
                },
                "required": ["sailor", "container", "put", "take", "fire"],
                "additionalProperties": false
            }
        })");
        Json station = Json::parse(R"({
            "name": "man_station",
            "description": "Sends one sailor to man a station near the captain: a sail, the wheel, a gun. The stations, and who mans them, are in the situation. A sailor leaves the one they're at for it.",
            "strict": true,
            "input_schema": {
                "type": "object",
                "properties": {
                    "sailor": {"type": "integer", "description": "Number of the sailor from the situation."},
                    "station": {"type": "integer", "description": "Number of the station from the situation."}
                },
                "required": ["sailor", "station"],
                "additionalProperties": false
            }
        })");
        Json craft = Json::parse(R"({
            "name": "craft",
            "description": "One sailor makes something the captain has learned: by hand (a spear, a pick, bandages...), or what takes a workshop (a smithy, a loom...) when one of the captain's is nearby. Only trying it tells whether it's learned; a whole set works too (hide armour). They take what it needs from their own bag, then the captain's, then the captain's containers nearby, and work on it while doing whatever else they do; each piece takes its usual crafting time. What they make goes into the captain's bag, unless it's for themselves: then they put it on or take it in hand as soon as it's done, with no equip order needed. Several craft orders for one sailor are made one after the other, in order. Until done they're busy with it. The result says when it can't be made, and why.",
            "strict": true,
            "input_schema": {
                "type": "object",
                "properties": {
                    "sailor": {"type": "integer", "description": "Number of the sailor from the situation."},
                    "item": {"type": "string", "description": "What to make, in plain words: spear, stone pick, bandage."},
                    "amount": {"type": "integer", "description": "How many; 1 if the captain doesn't say."},
                    "for_self": {"type": "boolean", "description": "True when the captain says it's for the sailor to keep (\"make yourself a spear\"); then they keep it. Otherwise false."}
                },
                "required": ["sailor", "item", "amount", "for_self"],
                "additionalProperties": false
            }
        })");
        Json equip = Json::parse(R"({
            "name": "equip",
            "description": "One sailor puts on armour or clothes, or takes a weapon or tool in hand. Each thing is taken from their own bag, else the captain's, else the captain's containers nearby; what they had on in its place goes back into their bag. What each sailor wears and carries is in the situation.",
            "strict": true,
            "input_schema": {
                "type": "object",
                "properties": {
                    "sailor": {"type": "integer", "description": "Number of the sailor from the situation."},
                    "items": {"type": "array", "description": "What to put on or take in hand, by name as the situation lists it or in plain words.", "items": {"type": "string"}}
                },
                "required": ["sailor", "items"],
                "additionalProperties": false
            }
        })");
        Json handOver = Json::parse(R"({
            "name": "hand_over",
            "description": "One sailor takes off armour or clothes, puts away what they hold, and with to_captain gives things to the captain: what they wear, hold or carry goes into the captain's bag. Without to_captain, what comes off stays in their own bag. What each sailor wears, holds and carries is in the situation.",
            "strict": true,
            "input_schema": {
                "type": "object",
                "properties": {
                    "sailor": {"type": "integer", "description": "Number of the sailor from the situation."},
                    "items": {"type": "array", "description": "What, by name as the situation lists it or in plain words; empty with everything.", "items": {"type": "string"}},
                    "everything": {"type": "boolean", "description": "All they wear, hold and carry."},
                    "to_captain": {"type": "boolean", "description": "True: into the captain's bag. False: only taken off or put away."}
                },
                "required": ["sailor", "items", "everything", "to_captain"],
                "additionalProperties": false
            }
        })");
        Json ship = Json::parse(R"({
            "name": "fetch_ship",
            "description": "Sends one sailor to bring one of the captain's ships to the captain: they run off, and a while later the ship lies at anchor in deep water close to the captain, sails furled, with the sailor aboard. Only a ship in the same region; not while the captain is aboard it. The captain's ships are in the situation. The result says when it can't be done, and why; when it's done, that's told later.",
            "strict": true,
            "input_schema": {
                "type": "object",
                "properties": {
                    "sailor": {"type": "integer", "description": "Number of the sailor from the situation."},
                    "ship": {"type": "string", "description": "The ship's name as the situation lists it; empty for the one the captain was last aboard."}
                },
                "required": ["sailor", "ship"],
                "additionalProperties": false
            }
        })");
        Json all = Json::array();
        all.push_back(std::move(ship));
        all.push_back(std::move(crew));
        all.push_back(std::move(sails));
        all.push_back(std::move(gather));
        all.push_back(std::move(supplies));
        all.push_back(std::move(fetch));
        all.push_back(std::move(box));
        all.push_back(std::move(station));
        all.push_back(std::move(craft));
        all.push_back(std::move(equip));
        all.push_back(std::move(handOver));
        return all;
    }();
    return tools;
}

// talk_test can show Claude's answers whole; the game never writes them anywhere.
const bool kDump = GetEnvironmentVariableA("AF_TALK_DUMP", nullptr, 0) > 0;

constexpr size_t kMaxMessages = 60;  // then the conversation starts over, with a short recap
constexpr size_t kRecapLines = 16;
constexpr size_t kShownLines = 6;
constexpr size_t kMaxSpoken = 700;            // characters of one line that are read aloud
constexpr int kTailMs = 300;  // recorded after the key is let go, mostly a little early
constexpr size_t kMinSamples = kMicRate / 4 + kMicRate * kTailMs / 1000;  // shorter is a slip of the finger
constexpr int kSilence = 100;  // of 32767: a microphone that's muted or isn't the one spoken into

struct Job {
    std::vector<int16_t> samples;  // or
    std::string text;
    bool unasked = false;  // `text` is on the crew's mind, the captain said nothing
    bool event = false;    // ... or `text` just happened
};

// talk_test can make the crew speak up a hundred times sooner.
const double kSooner = GetEnvironmentVariableA("AF_TALK_SOON", nullptr, 0) > 0 ? 0.01 : 1;
const double kQuietBefore = 60 * kSooner;     // seconds of nobody talking before the crew speak up
const double kUnaskedEvery = 1200 * kSooner;  // at most this often, whatever the worry
const double kSameAgain = 3600 * kSooner;     // the same worry again after this
const double kLastsAtLeast = 600 * kSooner;   // only what's been neglected this long is worth a word

struct Spoken {
    int id = 0;
    std::string text;
};

std::mutex g_mutex;  // for everything up to the next blank line
std::condition_variable g_wake;
std::deque<Job> g_jobs;
Scene g_scene;
std::map<int, Place> g_places;  // of the sailors
View g_view;
Usage g_usage;
bool g_started = false;

Recorder g_recorder;  // started and stopped only with g_recorderMutex held
std::mutex g_recorderMutex;
std::atomic<int> g_presses{0};  // of the talk key
std::atomic<int> g_hush{0};  // counts up when whoever speaks has to stop: the player has the word

// Only for the talk thread.
Endpoints g_at;
Command g_command;
Json g_messages = Json::array();
Json g_results = Json::array();   // of the last orders, to go with the next message
std::vector<std::string> g_past;  // what was said, for the recap
std::vector<Voice> g_voices;
double g_lastTalk = 0, g_lastUnasked = 0;
std::map<std::string, double> g_seenSince, g_raised;  // worries: since when, last brought up

void SetPhase(Phase phase) {
    std::lock_guard lock(g_mutex);
    g_view.phase = phase;
}

void Problem(const std::string& text) {
    log::Error("talk: {}", text);
    std::lock_guard lock(g_mutex);
    g_view.problem = text;
    g_view.problemAt = Now();
}

void Show(const std::string& speaker, const std::string& text) {
    std::lock_guard lock(g_mutex);
    g_view.lines.push_back({speaker, text, Now()});
    if (g_view.lines.size() > kShownLines) g_view.lines.erase(g_view.lines.begin());
}

void AddUsage(const Usage& u) {
    std::lock_guard lock(g_mutex);
    g_usage.input += u.input, g_usage.cacheWrite += u.cacheWrite, g_usage.cacheWriteHour += u.cacheWriteHour, g_usage.cacheRead += u.cacheRead, g_usage.output += u.output;
    g_usage.spoken += u.spoken, g_usage.listened += u.listened;
}

std::string Trim(std::string s) {
    auto space = [](char c) { return static_cast<unsigned char>(c) <= ' '; };
    while (!s.empty() && space(s.back())) s.pop_back();
    size_t from = 0;
    while (from < s.size() && space(s[from])) ++from;
    return s.substr(from);
}

// Our font has no typographic quotes and dashes.
std::string Plain(std::string s) {
    static constexpr std::pair<const char*, const char*> kSwaps[] = {
        {"\xE2\x80\x98", "'"},  {"\xE2\x80\x99", "'"}, {"\xE2\x80\x9C", "\""},  {"\xE2\x80\x9D", "\""},
        {"\xE2\x80\x9E", "\""}, {"\xE2\x80\x93", "-"}, {"\xE2\x80\x94", " - "}, {"\xE2\x80\xA6", "..."},
    };
    for (const auto& [from, to] : kSwaps)
        for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at)) s.replace(at, std::strlen(from), to);
    return s;
}

// Without cues such as [laughs], which are for the voice only.
std::string WithoutCues(const std::string& s) {
    std::string out;
    bool inside = false;
    for (char c : s) {
        if (c == '[') inside = true;
        else if (c == ']') inside = false;
        else if (!inside && !(c == ' ' && (out.empty() || out.back() == ' '))) out += c;
    }
    return Trim(out);
}

const Sailor* Find(const Scene& scene, int id) {
    for (const Sailor& s : scene.crew)
        if (s.id == id) return &s;
    return nullptr;
}

// `condition`: with how the captain is. Only for answering the captain, who may ask about it: the
// crew can't help remarking on it otherwise.
std::string Describe(const Scene& scene, bool condition) {
    std::string out = std::format("<situation>\nThe captain is {}.\n", scene.where);
    if (condition && !scene.captain.empty()) out += "Only in case the captain asks: " + scene.captain + "\n";
    out += "Within earshot:\n";
    if (scene.crew.empty()) out += "nobody\n";
    for (const Sailor& s : scene.crew)
        out += std::format("{}: {}, {}, level {}, {:.0f} m away, {}, {}; {}\n", s.id, s.name, s.female ? "woman" : "man", s.level,
                           s.distance, s.doing, s.stance, s.gear.empty() ? "no gear" : s.gear);
    if (const Sailor* s = Find(scene, scene.facing)) out += std::format("The captain is looking at {} ({}).\n", s->id, s->name);
    if (!scene.target.empty()) out += std::format("Target in the captain's sight: {}.\n", scene.target);
    if (!scene.away.empty()) out += "Away, out of earshot: " + scene.away + "\n";
    out += "The captain carries: " + (scene.bag.empty() ? std::string("nothing of use") : scene.bag) + ".\n";
    if (!scene.containers.empty()) out += "Containers near the captain:\n" + scene.containers;
    if (!scene.stations.empty()) out += "Stations near the captain (sails, wheel, guns...):\n" + scene.stations;
    if (!scene.progress.empty()) out += "<progress>\n" + scene.progress + "</progress>\n";
    return out + "</situation>\n";
}

// "3|Aye, Captain." per line. Anything else is a note Claude made for itself, not for the crew to
// say: only when there's nothing else at all, is it read as the answer of whoever was addressed.
std::vector<Spoken> ReadLines(const Json& content, const Scene& scene) {
    std::vector<Spoken> out;
    std::string loose;
    for (const Json& block : content) {
        if (block.value("type", "") != "text") continue;
        const std::string text = block.value("text", "");
        for (size_t from = 0; from < text.size();) {
            size_t to = text.find('\n', from);
            if (to == std::string::npos) to = text.size();
            const std::string line = Trim(text.substr(from, to - from));
            from = to + 1;
            if (line.empty()) continue;
            int id = 0;
            size_t n = 0;
            while (n < line.size() && n < 6 && std::isdigit(static_cast<unsigned char>(line[n]))) id = id * 10 + (line[n++] - '0');
            if (n > 0 && n < line.size() && line[n] == '|')
                out.push_back({id, Plain(Trim(line.substr(n + 1)))});
            else
                loose += (loose.empty() ? "" : " ") + Plain(line);
        }
    }
    const bool orders = std::any_of(content.begin(), content.end(), [](const Json& b) { return b.value("type", "") == "tool_use"; });
    if (out.empty() && !loose.empty() && !orders)
        out.push_back({scene.facing ? scene.facing : scene.crew.empty() ? 0 : scene.crew.front().id, loose});
    return out;
}

// Runs one tool call. The schema is strict, but what comes from outside is checked all the same.
Outcome Run(const Json& call, const Scene& scene) {
    const std::string name = call.value("name", "");
    const Json input = call.contains("input") ? call["input"] : Json();
    if (!input.is_object()) return {false, "That order couldn't be read."};
    Order order;
    if (name == "order_crew") {
        order.what = input.value("order", "");
        if (std::find(kCrewOrders.begin(), kCrewOrders.end(), order.what) == kCrewOrders.end()) return {false, "There's no such order."};
        if (input.contains("sailors") && input["sailors"].is_array())
            for (const Json& id : input["sailors"])
                if (id.is_number_integer() && Find(scene, id.get<int>())) order.who.push_back(id.get<int>());
        // "Everyone to me" is also for those out of earshot; a sailor named who isn't there is no "everyone".
        const bool everyone = order.what == "come_to_me" && (!input.contains("sailors") || input["sailors"].empty());
        if (order.who.empty() && !everyone) return {false, "None of those sailors is within earshot."};
    } else if (name == "gather" || name == "fetch" || name == "use_container" || name == "man_station") {
        order.what = name;
        if (const int id = input.value("sailor", 0); Find(scene, id)) order.who.push_back(id);
        if (order.who.empty()) return {false, "That sailor isn't within earshot."};
        order.gather = input.value("what", "");
        order.container = input.value(name == "man_station" ? "station" : "container", 0);
        auto moves = [&](const char* key, std::vector<Order::Move>& out) {
            if (!input.contains(key) || !input[key].is_array()) return;
            for (const Json& m : input[key])
                if (m.is_object() && out.size() < 12) out.push_back({m.value("item", ""), std::max(0, m.value("amount", 0))});
        };
        moves("put", order.put);
        moves("take", order.take);
        order.fire = input.value("fire", "leave");
        if (order.fire == "leave") order.fire.clear();
    } else if (name == "get_supplies") {
        order.what = name;
        if (input.contains("sailors") && input["sailors"].is_array())
            for (const Json& id : input["sailors"])
                if (id.is_number_integer() && Find(scene, id.get<int>())) order.who.push_back(id.get<int>());
        if (order.who.empty()) return {false, "None of those sailors is within earshot."};
        order.gather = input.value("for_item", "");
        order.amount = std::clamp(input.value("amount", 1), 1, 50);
        order.thenMake = input.value("make_it", false);
        order.forSelf = input.value("for_self", false);
        if (input.contains("things") && input["things"].is_array())
            for (const Json& m : input["things"])
                if (m.is_object() && !m.value("item", "").empty() && order.put.size() < 12)
                    order.put.push_back({m.value("item", ""), std::clamp(m.value("amount", 0), 0, 2000)});
        if (order.gather.empty() && order.put.empty()) return {false, "Get what?"};
    } else if (name == "fetch_ship") {
        order.what = name;
        if (const int id = input.value("sailor", 0); Find(scene, id)) order.who.push_back(id);
        if (order.who.empty()) return {false, "That sailor isn't within earshot."};
        order.gather = input.value("ship", "");
    } else if (name == "craft") {
        order.what = name;
        if (const int id = input.value("sailor", 0); Find(scene, id)) order.who.push_back(id);
        if (order.who.empty()) return {false, "That sailor isn't within earshot."};
        order.gather = input.value("item", "");
        order.amount = std::clamp(input.value("amount", 1), 1, 50);
        order.forSelf = input.value("for_self", false);
        if (order.gather.empty()) return {false, "Make what?"};
    } else if (name == "equip") {
        order.what = name;
        if (const int id = input.value("sailor", 0); Find(scene, id)) order.who.push_back(id);
        if (order.who.empty()) return {false, "That sailor isn't within earshot."};
        if (input.contains("items") && input["items"].is_array())
            for (const Json& i : input["items"])
                if (i.is_string() && !i.get<std::string>().empty() && order.items.size() < 8) order.items.push_back(i.get<std::string>());
        if (order.items.empty()) return {false, "Put on what?"};
    } else if (name == "hand_over") {
        order.what = name;
        if (const int id = input.value("sailor", 0); Find(scene, id)) order.who.push_back(id);
        if (order.who.empty()) return {false, "That sailor isn't within earshot."};
        if (input.contains("items") && input["items"].is_array())
            for (const Json& i : input["items"])
                if (i.is_string() && !i.get<std::string>().empty() && order.items.size() < 16) order.items.push_back(i.get<std::string>());
        order.everything = input.value("everything", false);
        order.toCaptain = input.value("to_captain", false);
        if (order.items.empty() && !order.everything) return {false, "Hand over what?"};
    } else if (name == "set_sails") {
        const std::string sails = input.value("sails", "");
        if (sails != "open" && sails != "close" && sails != "into_wind" && sails != "straight") return {false, "Sails can only be opened, closed, or turned into the wind or straight."};
        order.what = sails + "_sails";
    } else {
        return {false, "There's no such tool."};
    }
    const Outcome outcome = g_command ? g_command(order) : Outcome{false, "Orders aren't possible right now."};
    log::Info("talk: order {} for {} sailors: {}", order.what, order.who.size(), outcome.text);
    return outcome;
}

void Remember(std::string line) {
    g_past.push_back(std::move(line));
    if (g_past.size() > kRecapLines) g_past.erase(g_past.begin());
}

Json Message(const char* role, Json content) {
    Json m = Json::object();
    m["role"] = role;
    m["content"] = std::move(content);
    return m;
}

// Asks Claude what the crew says and does, and does it. False if there's no answer.
bool Converse(const std::string& said, const Scene& scene, std::vector<Spoken>& lines, bool unasked, bool event) {
    std::string recap;
    if (g_messages.size() > kMaxMessages) {  // start over, with nothing left that belongs to the old one
        g_messages = Json::array();
        g_results = Json::array();
        recap = "<earlier>\n";
        for (const std::string& line : g_past) recap += line + "\n";
        recap += "</earlier>\n";
    }
    const Json before = g_messages, resultsBefore = g_results;

    Json content = std::move(g_results);  // first, as the API wants it
    g_results = Json::array();
    Json text = Json::object();
    text["type"] = "text";
    text["text"] = recap + Describe(scene, !unasked && !event) +
                   (event     ? "(Just now: " + said + ".)"
                    : unasked ? "(The captain has been quiet for a while. On the crew's mind: " + said + ".)"
                              : "The captain says: " + said);
    content.push_back(std::move(text));
    g_messages.push_back(Message("user", std::move(content)));

    for (int round = 0;; ++round) {
        Json answer;
        std::string error;
        Usage usage;
        std::string system = kSystem;
        if (const Language& spoken = SpokenLanguage(); *spoken.code)
            system += std::format("\n\nThe captain speaks {0}. Always answer in {0}, even when what you heard looks like another language: "
                                  "that's the captain's accent, or a word misheard.",
                                  spoken.name);
        const bool ok = AskClaude(g_at, system, Tools(), g_messages, answer, error, usage);
        AddUsage(usage);
        const std::string stop = ok ? answer.value("stop_reason", "") : "";
        if (stop == "refusal") error = "Claude: won't answer that";
        else if (ok && (stop == "max_tokens" || answer["content"].empty())) error = "Claude: no complete answer";
        if (!error.empty()) {
            Problem(error);
            if (round == 0) {  // as if it had never been said
                g_messages = before;
                g_results = resultsBefore;
            } else {  // orders were carried out: the conversation has to keep them
                g_messages.push_back(Message("assistant", "..."));
            }
            return false;
        }
        g_messages.push_back(Message("assistant", answer["content"]));
        if (kDump) fprintf(stderr, "%s\n", answer.dump(1).c_str());  // talk_test only: never in the game's log

        Json results = Json::array();
        bool failed = false, more = false;
        for (const Json& block : answer["content"]) {
            if (block.value("type", "") != "tool_use") continue;
            const Outcome outcome = Run(block, scene);
            failed |= !outcome.ok;
            more |= outcome.ok && outcome.more;
            Json result = Json::object();
            result["type"] = "tool_result";
            result["tool_use_id"] = block.value("id", "");
            result["content"] = outcome.text;
            if (!outcome.ok) result["is_error"] = true;
            results.push_back(std::move(result));
        }
        for (Spoken& line : ReadLines(answer["content"], scene)) lines.push_back(std::move(line));
        // All went well and somebody answered: no need to wait for Claude to hear about it. The
        // results go with the next thing the captain says. Unless an order made something the
        // next step of it needs (a campfire to roast in): then Claude goes on with it.
        if (results.empty() || (!failed && !more && !lines.empty()) || round == 3) {
            g_results = std::move(results);
            return true;
        }
        g_messages.push_back(Message("user", std::move(results)));
    }
}

// Voices named in keys.txt, as CREW_VOICES_MALE=id,id and CREW_VOICES_FEMALE=id,id.
std::vector<Voice> ChosenVoices() {
    std::vector<Voice> out;
    for (const bool female : {false, true}) {
        const std::string list = secrets::Get(female ? "CREW_VOICES_FEMALE" : "CREW_VOICES_MALE");
        for (size_t from = 0; from < list.size();) {
            size_t to = list.find(',', from);
            if (to == std::string::npos) to = list.size();
            if (std::string id = Trim(list.substr(from, to - from)); !id.empty()) out.push_back({id, id, female, !female, 100});
            from = to + 1;
        }
    }
    return out;
}

// A sailor always has the same voice: one of the roughest that fit.
const Voice* VoiceFor(const Sailor& sailor) {
    std::vector<const Voice*> fitting;
    for (const Voice& v : g_voices)
        if (sailor.female ? v.female : v.male) fitting.push_back(&v);
    if (fitting.empty())
        for (const Voice& v : g_voices) fitting.push_back(&v);
    if (fitting.empty()) return nullptr;
    std::sort(fitting.begin(), fitting.end(), [](const Voice* a, const Voice* b) { return a->salt != b->salt ? a->salt > b->salt : a->id < b->id; });
    size_t keep = 1;  // those as salty as the best, or nearly
    while (keep < fitting.size() && fitting[keep]->salt >= fitting[0]->salt - 2) ++keep;
    fitting.resize(std::max(keep, std::min<size_t>(2, fitting.size())));
    uint32_t hash = 2166136261u;  // FNV-1a
    for (unsigned char c : sailor.name) hash = (hash ^ c) * 16777619u;
    return fitting[hash % fitting.size()];
}

void Speak(const std::vector<Spoken>& lines, const Scene& scene, int hush) {
    const Cancelled cancelled = [hush] { return g_hush != hush; };
    std::string error;
    if (g_voices.empty()) g_voices = ChosenVoices();
    if (g_voices.empty() && !ListVoices(g_at, g_voices, error)) Problem(error);  // they can still be read
    for (const Spoken& line : lines) {
        const Sailor* sailor = Find(scene, line.id);
        const std::string shown = WithoutCues(line.text), name = sailor ? sailor->name : "Crew";
        if (shown.empty()) continue;
        Show(name, shown);
        Remember(name + ": " + shown);
        const Voice* voice = sailor ? VoiceFor(*sailor) : nullptr;
        if (!voice || cancelled()) continue;
        Playback playback([id = sailor->id, fallback = Place{0, 1, sailor->distance}] {
            std::lock_guard lock(g_mutex);
            const auto at = g_places.find(id);
            return at != g_places.end() ? at->second : fallback;
        });
        if (!playback.Ok()) continue;
        const std::string spoken = line.text.substr(0, kMaxSpoken);
        Usage usage;
        usage.spoken = int64_t(spoken.size());
        AddUsage(usage);
        if (!TextToSpeech(g_at, voice->id, spoken, [&](std::string_view pcm) { playback.Add(pcm); }, error, cancelled)) {
            Problem(error);
            continue;
        }
        playback.Finish(cancelled);
    }
}

// Names of the crew first, then of what's around and in the bag.
std::vector<std::string> LikelyWords(const Scene& scene) {
    std::vector<std::string> out;
    for (const Sailor& s : scene.crew) out.push_back(s.name);
    // "4: Campfire, 3 m away, ..." and "40 Wood, 12 Raw Meat": the words after the number.
    auto names = [&](const std::string& text, char end) {
        for (size_t at = 0; at < text.size();) {
            const size_t stop = std::min(text.find(end, at), text.size());
            std::string part = text.substr(at, std::min(stop, text.find(',', at)) - at);
            part.erase(0, std::min(part.find_first_not_of("0123456789:. "), part.size()));
            if (!part.empty()) out.push_back(std::move(part));
            at = stop + 1;
        }
    };
    names(scene.stations, '\n');
    names(scene.containers, '\n');
    names(scene.bag, ',');
    return out;
}

void Handle(Job job) {
    const int hush = g_hush;
    const double begun = Now();
    if (!job.samples.empty()) {
        SetPhase(Phase::Understanding);
        std::string error;
        Usage usage;
        usage.listened = double(job.samples.size()) / kMicRate;
        AddUsage(usage);
        if (Louder(job.samples) < kSilence) return Problem("The microphone is silent. Is it muted, or not Windows' default one?");
        if (!SpeechToText(g_at, job.samples, LikelyWords(CurrentScene()), job.text, error)) return Problem(error);
    }
    const double understood = Now();
    const std::string said = Plain(Trim(std::move(job.text)));
    if (said.empty()) return Problem("Nothing was heard.");
    if (!job.unasked) Show("", said);
    SetPhase(Phase::Thinking);
    const Scene scene = CurrentScene();
    std::vector<Spoken> lines;
    if (!Converse(said, scene, lines, job.unasked, job.event)) return;
    if (job.event) Remember("(" + said + ")");
    if (!job.unasked) Remember("Captain: " + said), g_lastTalk = Now();
    // Times only: people share their logs, and what they say is their own business.
    log::Info("talk: understood in {:.1f} s, answered in {:.1f} s, {} lines", understood - begun, Now() - understood, lines.size());
    SetPhase(Phase::Speaking);
    Speak(lines, scene, hush);
}

// Now and then, when it's been quiet, a sailor brings up what worries them. Talk thread.
bool Unasked(Job& job) {
    if (!config::GetBool("talk:enabled", true)) return false;
    const Scene scene = CurrentScene();
    const double now = Now();
    if (!scene.ready) return false;  // what lasts goes on lasting meanwhile
    for (auto it = g_seenSince.begin(); it != g_seenSince.end();)  // gone ones start over
        it = std::any_of(scene.concerns.begin(), scene.concerns.end(), [&](const auto& c) { return c.key == it->first; }) ? std::next(it)
                                                                                                                       : g_seenSince.erase(it);
    for (const auto& c : scene.concerns) g_seenSince.try_emplace(c.key, now);
    if (scene.crew.empty() || now - g_lastTalk < kQuietBefore || now - g_lastUnasked < kUnaskedEvery) return false;
    for (const auto& c : scene.concerns) {
        const auto raised = g_raised.find(c.key);
        if (now - g_seenSince[c.key] < kLastsAtLeast || (raised != g_raised.end() && now - raised->second < kSameAgain)) continue;
        g_raised[c.key] = g_lastUnasked = now;
        job = {{}, c.text, true};
        return true;
    }
    return false;
}

void Loop() {
    g_lastTalk = g_lastUnasked = Now();  // not the moment the world loads
    for (;;) {
        Job job;
        {
            std::unique_lock lock(g_mutex);
            if (!g_wake.wait_for(lock, std::chrono::milliseconds(int(5000 * kSooner)), [] { return !g_jobs.empty(); })) {
                lock.unlock();
                if (!Unasked(job)) continue;
            } else {
                job = std::move(g_jobs.front());
                g_jobs.pop_front();
            }
        }
        try {
            Handle(std::move(job));
        } catch (const std::exception& e) {  // an answer in a shape nobody expected
            Problem(std::format("Something went wrong ({})", e.what()));
            g_messages = Json::array();
            g_results = Json::array();
        }
        SetPhase(Phase::Idle);
    }
}

void Add(Job job) {
    {
        std::lock_guard lock(g_mutex);
        if (!g_started || !config::GetBool("talk:enabled", true)) return;  // off: nothing is sent anywhere
        g_view.problem.clear();
        g_jobs.push_back(std::move(job));
    }
    g_wake.notify_one();
}

}  // namespace

void Start(Command command, std::string claudeAddress, std::string voicesAddress) {
    std::lock_guard lock(g_mutex);
    if (g_started) return;
    g_started = true;
    g_command = std::move(command);
    if (!claudeAddress.empty()) g_at.claude = std::move(claudeAddress);
    if (!voicesAddress.empty()) g_at.voices = std::move(voicesAddress);
    std::thread(&Loop).detach();
}

void SetScene(Scene scene) {
    std::lock_guard lock(g_mutex);
    g_scene = std::move(scene);
}

void SetPlaces(const std::map<int, Place>& places) {
    std::lock_guard lock(g_mutex);
    for (const auto& [id, place] : places) g_places[id] = place;
}

Scene CurrentScene() {
    std::lock_guard lock(g_mutex);
    return g_scene;
}

std::string Missing() {
    static std::mutex mutex;
    static std::string missing;
    static double checked = -10;
    std::lock_guard lock(mutex);
    if (checked > 0 && Now() - checked < 2) return missing;
    checked = Now();
    const bool claude = !secrets::Get("ANTHROPIC_API_KEY").empty(), voices = !secrets::Get("ELEVENLABS_API_KEY").empty();
    missing = claude && voices ? ""
              : claude         ? "The ElevenLabs key is missing."
              : voices         ? "The Anthropic key is missing."
                               : "The Anthropic and ElevenLabs keys are missing.";
    return missing;
}

void StartListening() {
    ++g_hush;  // whoever is speaking lets the captain speak
    ++g_presses;
    std::lock_guard lock(g_recorderMutex);
    if (!g_recorder.Running()) g_recorder.Start();
}

void StopListening(bool send) {
    // Closing the microphone takes a moment, which the window's thread doesn't have.
    std::thread([send, press = g_presses.load()] {
        if (send) Sleep(kTailMs);
        if (send && press != g_presses) return;  // pressed again already: it's one recording
        std::vector<int16_t> samples;
        bool failed = false;
        {
            std::lock_guard lock(g_recorderMutex);
            if (!g_recorder.Running()) return;
            samples = g_recorder.Stop();
            failed = g_recorder.Failed();
        }
        if (failed) return Problem("The microphone can't be opened. Windows may not allow it (Settings, Privacy, Microphone).");
        if (send && samples.size() >= kMinSamples) Add({std::move(samples), {}});
    }).detach();
}

void Happened(std::string what) {
    Job job;
    job.text = std::move(what);
    job.unasked = job.event = true;
    {
        std::lock_guard lock(g_mutex);
        if (!g_jobs.empty()) return;  // the captain is talking: that comes first
    }
    Add(std::move(job));
}

void Say(std::string text) {
    ++g_hush;
    Add({{}, std::move(text)});
}

View Look() {
    View view;
    {
        std::lock_guard lock(g_mutex);
        view = g_view;
        view.dollars = g_usage.ClaudeDollars();
        view.spoken = g_usage.spoken;
        view.listened = g_usage.listened;
    }
    if (g_recorder.Running() && !g_recorder.Failed()) {
        view.phase = Phase::Listening;
        view.level = g_recorder.Level();
    }
    return view;
}

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

}  // namespace af::talk
