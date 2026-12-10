#pragma once

#include <cstdint>

namespace af::hooks {

bool Init();
void Shutdown();

// Detours `target` to `detour`; *original receives a callable trampoline. Enabled immediately.
bool Install(const char* label, void* target, void* detour, void** original);

template <typename Fn>
bool Install(const char* label, uintptr_t target, Fn detour, Fn* original) {
    return Install(label, reinterpret_cast<void*>(target), reinterpret_cast<void*>(detour),
                   reinterpret_cast<void**>(original));
}

}  // namespace af::hooks
