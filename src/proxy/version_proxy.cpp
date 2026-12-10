// version.dll proxy.
//
// AtlasGame.exe imports VERSION.dll. Windows looks in the exe's folder before System32
// (version.dll is not a KnownDLL), so placing our DLL there as version.dll gets it loaded
// at startup. Every export is forwarded to the real System32 copy.
//
// All version.dll exports take at most 8 integer/pointer arguments and return an integer,
// so one generic 8-argument forwarder works for each of them under the x64 calling
// convention (unused trailing arguments are read but ignored by the callee).

#include <windows.h>

#include <atomic>

namespace {

HMODULE g_real = nullptr;

HMODULE RealVersionDll() {
    static std::atomic<HMODULE> cached{nullptr};
    HMODULE h = cached.load(std::memory_order_acquire);
    if (h) return h;
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (n == 0 || n > MAX_PATH - 16) return nullptr;
    lstrcatW(path, L"\\version.dll");
    h = LoadLibraryW(path);
    cached.store(h, std::memory_order_release);
    g_real = h;
    return h;
}

using Fn8 = INT_PTR(WINAPI*)(INT_PTR, INT_PTR, INT_PTR, INT_PTR, INT_PTR, INT_PTR, INT_PTR, INT_PTR);

FARPROC Resolve(const char* name) {
    HMODULE h = RealVersionDll();
    return h ? GetProcAddress(h, name) : nullptr;
}

}  // namespace

#define AF_FORWARD(name)                                                                      \
    extern "C" INT_PTR WINAPI Proxy_##name(INT_PTR a, INT_PTR b, INT_PTR c, INT_PTR d,       \
                                           INT_PTR e, INT_PTR f, INT_PTR g, INT_PTR h) {     \
        static Fn8 fn = reinterpret_cast<Fn8>(Resolve(#name));                                \
        if (!fn) {                                                                            \
            SetLastError(ERROR_PROC_NOT_FOUND);                                               \
            return 0;                                                                         \
        }                                                                                     \
        return fn(a, b, c, d, e, f, g, h);                                                    \
    }

AF_FORWARD(GetFileVersionInfoA)
AF_FORWARD(GetFileVersionInfoByHandle)
AF_FORWARD(GetFileVersionInfoExA)
AF_FORWARD(GetFileVersionInfoExW)
AF_FORWARD(GetFileVersionInfoSizeA)
AF_FORWARD(GetFileVersionInfoSizeExA)
AF_FORWARD(GetFileVersionInfoSizeExW)
AF_FORWARD(GetFileVersionInfoSizeW)
AF_FORWARD(GetFileVersionInfoW)
AF_FORWARD(VerFindFileA)
AF_FORWARD(VerFindFileW)
AF_FORWARD(VerInstallFileA)
AF_FORWARD(VerInstallFileW)
AF_FORWARD(VerLanguageNameA)
AF_FORWARD(VerLanguageNameW)
AF_FORWARD(VerQueryValueA)
AF_FORWARD(VerQueryValueW)

namespace af::proxy {
// Load the real DLL eagerly (outside DllMain) so the first forwarded call is cheap.
void Init() { RealVersionDll(); }
}  // namespace af::proxy
