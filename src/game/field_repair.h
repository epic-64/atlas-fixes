#pragma once

// Repair anywhere: tools, weapons and armour you carry can be repaired on the spot, also those
// the game wants a crafting station for. Materials and time stay the game's.
// Config: "gameplay:repairAnywhere" (default on). Only in a world your own game runs.
namespace af::field_repair {

// Installs the hook. Call after hooks::Init(), with the PDB loaded.
bool Init();

}  // namespace af::field_repair
