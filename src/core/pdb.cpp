#include "core/pdb.h"

#include <windows.h>
// dbghelp.h must come after windows.h
#include <dbghelp.h>

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/log.h"

namespace af::pdb {
namespace {

// DbgHelp sessions are keyed by this handle value. Using our own fake handle keeps us
// out of the way of the game's crash reporter, which uses DbgHelp with the real one.
const HANDLE kSession = reinterpret_cast<HANDLE>(0xA71A5F1);

// From the DIA SDK's cvconst.h (enum SymTagEnum), which dbghelp.h doesn't include.
constexpr DWORD SymTagFunction = 5;
constexpr DWORD SymTagData = 7;
constexpr DWORD SymTagBaseClass = 18;

std::mutex g_mutex;  // DbgHelp is not thread-safe
DWORD64 g_base = 0;
std::unordered_map<std::string, uint32_t> g_typeIds;
std::unordered_map<std::string, int32_t> g_offsets;

std::wstring Widen(std::string_view s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

template <typename T>
bool TypeInfo(ULONG typeId, IMAGEHLP_SYMBOL_TYPE_INFO what, T& out) {
    return SymGetTypeInfo(kSession, g_base, typeId, what, &out) != FALSE;
}

std::wstring TypeName(ULONG typeId) {
    WCHAR* name = nullptr;
    if (!SymGetTypeInfo(kSession, g_base, typeId, TI_GET_SYMNAME, &name) || !name) return {};
    std::wstring out(name);
    LocalFree(name);
    return out;
}

std::vector<ULONG> Children(ULONG typeId) {
    DWORD count = 0;
    if (!TypeInfo(typeId, TI_GET_CHILDRENCOUNT, count) || count == 0) return {};
    std::vector<char> buf(sizeof(TI_FINDCHILDREN_PARAMS) + count * sizeof(ULONG));
    auto* p = reinterpret_cast<TI_FINDCHILDREN_PARAMS*>(buf.data());
    p->Count = count;
    p->Start = 0;
    if (!SymGetTypeInfo(kSession, g_base, typeId, TI_FINDCHILDREN, p)) return {};
    return {p->ChildId, p->ChildId + count};
}

// Caller holds g_mutex.
uint32_t TypeIdLocked(std::string_view type) {
    std::string key(type);
    if (auto it = g_typeIds.find(key); it != g_typeIds.end()) return it->second;

    alignas(SYMBOL_INFOW) char buf[sizeof(SYMBOL_INFOW) + MAX_SYM_NAME * sizeof(WCHAR)] = {};
    auto* info = reinterpret_cast<SYMBOL_INFOW*>(buf);
    info->SizeOfStruct = sizeof(SYMBOL_INFOW);
    info->MaxNameLen = MAX_SYM_NAME;
    uint32_t id = 0;
    if (SymGetTypeFromNameW(kSession, g_base, Widen(type).c_str(), info)) id = info->TypeIndex;
    g_typeIds.emplace(std::move(key), id);
    return id;
}

// Depth-first search through the type's own fields, then its base classes.
int32_t FindFieldLocked(ULONG typeId, const std::wstring& field, int32_t baseOffset, int depth) {
    if (depth > 32) return -1;
    std::vector<std::pair<ULONG, int32_t>> bases;
    for (ULONG child : Children(typeId)) {
        DWORD tag = 0;
        if (!TypeInfo(child, TI_GET_SYMTAG, tag)) continue;
        if (tag == SymTagData) {
            DWORD off = 0;
            if (!TypeInfo(child, TI_GET_OFFSET, off)) continue;  // static member
            if (TypeName(child) == field) return baseOffset + int32_t(off);
        } else if (tag == SymTagBaseClass) {
            DWORD off = 0, baseType = 0;
            TypeInfo(child, TI_GET_OFFSET, off);
            if (TypeInfo(child, TI_GET_TYPE, baseType)) bases.emplace_back(baseType, int32_t(off));
        }
    }
    for (auto [baseType, off] : bases) {
        int32_t r = FindFieldLocked(baseType, field, baseOffset + off, depth + 1);
        if (r >= 0) return r;
    }
    return -1;
}

}  // namespace

bool Load() {
    std::lock_guard lock(g_mutex);
    if (g_base) return true;

    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    std::wstring dir(exe, n);
    dir = dir.substr(0, dir.find_last_of(L"\\/"));

    // No SYMOPT_DEFERRED_LOADS: we want the PDB loaded now (we're off the game thread),
    // and with deferred loads the module reports SymDeferred until the first lookup.
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_FAIL_CRITICAL_ERRORS);
    if (!SymInitializeW(kSession, dir.c_str(), FALSE)) {
        log::Error("SymInitialize failed: {}", GetLastError());
        return false;
    }
    auto moduleBase = reinterpret_cast<DWORD64>(GetModuleHandleW(nullptr));
    DWORD64 base = SymLoadModuleExW(kSession, nullptr, exe, nullptr, moduleBase, 0, nullptr, 0);
    if (!base) {
        log::Error("SymLoadModuleEx failed: {}", GetLastError());
        SymCleanup(kSession);
        return false;
    }

