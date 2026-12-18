#include "game/party.h"

#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <optional>
#include <utility>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/crew.h"
#include "game/footpath.h"
#include "game/knockout.h"
#include "game/safe_read.h"
#include "game/sway_math.h"
#include "game/ue.h"
#include "talk/talk.h"

namespace af::party {
namespace {

using sway::Rot;
using sway::Vec;

// void APrimalDinoCharacter::SetTamedFollowTarget(APrimalCharacter*)
using SetFollowFn = void(__fastcall*)(void* dino, void* leader);
// bool APrimalCharacter::TeleportTo(const FVector&, const FRotator&, bool isATest, bool noCheck, bool).
// Unless noCheck, it looks for room around the place and gives up if there's none.
using TeleportToFn = bool(__fastcall*)(void* actor, const Vec* at, const Rot* turn, bool test, bool noCheck, bool);
// The whistle wheel: filled each time it opens, then the number of what was chosen is carried out.
using FillWheelFn = void(__fastcall*)(void* wheel, void* character);
using WheelReadyFn = void(__fastcall*)(void* wheel);
using ActionFn = void(__fastcall*)(void* controller, int32_t action);
using ReallocFn = void*(__fastcall*)(void* memory, size_t bytes, uint32_t align);

SetFollowFn origSetFollow = nullptr;
TeleportToFn fnTeleportTo = nullptr;
FillWheelFn origFillWheel = nullptr;
WheelReadyFn fnWheelReady = nullptr;
ActionFn origAction = nullptr;
ReallocFn fnRealloc = nullptr;

struct {
    int32_t root = -1, toWorld = -1, rotation = -1, movement = -1, mode = -1;
    int32_t following = -1, id1 = -1, id2 = -1;
    int32_t names = -1, actions = -1, divisions = -1, emotes = -1, hud = -1, whistles = -1;
    int32_t cameraManager = -1, view = -1;
} off;

constexpr uint8_t kWalking = 1;       // EMovementMode
constexpr int32_t kToMe = 0x7A0E;     // our number on the wheel; the game's go to about 100
constexpr float kFar = 4000;          // cm from the captain: left behind
constexpr float kStuckFar = 1200, kStuckAbove = 500;  // standing still this far off, or this much higher or lower: can't get here
constexpr float kFighting = 8000;     // cm: a fight this near isn't broken off
constexpr float kIdle = 10000;        // cm: who comes when nobody is in the party
constexpr float kHere = 700;          // cm: no need to bring them
constexpr int kFarLooks = 4, kStuckLooks = 8, kForgotLooks = 3, kAboardLooks = 5;  // a second each
constexpr double kGrace = 10;         // s after they were brought before they can be again
constexpr double kLies = 8;           // s knocked out before they wake up elsewhere
constexpr double kRests = 300;        // s of rest after that
constexpr float kWakesWith = 0.25f;   // of their health, and of food if they had less
constexpr double kPatience = 60;      // s a call waits for the captain to stand on firm ground

struct Member {
    void* actor = nullptr;
    std::string key;  // in the settings, so the party outlasts the game being closed
    Vec last;
    int farOff = 0, still = 0, forgot = 0, ashore = 0;
    double quietUntil = 0;  // world time
    double calledUntil = 0;
    void* ship = nullptr;     // of the captain's, last seen aboard
    bool struck = false;      // would have died, since the last tick
    double wakes = 0;         // knocked out until then; 0: isn't
    double restsUntil = 0;
    bool waits = false;       // on the ship, for the captain to come back or call
    int stance = -1;          // to give back
    knockout::Body body;
};

// Only for the game thread.
std::vector<Member> g_party;
void* g_world = nullptr;
void* g_ship = nullptr;  // the captain's own, last aboard
bool g_callEveryone = false;
std::map<uintptr_t, bool> g_orders;  // return addresses: whether they're in an order of the captain's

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

bool Flag(const void* object, const char* name) {
    bool v = false;
    return ue::ReadBoolProperty(object, name, v) && v;
}

bool Place(const void* actor, Vec& at) {
    void* root = Read<void*>(actor, off.root);
    return root && SafeRead(root, off.toWorld + 0x10, at) && std::isfinite(at.x + at.y + at.z);  // FTransform::Translation
}

footpath::Point P(const Vec& v) { return {v.x, v.y, v.z}; }
bool On() { return config::GetBool("crew:stayTogether", true); }
bool Gone(const void* actor) { return Flag(actor, "bIsDead"); }

Member* Find(const void* actor) {
    const auto it = std::find_if(g_party.begin(), g_party.end(), [&](const Member& m) { return m.actor == actor; });
    return it == g_party.end() ? nullptr : &*it;
}

std::string KeyOf(const void* actor) {
    const uint32_t a = Read<uint32_t>(actor, off.id1), b = Read<uint32_t>(actor, off.id2);
    return a || b ? std::format("party:{:08x}{:08x}", a, b) : std::string();
}

// --- Bringing someone -------------------------------------------------------------------------

struct View {
    Vec at;
    Rot turn;
};

// A place to turn up at: on ground one can walk to from the captain, and if there is one, out of
// what the camera sees.
std::optional<Vec> Spot(const Vec& me, void* captain, void* actor) {
    View view{};
    void* controller = ue::LocalPlayerController();
    void* camera = Read<void*>(controller, off.cameraManager);
    const bool sees = camera && SafeRead(camera, off.view, view);
    const float yaw = sees ? view.turn.yaw : 0;
    std::vector<Vec> taken;
    for (const Member& m : g_party)
        if (Vec at; m.actor != actor && ue::IsLive(m.actor) && Place(m.actor, at)) taken.push_back(at);

    std::optional<Vec> seen;
    for (const float a : {180.0f, 160.0f, -160.0f, 140.0f, -140.0f, 120.0f, -120.0f, 100.0f, -100.0f, 70.0f, -70.0f, 35.0f, -35.0f, 0.0f}) {
        const float dx = std::cos((yaw + a) / sway::kDegrees), dy = std::sin((yaw + a) / sway::kDegrees);
        footpath::Point from = P(me);
        std::optional<Vec> best;
        for (float d = 200; d <= 800; d += 200) {  // step by step, so also up or down a slope
            footpath::Point ground;
            if (!footpath::Stand(ue::World(), from, me.x + dx * d, me.y + dy * d, captain, ground)) break;
            const Vec at{ground.x, ground.y, ground.z + 92};
            from = P(at);
            if (std::any_of(taken.begin(), taken.end(), [&](const Vec& t) { return sway::Length(t - at) < 110; })) continue;
            const Vec to = at - view.at;
            const float flat = std::max(1.0f, std::hypot(to.x, to.y));
            const bool visible = sees && (to.x * std::cos(yaw / sway::kDegrees) + to.y * std::sin(yaw / sway::kDegrees)) / flat > 0.35f;
            if (!visible) best = at;
            else if (!seen) seen = at;
        }
        if (best) return best;
    }
    return seen;
}

// Where the captain walked lately, the newest last: there's always room to stand, also where the
// look for ground finds none (under a roof, in a cave).
std::vector<Vec> g_trail;

void Remember(const Vec& me) {
    if (!g_trail.empty() && sway::Length(g_trail.back() - me) < 100) return;
    if (!g_trail.empty() && sway::Length(g_trail.back() - me) > 2000) g_trail.clear();  // jumped
    g_trail.push_back(me);
    if (g_trail.size() > 15) g_trail.erase(g_trail.begin());
}

std::optional<Vec> OnTrail(const Vec& me, const void* actor) {
    for (auto p = g_trail.rbegin(); p != g_trail.rend(); ++p) {
        const float d = sway::Length(*p - me);
        if (d < 130 || d > 1500) continue;
        if (std::none_of(g_party.begin(), g_party.end(), [&](const Member& m) {
                Vec at;
                return m.actor != actor && ue::IsLive(m.actor) && Place(m.actor, at) && sway::Length(at - *p) < 110;
            }))
            return *p;
    }
    return {};
}

bool Bring(Member& m, const Vec& me, void* captain, const char* why) {
    if (!crew::Release(m.actor)) {
        log::Info("party: {} {}, but is with a ship on its way", ue::ObjectName(m.actor), why);
        return false;
    }
    std::optional<Vec> spot = Spot(me, captain, m.actor);
    const char* where = "near";
    if (!spot) spot = OnTrail(me, m.actor), where = "where they just walked";
    if (!spot) spot = me, where = "right where they are";
    Vec was, at;
    Place(m.actor, was);
    const Rot turn{0, std::atan2(me.y - spot->y, me.x - spot->x) * sway::kDegrees, 0};
    bool went = false;
    for (const bool noCheck : {false, true})
        if (!went) Guarded([&] { went = fnTeleportTo(m.actor, &*spot, &turn, false, noCheck, false); });
    went = went && Place(m.actor, at) && sway::Length(at - *spot) < 500;
    log::Info("party: {} {}, {:.0f} m off; {} ({})", ue::ObjectName(m.actor), why, sway::Length(was - me) / 100, went ? "brought to the captain" : "couldn't be brought", where);
    if (went) crew::Halt(m.actor), crew::Follow(m.actor, true);
    return went;
}

bool Board(Member& m, void* ship, const char* why) {
    if (!crew::Release(m.actor)) return false;
    const bool went = crew::PutAboard(m.actor, ship);
    log::Info("party: {} {}; {}", ue::ObjectName(m.actor), why, went ? "put aboard" : "couldn't be put aboard");
    if (went) crew::Follow(m.actor, true);
    return went;
}

void Settle(Member& m, double now, double grace) {
    m.farOff = m.still = m.forgot = m.ashore = 0;
    m.quietUntil = now + grace;
}

// --- Knocked out ------------------------------------------------------------------------------

// On every death of a creature or sailor: only looks and remembers.
bool Refuse(void* character) {
    Member* m = Find(character);
    if (!m || ue::World() != g_world || Gone(character) || !config::GetBool("crew:knockedOut", true)) return false;
    m->struck = true;
    return true;
}

void Wake(Member& m, double now) {
    knockout::Rise(m.actor, m.body);
    knockout::Heal(m.actor, kWakesWith, kWakesWith);
    if (m.stance >= 0) crew::SetStance(m.actor, m.stance), m.stance = -1;
    void* ship = nullptr;
    for (void* s : {m.ship, g_ship})
        if (!ship && s && crew::IsOwnShip(s)) ship = s;
    const bool aboard = ship && (crew::ShipOf(m.actor) == ship || crew::PutAboard(m.actor, ship));
    const std::string name = crew::Name(m.actor);
    log::Info("party: {} comes round, {}", ue::ObjectName(m.actor), aboard ? "aboard the ship" : ship ? "but couldn't be put aboard" : "with no ship to go to");
    Settle(m, now, aboard ? 0 : 3);
    m.wakes = 0;
    m.calledUntil = 0;
    if (aboard) {
        m.restsUntil = now + kRests, m.waits = true;
        crew::Follow(m.actor, false);
        talk::Happened(std::format("{} was knocked out and nearly killed. Shipmates carried them back aboard the {}, where they're resting now", name, crew::Name(ship)));
    } else {
        crew::Follow(m.actor, true);
        talk::Happened(std::format("{} was knocked out and nearly killed, and has just come round, weak and hurting", name));
    }
}

// Every tick, also while the captain is dead.
void Knocked(double now) {
    for (Member& m : g_party) {
        if (!m.struck && !m.wakes) continue;
        if (!ue::IsLive(m.actor) || Gone(m.actor)) continue;  // left out at the next look
        if (m.struck && !m.wakes) {
            crew::Release(m.actor);
            crew::Follow(m.actor, false);
            m.stance = crew::StanceOf(m.actor);
            crew::SetStance(m.actor, 0);  // peaceful
            m.body = {};
            m.body.held = !crew::Aboard(m.actor);
            m.wakes = now + kLies;
            m.restsUntil = 0, m.waits = false;
            log::Info("party: {} is knocked out instead of killed", ue::ObjectName(m.actor));
        }
        m.struck = false;
        knockout::Heal(m.actor, 0.02f, 0);
        if (now >= m.wakes || m.wakes > now + kLies + 1) Wake(m, now);
        else knockout::Lie(m.actor, m.body);
    }
}

// --- The party --------------------------------------------------------------------------------

// Whoever was with the captain when the game was last closed, or before a death.
void Recall(const Vec& me) {
    for (void* actor : crew::CrewNear(P(me), 30000)) {
        if (Find(actor) || crew::Posted(actor)) continue;
        const std::string key = KeyOf(actor);
        if (!key.empty() && config::GetBool(key, false)) {
            log::Info("party: {} was with the captain before", ue::ObjectName(actor));
            Join(actor);
        }
    }
}

void Look(void* pawn, const Vec& me, double now) {
    const bool on = On();
    for (void* actor : crew::CrewNear(P(me), 6000))
        if (ue::ReadWeakObject(actor, off.following) == pawn && !crew::Posted(actor)) Join(actor);
    static int looks = 0;
    if (on && looks++ % 10 == 0) Recall(me);

    void* ship = crew::OwnShip(pawn);
    if (ship) g_ship = ship;
    const bool ashore = !crew::Aboard(pawn) && Read<uint8_t>(Read<void*>(pawn, off.movement), off.mode) == kWalking;
    if (ashore) Remember(me);
    for (size_t i = 0; i < g_party.size();) {
        Member& m = g_party[i];
        Vec at;
        if (!ue::IsLive(m.actor) || Gone(m.actor)) {
            if (ue::IsLive(m.actor)) {
                log::Info("party: {} is dead", ue::ObjectName(m.actor));
                if (!m.key.empty()) config::SetBool(m.key, false);
            }
            g_party.erase(g_party.begin() + i);
            continue;
        }
        if (crew::Posted(m.actor)) {  // at a sail, the wheel or a gun
            void* actor = m.actor;
            Leave(actor);
            continue;
        }
        ++i;
        if (!Place(m.actor, at)) continue;
        const float d = sway::Length(at - me);
        if (void* aboard = crew::ShipOf(m.actor); aboard && crew::IsOwnShip(aboard)) m.ship = aboard;
        if (m.wakes || now < m.restsUntil) continue;
        if (m.waits) {  // rested; with the captain again once they're near, or call
            if (now >= m.calledUntil && !(ship && crew::ShipOf(m.actor) == ship) && d > kFar) continue;
            m.waits = false;
            Settle(m, now, 0);
            crew::Follow(m.actor, true);
            log::Info("party: {} has rested and is with the captain again", ue::ObjectName(m.actor));
        }
        const bool called = now < m.calledUntil;
        if (!called && (!on || now < m.quietUntil || crew::OnErrand(m.actor))) {
            m.farOff = m.still = m.forgot = m.ashore = 0;
            m.last = at;
            continue;
        }

        if (ship) {
            m.farOff = m.still = 0;
            if (crew::ShipOf(m.actor) == ship) {
                m.ashore = 0, m.calledUntil = 0;
            } else if (++m.ashore >= kAboardLooks || called) {
                if (Board(m, ship, called ? "is called" : "isn't aboard with the captain")) m.calledUntil = 0;
                Settle(m, now, 5);
                continue;
            }
        } else if (ashore) {
            m.ashore = 0;
            const bool fights = !called && d < kFighting && crew::Fighting(m.actor);
            m.still = sway::Length(at - m.last) < 50 ? m.still + 1 : 0;
            m.farOff = d > kFar ? m.farOff + 1 : 0;
            const bool stuck = m.still >= kStuckLooks && (d > kStuckFar || std::fabs(at.z - me.z) > kStuckAbove);
            if (called && d < kHere && std::fabs(at.z - me.z) < 300) {
                crew::Follow(m.actor, true);
                m.calledUntil = 0;
            } else if (called || (!fights && (m.farOff >= kFarLooks || stuck))) {
                const bool went = Bring(m, me, pawn, called ? "is called" : stuck ? "can't get to the captain" : "fell behind");
                if (went) m.calledUntil = 0;
                Settle(m, now, went ? kGrace : 2);
                continue;
            }
        }
        if (called && !ship && !ashore) {
            static double told = 0;
            if (now > told + 15 || now < told) {
                told = now;
                log::Info("party: {} is called, but the captain isn't on firm ground (aboard something: {}, moving as {})", ue::ObjectName(m.actor),
                          crew::Aboard(pawn), Read<uint8_t>(Read<void*>(pawn, off.movement), off.mode));
            }
        }
        m.last = at;

        m.forgot = on && ue::ReadWeakObject(m.actor, off.following) != pawn ? m.forgot + 1 : 0;
        if (m.forgot >= kForgotLooks) {
            crew::Follow(m.actor, true);
            log::Info("party: {} had stopped following without being told; {}", ue::ObjectName(m.actor),
                      ue::ReadWeakObject(m.actor, off.following) == pawn ? "follows again" : "and won't follow");
            m.forgot = -5;
        }
    }
}

// --- Hooks ------------------------------------------------------------------------------------

// The captain's own orders, by whistle, use menu or "go there". Anything else that ends a sailor's
// following (their leader died, the game's own doings) isn't the captain's will.
bool IsOrder(uintptr_t from) {
    const auto known = g_orders.find(from);
    if (known != g_orders.end()) return known->second;
    const std::string name = pdb::FunctionAt(from).name;
    const bool order = name.find("TamedProcessOrder") != std::string::npos || name.find("TryMultiUse") != std::string::npos ||
                       name.find("MoveToInnerLoop") != std::string::npos;
    log::Info("party: following is changed by {} ({})", name, order ? "an order" : "no order");
    return g_orders[from] = order;
}

void __fastcall SetFollowDetour(void* dino, void* leader) {
    const uintptr_t from = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (leader != ue::LocalPawn() && Find(dino) && !crew::Telling() && IsOrder(from)) Leave(dino);
    origSetFollow(dino, leader);
}

struct Array {  // TArray
    void* data = nullptr;
    int32_t num = 0, max = 0;
};

// Room for one more at the end of a TArray field, and the place for it.
void* Grow(void* object, int32_t offset, size_t size) {
    Array a;
    if (!SafeRead(object, offset, a) || a.num < 0 || a.num > 60) return nullptr;
    if (a.num >= a.max) {
        void* data = fnRealloc(a.data, size * (a.num + 4), 0);
        if (!data) return nullptr;
        a.data = data, a.max = a.num + 4;
        if (!SafeCopy(static_cast<uint8_t*>(object) + offset, &a, sizeof(a))) return nullptr;
    }
    return static_cast<uint8_t*>(a.data) + size * a.num;
}

void AddToWheel(void* wheel) {
    Array names, actions;
    if (!SafeRead(wheel, off.names, names) || !SafeRead(wheel, off.actions, actions) || names.num != actions.num || names.num < 1) {
        static bool told = false;
        if (!told) log::Error("party: the whistle wheel isn't as expected: {} names, {} actions", names.num, actions.num);
        told = true;
        return;
    }
    static constexpr wchar_t kName[] = L"Everyone to Me";
    void* name = Grow(wheel, off.names, sizeof(Array));
    void* action = name ? Grow(wheel, off.actions, sizeof(int32_t)) : nullptr;
    void* text = action ? fnRealloc(nullptr, sizeof(kName), 0) : nullptr;
    if (!text) return;
    std::memcpy(text, kName, sizeof(kName));
    const Array string{text, int32_t(std::size(kName)), int32_t(std::size(kName))};
    std::memcpy(name, &string, sizeof(string));
    std::memcpy(action, &kToMe, sizeof(kToMe));
    auto* w = static_cast<uint8_t*>(wheel);
    ++reinterpret_cast<Array*>(w + off.names)->num;
    ++reinterpret_cast<Array*>(w + off.actions)->num;
    const int32_t count = names.num + 1;
    std::memcpy(w + off.divisions, &count, sizeof(count));
    fnWheelReady(wheel);  // again, with one more
    static bool told = false;
    if (!told) log::Info("party: on the whistle wheel, as number {}", count);
    told = true;
}

void __fastcall FillWheelDetour(void* wheel, void* character) {
    origFillWheel(wheel, character);
    void* hud = Read<void*>(wheel, off.hud);
    const bool whistles = hud ? Read<void*>(hud, off.whistles) == wheel : Read<uint8_t>(wheel, off.emotes, 1) == 0;
    if (whistles) Guarded([&] { AddToWheel(wheel); });
}

void __fastcall ActionDetour(void* controller, int32_t action) {
    if (action == kToMe) {
        if (controller == ue::LocalPlayerController()) g_callEveryone = true;  // at our next tick
        return;
    }
    origAction(controller, action);
}

}  // namespace

void Join(void* actor) {
    if (!actor) return;
    if (Member* m = Find(actor)) {  // told to come along while resting
        if (!m->wakes) m->restsUntil = 0, m->waits = false;
        return;
    }
    Member m;
    m.actor = actor;
    m.key = KeyOf(actor);
    Place(actor, m.last);
    if (!m.key.empty() && !config::GetBool(m.key, false)) config::SetBool(m.key, true);
    log::Info("party: {} is with the captain", ue::ObjectName(actor));
    g_party.push_back(std::move(m));
}

void Leave(void* actor) {
    Member* m = Find(actor);
    if (!m) return;
    if (!m->key.empty()) config::SetBool(m->key, false);
    log::Info("party: {} stays behind as told", ue::ObjectName(actor));
    g_party.erase(g_party.begin() + (m - g_party.data()));
}

std::vector<void*> Members() {
    std::vector<void*> out;
    for (const Member& m : g_party)
        if (ue::IsLive(m.actor)) out.push_back(m.actor);
    return out;
}

bool OutCold(const void* actor) {
    const Member* m = Find(actor);
    return m && m->wakes;
}

std::string Doing(const void* actor) {
    const Member* m = Find(actor);
    if (!m) return {};
    return m->wakes ? "knocked out, lying senseless" : ue::WorldTime() < m->restsUntil ? "resting from their wounds" : "";
}

int Call(void* actor) {
    if (!Find(actor)) Join(actor);
    Member* m = Find(actor);
    if (!m || m->wakes || ue::WorldTime() < m->restsUntil) return 0;
    m->calledUntil = ue::WorldTime() + kPatience;
    return 1;
}

int CallEveryone() {
    Vec me;
    void* pawn = ue::LocalPawn();
    if (g_party.empty() && pawn && Place(pawn, me))
        for (void* actor : crew::CrewNear(P(me), kIdle))
            if (!crew::Posted(actor) && !crew::OnErrand(actor)) Join(actor);
    int n = 0;
    for (void* actor : Members()) n += Call(actor);
    log::Info("party: everyone to the captain, {} of them", n);
    return n;
}

void Update() {
    if (!fnTeleportTo) return;
    void *world = ue::World(), *pawn = ue::LocalPawn();
    if (world != g_world) g_party.clear(), g_trail.clear(), g_callEveryone = false, g_ship = nullptr, g_world = world;
    const double now = ue::WorldTime();
    if (world) Knocked(now);
    Vec me;
    if (!world || !pawn || !ue::IsA(pawn, "ShooterCharacter") || !crew::Here(pawn) || !Place(pawn, me)) return;
    static double next = 0;
    const bool call = std::exchange(g_callEveryone, false);
    if (call) CallEveryone();
    if (!call && now < next && next < now + 5) return;
    next = now + 1;
    Look(pawn, me, now);
}

bool Init() {
    const struct {
        const char *type, *field;
        int32_t* out;
    } fields[] = {
        {"AActor", "RootComponent", &off.root},
        {"USceneComponent", "ComponentToWorld", &off.toWorld},
        {"ACharacter", "CharacterMovement", &off.movement},
        {"UCharacterMovementComponent", "MovementMode", &off.mode},
        {"APrimalDinoCharacter", "TamedFollowTarget", &off.following},
        {"APrimalDinoCharacter", "DinoID1", &off.id1},
        {"APrimalDinoCharacter", "DinoID2", &off.id2},
        {"URadialSelectorHUD", "ActionNames", &off.names},
        {"URadialSelectorHUD", "NumDivisions", &off.divisions},
        {"URadialSelectorHUD", "HUDOwner", &off.hud},
        {"URadialSelectorHUD_PlayerAction", "IntActionBindings", &off.actions},
        {"URadialSelectorHUD_PlayerAction", "bAddUnlockableEmotes", &off.emotes},
        {"AShooterHUD", "WhistleRadialSelector", &off.whistles},
        {"APlayerController", "PlayerCameraManager", &off.cameraManager},
    };
    bool ok = true;
    for (const auto& f : fields)
        if ((*f.out = pdb::Offset(f.type, f.field)) < 0) {
            log::Error("party: {}::{} not found", f.type, f.field);
            ok = false;
        }
    const int32_t cache = pdb::Offset("APlayerCameraManager", "CameraCache"), pov = pdb::Offset("FCameraCacheEntry", "POV");
    if (cache < 0 || pov < 0) log::Error("party: the camera's view not found"), ok = false;
    off.view = cache + pov;  // FMinimalViewInfo: location, rotation, ...
    fnRealloc = reinterpret_cast<ReallocFn>(pdb::Address("FMemory::Realloc"));
    fnWheelReady = reinterpret_cast<WheelReadyFn>(pdb::Address("URadialSelectorHUD::Initialize", 0));
    const uintptr_t follow = pdb::Address("APrimalDinoCharacter::SetTamedFollowTarget", 1);
    const uintptr_t fill = pdb::Address("URadialSelectorHUD_PlayerAction::InitializePlayerActionSelector", 1);
    const uintptr_t action = pdb::Address("AShooterPlayerController::TriggerPlayerAction", 1);
    const uintptr_t teleport = pdb::Address("APrimalCharacter::TeleportTo", 5);
    if (!ok || !follow || !teleport) {
        log::Error("party: symbols missing");
        return false;
    }
    if (!knockout::Init(&Refuse)) log::Error("party: they can die");
    // Without this hook a "stay" would be taken for the game's forgetfulness.
    if (!hooks::Install("APrimalDinoCharacter::SetTamedFollowTarget", follow, &SetFollowDetour, &origSetFollow)) return false;
    fnTeleportTo = reinterpret_cast<TeleportToFn>(teleport);
    if (!fnRealloc || !fnWheelReady || !fill || !action ||
        !hooks::Install("AShooterPlayerController::TriggerPlayerAction", action, &ActionDetour, &origAction) ||
        !hooks::Install("URadialSelectorHUD_PlayerAction::InitializePlayerActionSelector", fill, &FillWheelDetour, &origFillWheel))
        log::Error("party: not on the whistle wheel");
    return true;
}

}  // namespace af::party
