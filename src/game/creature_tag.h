#pragma once

// The tag over a crew member's or tame's head when you look at them: name, health, what they're
// doing and, only when something's wrong, a warning. It replaces the game's purple info box,
// the floating name over them and the crew's wages line. Drawn by render/creature_tag_view.

#include <cstdint>
#include <string>

namespace af::creature_tag {

enum class Warning : uint8_t { None, Unpaid, Hurt, Hungry };

struct Tag {
    bool valid = false;
    std::string name;
    std::string doing;      // "Following you · fights your target"
    std::string warning;    // "Hungry", or empty
    Warning warningKind = Warning::None;
    float health = -1;      // share, -1 unknown
    float x = 0, y = 0;     // the head, in viewport pixels
    float viewW = 0, viewH = 0;
    uint64_t timeMs = 0;    // GetTickCount64 when it was made
};

bool Init();  // after hooks::Init(), with the PDB loaded

// The game asks for its info box over `dino` (it does every frame you look at one). True: it's
// ours, the tag is made and the box isn't wanted. Game thread.
bool Claim(void* dino);

// A tag is up (game thread): the crew's wages line under it is dropped (canvas_text).
bool Showing();

// The tag for this frame, if you're looking at one (safe from any thread).
Tag Latest();

}  // namespace af::creature_tag
