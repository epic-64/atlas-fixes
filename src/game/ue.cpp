#include "game/ue.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <unordered_map>

#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"

namespace af::ue {
namespace {

struct {
    void** gEngine = nullptr;        // UEngine* GEngine
    uint8_t* gUObjectArray = nullptr;  // FUObjectArray GUObjectArray
} g;

struct {
    int32_t objClass, objName, structSuper, structChildren, fieldNext, propOffset, boolByteOffset,
        boolFieldMask, worldTime, classDefaultObject;
    int32_t engineGameViewport, viewportWorld, worldGameInstance, gameInstanceLocalPlayers,
        playerController, controllerPawn;
    int32_t objIndex;        // UObjectBase::InternalIndex
    int32_t objectChunks;    // FUObjectArray::ObjObjects + FChunkedFixedUObjectArray::Objects
    int32_t objectArrayNum;  // FUObjectArray::ObjObjects + FChunkedFixedUObjectArray::NumElements
} off;

using NameToStringFn = void(__fastcall*)(const FName* self, FString* out);
using FreeFn = void(__fastcall*)(void* ptr);
using EngineTickFn = void(__fastcall*)(void* self, float deltaSeconds, bool idleMode);

NameToStringFn fnNameToString = nullptr;
FreeFn fnFree = nullptr;
EngineTickFn origEngineTick = nullptr;
TickCallback tickCallback = nullptr;

bool Need(bool ok, const char* what, bool& allOk) {
    if (!ok) {
        log::Error("unresolved: {}", what);
        allOk = false;
    }
    return ok;
}

int32_t Field(const char* type, const char* field, bool& allOk) {
    int32_t o = pdb::Offset(type, field);
    if (o < 0) {
        log::Error("unresolved field: {}::{}", type, field);
        allOk = false;
    }
    return o;
}

std::string Narrow(const wchar_t* s, int len) {
    if (!s || len <= 0) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s, len, nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, len, out.data(), n, nullptr, nullptr);
    return out;
}

// A freeze, found: the game's own tick against ours, each logged when it takes half a second.
void __fastcall EngineTickDetour(void* self, float deltaSeconds, bool idleMode) {
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    origEngineTick(self, deltaSeconds, idleMode);
    const auto between = Clock::now();
    if (tickCallback) tickCallback(deltaSeconds);
    const double game = std::chrono::duration<double, std::milli>(between - start).count();
    const double ours = std::chrono::duration<double, std::milli>(Clock::now() - between).count();
    if (game > 500) log::Info("slow frame: the game's tick took {:.0f} ms", game);
    if (ours > 500) log::Info("slow frame: our tick took {:.0f} ms", ours);
}

}  // namespace

bool Resolve() {
    bool ok = true;
    g.gEngine = reinterpret_cast<void**>(pdb::Address("GEngine"));
    g.gUObjectArray = reinterpret_cast<uint8_t*>(pdb::Address("GUObjectArray"));
    Need(g.gEngine, "GEngine", ok);
    Need(g.gUObjectArray, "GUObjectArray", ok);

    fnNameToString = reinterpret_cast<NameToStringFn>(pdb::Address("FName::ToString", 1));
    fnFree = reinterpret_cast<FreeFn>(pdb::Address("FMemory::Free", 1));
    Need(fnNameToString, "FName::ToString(FString&)", ok);
    Need(fnFree, "FMemory::Free", ok);

    off.objClass = Field("UObjectBase", "Class", ok);
    off.objName = Field("UObjectBase", "Name", ok);
    off.structSuper = Field("UStruct", "SuperStruct", ok);
    off.structChildren = Field("UStruct", "Children", ok);
    off.fieldNext = Field("UField", "Next", ok);
    off.propOffset = Field("UProperty", "Offset_Internal", ok);
    off.boolByteOffset = Field("UBoolProperty", "ByteOffset", ok);
    off.boolFieldMask = Field("UBoolProperty", "FieldMask", ok);
    off.worldTime = Field("UWorld", "TimeSeconds", ok);
    off.classDefaultObject = Field("UClass", "ClassDefaultObject", ok);
    off.engineGameViewport = Field("UEngine", "GameViewport", ok);
    off.viewportWorld = Field("UGameViewportClient", "World", ok);
    off.worldGameInstance = Field("UWorld", "OwningGameInstance", ok);
    off.gameInstanceLocalPlayers = Field("UGameInstance", "LocalPlayers", ok);
    off.playerController = Field("UPlayer", "PlayerController", ok);
    off.controllerPawn = Field("AController", "Pawn", ok);
    int32_t objObjects = Field("FUObjectArray", "ObjObjects", ok);
    int32_t numElements = Field("FChunkedFixedUObjectArray", "NumElements", ok);
    off.objectArrayNum = objObjects + numElements;
    off.objectChunks = objObjects + Field("FChunkedFixedUObjectArray", "Objects", ok);
    off.objIndex = Field("UObjectBase", "InternalIndex", ok);
    return ok;
}

