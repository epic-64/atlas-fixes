#include "game/climb.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <set>
#include <type_traits>
#include <vector>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/climb_track.h"
#include "game/crew.h"
#include "game/footpath.h"
#include "game/safe_read.h"
#include "game/ue.h"

// Sailors can't use climbing picks: the game's climbing is all in the weapon (AShooterWeapon_Climb)
// and only for players. But they have the player's skeleton, and their animation blueprint has the
// FullBodySlot the climbing montages play in. So the mod moves them itself (movement mode None, so
// the game doesn't) and plays the montages the captain's picks played.

namespace af::climb {
namespace {

struct WeaponAnim {  // FWeaponAnim
    void *firstPerson, *targeting, *thirdPerson, *camera;
};
// float AShooterWeapon::PlayWeaponAnimationEx(const FWeaponAnim&, float rate, bool x 7). Every move
// with the picks goes through it, in first person too.
using PlayWeaponFn = float(__fastcall*)(void* weapon, const WeaponAnim* anim, float rate, bool, bool, bool, bool, bool, bool, bool);
using SetModeFn = void(__fastcall*)(void* movement, int32_t mode, uint8_t custom);
using SetLocationFn = bool(__fastcall*)(void* actor, const Vec* location, bool sweep);
using SetRotationFn = bool(__fastcall*)(void* actor, const Rot* rotation);
using EnableIkFn = void(__fastcall*)(void* character, bool enable, bool force);
using MontagePlayFn = float(__fastcall*)(void* instance, void* montage, float rate, bool, bool);
using MontageSetFn = void(__fastcall*)(void* instance, void* montage, float value);
using MontagePositionFn = float(__fastcall*)(void* instance, void* montage);
using MontageStopFn = void(__fastcall*)(void* instance, float blendOut, void* montage);
using MontageActiveFn = bool(__fastcall*)(void* instance, void* montage);

PlayWeaponFn origPlayWeapon = nullptr;
SetModeFn fnSetMode = nullptr;
SetLocationFn fnSetLocation = nullptr;
SetRotationFn fnSetRotation = nullptr;
EnableIkFn fnEnableIk = nullptr;
MontagePlayFn fnPlay = nullptr;
MontageSetFn fnSetRate = nullptr, fnSetPosition = nullptr;
MontagePositionFn fnPosition = nullptr;
MontageStopFn fnStop = nullptr;
MontageActiveFn fnActive = nullptr;

struct {
    int32_t root = -1, toWorld = -1, rotation = -1, movement = -1, mode = -1, velocity = -1, capsule = -1, halfHeight = -1;
    int32_t weapon = -1, weaponPawn = -1, climbing = -1;
    int32_t mesh = -1, animInstance = -1, length = -1, rateScale = -1, blendOut = -1;
} off;

constexpr uint8_t kNone = 0, kWalking = 1, kFalling = 2, kSwimming = 3;  // EMovementMode
constexpr float kReach = 4000;       // cm from where the climb began: who comes along
constexpr float kHigher = 250, kAlong = 500;  // cm the climb has to lead up (or down) or along before anyone sets out
constexpr float kAtWall = 180;       // cm from where the climb began: there
constexpr double kWalkSeconds = 45;  // to get to the wall
constexpr double kLateSeconds = 60;  // after the captain is up, sailors can still set out
constexpr float kHurry = 1.4f;       // how much faster they climb when they're far behind

struct Recording : Track {
    double ended = 0;               // world time the captain was up
    std::set<const void*> settled;  // who has climbed it, can't, or was told otherwise

