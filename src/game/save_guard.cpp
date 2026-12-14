#include "game/save_guard.h"

#include <windows.h>

#include <atomic>
#include <cstdint>

#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"

// While UWorld::SaveToFile runs, the game makes every thread pass for the game thread (it clears
// GIsGameThreadIdInitialized, so its helper threads may touch objects). It finishes all rendering
// first, so that nothing is drawn meanwhile. But on the way to the main menu a loading screen is
// up, and that goes on drawing: the render thread then takes itself for the game thread, doesn't
// hand its commands to the RHI thread, and the game stops with "Assertion failed: IsInRHIThread()"
// (confirmed by our crash log, 2026-12-14).
//
// So during a save:
// - the loading screen's thread is kept from its next frame (it needs GSlateCriticalSection);
// - the user interface isn't drawn, whichever thread asks. Holding the lock alone wasn't enough;
// - should drawing reach the render thread all the same, it waits for the save to be over. The
//   save doesn't wait for the render thread after its first step, so they can't block each other.

namespace af::save_guard {
namespace {

// TSharedPtr<FWriteFileTaskInfo> UWorld::SaveToFile(const FString&, const FString&, const FString&,
// TFunction<void(bool)>&&, TArray<TSubclassOf<AActor>>*, bool); the result is written to `result`.
using SaveToFileFn = void*(__fastcall*)(void* world, void* result, void* a, void* b, void* c, void* d, void* e, uint64_t f);
// FSlateApplication::PrivateDrawWindows(TSharedPtr<SWindow> onlyThisOne): by value, so by pointer.
using DrawWindowsFn = void(__fastcall*)(void* app, void** onlyThisOne);
// FRHICommandListExecutor::ExecuteInner(FRHICommandListBase&)
using ExecuteFn = void(__fastcall*)(void* executor, void* list);
SaveToFileFn origSaveToFile = nullptr;
DrawWindowsFn origDrawWindows = nullptr;
ExecuteFn origExecute = nullptr;

CRITICAL_SECTION* slate = nullptr;              // GSlateCriticalSection
const volatile DWORD* loadingThread = nullptr;  // GSlateLoadingThreadId, 0 without a loading screen
const volatile bool* idsReady = nullptr;        // GIsGameThreadIdInitialized

std::atomic<DWORD> g_saving{0};  // the thread that's saving, 0 if none
std::atomic<int> g_skipped{0}, g_waited{0};
std::atomic<DWORD> g_drawer{0};  // a thread that wanted to draw meanwhile

constexpr ULONGLONG kPatience = 2000;  // ms; a frame takes a few. Then save anyway, as the game would
constexpr ULONGLONG kLongestSave = 5000;

bool Hold() {
    ULONGLONG start = GetTickCount64();
    while (!TryEnterCriticalSection(slate)) {
        if (GetTickCount64() - start > kPatience) return false;
        Sleep(1);
    }
    return true;
}

void* __fastcall SaveToFileDetour(void* world, void* result, void* a, void* b, void* c, void* d, void* e, uint64_t f) {
    bool held = Hold();
    bool loading = *loadingThread != 0;
    g_skipped = g_waited = 0;
    g_drawer = 0;
    g_saving = GetCurrentThreadId();
    ULONGLONG start = GetTickCount64();
    void* r = origSaveToFile(world, result, a, b, c, d, e, f);
    ULONGLONG took = GetTickCount64() - start;
    g_saving = 0;
    if (held) LeaveCriticalSection(slate);
    if (!held) log::Error("save guard: the loading screen didn't let go; saved without holding it");
    log::Info("save guard: world saved in {} ms{}", took, loading ? ", loading screen up" : "");
    if (g_skipped || g_waited)
        log::Info("save guard: kept {} frames from being drawn meanwhile (thread {}; loading screen {}, saving {}), the render thread waited {} times",
                  int(g_skipped), DWORD(g_drawer), DWORD(*loadingThread), GetCurrentThreadId(), int(g_waited));
    return r;
}

void __fastcall DrawWindowsDetour(void* app, void** onlyThisOne) {
    // One window alone is left to the render thread's wait: we'd have to release the pointer.
    if (g_saving && !*onlyThisOne) {
        ++g_skipped;
        g_drawer = GetCurrentThreadId();
        return;
    }
    origDrawWindows(app, onlyThisOne);
}

void __fastcall ExecuteDetour(void* executor, void* list) {
    if (DWORD saving = g_saving; saving && !*idsReady && saving != GetCurrentThreadId()) {
        ++g_waited;
        ULONGLONG start = GetTickCount64();
        while (g_saving && !*idsReady && GetTickCount64() - start < kLongestSave) Sleep(1);
    }
    origExecute(executor, list);
}

}  // namespace

bool Init() {
    slate = reinterpret_cast<CRITICAL_SECTION*>(pdb::Address("GSlateCriticalSection"));
    loadingThread = reinterpret_cast<const volatile DWORD*>(pdb::Address("GSlateLoadingThreadId"));
    idsReady = reinterpret_cast<const volatile bool*>(pdb::Address("GIsGameThreadIdInitialized"));
    uintptr_t save = pdb::Address("UWorld::SaveToFile", 6);
    uintptr_t draw = pdb::Address("FSlateApplication::PrivateDrawWindows", 1);
    uintptr_t execute = pdb::Address("FRHICommandListExecutor::ExecuteInner", 1);
    if (!slate || !loadingThread || !idsReady || !save || !draw || !execute) {
        log::Error("save guard: symbols not found");
        return false;
    }
    bool ok = hooks::Install("FSlateApplication::PrivateDrawWindows", draw, &DrawWindowsDetour, &origDrawWindows);
    ok &= hooks::Install("FRHICommandListExecutor::ExecuteInner", execute, &ExecuteDetour, &origExecute);
    ok &= hooks::Install("UWorld::SaveToFile", save, &SaveToFileDetour, &origSaveToFile);
    return ok;
}

}  // namespace af::save_guard
