#pragma once

// The game's single player menu (UUI_HostSession): reads its worlds, rules and mods into the
// snapshot and works it through its own widgets and calls, while our start screen covers it.

#include <cstdint>
#include <string>

#include "game/state.h"

namespace af::host {

bool Init();  // resolve offsets and functions, hook the menu's tick; after hooks::Init()

void Read(state::Start& out);  // game thread

// Any thread; run on the game thread by Update(). Worlds are named by their place in the list
// and their map.
void SelectWorld(int index);
void SetRule(int rule, float value);  // index into rules::All()
void SetMod(uint64_t id, bool on);
void MoveMod(uint64_t id, int place);  // among the mods that are on
void UpdateMods();
void Play();
void HostGame(std::string name, std::string password, int maxPlayers);
void DeleteSave(int index, std::string map);
void BackUp();  // all worlds, now; the backup is kept until deleted by hand
void RestoreBackup(std::string id, std::string map);
void KeepBackup(std::string id, bool keep);
void DeleteBackup(std::string id);
void Back();  // to the main menu; what was changed is kept
void Update();

}  // namespace af::host
