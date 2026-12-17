#include "game/preload.h"

#include <windows.h>

#include <map>
#include <string>

#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::preload {
namespace {

struct FString {  // TArray<TCHAR>, the terminator counted
    const wchar_t* data;
    int32_t num, max;
};

// FAsyncPackage& LoadPackageAsync(const FString& name, const FGuid* guid, FName type, const TCHAR* from):
// copies the name, queues the package and returns.
using LoadAsyncFn = void*(__fastcall*)(const FString* name, const void* guid, uint64_t type, const wchar_t* from);
// UObject* StaticFindObject(UClass* cls, UObject* outer, const TCHAR* name, bool exact): only what's in memory
using FindFn = void*(__fastcall*)(void* cls, void* outer, const wchar_t* name, bool exact);
LoadAsyncFn fnLoadAsync = nullptr;
FindFn fnFind = nullptr;
const bool* gSaving = nullptr;      // GIsSavingPackage: finding objects then is fatal
const bool* gCollecting = nullptr;  // GIsGarbageCollecting: likewise
int32_t g_flags = -1;               // UObjectBase::ObjectFlags

constexpr uint32_t kRootSet = 0x80;                             // RF_RootSet: never collected
constexpr uint32_t kLoading = 0x400 | 0x800 | 0x1000;           // RF_NeedLoad, RF_AsyncLoading, RF_NeedPostLoad
constexpr double kAgain = 60;                                   // s: ask again if it still isn't there

struct Entry {
    void* found = nullptr;
    double asked = -1;  // tick count in s; -1: not yet
    bool wanted = false;
    bool told = false;
};
std::map<std::wstring, Entry> g_entries;
double g_nextCheck = 0;

double Now() { return double(GetTickCount64()) / 1000; }

bool Ask(const std::wstring& package) {
    __try {
        FString name{package.c_str(), int32_t(package.size() + 1), int32_t(package.size() + 1)};
        fnLoadAsync(&name, nullptr, 0, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* Find(void* uclass, const wchar_t* path) {
    __try {
        return fnFind(uclass, nullptr, path, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool InWorld() { return ue::World() && ue::LocalPawn(); }

// Whether it has come in; keeps it if so.
bool Check(const std::wstring& path, Entry& e) {
    if (e.found) return true;
    if (!fnFind || (gSaving && *gSaving) || (gCollecting && *gCollecting)) return false;
    void* engine = ue::Engine();
    void* uclass = engine ? ue::ClassOf(ue::ClassOf(engine)) : nullptr;  // UClass: a class's class
    if (!uclass) return false;
    void* cls = Find(uclass, path.c_str());
    uint32_t flags = 0;
    if (!cls || !SafeRead(cls, g_flags, flags) || (flags & kLoading)) return false;
    flags |= kRootSet;
    SafeCopy(static_cast<uint8_t*>(cls) + g_flags, &flags, sizeof(flags));
    e.found = cls;
    if (e.asked >= 0) log::Info("preload: {} is in, after {:.1f} s", ue::ObjectName(cls), Now() - e.asked);
    return true;
}

void Request(const std::wstring& path, Entry& e) {
    if (!fnLoadAsync || e.found || (e.asked >= 0 && Now() - e.asked < kAgain)) return;
    if (e.asked >= 0 && !e.told) {
        e.told = true;
        std::string narrow;
        for (wchar_t c : path) narrow += c < 128 ? char(c) : '?';
        log::Error("preload: {} hasn't come in after {:.0f} s; asking again", narrow, kAgain);
    }
    const std::wstring package = path.substr(0, path.find(L'.'));
    if (Ask(package)) e.asked = Now();
}

}  // namespace

bool Init() {
    fnLoadAsync = reinterpret_cast<LoadAsyncFn>(pdb::Address("LoadPackageAsync", 4));
    fnFind = reinterpret_cast<FindFn>(pdb::Address("StaticFindObject", 4));
    gSaving = reinterpret_cast<const bool*>(pdb::Address("GIsSavingPackage"));
    gCollecting = reinterpret_cast<const bool*>(pdb::Address("GIsGarbageCollecting"));
    g_flags = pdb::Offset("UObjectBase", "ObjectFlags");
    if (!fnLoadAsync || !fnFind || !gSaving || !gCollecting || g_flags < 0) {
        log::Error("preload: LoadPackageAsync, StaticFindObject or the object flags not found");
        fnLoadAsync = nullptr;
        fnFind = nullptr;
        return false;
    }
    return true;
}

void Want(const wchar_t* path) { g_entries[path].wanted = true; }

void* Class(const wchar_t* path) {
    Entry& e = g_entries[path];
    if (Check(path, e)) return e.found;
    if (InWorld()) Request(path, e);
    return nullptr;
}

void Update() {
    const double now = Now();
    if (now < g_nextCheck) return;
    g_nextCheck = now + 0.5;
    if (!InWorld()) return;
    for (auto& [path, e] : g_entries)
        if (e.wanted && !Check(path, e)) Request(path, e);
}

}  // namespace af::preload