    IMAGEHLP_MODULEW64 mod = {};
    mod.SizeOfStruct = sizeof(mod);
    if (!SymGetModuleInfoW64(kSession, base, &mod) || mod.SymType != SymPdb || !mod.GlobalSymbols ||
        !mod.TypeInfo) {
        log::Error("PDB for the game exe not loaded (symtype {}, globals {}, types {})",
                   int(mod.SymType), int(mod.GlobalSymbols), int(mod.TypeInfo));
        SymCleanup(kSession);
        return false;
    }
    g_base = base;
    return true;
}

uintptr_t Address(std::string_view name, int paramCount) {
    std::lock_guard lock(g_mutex);
    if (!g_base) return 0;

    struct Ctx {
        int paramCount;
        uintptr_t result = 0;
    } ctx{paramCount};

    auto cb = [](PSYMBOL_INFOW s, ULONG, PVOID user) -> BOOL {
        auto* c = static_cast<Ctx*>(user);
        if (c->paramCount >= 0) {
            if (s->Tag != SymTagFunction) return TRUE;
            DWORD count = 0;
            TypeInfo(s->TypeIndex, TI_GET_CHILDRENCOUNT, count);
            if (int(count) != c->paramCount) return TRUE;
        }
        c->result = static_cast<uintptr_t>(s->Address);
        return FALSE;  // stop
    };
    SymEnumSymbolsW(kSession, g_base, Widen(name).c_str(), cb, &ctx);
    return ctx.result;
}

int32_t Offset(std::string_view type, std::string_view field) {
    std::lock_guard lock(g_mutex);
    if (!g_base) return -1;
    std::string key = std::string(type) + "::" + std::string(field);
    if (auto it = g_offsets.find(key); it != g_offsets.end()) return it->second;
    int32_t off = -1;
    if (uint32_t id = TypeIdLocked(type)) off = FindFieldLocked(id, Widen(field), 0, 0);
    g_offsets.emplace(std::move(key), off);
    return off;
}

uint32_t SizeOf(std::string_view type) {
    std::lock_guard lock(g_mutex);
    if (!g_base) return 0;
    uint32_t id = TypeIdLocked(type);
    ULONG64 len = 0;
    return id && TypeInfo(id, TI_GET_LENGTH, len) ? uint32_t(len) : 0;
}

Function FunctionAt(uintptr_t address) {
    std::lock_guard lock(g_mutex);
    if (!g_base) return {};
    alignas(SYMBOL_INFOW) char buf[sizeof(SYMBOL_INFOW) + MAX_SYM_NAME * sizeof(WCHAR)] = {};
    auto* info = reinterpret_cast<SYMBOL_INFOW*>(buf);
    info->SizeOfStruct = sizeof(SYMBOL_INFOW);
    info->MaxNameLen = MAX_SYM_NAME;
    DWORD64 displacement = 0;
    if (!SymFromAddrW(kSession, address, &displacement, info)) return {};
    Function f;
    int n = WideCharToMultiByte(CP_UTF8, 0, info->Name, int(info->NameLen), nullptr, 0, nullptr, nullptr);
    f.name.resize(n);
    WideCharToMultiByte(CP_UTF8, 0, info->Name, int(info->NameLen), f.name.data(), n, nullptr, nullptr);
    f.start = uintptr_t(address - displacement);
    return f;
}

}  // namespace af::pdb