bool InstallTickHook(TickCallback callback) {
    tickCallback = callback;
    uintptr_t target = pdb::Address("UGameEngine::Tick", 2);
    return hooks::Install("UGameEngine::Tick", target, &EngineTickDetour, &origEngineTick);
}

std::string NameToString(const FName& name) {
    // An FName's text never changes, so cache it: tree walks resolve hundreds per tick.
    static std::unordered_map<uint64_t, std::string> cache;
    uint64_t key = (uint64_t(uint32_t(name.comparisonIndex)) << 32) | uint32_t(name.number);
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    FString s{};
    fnNameToString(&name, &s);
    std::string out = Narrow(s.chars.data, s.chars.num - 1);  // num includes the terminator
    if (s.chars.data) fnFree(s.chars.data);
    if (cache.size() < 200000) cache.emplace(key, out);
    return out;
}

std::string ObjectName(const void* object) {
    FName name;
    if (!object || !SafeRead(object, off.objName, name)) return {};
    return NameToString(name);
}

std::string ClassName(const void* object) {
    void* cls = nullptr;
    if (!object || !SafeRead(object, off.objClass, cls)) return {};
    return ObjectName(cls);
}

bool IsA(const void* object, std::string_view className) {
    void* cls = nullptr;
    if (!SafeRead(object, off.objClass, cls)) return false;
    // Cache per (class, name): class hierarchies don't change at runtime.
    static std::map<std::pair<void*, std::string>, bool, std::less<>> cache;
    auto key = std::make_pair(cls, std::string(className));
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    bool result = false;
    for (void* c = cls; c && !result;) {
        result = ObjectName(c) == className;
        void* super = nullptr;
        SafeRead(c, off.structSuper, super);
        c = super;
    }
    if (cache.size() < 50000) cache.emplace(std::move(key), result);
    return result;
}

void* SuperOf(const void* cls) {
    void* super = nullptr;
    SafeRead(cls, off.structSuper, super);
    return super;
}

void* ClassOf(const void* object) {
    void* cls = nullptr;
    SafeRead(object, off.objClass, cls);
    return cls;
}

bool IsChildOf(const void* cls, const void* base) {
    if (!cls || !base) return false;
    for (int depth = 0; cls && depth < 64; ++depth) {
        if (cls == base) return true;
        void* super = nullptr;
        SafeRead(cls, off.structSuper, super);
        cls = super;
    }
    return false;
}

void* DefaultObject(const void* cls) {
    void* cdo = nullptr;
    SafeRead(cls, off.classDefaultObject, cdo);
    return cdo;
}

int FindVirtualSlot(const void* object, std::string_view baseClass, uintptr_t function) {
    void* cls = ClassOf(object);
    for (int depth = 0; cls && ObjectName(cls) != baseClass; ++depth) {
        void* super = nullptr;
        if (depth >= 64 || !SafeRead(cls, off.structSuper, super)) return -2;
        cls = super;
    }
    void** vtable = nullptr;
    if (!cls || !function || !SafeRead(DefaultObject(cls), 0, vtable)) return -2;
    for (int i = 0; i < 1024; ++i) {
        uintptr_t entry = 0;
        if (!SafeRead(vtable, i * int32_t(sizeof(void*)), entry) || !entry) break;
        if (entry == function) return i;
    }
    return -2;
}

