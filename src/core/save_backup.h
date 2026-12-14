#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Dated copies of the single player saves. The game keeps one backup of each file itself and
// replaces it when it loads, so it's no help once something that went wrong has been saved.
//
// `saved` is ShooterGame/Saved everywhere, `world` the name of a world's folder in it
// ("SavedAtlasLocal"). Nothing here may run while a world is loaded, except List().
namespace af::save_backup {

std::filesystem::path SavedFolder();  // the running game's

// The state a world's folder is in.
struct Save {
    bool there = false;
    int64_t at = 0;      // seconds since 1970
    int x = -1, y = -1;  // the region last played in, if known
};
Save ReadSave(const std::filesystem::path& worldFolder);

struct Backup {
    std::string name;    // of its folder
    bool dated = false;  // named by us, not by the player
    bool kept = false;   // never deleted by itself
    int64_t madeAt = 0;  // seconds since 1970, 0 if its name doesn't say
    uint64_t bytes = 0;
    int worlds = 0;       // how many worlds are in it
    Save save;            // of the world asked for
    bool current = false;  // that world is the same now
};
// The backups that have a save of `world`, the latest save first.
std::vector<Backup> List(const std::filesystem::path& saved, const std::string& world);

enum class Made { New, Already, NoSaves, Failed };  // Already: the newest one is the same
// Copies the saves, then deletes the oldest dated backups over `keep` (0: deletes none), but
// not `spare`. `name` gets the backup's.
Made Make(const std::filesystem::path& saved, int keep, std::string* name = nullptr, const std::string& spare = {});

// Puts a world back as it was in a backup; what's there now is backed up first. If that or
// anything else fails, the world stays as it is.
bool Restore(const std::filesystem::path& saved, const std::string& name, const std::string& world, int keep);

bool SetKept(const std::filesystem::path& saved, const std::string& name, bool kept);
bool Delete(const std::filesystem::path& saved, const std::string& name);

int Keep();  // "saves:keepBackups", 10 unless set; 0 turns the backup at startup off

// Call first thing at startup, before the game opens the saves: backs them up, after tidying up
// what a restore that was cut short left behind.
void AtStartup();
void Recover(const std::filesystem::path& saved);

}  // namespace af::save_backup
