#include "core/crash_log.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <thread>
#include <cstdint>
#include <format>
#include <string>

#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"

// Stacks are written as module+offset. Names would need DbgHelp, which isn't thread safe and which
// the game's own crash handler uses at the same time. tools/calls.py and the PDB turn them into names.

namespace af::crash_log {
namespace {

using FailFn = void(__fastcall*)(const wchar_t* error, const char* file, int line, const wchar_t* text, bool ensure);
using ReportFn = int(__fastcall*)(EXCEPTION_POINTERS* info);
using ExitFn = void(__fastcall*)(bool force);
FailFn origFail = nullptr;
ReportFn origReport = nullptr;
ExitFn origExit = nullptr;

// The engine's idea of which thread is which; see game/save_guard.cpp.
const volatile bool* idsReady = nullptr;
const volatile DWORD* gameThread = nullptr;
const volatile DWORD* loadingThread = nullptr;

constexpr int kFrames = 40;

std::string Place(uintptr_t address) {
    HMODULE module = nullptr;
    wchar_t path[MAX_PATH] = L"";
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(address), &module) || !GetModuleFileNameW(module, path, MAX_PATH))
        return std::format("{:#x}", address);
    const wchar_t* name = wcsrchr(path, L'\\');
    std::string out;
    for (const wchar_t* c = name ? name + 1 : path; *c; ++c) out += *c < 128 ? char(*c) : '?';
    return std::format("{}+{:#x}", out, address - reinterpret_cast<uintptr_t>(module));
}

std::string Narrow(const wchar_t* text) {
    if (!text) return {};
    char buf[1024];
    int n = WideCharToMultiByte(CP_UTF8, 0, text, int(wcsnlen(text, 300)), buf, int(sizeof(buf)), nullptr, nullptr);
    return std::string(buf, std::max(n, 0));
}

void WriteThreads() {
    log::Info("crash log: thread {}, game thread {}, loading screen thread {}, thread ids {}", GetCurrentThreadId(),
              DWORD(*gameThread), DWORD(*loadingThread), bool(*idsReady) ? "in use" : "SWITCHED OFF");
}

void WriteStack() {
    void* frames[kFrames];
    int n = RtlCaptureStackBackTrace(2, kFrames, frames, nullptr);
    for (int i = 0; i < n; ++i) log::Info("crash log:   {}", Place(reinterpret_cast<uintptr_t>(frames[i])));
}

// The stack at the moment of the exception. Stops at the first frame that can't be unwound.
int Unwind(const CONTEXT& at, uintptr_t* out, int capacity) {
    CONTEXT c = at;
    int n = 0;
    __try {
        while (n < capacity && c.Rip) {
            out[n++] = c.Rip;
            DWORD64 base = 0;
            if (RUNTIME_FUNCTION* fn = RtlLookupFunctionEntry(c.Rip, &base, nullptr)) {
                void* handler = nullptr;
                DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fn, &c, &handler, &frame, nullptr);
            } else {
                c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
                c.Rsp += 8;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return n;
}

void __fastcall FailDetour(const wchar_t* error, const char* file, int line, const wchar_t* text, bool ensure) {
    log::Error("crash log: {} [{}:{}] {}", Narrow(error), file ? file : "", line, Narrow(text));
    WriteThreads();
    WriteStack();
    origFail(error, file, line, text, ensure);
}

int __fastcall ReportDetour(EXCEPTION_POINTERS* info) {
    if (info && info->ExceptionRecord && info->ContextRecord) {
        const EXCEPTION_RECORD& r = *info->ExceptionRecord;
        log::Error("crash log: exception {:#x} at {}", uint32_t(r.ExceptionCode), Place(reinterpret_cast<uintptr_t>(r.ExceptionAddress)));
        if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2)
            log::Info("crash log: {} {:#x}", r.ExceptionInformation[0] ? "writing" : "reading", uint64_t(r.ExceptionInformation[1]));
        WriteThreads();
        uintptr_t frames[kFrames];
        int n = Unwind(*info->ContextRecord, frames, kFrames);
        for (int i = 0; i < n; ++i) log::Info("crash log:   {}", Place(frames[i]));
    }
    int r = origReport(info);
    log::Info("crash log: the game's own crash report is done");
    return r;
}

void __fastcall ExitDetour(bool force) {
    log::Info("crash log: the game asks to exit{}", force ? " at once" : "");
    if (force) {
        WriteThreads();
        WriteStack();
    }
    origExit(force);
}

std::atomic<uint64_t> g_beat{0};  // GetTickCount64 at the game thread's last tick

// Where the game thread is, while it's held still for a moment. Nothing that allocates or
// takes a lock in here: the game thread may be holding it.
int Sample(DWORD thread, uintptr_t* out, int capacity) {
    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, thread);
    if (!h) return 0;
    int n = 0;
    if (SuspendThread(h) != DWORD(-1)) {
        CONTEXT c{};
        c.ContextFlags = CONTEXT_FULL;
        if (GetThreadContext(h, &c)) n = Unwind(c, out, capacity);
        ResumeThread(h);
    }
    CloseHandle(h);
    return n;
}

void Watch() {
    uint64_t reported = 0;  // the beat a stall was last written for
    int samples = 0;
    uint64_t nextSample = 0;
    for (;;) {
        Sleep(250);
        const uint64_t beat = g_beat.load(), now = GetTickCount64();
        if (!beat || now - beat < 2000) continue;
        if (beat != reported) reported = beat, samples = 0, nextSample = now;
        if (samples >= 3 || now < nextSample) continue;
        uintptr_t frames[kFrames];
        const int n = Sample(DWORD(*gameThread), frames, kFrames);
        ++samples;
        nextSample = now + 1500;
        log::Info("freeze: the game thread hasn't finished a tick for {:.1f} s; it's at:", double(now - beat) / 1000);
        for (int i = 0; i < n; ++i) {
            const pdb::Function f = pdb::FunctionAt(frames[i]);
            log::Info("freeze:   {} {}", Place(frames[i]), f.name.empty() ? "" : std::format("{}+{:#x}", f.name, frames[i] - f.start));
        }
    }
}

}  // namespace

void Beat() { g_beat = GetTickCount64(); }

bool Init() {
    idsReady = reinterpret_cast<const volatile bool*>(pdb::Address("GIsGameThreadIdInitialized"));
    gameThread = reinterpret_cast<const volatile DWORD*>(pdb::Address("GGameThreadId"));
    loadingThread = reinterpret_cast<const volatile DWORD*>(pdb::Address("GSlateLoadingThreadId"));
    uintptr_t fail = pdb::Address("StaticFailDebug", 5);
    uintptr_t report = pdb::Address("ReportCrash", 1);
    uintptr_t exit = pdb::Address("FWindowsPlatformMisc::RequestExit", 1);
    if (!idsReady || !gameThread || !loadingThread || !fail || !report || !exit) {
        log::Error("crash log: symbols not found");
        return false;
    }
    bool ok = hooks::Install("StaticFailDebug", fail, &FailDetour, &origFail);
    ok &= hooks::Install("ReportCrash", report, &ReportDetour, &origReport);
    ok &= hooks::Install("FWindowsPlatformMisc::RequestExit", exit, &ExitDetour, &origExit);
    std::thread(&Watch).detach();
    return ok;
}

}  // namespace af::crash_log