int32_t ObjectCount() {
    int32_t n = 0;
    SafeRead(g.gUObjectArray, off.objectArrayNum, n);
    return n;
}

void* ObjectAt(int32_t index) {
    constexpr int32_t kChunk = 0x10000, kItemSize = 0x10;
    void *chunks = nullptr, *chunk = nullptr, *entry = nullptr;
    if (index < 0 || index >= ObjectCount()) return nullptr;
    if (!SafeRead(g.gUObjectArray, off.objectChunks, chunks) || !SafeRead(chunks, (index / kChunk) * int32_t(sizeof(void*)), chunk) ||
        !SafeRead(chunk, (index % kChunk) * kItemSize, entry))
        return nullptr;
    return entry;
}

bool IsLive(const void* object) {
    constexpr int32_t kChunk = 0x10000, kItemSize = 0x10;  // elements per chunk, sizeof(FUObjectItem)
    int32_t index = -1;
    void *chunks = nullptr, *chunk = nullptr, *entry = nullptr;
    if (!object || !SafeRead(object, off.objIndex, index) || index < 0 || index >= ObjectCount()) return false;
    return SafeRead(g.gUObjectArray, off.objectChunks, chunks) &&
           SafeRead(chunks, (index / kChunk) * int32_t(sizeof(void*)), chunk) &&
           SafeRead(chunk, (index % kChunk) * kItemSize, entry) && entry == object;
}

void* ReadWeakObject(const void* base, int32_t offset) {
    constexpr int32_t kChunk = 0x10000, kItemSize = 0x10;
    int32_t index = -1;  // FWeakObjectPtr: object index, then serial number
    void *chunks = nullptr, *chunk = nullptr, *entry = nullptr;
    if (!base || !SafeRead(base, offset, index) || index < 0 || index >= ObjectCount()) return nullptr;
    SafeRead(g.gUObjectArray, off.objectChunks, chunks) && SafeRead(chunks, (index / kChunk) * int32_t(sizeof(void*)), chunk) &&
        SafeRead(chunk, (index % kChunk) * kItemSize, entry);
    return entry;
}

std::string ReadFString(const void* base, int32_t offset, int maxChars) {
    FString s{};
    if (!SafeRead(base, offset, s) || !s.chars.data || s.chars.num <= 1) return {};
    int n = std::min(s.chars.num - 1, maxChars);  // num includes the terminator
    std::wstring buf(size_t(n), L'\0');
    if (!SafeCopy(buf.data(), s.chars.data, size_t(n) * sizeof(wchar_t))) return {};
    return Narrow(buf.c_str(), n);
}

bool FindBoolProperty(const void* object, std::string_view property, BoolLocation& where) {
    void* cls = nullptr;
    if (!SafeRead(object, off.objClass, cls)) return false;
    static std::map<std::pair<void*, std::string>, BoolLocation, std::less<>> cache;
    auto key = std::make_pair(cls, std::string(property));
    auto it = cache.find(key);
    if (it == cache.end()) {
        BoolLocation loc;
        for (void* c = cls; c && loc.offset < 0;) {
            void* field = nullptr;
            SafeRead(c, off.structChildren, field);
            for (int guard = 0; field && guard < 5000; ++guard) {
                if (ObjectName(field) == property && ClassName(field) == "BoolProperty") {
                    int32_t base = 0;
                    uint8_t byteOffset = 0, mask = 0;
                    if (SafeRead(field, off.propOffset, base) && SafeRead(field, off.boolByteOffset, byteOffset) &&
                        SafeRead(field, off.boolFieldMask, mask) && mask) {
                        loc.offset = base + byteOffset;
                        loc.mask = mask;
                    }
                    break;
                }
                void* next = nullptr;
                SafeRead(field, off.fieldNext, next);
                field = next;
            }
            void* super = nullptr;
            SafeRead(c, off.structSuper, super);
            c = super;
        }
        if (loc.offset < 0) log::Error("bool property not found: {}::{}", ObjectName(cls), property);
        it = cache.emplace(std::move(key), loc).first;
    }
    where = it->second;
    return where.offset >= 0;
}

