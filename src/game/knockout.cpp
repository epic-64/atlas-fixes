#include "game/knockout.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <type_traits>
#include <utility>

#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::knockout {
namespace {

// bool APrimalDinoCharacter::Die(float damage, const FDamageEvent&, AController* killer, AActor* causer).
// Sailors are dinos to the game. Everything that kills goes through it, and is done when it says no.
using DieFn = bool(__fastcall*)(void* self, float damage, const void* event, void* killer, void* causer);
// Below the world: this hides them for good, whatever Die says.
using FellFn = void(__fastcall*)(void* self, const void* damageType);
using SetModeFn = void(__fastcall*)(void* movement, int32_t mode, uint8_t custom);
using NameFn = void*(__fastcall*)(ue::FName* self, const void* text, int32_t find, bool);
using ClassFn = void*(__fastcall*)();
using LoadObjectFn = void*(__fastcall*)(void* cls, void* outer, const wchar_t* name, const wchar_t* file, uint32_t flags, void* sandbox, bool);
// float UAnimInstance::PlaySlotAnimation(UAnimSequenceBase*, FName slot, float blendIn, float blendOut, float rate)
using PlaySlotFn = float(__fastcall*)(void* instance, void* sequence, uint64_t slot, float blendIn, float blendOut, float rate);
using MontageSetFn = void(__fastcall*)(void* instance, void* montage, float value);
using MontagePositionFn = float(__fastcall*)(void* instance, void* montage);
using MontageStopFn = void(__fastcall*)(void* instance, float blendOut, void* montage);
using MontageActiveFn = bool(__fastcall*)(void* instance, void* montage);
using CurrentMontageFn = void*(__fastcall*)(void* instance);

DieFn origDie = nullptr;
FellFn origFell = nullptr;
SetModeFn fnSetMode = nullptr;
NameFn fnName = nullptr;
ClassFn fnSequenceClass = nullptr;
LoadObjectFn fnLoad = nullptr;
PlaySlotFn fnPlaySlot = nullptr;
MontageSetFn fnSetRate = nullptr, fnSetPosition = nullptr;
MontagePositionFn fnPosition = nullptr;
MontageStopFn fnStop = nullptr;
MontageActiveFn fnActive = nullptr;
CurrentMontageFn fnCurrent = nullptr;
bool (*g_refuse)(void*) = nullptr;
bool g_animates = false;

struct {
    int32_t status = -1, current = -1, max = -1, movement = -1, mode = -1, velocity = -1, mesh = -1, animInstance = -1, length = -1;
} off;

constexpr uint8_t kNone = 0, kWalking = 1, kFalling = 2;  // EMovementMode
constexpr int kHealth = 0, kFood = 4;                     // EPrimalCharacterStatusValue
constexpr float kBlend = 0.25f;
constexpr wchar_t kFall[] = L"/Game/Atlas/Human/Male/Animations/TPV/Behavior/HM_TPV_Death_Front.HM_TPV_Death_Front";

template <typename Fn>
bool Guarded(Fn&& fn) {
    __try {
        fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename T>
T Read(const void* object, int32_t offset, T fallback = {}) {
    T v = fallback;
    return object && SafeRead(object, offset, v) ? v : fallback;
}

void* Anims(const void* character) {
    void* instance = Read<void*>(Read<void*>(character, off.mesh), off.animInstance);
    return instance && ue::IsLive(instance) ? instance : nullptr;
}

// FName(const TCHAR*) and FName(const char*) look the same from here: whichever it is, the right
// text gives the right name.
uint64_t FullBody() {
    static uint64_t slot = 0;
    static bool tried = false;
    if (tried) return slot;
    tried = true;
    alignas(8) static const wchar_t wide[32] = L"FullBodySlot";
    alignas(8) static const char narrow[32] = "FullBodySlot";
    for (const void* text : {static_cast<const void*>(wide), static_cast<const void*>(narrow)}) {
        ue::FName name{};
        static_assert(sizeof(name) == sizeof(slot));
        if (!Guarded([&] { fnName(&name, text, 1, true); }) || ue::NameToString(name) != "FullBodySlot") continue;
        std::memcpy(&slot, &name, sizeof(slot));
        break;
    }
    if (!slot) log::Error("knockout: no name for the body's animation slot");
    return slot;
}

bool __fastcall DieDetour(void* self, float damage, const void* event, void* killer, void* causer) {
    if (g_refuse(self)) {
        Heal(self, 0.02f, 0);
        return false;
    }
    return origDie(self, damage, event, killer, causer);
}

void __fastcall FellDetour(void* self, const void* damageType) {
    if (!g_refuse(self)) origFell(self, damageType);
}

}  // namespace

void Heal(void* character, float health, float food) {
    void* status = Read<void*>(character, off.status);
    if (!status) return;
    for (const auto& [stat, share] : {std::pair{kHealth, health}, std::pair{kFood, food}}) {
        const int32_t at = stat * int32_t(sizeof(float));
        const float most = Read<float>(status, off.max + at), now = Read<float>(status, off.current + at), least = most * share;
        if (most > 0 && !(now >= least)) SafeCopy(static_cast<uint8_t*>(status) + off.current + at, &least, sizeof(least));
    }
}

void Lie(void* character, Body& body) {
    // On the ground their feet are taken from them, so the AI can't walk them about. Not on a ship:
    // it would sail away from under them.
    void* movement = Read<void*>(character, off.movement);
    const uint8_t mode = Read<uint8_t>(movement, off.mode, 0xFF);
    if (movement && mode == kWalking && body.held) {
        const float still[3] = {};
        SafeCopy(static_cast<uint8_t*>(movement) + off.velocity, still, sizeof(still));
        Guarded([&] { fnSetMode(movement, kNone, 0); });
    }
    void* anims = g_animates ? Anims(character) : nullptr;
    if (!anims) return;
    const bool active = body.montage && ue::IsLive(body.montage) && [&] {
        bool a = false;
        Guarded([&] { a = fnActive(anims, body.montage); });
        return a;
    }();
    if (!active) {
        const bool again = body.montage != nullptr;  // something was played over it: straight back to lying
        void* sequence = nullptr;
        Guarded([&] {
            if (void* cls = fnSequenceClass()) sequence = fnLoad(cls, nullptr, kFall, nullptr, 0, nullptr, true);
        });
        const uint64_t slot = FullBody();
        body.montage = nullptr;
        float lasts = 0;
        if (sequence && slot)
            Guarded([&] {
                lasts = fnPlaySlot(anims, sequence, slot, again ? 0.0f : kBlend, kBlend, 1.0f);
                if (lasts > 0) body.montage = fnCurrent(anims);
            });
        if (!body.montage) {
            static bool told = false;
            if (!told) log::Error("knockout: the fall can't be played (sequence {}, lasts {:.1f})", sequence != nullptr, lasts);
            told = true;
            g_animates = false;
            return;
        }
        if (again) Guarded([&] { fnSetPosition(anims, body.montage, std::max(0.0f, Read<float>(body.montage, off.length) - kBlend - 0.1f)); });
    }
    const float end = Read<float>(body.montage, off.length) - kBlend - 0.12f;
    Guarded([&] {
        if (fnPosition(anims, body.montage) >= end) fnSetRate(anims, body.montage, 0.0f);  // and stays down
    });
}

void Rise(void* character, Body& body) {
    void* anims = body.montage && ue::IsLive(body.montage) ? Anims(character) : nullptr;
    if (anims) Guarded([&] { fnStop(anims, 0.5f, body.montage); });
    body.montage = nullptr;
    void* movement = Read<void*>(character, off.movement);
    if (movement && Read<uint8_t>(movement, off.mode, 0xFF) == kNone) Guarded([&] { fnSetMode(movement, kFalling, 0); });
}

bool Init(bool (*refuse)(void*)) {
    const struct {
        const char *type, *field;
        int32_t* out;
    } fields[] = {
        {"APrimalCharacter", "MyCharacterStatusComponent", &off.status},
        {"UPrimalCharacterStatusComponent", "CurrentStatusValues", &off.current},
        {"UPrimalCharacterStatusComponent", "MaxStatusValues", &off.max},
        {"ACharacter", "CharacterMovement", &off.movement},
        {"UCharacterMovementComponent", "MovementMode", &off.mode},
        {"UCharacterMovementComponent", "Velocity", &off.velocity},
        {"ACharacter", "Mesh", &off.mesh},
        {"USkeletalMeshComponent", "AnimScriptInstance", &off.animInstance},
        {"UAnimSequenceBase", "SequenceLength", &off.length},
    };
    for (const auto& f : fields)
        if ((*f.out = pdb::Offset(f.type, f.field)) < 0) {
            log::Error("knockout: {}::{} not found", f.type, f.field);
            return false;
        }
    g_animates = true;
    auto find = [&](auto& fn, const char* name, int params) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(pdb::Address(name, params));
        if (!fn) log::Error("knockout: {} not found; they won't be seen to fall", name), g_animates = false;
    };
    find(fnName, "FName::FName", 3);
    find(fnSequenceClass, "UAnimSequence::StaticClass", 0);
    find(fnLoad, "StaticLoadObject", 7);
    find(fnPlaySlot, "UAnimInstance::PlaySlotAnimation", 5);
    find(fnSetRate, "UAnimInstance::Montage_SetPlayRate", 2);
    find(fnSetPosition, "UAnimInstance::Montage_SetPosition", 2);
    find(fnPosition, "UAnimInstance::Montage_GetPosition", 1);
    find(fnStop, "UAnimInstance::Montage_Stop", 2);
    find(fnActive, "UAnimInstance::Montage_IsActive", 1);
    find(fnCurrent, "UAnimInstance::GetCurrentActiveMontage", 0);
    fnSetMode = reinterpret_cast<SetModeFn>(pdb::Address("UCharacterMovementComponent::SetMovementMode", 2));
    const uintptr_t die = pdb::Address("APrimalDinoCharacter::Die", 4), fell = pdb::Address("APrimalDinoCharacter::FellOutOfWorld", 1);
    if (!fnSetMode || !die || !fell) {
        log::Error("knockout: symbols missing");
        return false;
    }
    g_refuse = refuse;
    if (!hooks::Install("APrimalDinoCharacter::Die", die, &DieDetour, &origDie)) return false;
    return hooks::Install("APrimalDinoCharacter::FellOutOfWorld", fell, &FellDetour, &origFell);
}

}  // namespace af::knockout
