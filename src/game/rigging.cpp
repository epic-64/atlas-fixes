#include "game/rigging.h"

#include <windows.h>

#include <intrin.h>

#include <string>
#include <type_traits>
#include <unordered_set>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/canvas_text.h"
#include "game/options.h"
#include "game/rigging_math.h"
#include "game/safe_read.h"
#include "game/ue.h"

// A climb is the game's own ladder climb (APrimalStructureLadder::StartClimbingLadder), minus the
// ladder: the same flags, the weapon put away, the character attached to the ship's structure, and
// APrimalStructureLadder::EndClimbingLadder to end it, which undoes all that and copes with there
// being no ladder. No ladder is placed, so nothing of this gets into the save.
//
// Ladders use movement mode Custom/0, which AShooterCharacter::Tick ends when there's no ladder.
// We use Custom/7: the game's PhysCustom does nothing for it, and ours moves the character.

namespace af::rigging {
namespace {

using sway::Rot;

using PhysCustomFn = void(__fastcall*)(void* movement, float delta, int iterations);
using EndClimbingFn = void(__fastcall*)(void* character, bool lateralJump, const Vec* jump);  // static
using UseFn = void(__fastcall*)(void* controller, bool gamepad);
using StartJumpFn = void(__fastcall*)(void* character);
using LadderTransformFn = Transform*(__fastcall*)(void* character, Transform* result);
// The mode is an int: passed as a byte, the rest of the register is junk, and the game then doesn't
// see Custom and drops the custom mode.
using SetModeFn = void(__fastcall*)(void* movement, int32_t mode, uint8_t custom);
using AttachFn = void(__fastcall*)(void* character, void* component);
using SetLocationFn = bool(__fastcall*)(void* actor, const Vec* location, bool sweep);
using SetRotationFn = bool(__fastcall*)(void* actor, const Rot* rotation);
using SetControlFn = void(__fastcall*)(void* controller, const Rot* rotation);
using EnableIkFn = void(__fastcall*)(void* character, bool enable, bool force);
using FlagFn = void(__fastcall*)(void* character, bool flag);
using QueryFlagFn = bool(__fastcall*)(void* character, bool flag);
using QueryFn = bool(__fastcall*)(void* character);
using ShipOfFn = void*(__fastcall*)(void* character, bool notTheLast, bool onlyTheLast);

PhysCustomFn origPhysCustom = nullptr;
EndClimbingFn origEndClimbing = nullptr;
UseFn origUsePress = nullptr, origUseRelease = nullptr;
StartJumpFn origStartJump = nullptr, origPushedThroughWalls = nullptr;
LadderTransformFn origLadderTransform = nullptr;
SetModeFn fnSetMode = nullptr;
AttachFn fnAttach = nullptr;
SetLocationFn fnSetLocation = nullptr;
SetRotationFn fnSetRotation = nullptr;
SetControlFn fnSetControl = nullptr;
EnableIkFn fnEnableIk = nullptr;
FlagFn fnGiveDefaultWeapon = nullptr;
QueryFlagFn fnIsCarrying = nullptr;
QueryFn fnIsFirstPerson = nullptr;
ShipOfFn fnShipOf = nullptr;

struct {
    int32_t root = -1, toWorld = -1;  // AActor, USceneComponent
    int32_t movement = -1, mode = -1, customMode = -1, velocity = -1;
    int32_t capsule = -1, halfHeight = -1, radius = -1;       // ACharacter::CapsuleComponent
    int32_t weapon = -1, defaultWeapon = -1, hadWeapon = -1;  // the last: mask kHadWeapon
    int32_t wallCheck = -1;  // where the check against being pushed through walls last saw the character
    int32_t sails = -1, sailMesh = -1, mesh = -1, bones = -1;
    int32_t cameraManager = -1, pov = -1, povLocation = -1, povRotation = -1;
} off;

constexpr uint8_t kWalking = 1, kFalling = 2, kCustom = 5, kOurs = 7;  // EMovementMode, and our custom one
constexpr uint8_t kHadWeapon = 2;
constexpr float kReach = 230;     // cm from the body to the net, over the rail
constexpr float kSpeed = 200;     // cm/s up and down
constexpr float kSideSpeed = 90;  // across
constexpr float kGap = 8;         // between the capsule and the ropes
constexpr float kGetOn = 0.35f, kIntoNest = 1.0f, kOntoDeck = 0.45f;  // s

enum class Stage { None, On, Climb, Nest, Deck };
enum class Offer { None, Up, Down };

uint64_t g_tick = 2;

// A walking key. The game reports each twice a frame, to the controller and to the character, and
// the second time as 0, because the first has used it up. So zeros say nothing: a key is let go of
// once it has stopped reporting.
struct Key {
    float value = 0;
    uint64_t tick = 0;

