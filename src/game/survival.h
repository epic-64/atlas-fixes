#pragma once

#include <string>
#include <vector>

// Gentler survival, so you don't wake up dead after being away from the keyboard:
// - hunger no longer hurts: below half full, your stamina tops out lower, down to 30% when starving
// - vitamins out of balance no longer hurt: each one too low or too high lowers your health's top,
//   down to 40% at most
// - heat and cold no longer hurt: heatstroke lowers your stamina's top, and freezing makes you take
//   more damage, 15% and more the further past it, up to 40%; they still make you thirsty and
//   hungry, as in the game. Stamina's top stays at 20% or more.
// - thirst no longer hurts: below half full, your health tops out lower, down to 50% when parched
// Health's top stays at 30% or more. "gameplay:gentleSurvival" (on).

namespace af::survival {

bool Init();    // after ue::Resolve()
void Update();  // game thread, every tick

// The share of the usual maximum the local player has now: stat 0 health, 1 stamina; 1 otherwise.
float MaxShare(int stat);

// What the conditions do to the player now, for the character screen. Game thread.
struct Effect {
    enum Kind { Hunger, Vitamin, Heat, Cold, Thirst } kind;
    std::string name, what;  // "Hungry", "Stamina tops out at 70%"
};
const std::vector<Effect>& Effects();

}  // namespace af::survival
