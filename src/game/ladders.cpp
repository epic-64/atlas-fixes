#include "game/ladders.h"

#include <windows.h>

#include <algorithm>
#include <cmath>

#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::ladders {
namespace {

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

// void APrimalStructureLadder::StartClimbingLadder(AShooterCharacter*)
using StartFn = void(__fastcall*)(void* ladder, void* character);
// FVector APrimalStructureLadder::GetLadderStartClimbLocation(bool bottom): returned through a pointer
using StartLocationFn = Vec3*(__fastcall*)(void* ladder, Vec3* out, bool bottom);
using ForwardFn = Vec3*(__fastcall*)(const void* actor, Vec3* out);
using SetLocationFn = bool(__fastcall*)(void* actor, const Vec3* at, bool sweep);
StartFn origStart = nullptr;
StartLocationFn fnStartLocation = nullptr;
ForwardFn fnForward = nullptr;
SetLocationFn fnSetLocation = nullptr;

struct {
    int32_t root = -1, componentToWorld = -1, capsule = -1, radius = -1;
} off;

bool Where(const void* actor, Vec3& at) {
    void* root = nullptr;
    return SafeRead(actor, off.root, root) && SafeRead(root, off.componentToWorld + 16, at) && std::isfinite(at.x) &&
           std::isfinite(at.y) && std::isfinite(at.z);
}

// The ladder's line and outward direction: its bottom climb point and forward vector. The game
// puts a climber at a point on the line minus forward * capsule radius, so outside is the side
// forward points away from.
bool Frame(void* ladder, Vec3& bottom, Vec3& top, Vec3& forward) {
    __try {
        fnStartLocation(ladder, &bottom, true);
        fnStartLocation(ladder, &top, false);
        fnForward(ladder, &forward);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Place(void* character, const Vec3& at) {
    __try {
        return fnSetLocation(character, &at, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

float Side(const Vec3& p, const Vec3& line, const Vec3& forward) {  // horizontal, along forward
    return (p.x - line.x) * forward.x + (p.y - line.y) * forward.y;
}

void __fastcall StartDetour(void* ladder, void* character) {
    Vec3 before, bottom, top, forward;
    const bool known = character && Where(character, before) && Frame(ladder, bottom, top, forward);
    origStart(ladder, character);
    Vec3 after;
    if (!known || !Where(character, after)) return;
    const float flat = std::sqrt(forward.x * forward.x + forward.y * forward.y);
    if (flat < 0.5f) return;  // a ladder lying down: nothing to say about sides
    forward = {forward.x / flat, forward.y / flat, 0};
    const float from = Side(before, bottom, forward), to = Side(after, bottom, forward);
    // Reached from outside, put inside; a refused climb leaves the character where they were.
    if (from >= 0 || to <= 0) return;
    float radius = 34;
    void* capsule = nullptr;
    if (SafeRead(character, off.capsule, capsule) && capsule) SafeRead(capsule, off.radius, radius);
    radius = std::clamp(radius, 10.0f, 100.0f);
    const float back = to + radius;  // to the outside, a capsule's radius off the ladder line
    const Vec3 fixed{after.x - forward.x * back, after.y - forward.y * back, after.z};
    const bool moved = Place(character, fixed);
    log::Info("ladders: {} got on from outside ({:.0f} cm) but was put inside ({:.0f} cm); moved back out {}", ue::ObjectName(ladder),
              from, to, moved ? "" : "failed");
}

}  // namespace

bool Init() {
    off.root = pdb::Offset("AActor", "RootComponent");
    off.componentToWorld = pdb::Offset("USceneComponent", "ComponentToWorld");
    off.capsule = pdb::Offset("ACharacter", "CapsuleComponent");
    off.radius = pdb::Offset("UCapsuleComponent", "CapsuleRadius");
    fnStartLocation = reinterpret_cast<StartLocationFn>(pdb::Address("APrimalStructureLadder::GetLadderStartClimbLocation", 1));
    fnForward = reinterpret_cast<ForwardFn>(pdb::Address("AActor::GetActorForwardVector", 0));
    fnSetLocation = reinterpret_cast<SetLocationFn>(pdb::Address("AActor::SetActorLocation", 2));
    const uintptr_t start = pdb::Address("APrimalStructureLadder::StartClimbingLadder", 1);
    if (off.root < 0 || off.componentToWorld < 0 || off.capsule < 0 || off.radius < 0 || !fnStartLocation || !fnForward ||
        !fnSetLocation || !start) {
        log::Error("ladders: symbols missing");
        return false;
    }
    return hooks::Install("APrimalStructureLadder::StartClimbingLadder", start, &StartDetour, &origStart);
}

}  // namespace af::ladders
