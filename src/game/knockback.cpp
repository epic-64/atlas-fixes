#include "game/knockback.h"

#include <windows.h>

#include <algorithm>
#include <cmath>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::knockback {
namespace {

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

// Every hit on a character pushes through here (players, crew, beasts). It adds the push to the
// movement component's PendingImpulseToApply, which the next movement tick adds to the velocity,
// switching to falling first if there's any z in it (ApplyAccumulatedForces).
using DamageMomentumFn = void(__fastcall*)(void* self, float damage, const void* event, void* instigator, void* causer);
DamageMomentumFn origDamageMomentum = nullptr;
// Some creatures' attacks may throw by this instead; only noted in the log for now.
using LaunchFn = void(__fastcall*)(void* self, const Vec3* velocity, bool overrideXY, bool overrideZ);
LaunchFn origLaunch = nullptr;

int32_t offMovement = -1;  // ACharacter::CharacterMovement
int32_t offPending = -1;   // UCharacterMovementComponent::PendingImpulseToApply
int32_t offMode = -1;      // UCharacterMovementComponent::MovementMode
constexpr uint8_t kWalking = 1;

float Length(const Vec3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

bool NotedLately(double& last) {
    const double now = double(GetTickCount64()) / 1000;
    if (now - last < 0.5) return true;
    last = now;
    return false;
}

void __fastcall DamageMomentumDetour(void* self, float damage, const void* event, void* instigator, void* causer) {
    void* movement = nullptr;
    Vec3 before, after;
    uint8_t mode = 0;
    const bool known = SafeRead(self, offMovement, movement) && movement && SafeRead(movement, offPending, before) &&
                       SafeRead(movement, offMode, mode);
    origDamageMomentum(self, damage, event, instigator, causer);
    if (!known || !SafeRead(movement, offPending, after)) return;
    const Vec3 push{after.x - before.x, after.y - before.y, after.z - before.z};
    const float size = Length(push);
    if (!(size > 0.01f)) return;
    const bool you = self == ue::LocalPawn();
    const float share = std::clamp(you ? config::GetFloat("combat:knockbackYou", 15) : config::GetFloat("combat:knockbackOthers", 30), 0.0f, 100.0f) / 100;
    if (share < 0.999f) {
        const Vec3 gentler{before.x + push.x * share, before.y + push.y * share, before.z + (mode == kWalking ? 0 : push.z * share)};
        SafeCopy(reinterpret_cast<uint8_t*>(movement) + offPending, &gentler, sizeof(gentler));
    }
    static double noted = 0;
    if (!NotedLately(noted))
        log::Info("knockback: {} hit by {}: the game's push {:.0f} cm/s, {:.0f} of it up; {:.0f}% kept", you ? "you" : ue::ClassName(self),
                  causer ? ue::ClassName(causer) : "?", size, push.z, share * 100);
}

void __fastcall LaunchDetour(void* self, const Vec3* velocity, bool overrideXY, bool overrideZ) {
    static double noted = 0;
    Vec3 v;
    if (self == ue::LocalPawn() && SafeRead(velocity, 0, v) && !NotedLately(noted))
        log::Info("knockback: you were launched by something else, {:.0f} cm/s, {:.0f} of it up", Length(v), v.z);
    origLaunch(self, velocity, overrideXY, overrideZ);
}

}  // namespace

bool Init() {
    offMovement = pdb::Offset("ACharacter", "CharacterMovement");
    offPending = pdb::Offset("UCharacterMovementComponent", "PendingImpulseToApply");
    offMode = pdb::Offset("UCharacterMovementComponent", "MovementMode");
    const uintptr_t momentum = pdb::Address("APrimalCharacter::ApplyDamageMomentum", 4);
    if (offMovement < 0 || offPending < 0 || offMode < 0 || !momentum) {
        log::Error("knockback: symbols missing");
        return false;
    }
    if (const uintptr_t launch = pdb::Address("ACharacter::LaunchCharacter", 3))
        hooks::Install("ACharacter::LaunchCharacter", launch, &LaunchDetour, &origLaunch);
    return hooks::Install("APrimalCharacter::ApplyDamageMomentum", momentum, &DamageMomentumDetour, &origDamageMomentum);
}

}  // namespace af::knockback
