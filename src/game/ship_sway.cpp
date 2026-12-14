#include "game/ship_sway.h"

#include <windows.h>

#include <algorithm>
#include <cmath>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/sway_math.h"
#include "game/ue.h"

namespace af::ship_sway {
namespace {

using sway::Rot;
using sway::Vec;

// void APlayerCameraManager::DoUpdateCamera(float). Works out the camera from scratch each frame
// and leaves it in CameraCache, which is what gets drawn, what the hands and the weapon in first
// person are then placed by, and what aiming goes by. So changing it there moves all of them
// together, and nothing of ours is in the next frame's camera.
using DoUpdateCameraFn = void(__fastcall*)(void* manager, float delta);
DoUpdateCameraFn origDoUpdateCamera = nullptr;

// APrimalRaft* APrimalCharacter::GetBasedOnRaft(bool, bool). With both false: the ship stood on,
// else the one whose seat is taken, else the one stood on a moment ago (so also during a jump).
using GetBasedOnRaftFn = void*(__fastcall*)(void* character, bool notTheLast, bool onlyTheLast);
GetBasedOnRaftFn fnGetBasedOnRaft = nullptr;

struct {
    int32_t cameraManager = -1;     // APlayerController::PlayerCameraManager
    int32_t viewTarget = -1;        // APlayerCameraManager::ViewTarget .Target
    int32_t pov = -1;               // APlayerCameraManager::CameraCache .POV
    int32_t location = -1, rotation = -1, aimRotation = -1, fov = -1;  // FMinimalViewInfo
    int32_t rootComponent = -1;     // AActor::RootComponent
    int32_t componentToWorld = -1;  // USceneComponent::ComponentToWorld (rotation quat, then translation)
    int32_t seat = -1;              // APrimalCharacter::SeatingStructure (weak pointer)
    int32_t eyeHeight = -1;         // APawn::BaseEyeHeight
} off;

constexpr float kHorizonShare = 0.8f;       // the horizon's tilt, of the line of sight's
constexpr float kMostLean = 20 / sway::kDegrees;  // a sinking ship leans further than is pleasant
constexpr double kSettle = 0.35;            // s, for boarding and leaving to fade by 1/e
constexpr float kNear = 800, kFar = 2000;   // cm: a camera further off than this watches the ship from outside
constexpr float kSightFov = 60;             // below this the view is zoomed in, and takes on less

// What's put on top of the ship's lean so that it never jumps: when the ship changes (boarding,
// leaving, stepping over to another) it starts as the difference and fades out.
Vec applied, carry;
void* lastShip = nullptr;
bool told = false;

void* ShipOf(void* pawn) {
    __try {
        return fnGetBasedOnRaft(pawn, false, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool RootTransform(void* actor, float (&quat)[4], Vec& location) {
    void* root = nullptr;
    return SafeRead(actor, off.rootComponent, root) && SafeRead(root, off.componentToWorld, quat) &&
           SafeRead(root, off.componentToWorld + 16, location);
}

// The ship whose sway the camera should have, and its lean.
void* FindShip(void* pawn, Vec& lean) {
    bool seated = false;
    if (ue::ReadBoolProperty(pawn, "bIsOnSeatingStructure", seated) && seated) {
        // Cannons and the like are laid by where the player looks, not by the camera.
        void* seat = ue::ReadWeakObject(pawn, off.seat);
        if (seat && ue::IsA(seat, "PrimalStructureTurretBallista")) return nullptr;
    }
    void* ship = ShipOf(pawn);
    float q[4] = {};
    Vec at;
    if (!ship || !RootTransform(ship, q, at)) return nullptr;
    Vec up = {2 * (q[0] * q[2] + q[3] * q[1]), 2 * (q[1] * q[2] - q[3] * q[0]), 1 - 2 * (q[0] * q[0] + q[1] * q[1])};
    if (!std::isfinite(up.x) || !std::isfinite(up.y) || !std::isfinite(up.z)) return nullptr;
    lean = sway::Lean(up, kMostLean);
    return ship;
}

float Fade(float v, float from, float to) {
    float t = std::clamp((v - from) / (to - from), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

void Apply(void* manager, float delta) {
    void *controller = ue::LocalPlayerController(), *mine = nullptr;
    if (!controller || !SafeRead(controller, off.cameraManager, mine) || mine != manager) return;

    float share = std::clamp(config::GetFloat("gameplay:shipSway", 50), 0.0f, 100.0f) / 100;
    void *pawn = ue::LocalPawn(), *target = nullptr;
    bool own = share > 0 && pawn && ue::IsA(pawn, "ShooterCharacter") &&
               SafeRead(manager, off.viewTarget, target) && target == pawn;
    if (!own) {  // off, dead, or looking through something else's eyes
        applied = carry = {};
        lastShip = nullptr;
        return;
    }

    Vec lean;
    void* ship = FindShip(pawn, lean);
    if (ship != lastShip) carry = applied - lean;
    lastShip = ship;
    carry = carry * static_cast<float>(std::exp(-std::max(delta, 0.0f) / kSettle));
    applied = lean + carry;
    if (sway::Length(applied) < 1e-5f) return;

    auto* pov = static_cast<uint8_t*>(manager) + off.pov;
    Vec at, feet;
    Rot look, aim;
    float fov = 0, quat[4] = {}, eyes = 0;
    if (!SafeRead(pov, off.location, at) || !SafeRead(pov, off.rotation, look) ||
        !SafeRead(pov, off.aimRotation, aim) || !SafeRead(pov, off.fov, fov) ||
        !SafeRead(pawn, off.eyeHeight, eyes) || !RootTransform(pawn, quat, feet))
        return;

    // In third person the camera swings round the head, so you stay where you are in the picture.
    Vec head = feet + Vec{0, 0, eyes};
    Vec arm = at - head;
    float distance = sway::Length(arm);
    share *= 1 - Fade(distance, kNear, kFar);
    if (fov > 0) share *= std::min(fov / kSightFov, 1.0f);

    Vec turn = sway::Share(applied, sway::ToAxes(look).x, share, share * kHorizonShare);
    Rot newLook = sway::Turn(look, turn), newAim = sway::Turn(aim, turn);
    Vec newAt = at + (sway::Turn(arm, turn) - arm) * Fade(distance, 60, 150);
    if (!std::isfinite(newLook.pitch + newLook.yaw + newLook.roll + newAt.x + newAt.y + newAt.z)) return;
    SafeCopy(pov + off.location, &newAt, sizeof(newAt));
    SafeCopy(pov + off.rotation, &newLook, sizeof(newLook));
    if (std::isfinite(newAim.pitch + newAim.yaw + newAim.roll)) SafeCopy(pov + off.aimRotation, &newAim, sizeof(newAim));

    if (ship && !told) {
        told = true;
        log::Info("ship sway: aboard a {}, leaning {:.1f} deg; camera {:.0f} cm from the head, pitch {:.1f} -> {:.1f}, "
                  "roll {:.1f} -> {:.1f}",
                  ue::ClassName(ship), sway::Length(lean) * sway::kDegrees, distance, look.pitch, newLook.pitch, look.roll,
                  newLook.roll);
    }
}

void __fastcall DoUpdateCameraDetour(void* manager, float delta) {
    origDoUpdateCamera(manager, delta);
    Apply(manager, delta);
}

}  // namespace

bool Init() {
    int32_t cache = pdb::Offset("APlayerCameraManager", "CameraCache"), pov = pdb::Offset("FCameraCacheEntry", "POV");
    int32_t view = pdb::Offset("APlayerCameraManager", "ViewTarget"), target = pdb::Offset("FTViewTarget", "Target");
    off.pov = cache < 0 || pov < 0 ? -1 : cache + pov;
    off.viewTarget = view < 0 || target < 0 ? -1 : view + target;
    off.cameraManager = pdb::Offset("APlayerController", "PlayerCameraManager");
    off.location = pdb::Offset("FMinimalViewInfo", "Location");
    off.rotation = pdb::Offset("FMinimalViewInfo", "Rotation");
    off.aimRotation = pdb::Offset("FMinimalViewInfo", "AimRotation");
    off.fov = pdb::Offset("FMinimalViewInfo", "FOV");
    off.rootComponent = pdb::Offset("AActor", "RootComponent");
    off.componentToWorld = pdb::Offset("USceneComponent", "ComponentToWorld");
    off.seat = pdb::Offset("APrimalCharacter", "SeatingStructure");
    off.eyeHeight = pdb::Offset("APawn", "BaseEyeHeight");
    for (int32_t o : {off.pov, off.viewTarget, off.cameraManager, off.location, off.rotation, off.aimRotation, off.fov,
                      off.rootComponent, off.componentToWorld, off.seat, off.eyeHeight}) {
        if (o < 0) {
            log::Error("ship sway: missing field offsets");
            return false;
        }
    }
    fnGetBasedOnRaft = reinterpret_cast<GetBasedOnRaftFn>(pdb::Address("APrimalCharacter::GetBasedOnRaft", 2));
    uintptr_t update = pdb::Address("APlayerCameraManager::DoUpdateCamera", 1);
    if (!fnGetBasedOnRaft || !update) {
        log::Error("ship sway: camera functions not found");
        return false;
    }
    return hooks::Install("APlayerCameraManager::DoUpdateCamera", update, &DoUpdateCameraDetour, &origDoUpdateCamera);
}

}  // namespace af::ship_sway
