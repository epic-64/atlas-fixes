#pragma once

#include <string>
#include <string_view>

// API keys, from %LOCALAPPDATA%\atlas-fixes\keys.txt ("NAME=key" lines): not in the settings file
// or the game folder, which people share. Never log them. Thread-safe.
namespace af::secrets {

// The key in the file, or else the environment variable of that name. Empty if there's neither.
// The file is read again once it has changed, so keys can be added while the game runs.
std::string Get(std::string_view name);

// Where the file is, for telling the player.
std::string FileName();

}  // namespace af::secrets
