#pragma once

// Minimal Unreal Engine types and helpers. Layouts that are part of the engine's ABI and
// tiny (FName, FString, TArray) are declared here; everything else is reached through
// field offsets looked up in the PDB at startup (see Resolve()).

#include <cstdint>
#include <string>
#include <string_view>

namespace af::ue {

struct FName {
    int32_t comparisonIndex;
    int32_t number;
};

template <typename T>
struct TArray {
    T* data;
    int32_t num;
    int32_t max;
};

struct FString {
    TArray<wchar_t> chars;
};

// Resolves engine globals, functions and field offsets. Call once after pdb::Load().
// Returns false (and logs what is missing) if anything required wasn't found.
bool Resolve();

// Must be called from the game thread.
std::string NameToString(const FName& name);
std::string ObjectName(const void* object);   // e.g. "PlayerPawn_C_0"
std::string ClassName(const void* object);    // name of the object's UClass

// True if the object's class is `className` (without the U/A prefix, e.g. "PrimalCharacter")
// or derives from it.
bool IsA(const void* object, std::string_view className);

// The object's UClass; whether a class is `base` or derives from it; a class's default
// object (holds the defaults of its properties, e.g. an item type's name and icon).
void* ClassOf(const void* object);
void* SuperOf(const void* cls);  // the class it derives from
bool IsChildOf(const void* cls, const void* base);
void* DefaultObject(const void* cls);

// Which vtable entry `function` is, for every class derived from `baseClass` (named as for IsA):
// `function` has to be baseClass's own version. -2 if it isn't there or `object` is no baseClass.
// It's looked up in baseClass's vtable, not the object's: a vtable has no end mark, so where the
// object's class overrides the function, a search of its vtable runs on into the next class's and
// finds an entry that is something else entirely on other classes.
int FindVirtualSlot(const void* object, std::string_view baseClass, uintptr_t function);

int32_t ObjectCount();
void* ObjectAt(int32_t index);  // the object table's entry, or null

// Whether `object` is a UObject that still exists: the engine's object table has it at its
// own index. For pointers the game may leave behind after deleting the object.
bool IsLive(const void* object);

// The object a TWeakObjectPtr field points to, or null. The serial number isn't checked: a
// stale pointer can name a newer object, so check the result's class.
void* ReadWeakObject(const void* base, int32_t offset);

// Reads the FString at `base + offset` as UTF-8 (at most `maxChars` characters).
std::string ReadFString(const void* base, int32_t offset, int maxChars = 256);

// Reads a bool UPROPERTY by name through the object's class reflection data, so native
// bitfields work too (the PDB doesn't give their bit positions). False if not found.
bool ReadBoolProperty(const void* object, std::string_view property, bool& out);
bool WriteBoolProperty(void* object, std::string_view property, bool value);

// Where a bool UPROPERTY lives in objects of `object`'s class: byte offset and bit mask.
struct BoolLocation {
    int32_t offset = -1;
    uint8_t mask = 0;
};
bool FindBoolProperty(const void* object, std::string_view property, BoolLocation& where);

// Byte offset of any UPROPERTY (blueprint variables too) in objects of `object`'s class, by name;
// -1 if it has none. Bools are bitfields: use the functions above for those.
int32_t PropertyOffset(const void* object, std::string_view property);
// The element size of an array UPROPERTY (TArray<...>) by name; -1 if it's no array.
int32_t ArrayElementSize(const void* object, std::string_view property);

// UWorld::TimeSeconds of the current world (game time, pauses with the game). -1 if unknown.
double WorldTime();

void* Engine();          // GEngine
void* World();           // the game viewport's world (single player: the one world)
void* LocalPlayerController();
void* LocalPawn();

// Runs `callback` on the game thread after every UGameEngine::Tick.
using TickCallback = void (*)(float deltaSeconds);
bool InstallTickHook(TickCallback callback);

}  // namespace af::ue
