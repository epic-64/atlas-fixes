#include "game/ship_spots.h"

#include <windows.h>

#include <intrin.h>

#include <type_traits>
#include <unordered_map>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/canvas_text.h"
#include "game/rigging.h"
#include "game/safe_read.h"
#include "game/ship_spots_math.h"
#include "game/ue.h"

namespace af::ship_spots {
namespace {

// What the player is aiming at, for everything to do with Use. The prompt is drawn from it, and the
// key acts on it.
using AimedFn = void*(__fastcall*)(void* controller, void** component, int32_t* bodyIndex, bool force);
using ShipOfFn = void*(__fastcall*)(void* character, bool notTheLast, bool onlyTheLast);
using AttachedShipFn = void*(__fastcall*)(void* structure);
using CanAnchorFn = bool(__fastcall*)(void* hull);
using AnchorFn = void(__fastcall*)(void* hull);
using ShowInventoryFn = void*(__fastcall*)(void* hud, void* inventory);
AimedFn origAimed = nullptr;
ShipOfFn fnShipOf = nullptr;
AttachedShipFn fnAttachedShip = nullptr;
CanAnchorFn fnCanAnchor = nullptr;
AnchorFn fnAnchor = nullptr;
ShowInventoryFn fnShowInventory = nullptr;

struct {
    int32_t root = -1, toWorld = -1, role = -1, team = -1, created = -1;
    int32_t hull = -1, dock = -1, shipInventory = -1, accessDistance = -1;
    int32_t canAnchor = -1, hullMesh = -1, mesh = -1, renderData = -1, bounds = -1;
    int32_t movement = -1, mode = -1, weapon = -1;
    int32_t cameraManager = -1, pov = -1, povRotation = -1, hud = -1;
} off;

constexpr uint8_t kAuthority = 3;              // ENetRole: this game runs the world the ship is in
constexpr uint8_t kWalking = 1, kFalling = 2;  // EMovementMode
constexpr double kFreePickup = 35;  // s; the game lets you take back what you just placed for 30
constexpr double kLoading = 10;     // s after a world opens: what appears then was loaded, not placed

// The game's functions that show the prompt and act on the key, and APrimalStructure's own handler
// of the use menu (and of the classes that only pass it on).
uintptr_t g_useCode[6] = {}, g_plainUse[3] = {}, g_tryUse = 0;
int g_tryUseSlot = -1;  // -1: not looked for yet

bool g_ready = false;
uint64_t g_tick = 0, g_otherTick = ~0ull;  // the tick something with a use of its own was aimed at
void* g_world = nullptr;
double g_worldOpened = 0;

struct {
    Spot spot = Spot::None;
    void *pawn = nullptr, *ship = nullptr, *hull = nullptr;
    bool usable = false;
    float length = 0;
} offer;

template <typename Fn>
bool Guarded(Fn&& fn) {
    __try {
        fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Flag(const void* object, const char* name) {
    bool v = false;
    return object && ue::ReadBoolProperty(object, name, v) && v;
}

template <typename T>
T Value(const void* base, int32_t offset, T otherwise = {}) {
    T v{};
    return SafeRead(base, offset, v) ? v : otherwise;
}

bool On() { return config::UiEnabled() && config::GetBool("gameplay:shipSpots", true); }

bool ReadHull(void* ship, void*& actor, Hull& hull) {
    void *component = nullptr, *mesh = nullptr, *render = nullptr;
    Vec bounds[2];  // FBoxSphereBounds: Origin, BoxExtent
    if (!SafeRead(ship, off.hull, actor) || !SafeRead(actor, off.hullMesh, component) || !SafeRead(component, off.mesh, mesh) ||
        !SafeRead(component, off.toWorld, hull.world) || !SafeRead(mesh, off.renderData, render) || !SafeRead(render, off.bounds, bounds))
        return false;
    hull.middle = bounds[0];
    hull.extent = bounds[1];
    return hull.Plausible();
}

// A ship with the two places: the player's own, afloat, with a hull we can measure. Others keep the
// prompts everywhere: that's how they are claimed, or launched from a dock.
bool HasSpots(void* ship, void* controller, void*& actor, Hull& hull) {
    return ship && !Value<void*>(ship, off.dock) && Value<uint8_t>(ship, off.role) == kAuthority &&
           Value<int32_t>(ship, off.team, -1) == Value<int32_t>(controller, off.team, -2) && ReadHull(ship, actor, hull);
}

// --- Parts that are only part of the ship ------------------------------------------------

// Whether a structure has no use of its own: it leaves the use menu to APrimalStructure.
bool IsPlain(void* structure) {
    static std::unordered_map<void*, bool> known;  // by class
    void* cls = ue::ClassOf(structure);
    if (auto it = known.find(cls); it != known.end()) return it->second;
    bool plain = false;
    if (g_tryUseSlot == -1) g_tryUseSlot = ue::FindVirtualSlot(structure, "PrimalStructure", g_tryUse);
    uintptr_t* table = nullptr;
    if (ue::IsA(structure, "PrimalStructureShipHull")) plain = true;
    else if (g_tryUseSlot >= 0 && SafeRead(structure, 0, table)) {
        const uintptr_t use = Value<uintptr_t>(table, g_tryUseSlot * int32_t(sizeof(void*)));
        for (uintptr_t p : g_plainUse) plain |= use && use == p;
        plain = plain && !Flag(structure, "bBlueprintMultiUseEntries");
    }
    log::Info("ship spots: {} {}", ue::ClassName(structure), plain ? "is only a part of the ship" : "has a use of its own");
    return known.emplace(cls, plain).first->second;
}

bool JustPlaced(void* structure) {
    const double created = Value<double>(structure, off.created), now = ue::WorldTime();
    return created > g_worldOpened + kLoading && now - created < kFreePickup;
}

bool IsQuiet(void* actor, void* controller) {
    void *ship = nullptr, *hullActor = nullptr;
    Hull hull;
    if (ue::IsA(actor, "PrimalRaft")) ship = actor;
    else if (!ue::IsA(actor, "PrimalStructure") || !IsPlain(actor) || JustPlaced(actor)) return false;
    else Guarded([&] { ship = fnAttachedShip(actor); });
    if (!HasSpots(ship, controller, hullActor, hull)) return false;
    return !Flag(Value<void*>(ue::LocalPawn(), off.weapon), "bWeaponAllowsUsingRepairBoxResources");
}

// Others ask too, such as weapons and the inventory key: they go on as before.
bool IsUseCode(uintptr_t address) {
    static std::unordered_map<uintptr_t, bool> known;
    if (auto it = known.find(address); it != known.end()) return it->second;
    const uintptr_t start = pdb::FunctionAt(address).start;
    bool use = false;
    for (uintptr_t f : g_useCode) use |= f && f == start;
    return known.emplace(address, use).first->second;
}

void* __fastcall AimedDetour(void* controller, void** component, int32_t* bodyIndex, bool force) {
    void* actor = origAimed(controller, component, bodyIndex, force);
    if (!actor || !g_ready || controller != ue::LocalPlayerController() || !IsUseCode(uintptr_t(_ReturnAddress())) || !On()) return actor;
    if (!IsQuiet(actor, controller)) {
        if (Flag(actor, "bEnableMultiUse")) g_otherTick = g_tick;
        return actor;
    }
    if (component) *component = nullptr;
    if (bodyIndex) *bodyIndex = -1;
    return nullptr;
}

// --- The two places ----------------------------------------------------------------------

void Look() {
    offer.spot = Spot::None;
    if (!On() || rigging::WantsUse() || g_otherTick == g_tick) return;
    void *pawn = ue::LocalPawn(), *controller = ue::LocalPlayerController(), *root = nullptr, *manager = nullptr, *ship = nullptr;
    if (!pawn || !controller || !ue::IsA(pawn, "ShooterCharacter")) return;
    const uint8_t mode = Value<uint8_t>(Value<void*>(pawn, off.movement), off.mode);
    if (mode != kWalking && mode != kFalling) return;
    if (Flag(pawn, "bIsRiding") || Flag(pawn, "bIsOnSeatingStructure") || Flag(pawn, "bIsSleeping")) return;
    Guarded([&] { ship = fnShipOf(pawn, false, false); });
    void* actor = nullptr;
    Hull hull;
    Transform body;
    sway::Rot view;
    if (!HasSpots(ship, controller, actor, hull) || !SafeRead(pawn, off.root, root) || !SafeRead(root, off.toWorld, body) ||
        !SafeRead(controller, off.cameraManager, manager) || !SafeRead(manager, off.pov + off.povRotation, view))
        return;

    static void* told = nullptr;
    if (told != ship) {
        told = ship;
        log::Info("ship spots: aboard {}, its hull {:.0f} long from x {:.0f} to {:.0f}", ue::ClassName(ship), hull.Length(),
                  hull.middle.x - hull.extent.x, hull.middle.x + hull.extent.x);
    }

    const Spot spot = SpotAt(hull, body.t, sway::ToAxes(view).x);
    if (spot == Spot::None) return;
    offer = {spot, pawn, ship, actor, true, hull.Length()};
    if (spot == Spot::Bow) return canvas_text::AddKeyPrompt("Use", "E", "Ship Details");
    if (!Value<uint8_t>(actor, off.canAnchor)) {  // it has none
        offer.spot = Spot::None;
        return;
    }
    // As the ship's own menu decides it.
    bool can = false;
    const bool moving = Flag(actor, "IsAnchoring");
    if (!moving) Guarded([&] { can = fnCanAnchor(actor); });
    offer.usable = can;
    if (moving) canvas_text::AddPrompt("The anchor is moving");
    else if (!can) canvas_text::AddPrompt(Flag(actor, "IsAnchored") ? "Can't raise the anchor now" : "Can't anchor here");
    else canvas_text::AddKeyPrompt("Use", "E", Flag(actor, "IsAnchored") ? "Raise Anchor" : "Drop Anchor");
}

void ShowPage(void* controller) {
    void *hud = Value<void*>(controller, off.hud), *inventory = Value<void*>(offer.ship, off.shipInventory);
    if (!hud || !inventory) return log::Error("ship spots: the ship has no page");
    // The page closes by itself beyond 10 m from the middle of the ship, which the bow of a big one is.
    const float reach = offer.length / 2 + 1000;
    if (Value<float>(inventory, off.accessDistance, reach) < reach)
        SafeCopy(static_cast<uint8_t*>(inventory) + off.accessDistance, &reach, sizeof(reach));
    void* page = nullptr;
    const bool ok = Guarded([&] { page = fnShowInventory(hud, inventory); });
    if (!ok || !page) log::Error("ship spots: the ship's page didn't open{}", ok ? "" : " (the game's call failed)");
}

}  // namespace

bool OnUse(void* controller) {
    if (!g_ready || offer.spot == Spot::None || offer.pawn != ue::LocalPawn() || !ue::IsLive(offer.ship) || !ue::IsLive(offer.hull))
        return false;
    const Spot spot = offer.spot;
    offer.spot = Spot::None;
    if (spot == Spot::Bow) {
        ShowPage(controller);
    } else if (offer.usable) {
        const bool down = Flag(offer.hull, "IsAnchored");
        const bool ok = Guarded([&] { fnAnchor(offer.hull); });
        log::Info("ship spots: {} the anchor{}", down ? "raising" : "dropping", ok ? "" : " failed");
    }
    return true;
}

void Update() {
    if (!g_ready) return;
    if (void* world = ue::World(); world != g_world) {
        g_world = world;
        g_worldOpened = ue::WorldTime();
    }
    Look();
    ++g_tick;
}

bool Init() {
    if (!rigging::HasUseKey()) {
        log::Error("ship spots: no hold of the Use key");  // then the prompts had better stay
        return false;
    }
    off.root = pdb::Offset("AActor", "RootComponent");
    off.toWorld = pdb::Offset("USceneComponent", "ComponentToWorld");
    off.role = pdb::Offset("AActor", "Role");
    off.team = pdb::Offset("AActor", "TargetingTeam");
    off.created = pdb::Offset("AActor", "CreationTime");
    off.hull = pdb::Offset("APrimalRaft", "MyShipHull");
    off.dock = pdb::Offset("APrimalRaft", "MyShipDock");
    off.shipInventory = pdb::Offset("APrimalCharacter", "MyInventoryComponent");
    off.accessDistance = pdb::Offset("UPrimalInventoryComponent", "MaxInventoryAccessDistance");
    off.canAnchor = pdb::Offset("APrimalStructureShipHull", "CanAnchor");
    off.hullMesh = pdb::Offset("APrimalStructure", "MyStaticMesh");
    off.mesh = pdb::Offset("UStaticMeshComponent", "StaticMesh");
    off.renderData = pdb::Offset("UStaticMesh", "RenderData");
    off.bounds = pdb::Offset("FStaticMeshRenderData", "Bounds");
    off.movement = pdb::Offset("ACharacter", "CharacterMovement");
    off.mode = pdb::Offset("UCharacterMovementComponent", "MovementMode");
    off.weapon = pdb::Offset("APrimalCharacter", "CurrentWeapon");
    off.cameraManager = pdb::Offset("APlayerController", "PlayerCameraManager");
    const int32_t cache = pdb::Offset("APlayerCameraManager", "CameraCache"), pov = pdb::Offset("FCameraCacheEntry", "POV");
    off.pov = cache < 0 || pov < 0 ? -1 : cache + pov;
    off.povRotation = pdb::Offset("FMinimalViewInfo", "Rotation");
    off.hud = pdb::Offset("APlayerController", "MyHUD");
    for (int32_t o : {off.root, off.toWorld, off.role, off.team, off.created, off.hull, off.dock, off.shipInventory, off.accessDistance,
                      off.canAnchor, off.hullMesh, off.mesh, off.renderData, off.bounds, off.movement, off.mode, off.weapon, off.cameraManager, off.pov,
                      off.povRotation, off.hud}) {
        if (o < 0) {
            log::Error("ship spots: missing field offsets");
            return false;
        }
    }

    bool all = true;
    auto find = [&](auto& fn, const char* name, int params) {
        const uintptr_t address = pdb::Address(name, params);
        if constexpr (std::is_pointer_v<std::remove_reference_t<decltype(fn)>>)
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(address);
        else fn = address;
        if (!address) log::Error("ship spots: {} not found", name);
        all &= address != 0;
    };
    find(fnShipOf, "APrimalCharacter::GetBasedOnRaft", 2);
    find(fnAttachedShip, "APrimalStructure::GetAttachedToShip", 0);
    find(fnCanAnchor, "APrimalStructureShipHull::CanDoAnchoring", 0);
    find(fnAnchor, "APrimalStructureShipHull::StartAnchoring", 0);  // raises it too, if it's down
    find(fnShowInventory, "AShooterHUD::ShowInventory", 1);
    find(g_useCode[0], "AShooterHUD::DrawUIHUD", 1);
    find(g_useCode[1], "AShooterPlayerController::OnUsePress", 1);
    find(g_useCode[2], "AShooterPlayerController::OnUseRelease", 1);
    find(g_useCode[3], "AShooterPlayerController::OnUseHeldTimer", 0);
    find(g_useCode[4], "AShooterPlayerController::OnRepeatUseHeldTimer", 0);
    find(g_useCode[5], "AShooterPlayerController::TickActor", 3);  // tutorial hints about what's aimed at
    find(g_tryUse, "APrimalStructure::TryMultiUse", 2);
    find(g_plainUse[1], "APrimalStructureShipPlank::TryMultiUse", 2);
    find(g_plainUse[2], "APrimalStructureShipDeck::TryMultiUse", 2);
    g_plainUse[0] = g_tryUse;
    AimedFn aimed = nullptr;
    find(aimed, "AShooterPlayerController::GetAimedUseActor", 3);
    if (!all) return false;
    g_ready = hooks::Install("AShooterPlayerController::GetAimedUseActor", reinterpret_cast<uintptr_t>(aimed), &AimedDetour, &origAimed);
    return g_ready;
}

}  // namespace af::ship_spots