    void Report(float v) {
        if (std::fabs(v) > 0.01f) value = std::clamp(v, -1.0f, 1.0f), tick = g_tick;
    }
    float Now() const { return tick + 1 >= g_tick ? value : 0; }
};

struct Climb {
    Stage stage = Stage::None;
    void *character = nullptr, *movement = nullptr, *sail = nullptr, *component = nullptr;
    int side = 0;
    float z = kLowest, u = 0;  // where on the net
    float time = 0;            // in this stage
    Vec from;                  // where it began, in the mesh's space so it goes with the ship
    bool overEdge = false;     // climbing on from the crow's nest: the way round its edge
    Vec deck;                  // where the climber stood on deck, in the mesh's space
    bool hasDeck = false;
    Key forward, right;
    ULONGLONG began = 0;
} climb;

struct {
    Offer kind = Offer::None;
    void *character = nullptr, *sail = nullptr, *component = nullptr;
    int side = 0;
    float u = 0;
} offer;

bool g_ready = false, g_ending = false, g_swallowRelease = false;
std::unordered_set<void*> g_told;  // the sails described in the log

template <typename Fn>
bool Guarded(Fn&& fn) {
    __try {
        fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// --- Reading the game -------------------------------------------------------------------

bool BodyOf(void* character, Vec& at, float& halfHeight, float& radius) {
    void *root = nullptr, *capsule = nullptr;
    Transform t;
    if (!SafeRead(character, off.root, root) || !SafeRead(root, off.toWorld, t)) return false;
    at = t.t;
    halfHeight = 88, radius = 30;
    if (SafeRead(character, off.capsule, capsule)) {
        SafeRead(capsule, off.halfHeight, halfHeight);
        SafeRead(capsule, off.radius, radius);
    }
    return std::isfinite(at.x + at.y + at.z) && halfHeight > 10 && halfHeight < 400 && radius > 5 && radius < 200;
}

bool ReadNet(void* component, int side, Net& net) {
    ue::TArray<Transform> bones{};
    net.side = side;
    return SafeRead(component, off.toWorld, net.world) && SafeRead(component, off.bones, bones) && bones.data &&
           bones.num == kBones && SafeCopy(&net.mast, bones.data + kMast, sizeof(Transform)) &&
           SafeCopy(&net.net, bones.data + kNet[side], sizeof(Transform)) && net.Plausible();
}

// The mast's mesh component if it has nets we know. Other masts are named in the log once.
void* MeshOf(void* sail) {
    void *component = nullptr, *mesh = nullptr;
    if (!ue::IsA(sail, "PrimalStructureSail") || !SafeRead(sail, off.sailMesh, component) ||
        !SafeRead(component, off.mesh, mesh))
        return nullptr;
    const std::string name = ue::ObjectName(mesh);
    if (name == "SK_Small_Mast_RIG") return component;
    static std::string last;
    if (name != last) {
        last = name;
        log::Info("rigging: {} has the mast {}, whose nets we don't know", ue::ClassName(sail), name);
    }
    return nullptr;
}

bool Camera(Vec& eye, Vec& look) {
    void *controller = ue::LocalPlayerController(), *manager = nullptr;
    Rot r;
    if (!controller || !SafeRead(controller, off.cameraManager, manager) ||
        !SafeRead(manager, off.pov + off.povLocation, eye) || !SafeRead(manager, off.pov + off.povRotation, r))
        return false;
    look = sway::ToAxes(r).x;
    return std::isfinite(look.x + look.y + look.z + eye.x + eye.y + eye.z);
}

bool Flag(void* object, const char* name) {
    bool v = false;
    ue::ReadBoolProperty(object, name, v);
    return v;
}

// --- Climbing ---------------------------------------------------------------------------

// Where the climber's middle is at height z, and which way they face: the net, from outside.
void OnNet(const Net& net, float z, float u, float radius, Vec& at, Rot& facing) {
    const Net::Frame f = net.FrameAt(z);
    at = net.At(z, u) + f.out * (radius + kGap);
    const Vec x = f.out * -1;
    facing = sway::ToRot({x, sway::Cross(f.up, x), f.up});
}

void Enter(Stage stage, Vec bodyInMesh) {
    climb.stage = stage;
    climb.time = 0;
    climb.from = bodyInMesh;
}

void End(const char* why) {
    if (climb.stage == Stage::None || g_ending) return;
    g_ending = true;
    climb.stage = Stage::None;
    const Vec still;
    SafeCopy(static_cast<uint8_t*>(climb.movement) + off.velocity, &still, sizeof(still));
    const bool ok = Guarded([&] { origEndClimbing(climb.character, false, &still); });
    g_ending = false;
    log::Info("rigging: off the net at height {:.0f} after {:.1f} s, {}{}{}", climb.z, (GetTickCount64() - climb.began) / 1000.0, why,
              climb.forward.tick ? "" : " (no forward or back key came)", ok ? "" : " (the game's call failed)");
}

void Physics(float delta) {
    Net net;
    Vec body;
    float half = 0, radius = 0;
    if (!ReadNet(climb.component, climb.side, net) || !BodyOf(climb.character, body, half, radius))
        return End("the net is gone");
    delta = std::clamp(delta, 0.0f, 0.1f);
    climb.time += delta;

    const float scale = std::max(std::fabs(net.world.s.z), 0.05f);
    const float edge = net.Sign() * (kNestEdge + (radius + kGap) / scale);
    const Vec nest{kNestX, net.Sign() * 85, kNestFloor + (half + 4) / scale};

    Vec at, speed;
    Rot facing;
    OnNet(net, climb.z, climb.u, radius, at, facing);
    bool done = false;
    const char* where = "";

    switch (climb.stage) {
        case Stage::On: {
            const float t = climb.time / (climb.overEdge ? kIntoNest : kGetOn);
            const Vec to = Unapply(net.world, at);
            at = Apply(net.world, climb.overEdge ? RoundTheEdge(to, climb.from, edge, 1 - t) : Lerp(climb.from, to, Ease(t)));
            if (t >= 1) climb.stage = Stage::Climb;
            break;
        }
        case Stage::Climb: {
            const float forward = climb.forward.Now(), right = climb.right.Now();
            const Net::Frame f = net.FrameAt(climb.z);
            climb.z += forward * kSpeed * delta / std::max(net.Stretch(climb.z), 0.05f);
            const float width = std::max(sway::Length(net.At(climb.z, 1) - net.At(climb.z, -1)) / 2, 10.0f);
            const Vec toRight = sway::Cross(f.up, f.out * -1);
            const float way = sway::Dot(toRight, f.across) >= 0 ? 1.0f : -1.0f;
            climb.u = std::clamp(climb.u + way * right * kSideSpeed * delta / width, -0.7f, 0.7f);
            speed = f.up * (forward * kSpeed);
            if (climb.z >= kHighest && forward > 0) Enter(Stage::Nest, Unapply(net.world, body));
            else if (climb.z <= kLowest && forward < 0) Enter(Stage::Deck, Unapply(net.world, body));
            climb.z = std::clamp(climb.z, kLowest, kHighest);
            OnNet(net, climb.z, climb.u, radius, at, facing);
            break;
        }
        case Stage::Nest:
            at = Apply(net.world, RoundTheEdge(climb.from, nest, edge, climb.time / kIntoNest));
            speed = net.FrameAt(climb.z).up * kSpeed;
            done = climb.time >= kIntoNest;
            where = "in the crow's nest";
            break;
        case Stage::Deck: {
            Vec to = climb.deck;
            if (!climb.hasDeck) {  // came from the crow's nest: just inside the rail
                to = net.InMesh(300, climb.u * 0.7f);
                to.y -= net.Sign() * 130 / scale;
                to.z = std::max(to.z, kDeck) + (half + 10) / scale;
            }
            at = Apply(net.world, Lerp(climb.from, to, Ease(climb.time / kOntoDeck)));
            done = climb.time >= kOntoDeck;
            where = "on deck";
            break;
        }
        default: return;
    }
    if (!std::isfinite(at.x + at.y + at.z + facing.pitch + facing.yaw + facing.roll)) return End("lost the net");

    SafeCopy(static_cast<uint8_t*>(climb.movement) + off.velocity, &speed, sizeof(speed));
    if (done) facing.pitch = facing.roll = 0;
    if (!Guarded([&] {
            fnSetLocation(climb.character, &at, false);
            fnSetRotation(climb.character, &facing);
        }))
        return End("couldn't be moved");
    if (done) SafeCopy(static_cast<uint8_t*>(climb.character) + off.wallCheck, &at, sizeof(at));
    if (done) End(where);
}

// In first person you'd be looking away from the net, as it's climbed from outside.
void FaceTheNet(void* controller, void* character, const Net& net, float radius) {
    if (!controller) return;
    Vec at;
    Rot facing;
    OnNet(net, climb.z, climb.u, radius, at, facing);
    const Rot look{20, facing.yaw, 0};
    Guarded([&] {
        if (fnIsFirstPerson(character)) fnSetControl(controller, &look);
    });
}

// Puts the weapon away as for a ladder; EndClimbingLadder takes it out again.
void PutWeaponAway(void* character) {
    void *weapon = nullptr, *usual = nullptr;
    uint8_t flags = 0;
    SafeRead(character, off.weapon, weapon);
    SafeRead(character, off.defaultWeapon, usual);
    if (!SafeRead(character, off.hadWeapon, flags)) return;
    const bool away = weapon && ue::ClassOf(weapon) != usual && !Flag(weapon, "bAllowOnLadder");
    flags = away ? uint8_t(flags | kHadWeapon) : uint8_t(flags & ~kHadWeapon);
    SafeCopy(static_cast<uint8_t*>(character) + off.hadWeapon, &flags, 1);
    if (away) Guarded([&] { fnGiveDefaultWeapon(character, false); });
}

void Start() {
    void *character = offer.character, *movement = nullptr, *sailRoot = nullptr;
    Net net;
    Vec body;
    float half = 0, radius = 0;
    if (!character || !SafeRead(character, off.movement, movement) || !SafeRead(offer.sail, off.root, sailRoot) ||
        !ReadNet(offer.component, offer.side, net) || !BodyOf(character, body, half, radius))
        return;

    const bool down = offer.kind == Offer::Down;
    if (climb.sail != offer.sail || climb.side != offer.side) climb.hasDeck = false;
    climb.character = character;
    climb.movement = movement;
    climb.sail = offer.sail;
    climb.component = offer.component;
    climb.side = offer.side;
    climb.u = std::clamp(offer.u, -0.6f, 0.6f);
    climb.z = down ? kHighest : kLowest;
    climb.overEdge = down;
    climb.forward = climb.right = {};
    climb.began = GetTickCount64();
    Enter(Stage::On, Unapply(net.world, body));
    if (!down) {
        climb.deck = climb.from;
        climb.deck.z += 3 / std::max(std::fabs(net.world.s.z), 0.05f);
        climb.hasDeck = true;
    }

    const bool ok = Guarded([&] {
        fnSetMode(movement, kCustom, kOurs);
        fnEnableIk(character, false, false);
        fnAttach(character, sailRoot);
    });
    const bool flagged = ue::WriteBoolProperty(character, "bIsClimbing", true);
    ue::WriteBoolProperty(movement, "bCanSlide", false);
    log::Info("rigging: {} the net on side {}, from ({:.0f}, {:.0f}, {:.0f}) in the mast's mesh{}{}", down ? "down" : "up",
              climb.side, climb.from.x, climb.from.y, climb.from.z, ok ? "" : "; starting failed",
              flagged ? "" : "; no climbing flag");
    uint8_t mode = 0, custom = 0;
    SafeRead(movement, off.mode, mode);
    SafeRead(movement, off.customMode, custom);
    if (!ok || mode != kCustom || custom != kOurs) {
        log::Error("rigging: the game didn't take our movement mode, it's {}/{}", mode, custom);
        return End("couldn't start");
    }
    PutWeaponAway(character);
    if (!down) FaceTheNet(ue::LocalPlayerController(), character, net, radius);
}

// --- What there is to climb -------------------------------------------------------------

void Describe(void* sail, void* component) {
    if (g_told.contains(sail)) return;
    Net net;
    void* root = nullptr;
    Transform at;
    if (!ReadNet(component, 1, net) || !SafeRead(sail, off.root, root) || !SafeRead(root, off.toWorld, at)) return;
    if (g_told.size() > 100) g_told.clear();
    g_told.insert(sail);
    const Vec foot = Unapply(at, net.At(kFoot)), low = Unapply(at, net.At(kLowest)), high = Unapply(at, net.At(kHighest));
    log::Info("rigging: {} scale {:.2f}; net from its foot ({:.0f}, {:.0f}, {:.0f}) by ({:.0f}, {:.0f}, {:.0f}) to "
              "({:.0f}, {:.0f}, {:.0f})",
              ue::ClassName(sail), net.world.s.z, foot.x, foot.y, foot.z, low.x, low.y, low.z, high.x, high.y, high.z);
}

void Look() {
    offer.kind = Offer::None;
    if (!config::GetBool("gameplay:climbRigging", true)) return;
    void *pawn = ue::LocalPawn(), *movement = nullptr, *ship = nullptr;
    uint8_t mode = 0;
    if (!pawn || !ue::IsA(pawn, "ShooterCharacter") || !SafeRead(pawn, off.movement, movement) ||
        !SafeRead(movement, off.mode, mode) || (mode != kWalking && mode != kFalling))
        return;
    if (Flag(pawn, "bIsRiding") || Flag(pawn, "bIsOnSeatingStructure") || Flag(pawn, "bIsSleeping")) return;
    bool carrying = true;
    Guarded([&] {
        ship = fnShipOf(pawn, false, false);
        carrying = fnIsCarrying(pawn, true);
    });
    if (!ship || carrying) return;

    Vec body, eye, look;
    float half = 0, radius = 0;
    if (!BodyOf(pawn, body, half, radius) || !Camera(eye, look)) return;

    ue::TArray<void*> sails{};
    if (!SafeRead(ship, off.sails, sails) || !sails.data || sails.num <= 0 || sails.num > 100) return;
    float nearest = kReach;
    for (int i = 0; i < sails.num; ++i) {
        void* sail = nullptr;
        if (!SafeRead(sails.data, i * 8, sail) || !ue::IsLive(sail)) continue;
        void* component = MeshOf(sail);
        if (!component) continue;
        Describe(sail, component);
        for (int side = 0; side < 2; ++side) {
            Net net;
            if (!ReadNet(component, side, net)) continue;
            const Vec in = Unapply(net.world, body);
            const bool nest = std::fabs(in.y) < kNestEdge + 15 && in.x > -70 && in.x < 215 && in.z > kNestFloor + 40 &&
                              in.z < kNestFloor + 260;
            if (nest) {  // looking down over this side
                const Vec out = Normal(Apply(net.world, {0, net.Sign(), 0}) - Apply(net.world, {0, 0, 0}));
                if (look.z < -0.2f && sway::Dot(look, out) > 0.35f) {
                    offer = {Offer::Down, pawn, sail, component, side, 0};
                    return;
                }
                continue;
            }
            if (in.z > 800) continue;
            float z = 0, u = 0;
            const float d = net.Distance(body, z, u);
            if (d < nearest && net.Seen(eye, look, kReach + sway::Length(eye - body) + 150)) {
                nearest = d;
                offer = {Offer::Up, pawn, sail, component, side, u};
            }
        }
    }
}

// --- Hooks ------------------------------------------------------------------------------

void __fastcall PhysCustomDetour(void* movement, float delta, int iterations) {
    uint8_t custom = 0;
    if (climb.stage != Stage::None && movement == climb.movement && SafeRead(movement, off.customMode, custom) &&
        custom == kOurs)
        return Physics(delta);
    origPhysCustom(movement, delta, iterations);
}

// Every tick the game looks whether the ship has pushed the character through one of its walls, and
// if so puts them back, ends the climb and lets them fall. Going round the edge of the crow's nest
// looks just like that, so it's skipped while climbing. It goes by where it last saw the character,
// which has to be kept up to date, or it would fetch them back down afterwards.
void __fastcall PushedThroughWallsDetour(void* character) {
    Vec body;
    float half = 0, radius = 0;
    if (climb.stage != Stage::None && character == climb.character && BodyOf(character, body, half, radius)) {
        SafeCopy(static_cast<uint8_t*>(character) + off.wallCheck, &body, sizeof(body));
        return;
    }
    origPushedThroughWalls(character);
}

// The game ends climbs for its own reasons too: being hit, knocked out, immobilised, ...
void __fastcall EndClimbingDetour(void* character, bool lateralJump, const Vec* jump) {
    if (!g_ending && climb.stage != Stage::None && character == climb.character) {
        const std::string by = "the game's doing: " + pdb::FunctionAt(uintptr_t(_ReturnAddress())).name;
        return End(by.c_str());
    }
    origEndClimbing(character, lateralJump, jump);
}

void __fastcall UsePressDetour(void* controller, bool gamepad) {
    if (g_ready && controller == ue::LocalPlayerController()) {
        if (climb.stage != Stage::None) {
            g_swallowRelease = true;
            return;
        }
        if (offer.kind != Offer::None && offer.character == ue::LocalPawn() && ue::IsLive(offer.sail)) {
            g_swallowRelease = true;
            Start();
            offer.kind = Offer::None;
            return;
        }
        g_swallowRelease = false;
    }
    origUsePress(controller, gamepad);
}

void __fastcall UseReleaseDetour(void* controller, bool gamepad) {
    if (g_swallowRelease && controller == ue::LocalPlayerController()) {
        g_swallowRelease = false;
        return;
    }
    origUseRelease(controller, gamepad);
}

void __fastcall StartJumpDetour(void* character) {
    if (climb.stage != Stage::None && character == climb.character) {
        if (climb.stage == Stage::Climb) End("let go");
        return;
    }
    origStartJump(character);
}

// The climbing animation goes by how far the character has moved along the ladder.
Transform* __fastcall LadderTransformDetour(void* character, Transform* result) {
    if (climb.stage != Stage::None && character == climb.character) {
        Transform t;
        if (SafeRead(climb.component, off.toWorld, t)) {
            t.s = {1, 1, 1};
            *result = t;
            return result;
        }
    }
    return origLadderTransform(character, result);
}

void Prompt(bool jump, const char* what) {
    static std::string useKey, jumpKey;
    static ULONGLONG read = 0;
    const ULONGLONG now = GetTickCount64();
    if (!read || now - read > 5000) {
        read = now;
        useKey = options::KeyOf("Use");
        jumpKey = options::KeyOf("Jump");
        if (useKey.empty()) useKey = "E";
        if (jumpKey.empty()) jumpKey = "Space";
    }
    canvas_text::AddPrompt("[" + (jump ? jumpKey : useKey) + "] : " + what);
}

}  // namespace

bool OnMoveForward(void* character, float value) {
    if (climb.stage == Stage::None || character != climb.character) return false;
    climb.forward.Report(value);
    return true;
}

bool OnMoveRight(void* character, float value) {
    if (climb.stage == Stage::None || character != climb.character) return false;
    climb.right.Report(value);
    return true;
}

void Update() {
    if (!g_ready) return;
    ++g_tick;
    if (climb.stage == Stage::None) {
        Look();
        if (offer.kind != Offer::None) Prompt(false, offer.kind == Offer::Up ? "Climb Rigging" : "Climb Down");
        return;
    }
    offer.kind = Offer::None;
    if (ue::LocalPawn() != climb.character || !ue::IsLive(climb.character)) {
        climb = Climb{};  // died, or left the world: nothing left to put right
        return;
    }
    uint8_t mode = 0, custom = 0;
    SafeRead(climb.movement, off.mode, mode);
    SafeRead(climb.movement, off.customMode, custom);
    if (!ue::IsLive(climb.sail) || !ue::IsLive(climb.component)) End("the mast is gone");
    else if (Flag(climb.character, "bIsSleeping") || Flag(climb.character, "bIsDead")) End("out cold");
    else if (mode != kCustom || custom != kOurs) End("the game moves the character otherwise");
    else if (climb.stage == Stage::Climb && GetTickCount64() - climb.began < 5000) Prompt(true, "Let Go");
}

bool Init() {
    off.root = pdb::Offset("AActor", "RootComponent");
    off.toWorld = pdb::Offset("USceneComponent", "ComponentToWorld");
    off.movement = pdb::Offset("ACharacter", "CharacterMovement");
    off.mode = pdb::Offset("UCharacterMovementComponent", "MovementMode");
    off.customMode = pdb::Offset("UCharacterMovementComponent", "CustomMovementMode");
    off.velocity = pdb::Offset("UCharacterMovementComponent", "Velocity");
    off.capsule = pdb::Offset("ACharacter", "CapsuleComponent");
    off.halfHeight = pdb::Offset("UCapsuleComponent", "CapsuleHalfHeight");
    off.radius = pdb::Offset("UCapsuleComponent", "CapsuleRadius");
    off.weapon = pdb::Offset("APrimalCharacter", "CurrentWeapon");
    off.defaultWeapon = pdb::Offset("APrimalCharacter", "DefaultWeapon");
    off.hadWeapon = pdb::Offset("AShooterCharacter", "bHadWeaponWhenStartedClimbingLadder");
    off.wallCheck = pdb::Offset("APrimalCharacter", "LastHitWallSweepCheckLocation");
    off.sails = pdb::Offset("APrimalRaft", "AttachedSails");
    off.sailMesh = pdb::Offset("APrimalStructureSail", "MySkeletalMeshComp");
    off.mesh = pdb::Offset("USkinnedMeshComponent", "SkeletalMesh");
    off.bones = pdb::Offset("USkinnedMeshComponent", "SpaceBases");
    off.cameraManager = pdb::Offset("APlayerController", "PlayerCameraManager");
    const int32_t cache = pdb::Offset("APlayerCameraManager", "CameraCache"), pov = pdb::Offset("FCameraCacheEntry", "POV");
    off.pov = cache < 0 || pov < 0 ? -1 : cache + pov;
    off.povLocation = pdb::Offset("FMinimalViewInfo", "Location");
    off.povRotation = pdb::Offset("FMinimalViewInfo", "Rotation");
    for (int32_t o : {off.root, off.toWorld, off.movement, off.mode, off.customMode, off.velocity, off.capsule,
                      off.halfHeight, off.radius, off.weapon, off.defaultWeapon, off.hadWeapon, off.wallCheck, off.sails, off.sailMesh,
                      off.mesh, off.bones, off.cameraManager, off.pov, off.povLocation, off.povRotation}) {
        if (o < 0) {
            log::Error("rigging: missing field offsets");
            return false;
        }
    }

    bool all = true;
    auto find = [&](auto& fn, const char* name, int params) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(pdb::Address(name, params));
        if (!fn) log::Error("rigging: {} not found", name);
        all &= fn != nullptr;
    };
    find(fnSetMode, "UCharacterMovementComponent::SetMovementMode", 2);
    find(fnAttach, "AShooterCharacter::AttachToLadder_Implementation", 1);
    find(fnSetLocation, "AActor::SetActorLocation", 2);
    find(fnSetRotation, "AActor::SetActorRotation", 1);
    find(fnSetControl, "AShooterPlayerController::SetControlRotation", 1);
    find(fnEnableIk, "APrimalCharacter::SetEnableIK", 2);
    find(fnGiveDefaultWeapon, "AShooterCharacter::ServerGiveDefaultWeapon_Implementation", 1);
    find(fnIsCarrying, "APrimalCharacter::IsCarryingSomething", 1);
    find(fnIsFirstPerson, "AShooterCharacter::IsFirstPerson", 0);
    find(fnShipOf, "APrimalCharacter::GetBasedOnRaft", 2);
    PhysCustomFn physics = nullptr;
    EndClimbingFn end = nullptr;
    UseFn press = nullptr, release = nullptr;
    StartJumpFn jump = nullptr, walls = nullptr;
    LadderTransformFn ladder = nullptr;
    find(physics, "UShooterCharacterMovement::PhysCustom", 2);
    find(end, "APrimalStructureLadder::EndClimbingLadder", 3);
    find(press, "AShooterPlayerController::OnUsePress", 1);
    find(release, "AShooterPlayerController::OnUseRelease", 1);
    find(jump, "APrimalCharacter::OnStartJump", 0);
    find(walls, "AShooterCharacter::CheckAndHandleBasedPlayersBeingPushedThroughWalls", 0);
    find(ladder, "AShooterCharacter::GetLadderComponentToWorld", 0);
    if (!all) return false;

    auto hook = [](const char* name, auto target, auto detour, auto* original) {
        return hooks::Install(name, reinterpret_cast<uintptr_t>(target), detour, original);
    };
    g_ready = hook("UShooterCharacterMovement::PhysCustom", physics, &PhysCustomDetour, &origPhysCustom) &&
              hook("APrimalStructureLadder::EndClimbingLadder", end, &EndClimbingDetour, &origEndClimbing) &&
              hook("APrimalCharacter::OnStartJump", jump, &StartJumpDetour, &origStartJump) &&
              hook("AShooterCharacter::CheckAndHandleBasedPlayersBeingPushedThroughWalls", walls, &PushedThroughWallsDetour,
                   &origPushedThroughWalls) &&
              hook("AShooterCharacter::GetLadderComponentToWorld", ladder, &LadderTransformDetour, &origLadderTransform) &&
              hook("AShooterPlayerController::OnUseRelease", release, &UseReleaseDetour, &origUseRelease) &&
              hook("AShooterPlayerController::OnUsePress", press, &UsePressDetour, &origUsePress);
    return g_ready;
}

}  // namespace af::rigging
