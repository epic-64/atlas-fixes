#pragma once

// Keeps the game from crashing when it saves the world behind a loading screen, as it does on
// "exit to main menu".
namespace af::save_guard {

bool Init();

}  // namespace af::save_guard
