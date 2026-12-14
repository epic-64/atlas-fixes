#include "game/free_camera.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <string>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/rigging.h"
#include "game/safe_read.h"
#include "game/state.h"
#include "game/ue.h"

namespace af::free_camera {
namespace {

// bool AShooterCharacter::IsFirstPerson() and IsInCombat(), both take only `this`.
// IsInCombat is the game's combat mode (the toggle on the reload key), with or without a
// weapon: unarmed it reads a character flag, armed it asks the weapon.
using CharacterQueryFn = bool(__fastcall*)(void* character);
CharacterQueryFn fnIsFirstPerson = nullptr, fnIsInCombat = nullptr;

struct {
    int32_t currentWeapon = -1;   // APrimalCharacter::CurrentWeapon
    int32_t movement = -1;        // ACharacter::CharacterMovement
    int32_t movementMode = -1;    // UCharacterMovementComponent::MovementMode (byte)
    int32_t rotationRate = -1;    // UCharacterMovementComponent::RotationRate (FRotator: pitch, yaw, roll)
    int32_t weaponState = -1;     // AShooterWeapon::CurrentState
    int32_t lastFireTime = -1;    // AShooterWeapon::LastFireTime (double, world time)
    int32_t controller = -1;      // APawn::Controller
    int32_t controlRotation = -1; // AController::ControlRotation (FRotator: pitch, yaw, roll)
    int32_t rootComponent = -1;   // AActor::RootComponent
    int32_t componentToWorld = -1;  // USceneComponent::ComponentToWorld (FTransform; rotation quat first)
} off;

// Movement input. APrimalCharacter::MoveForward / MoveRight build the walking direction from
// the camera's pitch but the *character's* yaw, then pass it to APawn::AddMovementInput (the
// FVector by pointer). In vanilla the character always faces the camera, so that's the same;
// in free mode it would make W mean "the way the character faces". While free mode is on we
// rotate those directions about the vertical by (camera yaw - character yaw), so W is always
// away from the camera and S toward it, and the character turns to walk forward.
using MoveFn = void(__fastcall*)(void* character, float value);
using AddMovementInputFn = void(__fastcall*)(void* pawn, const float* direction, float scale, bool force);
MoveFn origMoveForward = nullptr, origMoveRight = nullptr;
AddMovementInputFn origAddMovementInput = nullptr;
void* rebasePawn = nullptr;  // set while inside MoveForward/MoveRight of the free-mode pawn

constexpr uint8_t kWalking = 1, kFalling = 2, kSwimming = 3;  // EMovementMode in this engine
constexpr float kTurnRate = 540;     // deg/s, turning toward the walking direction
constexpr float kAttackTurnRate = 1440;  // deg/s, turning to the camera to attack
constexpr double kAttackHold = 0.8;  // s after the last swing to keep facing the camera

enum class Mode { Vanilla, Free, FaceCamera };

// What the game had before we took over, put back when we hand control back.
struct Saved {
    void* pawn = nullptr;
    void* movement = nullptr;
    bool useYaw = false, orient = false, desired = false, requireAccel = false;
    float yawRate = 0;
} saved;
Mode current = Mode::Vanilla;

// Calls a query; `unsure` if it faults.
bool Query(CharacterQueryFn fn, void* pawn, bool unsure) {
    if (!fn) return unsure;
    __try {
        return fn(pawn);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return unsure;
    }
}

bool Flag(void* object, const char* name) {
    bool v = false;
    ue::ReadBoolProperty(object, name, v);
    return v;
}

Mode Wanted(void* pawn, void* movement) {
    if (!config::GetBool("gameplay:freeCamera", true)) return Mode::Vanilla;
    if (Flag(pawn, "bIsRiding") || Flag(pawn, "bIsOnSeatingStructure")) return Mode::Vanilla;
    uint8_t mode = 0;
    if (!SafeRead(movement, off.movementMode, mode)) return Mode::Vanilla;
    if (mode != kWalking && mode != kFalling && mode != kSwimming) return Mode::Vanilla;  // ladders, flying, ...
    if (Query(fnIsFirstPerson, pawn, true)) return Mode::Vanilla;  // unsure: leave the game alone
    bool combat = fnIsInCombat ? Query(fnIsInCombat, pawn, true)
                               : state::Get().player.In(state::StatusState::CombatState);
    if (combat) return Mode::Vanilla;

    void* weapon = nullptr;
    SafeRead(pawn, off.currentWeapon, weapon);
    if (weapon) {  // swinging, or just swung (a pick at a rock, say), faces the camera
        int32_t ws = 0;
        double last = -1;
        SafeRead(weapon, off.weaponState, ws);
        SafeRead(weapon, off.lastFireTime, last);
        double now = ue::WorldTime();
        bool swinging = ws == 1 || Flag(weapon, "bWantsToFire") || Flag(weapon, "bWantsToAltFire") ||
                        (last > 0 && now >= 0 && now - last < kAttackHold);
        if (swinging) return Mode::FaceCamera;
    }
    return Mode::Free;
}

void Write(void* pawn, void* movement, bool useYaw, bool orient, bool desired, bool requireAccel, float yawRate) {
    ue::WriteBoolProperty(pawn, "bUseControllerRotationYaw", useYaw);
    ue::WriteBoolProperty(movement, "bOrientRotationToMovement", orient);
    ue::WriteBoolProperty(movement, "bUseControllerDesiredRotation", desired);
    ue::WriteBoolProperty(movement, "bRequireAccelerationForUseControllerDesiredRotation", requireAccel);
    SafeCopy(static_cast<uint8_t*>(movement) + off.rotationRate + 4, &yawRate, sizeof(yawRate));
}

void Restore() {
    if (saved.pawn && saved.pawn == ue::LocalPawn())
        Write(saved.pawn, saved.movement, saved.useYaw, saved.orient, saved.desired, saved.requireAccel,
              saved.yawRate);
    saved = {};
}

// Yaw in degrees of a unit quaternion (x, y, z, w).
float QuatYaw(const float q[4]) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    return std::atan2(2 * (w * z + x * y), 1 - 2 * (y * y + z * z)) * 57.29578f;
}

// Camera yaw minus character yaw, in degrees. False if anything can't be read.
bool YawDelta(void* pawn, float& delta) {
    void *controller = nullptr, *root = nullptr;
    float control[3] = {}, quat[4] = {};
    if (!SafeRead(pawn, off.controller, controller) || !controller) return false;
    if (!SafeRead(pawn, off.rootComponent, root) || !root) return false;
    if (!SafeRead(controller, off.controlRotation, control)) return false;
    if (!SafeRead(root, off.componentToWorld, quat)) return false;
    delta = control[1] - QuatYaw(quat);
    return std::isfinite(delta);
}

void __fastcall AddMovementInputDetour(void* pawn, const float* direction, float scale, bool force) {
    float delta = 0;
    if (pawn && pawn == rebasePawn && direction && YawDelta(pawn, delta)) {
        float r = delta / 57.29578f, c = std::cos(r), sn = std::sin(r);
        float rotated[3] = {direction[0] * c - direction[1] * sn, direction[0] * sn + direction[1] * c, direction[2]};
        return origAddMovementInput(pawn, rotated, scale, force);
    }
    origAddMovementInput(pawn, direction, scale, force);
}

// Marks the call as free-mode input when it is; nests safely.
struct Rebase {
    void* previous;
    explicit Rebase(void* character) : previous(rebasePawn) {
        if (current != Mode::Vanilla && character == saved.pawn) rebasePawn = character;
    }
    ~Rebase() { rebasePawn = previous; }
};

void __fastcall MoveForwardDetour(void* character, float value) {
    if (rigging::OnMoveForward(character, value)) return;
    Rebase rebase(character);
    origMoveForward(character, value);
}

void __fastcall MoveRightDetour(void* character, float value) {
    if (rigging::OnMoveRight(character, value)) return;
    Rebase rebase(character);
    origMoveRight(character, value);
}

}  // namespace

