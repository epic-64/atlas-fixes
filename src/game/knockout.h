#pragma once

#include <cstdint>

// What the party (party.cpp) needs to let a sailor be knocked out instead of killed: the body.
// The game's own unconsciousness isn't used, as it's part of taming and changes who controls them.
namespace af::knockout {

// `refuse` is asked on every death of a tamed or wild creature or crew member: true, and they
// don't die. It must not do more than remember it. False if the game can't be hooked.
bool Init(bool (*refuse)(void* character));

struct Body {
    void* montage = nullptr;
    bool held = false;  // kept where they lie, by the mod
};

// Game thread. Fall and lie there: every tick until Rise.
void Lie(void* character, Body& body);
void Rise(void* character, Body& body);

// Health (and food, if it's lower) to a share of the most it can be, at least.
void Heal(void* character, float health, float food);

}  // namespace af::knockout
