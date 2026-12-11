#include "core/log.h"

#include <windows.h>

#include <share.h>

#include <cstdio>
#include <mutex>
#include <string>

namespace af::log {
namespace {
std::mutex g_mutex;
FILE* g_file = nullptr;
}  // namespace

void Init(void* dllModule) {
    std::lock_guard lock(g_mutex);
    if (g_file) return;
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(static_cast<HMODULE>(dllModule), path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    std::wstring p(path, n);
    p = p.substr(0, p.find_last_of(L"\\/") + 1) + L"atlas-fixes.log";
    g_file = _wfsopen(p.c_str(), L"w", _SH_DENYWR);  // others may read it while the game runs
}

void Write(std::string_view line) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::string out = std::format("[{:02}:{:02}:{:02}.{:03}] {}\n", t.wHour, t.wMinute, t.wSecond,
                                  t.wMilliseconds, line);
    OutputDebugStringA(out.c_str());
    std::lock_guard lock(g_mutex);
    if (g_file) {
        fwrite(out.data(), 1, out.size(), g_file);
        fflush(g_file);
    }
}

}  // namespace af::log