bool Init() {
    off.currentWeapon = pdb::Offset("APrimalCharacter", "CurrentWeapon");
    off.movement = pdb::Offset("ACharacter", "CharacterMovement");
    off.movementMode = pdb::Offset("UCharacterMovementComponent", "MovementMode");
    off.rotationRate = pdb::Offset("UCharacterMovementComponent", "RotationRate");
    off.weaponState = pdb::Offset("AShooterWeapon", "CurrentState");
    off.lastFireTime = pdb::Offset("AShooterWeapon", "LastFireTime");
    fnIsFirstPerson = reinterpret_cast<CharacterQueryFn>(pdb::Address("AShooterCharacter::IsFirstPerson", 0));
    fnIsInCombat = reinterpret_cast<CharacterQueryFn>(pdb::Address("AShooterCharacter::IsInCombat", 0));
    if (!fnIsInCombat) log::Error("free camera: IsInCombat not found; using the combat status");
    off.controller = pdb::Offset("APawn", "Controller");
    off.controlRotation = pdb::Offset("AController", "ControlRotation");
    off.rootComponent = pdb::Offset("AActor", "RootComponent");
    off.componentToWorld = pdb::Offset("USceneComponent", "ComponentToWorld");
    for (int32_t o : {off.currentWeapon, off.movement, off.movementMode, off.rotationRate, off.weaponState,
                      off.lastFireTime, off.controller, off.controlRotation, off.rootComponent,
                      off.componentToWorld}) {
        if (o < 0) {
            log::Error("free camera: missing field offsets");
            return false;
        }
    }
    if (!fnIsFirstPerson) log::Error("free camera: IsFirstPerson not found; assuming third person");

    uintptr_t forward = pdb::Address("APrimalCharacter::MoveForward", 1);
    uintptr_t right = pdb::Address("APrimalCharacter::MoveRight", 1);
    uintptr_t add = pdb::Address("APawn::AddMovementInput", 3);
    if (!forward || !right || !add) {
        log::Error("free camera: movement input functions not found");
        off.movement = -1;  // without camera-relative input, free mode would steer wrong
        return false;
    }
    bool ok = hooks::Install("APawn::AddMovementInput", add, &AddMovementInputDetour, &origAddMovementInput) &&
              hooks::Install("APrimalCharacter::MoveForward", forward, &MoveForwardDetour, &origMoveForward) &&
              hooks::Install("APrimalCharacter::MoveRight", right, &MoveRightDetour, &origMoveRight);
    if (!ok) off.movement = -1;
    return ok;
}

