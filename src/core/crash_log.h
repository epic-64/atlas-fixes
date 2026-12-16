#pragma once

// Writes the game's fatal errors, crashes and forced exits to our log, with call stacks. The game
// has its own crash files, but not for every way it goes down.
namespace af::crash_log {

bool Init();

// The game thread finished a tick. When it hasn't for 2 seconds, a watchdog writes where it is
// stuck (its stack, with names), a few times while it lasts: a freeze, found.
void Beat();

}  // namespace af::crash_log
