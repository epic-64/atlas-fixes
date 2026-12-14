#pragma once

// Writes the game's fatal errors, crashes and forced exits to our log, with call stacks. The game
// has its own crash files, but not for every way it goes down.
namespace af::crash_log {

bool Init();

}  // namespace af::crash_log