void Update(double) {
    if (off.movement < 0) return;
    void* pawn = ue::LocalPawn();
    void* movement = nullptr;
    if (pawn && ue::IsA(pawn, "ShooterCharacter")) SafeRead(pawn, off.movement, movement);
    if (!movement) {
        saved = {};  // no character (dead, loading, driving something): nothing to restore onto
        current = Mode::Vanilla;
        return;
    }
    if (saved.pawn && saved.pawn != pawn) {  // respawned: the old pawn is gone
        saved = {};
        current = Mode::Vanilla;
    }

    Mode want = Wanted(pawn, movement);
    if (want == Mode::Vanilla) {
        if (current != Mode::Vanilla) Restore();
        current = Mode::Vanilla;
        return;
    }
    if (current == Mode::Vanilla) {
        saved.pawn = pawn;
        saved.movement = movement;
        ue::ReadBoolProperty(pawn, "bUseControllerRotationYaw", saved.useYaw);
        ue::ReadBoolProperty(movement, "bOrientRotationToMovement", saved.orient);
        ue::ReadBoolProperty(movement, "bUseControllerDesiredRotation", saved.desired);
        ue::ReadBoolProperty(movement, "bRequireAccelerationForUseControllerDesiredRotation", saved.requireAccel);
        SafeRead(movement, off.rotationRate + 4, saved.yawRate);
        log::Info("free camera: on (game had useYaw={} orient={} desired={} yawRate={})", saved.useYaw, saved.orient,
                  saved.desired, saved.yawRate);
    }
    // Re-asserted every tick: the game may flip these itself (e.g. on landing or emotes).
    if (want == Mode::Free)
        Write(pawn, movement, false, true, false, false, std::max(saved.yawRate, kTurnRate));
    else
        Write(pawn, movement, false, false, true, false, kAttackTurnRate);
    if (want != current && current != Mode::Vanilla)
        log::Info("free camera: {}", want == Mode::Free ? "free" : "facing camera to attack");
    current = want;
}

}  // namespace af::free_camera
