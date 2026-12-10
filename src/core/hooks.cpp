#include "core/hooks.h"

#include <MinHook.h>

#include "core/log.h"

namespace af::hooks {

bool Init() {
    MH_STATUS s = MH_Initialize();
    if (s != MH_OK && s != MH_ERROR_ALREADY_INITIALIZED) {
        log::Error("MH_Initialize: {}", MH_StatusToString(s));
        return false;
    }
    return true;
}

void Shutdown() {
    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
}

bool Install(const char* label, void* target, void* detour, void** original) {
    if (!target) {
        log::Error("hook {}: target address is null", label);
        return false;
    }
    MH_STATUS s = MH_CreateHook(target, detour, original);
    if (s == MH_OK) s = MH_EnableHook(target);
    if (s != MH_OK) {
        log::Error("hook {}: {}", label, MH_StatusToString(s));
        return false;
    }
    log::Info("hooked {} at {}", label, target);
    return true;
}

}  // namespace af::hooks