    const Vec& Start() const { return samples.front().at; }
    const Vec& Last() const { return samples.back().at; }
    bool LeadsSomewhere() const {
        return std::fabs(Last().z - Start().z) >= kHigher || std::hypot(Last().x - Start().x, Last().y - Start().y) >= kAlong;
    }
};

enum class Stage { Walk, Wait, Mount, Climb, Land };

struct Climber {
    void* actor = nullptr;
    std::shared_ptr<Recording> track;
    Stage stage = Stage::Walk;
    double since = 0;       // world time this stage began
    int tries = 0;
    double look = 0;        // walking: when to see whether they get anywhere
    Vec last;
    void* ahead = nullptr;  // the sailor who set out before them
    bool follow = true;     // the captain, once up
    bool hadIk = true;
    float t = 0;            // where in the recording
    size_t move = 0;        // the next animation
    void* montage = nullptr;
    float rate = 1;
    Vec from, to;
    Rot turn;
    float lasts = 0;        // this stage, if it takes a set time
    bool done = false;
};

// Only for the game thread.
std::vector<Climber> g_climbers;                   // in the order they set out
std::vector<std::shared_ptr<Recording>> g_tracks;  // recent climbs
std::shared_ptr<Recording> g_now;                  // the one the captain is on
std::vector<Move> g_played;                        // animations since the last tick
void *g_world = nullptr, *g_captain = nullptr;
Sample g_ground;                                   // where the captain last stood, and when
double g_groundAt = -1e9, g_last = 0;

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

bool Flag(const void* object, const char* name, bool fallback = false) {
    bool v = fallback;
    return ue::ReadBoolProperty(object, name, v) ? v : fallback;
}

bool Place(const void* actor, Vec& at, Rot& turn) {
    void* root = Read<void*>(actor, off.root);
    return root && SafeRead(root, off.toWorld + 0x10, at) && SafeRead(root, off.rotation, turn) &&  // FTransform::Translation
           std::isfinite(at.x + at.y + at.z + turn.pitch + turn.yaw + turn.roll);
}

float Flat(const Vec& a, const Vec& b) { return std::hypot(a.x - b.x, a.y - b.y); }
footpath::Point P(const Vec& v) { return {v.x, v.y, v.z}; }

// --- The sailor's body ------------------------------------------------------------------------

void* Movement(const void* actor) { return Read<void*>(actor, off.movement); }

void* Anims(const void* actor) {
    void* instance = Read<void*>(Read<void*>(actor, off.mesh), off.animInstance);
    return instance && ue::IsLive(instance) ? instance : nullptr;
}

void SetMode(void* actor, uint8_t mode) {
    void* movement = Movement(actor);
    if (!movement) return;
    const Vec still;
    SafeCopy(static_cast<uint8_t*>(movement) + off.velocity, &still, sizeof(still));
    if (Read<uint8_t>(movement, off.mode, 0xFF) != mode) Guarded([&] { fnSetMode(movement, mode, 0); });
}

void Put(void* actor, const Vec& at, const Rot& turn) {
    Guarded([&] {
        fnSetLocation(actor, &at, false);
        fnSetRotation(actor, &turn);
    });
}

void StopAnim(Climber& c) {
    void* anims = c.montage && ue::IsLive(c.montage) ? Anims(c.actor) : nullptr;
    if (anims) Guarded([&] { fnStop(anims, 0.25f, c.montage); });
    c.montage = nullptr;
}

// At its end an animation is held there: that's how one hangs on the wall until the next move. One
// that has begun is finished, also when the sailor then has to wait.
void Animate(Climber& c, float speed, float dt) {
    if (!c.montage) return;
    void* anims = ue::IsLive(c.montage) ? Anims(c.actor) : nullptr;
    if (!anims) {
        c.montage = nullptr;
        return;
    }
    const float hold = std::max(0.0f, Read<float>(c.montage, off.length) - Read<float>(c.montage, off.blendOut) - 0.05f);
    const float rate = c.rate * speed;
    const float step = rate * Read<float>(c.montage, off.rateScale, 1) * dt * 1.5f;
    Guarded([&] {
        if (!fnActive(anims, c.montage)) {  // something else was played over it: back to hanging
            fnPlay(anims, c.montage, 0.0f, false, false);
            fnSetPosition(anims, c.montage, hold);
            return;
        }
        fnSetRate(anims, c.montage, fnPosition(anims, c.montage) + step >= hold ? 0.0f : rate);
    });
}

void Play(Climber& c, const Move& m) {
    void* anims = ue::IsLive(m.montage) ? Anims(c.actor) : nullptr;
    float lasts = 0;
    if (anims) Guarded([&] { lasts = fnPlay(anims, m.montage, m.rate, false, false); });
    static int logs = 0;
    if (logs < 15 && ++logs)
        log::Info("climb: {} plays {} at {:.2f}{}", ue::ObjectName(c.actor), ue::IsLive(m.montage) ? ue::ObjectName(m.montage) : "something gone",
                  m.rate, lasts > 0 ? "" : ": the game refused");
    if (lasts <= 0) return;
    c.montage = m.montage;
    c.rate = m.rate;
}

// --- The captain ------------------------------------------------------------------------------

bool IsClimbing(const void* weapon) {
    return weapon && ue::IsA(weapon, "ShooterWeapon_Climb") && Read<uint8_t>(weapon, off.climbing) != 0;
}

float __fastcall PlayWeaponDetour(void* weapon, const WeaponAnim* anim, float rate, bool a, bool b, bool c, bool d, bool e, bool f, bool g) {
    WeaponAnim what{};
    if (g_captain && Read<void*>(weapon, off.weaponPawn) == g_captain && IsClimbing(weapon) && SafeRead(anim, 0, what) && what.thirdPerson &&
        g_played.size() < 20)
        g_played.push_back({0, what.thirdPerson, rate});
    return origPlayWeapon(weapon, anim, rate, a, b, c, d, e, f, g);
}

void Record(void* pawn, float dt, double now) {
    Vec at;
    Rot turn;
    if (!Place(pawn, at, turn)) return;
    const bool climbing = IsClimbing(Read<void*>(pawn, off.weapon));
    const uint8_t mode = Read<uint8_t>(Movement(pawn), off.mode);
    const bool ground = !climbing && (mode == kWalking || mode == kSwimming);
    if (!g_now && climbing && !crew::Aboard(pawn)) {
        g_now = std::make_shared<Recording>();
        g_tracks.push_back(g_now);
        const bool stood = now - g_groundAt < 2;
        g_now->Begin(stood ? g_ground : Sample{0, at, turn, true}, stood ? float(now - g_groundAt) : 0.0f);
    }
    if (g_now) {
        for (const Move& m : g_played) {
            const float speed = m.rate * Read<float>(m.montage, off.rateScale, 1);
            g_now->Play(m.montage, m.rate, speed > 0.05f ? std::min(Read<float>(m.montage, off.length) / speed, 2.0f) : 0);
        }
        if (g_now->samples.size() < 200000) g_now->Add(dt, at, turn, climbing);
        if (ground) {
            g_now->complete = true;
            g_now->ended = now;
            log::Info("climb: the captain is off the wall: {:.1f} m up, {:.1f} m along, {} moves, {:.0f} s of climbing",
                      (at.z - g_now->Start().z) / 100, Flat(at, g_now->Start()) / 100, g_now->moves.size(), g_now->End());
            g_now = nullptr;
        }
    }
    g_played.clear();
    if (ground) g_ground = {0, at, turn, false}, g_groundAt = now;
}

// --- The crew ---------------------------------------------------------------------------------

bool UpThere(const Climber& c) { return !c.done && (c.stage == Stage::Mount || c.stage == Stage::Climb || c.stage == Stage::Land); }

void Enter(Climber& c, Stage stage, double now) { c.stage = stage, c.since = now; }

// Back to themselves, wherever they are now.
void Finish(Climber& c, const char* how) {
    if (UpThere(c)) {
        StopAnim(c);
        SetMode(c.actor, kFalling);  // and from there onto their feet
        if (c.hadIk) Guarded([&] { fnEnableIk(c.actor, true, false); });
    }
    c.track->settled.insert(c.actor);
    c.done = true;
    if (c.follow) crew::Follow(c.actor, true);
    log::Info("climb: {} {}", ue::ObjectName(c.actor), how);
}

// Who sets out for the wall.
void Gather(const std::shared_ptr<Recording>& track, double now) {
    if (!track->LeadsSomewhere()) return;
    const Vec start = track->Start(), end = track->Last();
    for (void* actor : crew::FollowersNear(P(start), kReach)) {
        Vec at;
        Rot turn;
        if (track->settled.contains(actor) || !Place(actor, at, turn)) continue;
        if (std::any_of(g_climbers.begin(), g_climbers.end(), [&](const Climber& c) { return c.actor == actor; })) continue;
        if (std::fabs(at.z - start.z) > 600) continue;
        if (track->complete && sway::Length(at - end) < sway::Length(at - start)) continue;  // there already, some other way
        Climber c;
        c.actor = actor;
        c.track = track;
        c.since = now;
        crew::Follow(actor, false);
        const bool walks = Flat(at, start) > kAtWall && crew::WalkTo(actor, P(start));
        log::Info("climb: {} comes along, {:.0f} m from the wall{}", ue::ObjectName(actor), Flat(at, start) / 100, walks ? "" : ", not walking");
        g_climbers.push_back(std::move(c));
    }
}

// Room to stand at the top, a little on from where the climb ends, and not where someone is.
Vec Room(const Climber& c, const Vec& end, float yaw) {
    std::vector<Vec> taken;
    Vec at;
    Rot turn;
    if (g_captain && Place(g_captain, at, turn)) taken.push_back(at);
    for (const Climber& o : g_climbers)
        if (o.actor != c.actor && !o.done && o.stage == Stage::Land) taken.push_back(o.to);
    for (void* o : crew::FollowersNear(P(end), 600))
        if (o != c.actor && Place(o, at, turn)) taken.push_back(at);
    const float half = Read<float>(Read<void*>(c.actor, off.capsule), off.halfHeight, 88);
    for (const float r : {130.0f, 220.0f, 320.0f})
        for (const float a : {0.0f, 40.0f, -40.0f, 80.0f, -80.0f, 120.0f, -120.0f}) {  // ahead first: away from the edge
            const float angle = (yaw + a) / sway::kDegrees;
            footpath::Point spot;
            if (!footpath::Stand(ue::World(), P(end), end.x + std::cos(angle) * r, end.y + std::sin(angle) * r, c.actor, spot)) continue;
            const Vec to{spot.x, spot.y, spot.z + half + 3};
            if (std::none_of(taken.begin(), taken.end(), [&](const Vec& v) { return sway::Length(v - to) < 100; })) return to;
        }
    return end;
}

const Climber* Find(const void* actor) {
    const auto it = std::find_if(g_climbers.begin(), g_climbers.end(), [&](const Climber& c) { return c.actor == actor; });
    return it == g_climbers.end() ? nullptr : &*it;
}

void Step(Climber& c, float dt, double now) {
    if (c.done) return;
    Vec at;
    Rot turn;
    if (!ue::IsLive(c.actor)) {
        c.done = true;
        return;
    }
    if (!Place(c.actor, at, turn) || Flag(c.actor, "bIsDead") || Flag(c.actor, "bIsSleeping")) {
        c.follow = false;
        return Finish(c, "can't climb any more");
    }
    const Recording& track = *c.track;
    const Vec start = track.Start();

    if (c.stage == Stage::Walk) {
        const bool walking = crew::OnFoot(c.actor), there = Flat(at, start) < kAtWall && std::fabs(at.z - start.z) < 250;
        if (there) {
            crew::Halt(c.actor);
            return Enter(c, Stage::Wait, now);
        }
        // On the mod's own path they're looked after there. On the game's, see whether they move.
        if (!c.look) c.look = now + 1.5, c.last = at;
        if (!walking && now >= c.look) {
            c.tries = Flat(at, c.last) < 50 ? c.tries + 1 : 0;
            c.look = now + 1.5, c.last = at;
            if (c.tries) crew::WalkTo(c.actor, P(start));
        }
        if (now - c.since <= kWalkSeconds && c.tries < 3) return;
        // No way there on foot: put there, rather than left behind.
        crew::Halt(c.actor);
        Put(c.actor, start, {0, track.samples.front().turn.yaw, 0});
        log::Info("climb: {} couldn't walk to the wall, {:.0f} m; put there", ue::ObjectName(c.actor), Flat(at, start) / 100);
        Enter(c, Stage::Wait, now);
        return;
    }
    if (c.stage == Stage::Wait) {
        if (track.complete && !track.LeadsSomewhere()) return Finish(c, "stays: the captain is down again");
        c.ahead = nullptr;
        for (const Climber& o : g_climbers) {
            if (o.track != c.track || o.done || o.actor == c.actor) continue;
            if (UpThere(o)) c.ahead = o.actor;
        }
        for (const Climber& o : g_climbers) {  // one at a time, in the order they set out
            if (o.actor == c.actor) break;
            if (o.track == c.track && !o.done && o.stage == Stage::Wait) return;
        }
    }

    // Who's ahead: the sailor before them while on the wall, else the captain while they are.
    const Vec* ahead = nullptr;
    Vec aheadAt;
    Rot ignored;
    if (c.ahead) {
        const Climber* o = Find(c.ahead);
        if (!o || o->track != c.track || !UpThere(*o)) c.ahead = nullptr;
        else if (Place(c.ahead, aheadAt, ignored)) ahead = &aheadAt;
    }
    if (!c.ahead && !track.complete && g_captain && Place(g_captain, aheadAt, ignored)) ahead = &aheadAt;

    const float part = c.lasts > 0 ? std::clamp(float(now - c.since) / c.lasts, 0.0f, 1.0f) : 1.0f;
    switch (c.stage) {
        case Stage::Wait:
            if (Advance(track, 0, 0.01f, ahead) <= 0) return;
            crew::Halt(c.actor);
            c.from = at;
            c.turn = turn;
            c.lasts = std::clamp(sway::Length(at - start) / 300, 0.25f, 2.0f);
            c.hadIk = Flag(c.actor, "bEnableIK", true);
            SetMode(c.actor, kNone);
            Guarded([&] { fnEnableIk(c.actor, false, false); });
            log::Info("climb: {} starts up", ue::ObjectName(c.actor));
            return Enter(c, Stage::Mount, now);
        case Stage::Mount: {
            SetMode(c.actor, kNone);
            const Sample& s = track.samples.front();
            Put(c.actor, c.from + (s.at - c.from) * part, {Between(c.turn.pitch, s.turn.pitch, part), Between(c.turn.yaw, s.turn.yaw, part), 0});
            if (part >= 1) Enter(c, Stage::Climb, now);
            return;
        }
        case Stage::Climb: {
            SetMode(c.actor, kNone);
            const float speed = track.End() - c.t > 6 ? kHurry : 1.0f;
            c.t = Advance(track, c.t, dt * speed, ahead);
            while (c.move < track.moves.size() && track.moves[c.move].t < c.t) Play(c, track.moves[c.move++]);
            const Sample s = track.At(c.t);
            Put(c.actor, s.at, s.turn);
            if (s.wall || (c.move > 0 && c.t < track.moves[c.move - 1].t + 0.3f)) Animate(c, speed, dt);
            else StopAnim(c);  // let go, or over the edge
            if (!track.complete || c.t < track.End()) return;
            c.from = s.at;
            c.turn = s.turn;
            c.to = Room(c, s.at, s.turn.yaw);
            c.lasts = std::clamp(sway::Length(c.to - c.from) / 300, 0.05f, 1.5f);
            StopAnim(c);
            return Enter(c, Stage::Land, now);
        }
        case Stage::Land:
            SetMode(c.actor, kNone);
            Put(c.actor, c.from + (c.to - c.from) * part, {c.turn.pitch * (1 - part), c.turn.yaw, c.turn.roll * (1 - part)});
            if (part >= 1) Finish(c, "is up");
            return;
        default: return;
    }
}

// The climb won't be finished (the captain died, or climbed aboard a ship): those on the wall are
// put back to where it began, rather than left to fall.
void GiveUp(const char* why) {
    for (Climber& c : g_climbers) {
        if (c.done || !ue::IsLive(c.actor)) continue;
        if (UpThere(c)) {
            const Sample& s = c.track->samples.front();
            Put(c.actor, s.at, {0, s.turn.yaw, 0});
        }
        Finish(c, why);
    }
    g_climbers.clear();
    g_tracks.clear();
    g_now = nullptr;
}

}  // namespace

std::string Doing(const void* actor) {
    const Climber* c = Find(actor);
    if (!c || c->done) return {};
    return UpThere(*c) ? "climbing a wall after the captain" : "about to climb a wall after the captain";
}

bool OnWall(const void* actor) {
    const Climber* c = Find(actor);
    return c && UpThere(*c);
}

void LetGo(void* actor, bool follow) {
    for (Climber& c : g_climbers) {
        if (c.actor != actor || c.done) continue;
        c.follow = follow;
        if (UpThere(c)) continue;
        c.track->settled.insert(actor);
        c.done = true;
    }
}

void Drop(void* actor) {
    for (Climber& c : g_climbers)
        if (c.actor == actor && !c.done) Finish(c, "is brought to the captain");
}

void Update() {
    if (!origPlayWeapon) return;
    void *world = ue::World(), *pawn = ue::LocalPawn();
    const double now = ue::WorldTime();
    const float dt = std::clamp(float(now - g_last), 0.0f, 0.1f);
    g_last = now;
    if (world != g_world) {  // nothing of the old one is left to put right
        g_climbers.clear(), g_tracks.clear(), g_played.clear();
        g_now = nullptr, g_captain = nullptr, g_groundAt = -1e9, g_world = world;
    }
    const bool on = config::GetBool("crew:climbAfterYou", true) && pawn && ue::IsA(pawn, "ShooterCharacter") && !Flag(pawn, "bIsDead");
    if (!on || (g_captain && pawn != g_captain)) {
        GiveUp("goes no further: no captain to climb after");
        g_captain = nullptr;
        g_played.clear();
        if (!on) return;
    }
    g_captain = pawn;
    if (dt <= 0) return;  // paused
    if (g_now && crew::Aboard(pawn)) GiveUp("stays behind: the captain climbed aboard a ship");
    Record(pawn, dt, now);

    static double nextLook = 0;
    if (now >= nextLook || nextLook > now + 5) {  // the second: a new world's time began again
        nextLook = now + 0.5;
        std::erase_if(g_tracks, [&](const auto& t) { return t->complete && now - t->ended > kLateSeconds; });  // climbers keep theirs
        for (const auto& t : g_tracks) Gather(t, now);
    }
    for (Climber& c : g_climbers) Step(c, dt, now);
    std::erase_if(g_climbers, [](const Climber& c) { return c.done; });
}

// A world saved with climbing picks in hand crashed the game while it loaded: the character takes
// them in hand before its inventory is there, and the picks' own colouring reads their item without
// looking whether there is one. The one all weapons share looks, so without an item it's that one.
using ApplySettingsFn = void(__fastcall*)(void* weapon, bool, bool, bool);
ApplySettingsFn origPickSettings = nullptr, fnWeaponSettings = nullptr;
int32_t g_weaponItem = -1;

void __fastcall PickSettingsDetour(void* weapon, bool a, bool b, bool c) {
    if (Read<void*>(weapon, g_weaponItem)) return origPickSettings(weapon, a, b, c);
    static bool told = false;
    if (!told) log::Info("climb: picks in hand without their item yet (a world is loading); the game's crash there avoided");
    told = true;
    fnWeaponSettings(weapon, a, b, false);
}

void GuardPicks() {
    g_weaponItem = pdb::Offset("AShooterWeapon", "AssociatedPrimalItem");
    fnWeaponSettings = reinterpret_cast<ApplySettingsFn>(pdb::Address("AShooterWeapon::ApplyPrimalItemSettingsToWeapon", 3));
    const uintptr_t picks = pdb::Address("AShooterWeapon_Climb::ApplyPrimalItemSettingsToWeapon", 3);
    if (g_weaponItem < 0 || !fnWeaponSettings || !picks ||
        !hooks::Install("AShooterWeapon_Climb::ApplyPrimalItemSettingsToWeapon", picks, &PickSettingsDetour, &origPickSettings))
        log::Error("climb: a world saved with climbing picks in hand may crash the game as it loads");
}

bool Init() {
    GuardPicks();
    const struct {
        const char *type, *field;
        int32_t* out;
    } fields[] = {
        {"AActor", "RootComponent", &off.root},
        {"USceneComponent", "ComponentToWorld", &off.toWorld},
        {"USceneComponent", "RelativeRotation", &off.rotation},
        {"ACharacter", "CharacterMovement", &off.movement},
        {"UCharacterMovementComponent", "MovementMode", &off.mode},
        {"UCharacterMovementComponent", "Velocity", &off.velocity},
        {"ACharacter", "CapsuleComponent", &off.capsule},
        {"UCapsuleComponent", "CapsuleHalfHeight", &off.halfHeight},
        {"APrimalCharacter", "CurrentWeapon", &off.weapon},
        {"AShooterWeapon", "MyPawn", &off.weaponPawn},
        {"AShooterWeapon_Climb", "ClimbingMode", &off.climbing},
        {"ACharacter", "Mesh", &off.mesh},
        {"USkeletalMeshComponent", "AnimScriptInstance", &off.animInstance},
        {"UAnimSequenceBase", "SequenceLength", &off.length},
        {"UAnimSequenceBase", "RateScale", &off.rateScale},
        {"UAnimMontage", "BlendOutTime", &off.blendOut},
    };
    bool ok = true;
    for (const auto& f : fields)
        if ((*f.out = pdb::Offset(f.type, f.field)) < 0) {
            log::Error("climb: {}::{} not found", f.type, f.field);
            ok = false;
        }
    auto find = [&](auto& fn, const char* name, int params) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(pdb::Address(name, params));
        if (!fn) log::Error("climb: {} not found", name), ok = false;
    };
    find(fnSetMode, "UCharacterMovementComponent::SetMovementMode", 2);
    find(fnSetLocation, "AActor::SetActorLocation", 2);
    find(fnSetRotation, "AActor::SetActorRotation", 1);
    find(fnEnableIk, "APrimalCharacter::SetEnableIK", 2);
    find(fnPlay, "UAnimInstance::Montage_Play", 4);
    find(fnSetRate, "UAnimInstance::Montage_SetPlayRate", 2);
    find(fnSetPosition, "UAnimInstance::Montage_SetPosition", 2);
    find(fnPosition, "UAnimInstance::Montage_GetPosition", 1);
    find(fnStop, "UAnimInstance::Montage_Stop", 2);
    find(fnActive, "UAnimInstance::Montage_IsActive", 1);
    const uintptr_t play = pdb::Address("AShooterWeapon::PlayWeaponAnimationEx", 9);
    if (!ok || !play) {
        log::Error("climb: symbols missing");
        return false;
    }
    if (!hooks::Install("AShooterWeapon::PlayWeaponAnimationEx", play, &PlayWeaponDetour, &origPlayWeapon)) {
        origPlayWeapon = nullptr;
        return false;
    }
    return true;
}

}  // namespace af::climb
