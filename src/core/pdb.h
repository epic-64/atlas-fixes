#pragma once

#include <cstdint>
#include <string>
#include <string_view>

// Runtime lookups into AtlasGame.pdb (shipped with the game) through DbgHelp.
// Addresses are absolute (already relocated to the running module).
namespace af::pdb {

// Loads the PDB for the main executable. Blocking (a few seconds); call off the game thread.
bool Load();

// Address of a global variable or function by its full undecorated name,
// e.g. "GEngine" or "UObject::ProcessEvent". Returns 0 if missing.
// paramCount disambiguates overloads (not counting `this`); -1 = first match.
uintptr_t Address(std::string_view name, int paramCount = -1);

// Byte offset of a field inside a type, searching base classes too. -1 if missing.
int32_t Offset(std::string_view type, std::string_view field);

// sizeof(type), or 0 if missing.
uint32_t SizeOf(std::string_view type);

// The function containing `address` (e.g. a return address). Empty name if unknown.
// Slow (DbgHelp): cache results.
struct Function {
    std::string name;
    uintptr_t start = 0;
};
Function FunctionAt(uintptr_t address);

}  // namespace af::pdb