// The UProperty named `property` in `object`'s class or a parent; cached.
void* FindProperty(const void* object, std::string_view property) {
    void* cls = nullptr;
    if (!SafeRead(object, off.objClass, cls)) return nullptr;
    static std::map<std::pair<void*, std::string>, void*, std::less<>> cache;
    auto key = std::make_pair(cls, std::string(property));
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    void* found = nullptr;
    for (void* c = cls; c && !found;) {
        void* field = nullptr;
        SafeRead(c, off.structChildren, field);
        for (int guard = 0; field && guard < 5000; ++guard) {
            if (ObjectName(field) == property) {
                found = field;
                break;
            }
            void* next = nullptr;
            SafeRead(field, off.fieldNext, next);
            field = next;
        }
        void* super = nullptr;
        SafeRead(c, off.structSuper, super);
        c = super;
    }
    cache.emplace(std::move(key), found);
    return found;
}

int32_t PropertyOffset(const void* object, std::string_view property) {
    void* field = FindProperty(object, property);
    int32_t at = -1;
    return field && SafeRead(field, off.propOffset, at) ? at : -1;
}

int32_t ArrayElementSize(const void* object, std::string_view property) {
    static const int32_t innerAt = pdb::Offset("UArrayProperty", "Inner"), sizeAt = pdb::Offset("UProperty", "ElementSize");
    void* field = FindProperty(object, property);
    void* inner = nullptr;
    int32_t size = -1;
    if (!field || innerAt < 0 || sizeAt < 0 || ClassName(field) != "ArrayProperty" || !SafeRead(field, innerAt, inner) || !inner ||
        !SafeRead(inner, sizeAt, size) || size <= 0 || size > 4096)
        return -1;
    return size;
}

bool ReadBoolProperty(const void* object, std::string_view property, bool& out) {
    BoolLocation where;
    uint8_t byte = 0;
    if (!FindBoolProperty(object, property, where) || !SafeRead(object, where.offset, byte)) return false;
    out = (byte & where.mask) != 0;
    return true;
}

bool WriteBoolProperty(void* object, std::string_view property, bool value) {
    BoolLocation where;
    uint8_t byte = 0;
    if (!FindBoolProperty(object, property, where) || !SafeRead(object, where.offset, byte)) return false;
    byte = value ? uint8_t(byte | where.mask) : uint8_t(byte & ~where.mask);
    return SafeCopy(static_cast<uint8_t*>(object) + where.offset, &byte, 1);
}



double WorldTime() {
    double t = -1;
    if (!SafeRead(World(), off.worldTime, t)) return -1;
    return t;
}

void* Engine() { return g.gEngine ? *g.gEngine : nullptr; }

void* LocalPlayerController() {
    void* engine = Engine();
    void *viewport = nullptr, *world = nullptr, *gameInstance = nullptr;
    TArray<void*> players{};
    void *player = nullptr, *controller = nullptr;
    if (!SafeRead(engine, off.engineGameViewport, viewport)) return nullptr;
    if (!SafeRead(viewport, off.viewportWorld, world)) return nullptr;
    if (!SafeRead(world, off.worldGameInstance, gameInstance)) return nullptr;
    if (!SafeRead(gameInstance, off.gameInstanceLocalPlayers, players) || players.num < 1) return nullptr;
    if (!SafeRead(players.data, 0, player)) return nullptr;
    if (!SafeRead(player, off.playerController, controller)) return nullptr;
    return controller;
}

void* World() {
    void *viewport = nullptr, *world = nullptr;
    if (!SafeRead(Engine(), off.engineGameViewport, viewport)) return nullptr;
    if (!SafeRead(viewport, off.viewportWorld, world)) return nullptr;
    return world;
}

void* LocalPawn() {
    void* pawn = nullptr;
    SafeRead(LocalPlayerController(), off.controllerPawn, pawn);
    return pawn;
}

}  // namespace af::ue
