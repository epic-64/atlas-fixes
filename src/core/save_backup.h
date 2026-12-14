#pragma once

#include <filesystem>

// Dated copies of the single player saves. The game keeps one backup of each file itself and
// replaces it when it loads, so it's no help once something that went wrong has been saved.
namespace af::save_backup {

// Copies the saves before the game opens them: call first thing at startup. Keeps the newest
// "saves:keepBackups" copies (10; 0 turns backups off).
void AtStartup();

// What AtStartup does, for the given ShooterGame/Saved folder. True if there's a copy of the
// saves as they are now (a new one, or the newest one already was).
bool Run(const std::filesystem::path& saved, int keep);

}  // namespace af::save_backup
