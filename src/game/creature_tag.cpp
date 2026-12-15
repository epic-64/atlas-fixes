#include "game/creature_tag.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <mutex>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/crew.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::creature_tag {
namespace {

struct Vec3 {
    float x, y, z;
};

// void APrimalDinoCharacter::DrawDinoFloatingHUD(AShooterHUD*, bool)
using FloatingFn = void(__fastcall*)(void* dino, void* hud, bool);
// FVector APrimalDinoCharacter::GetFloatingHUDLocation(): returned through a hidden pointer
using HudLocationFn = Vec3*(__fastcall*)(void* dino, Vec3* out);
// FVector2D UVictoryCore::ProjectWorldToScreenPosition(const FVector&, APlayerController*, bool):
// off the top or left of the screen it gives (-5000, -5000) unless the flag is set
using ProjectFn = float*(__fastcall*)(float* out, const Vec3* world, void* controller, bool);

FloatingFn origFloating = nullptr;
HudLocationFn fnHudLocation = nullptr;
ProjectFn fnProject = nullptr;

struct {
    int32_t root = -1, scale = -1, team = -1, tamedName = -1, following = -1, aggression = -1, seat = -1, seatName = -1;
    int32_t name = -1, status = -1, current = -1, max = -1, myHud = -1, canvas = -1, sizeX = -1, sizeY = -1;
} off;

constexpr uint8_t kPassive = 0, kNeutral = 1, kAggressive = 2;

// Game thread.
void* g_tagged = nullptr;  // the creature whose tag was made last
uint64_t g_taggedMs = 0;

std::mutex g_mutex;
Tag g_latest;

template <typename T>
T Value(const void* object, int32_t offset, T fallback = {}) {
    if (object && offset >= 0) SafeRead(object, offset, fallback);
    return fallback;
}

bool Flag(const void* object, const char* property) {
    bool on = false;
    return ue::ReadBoolProperty(object, property, on) && on;
}

float Share(const void* character, int stat) {
    void* status = Value<void*>(character, off.status);
    float now = 0, most = 0;
    if (!status || !SafeRead(status, off.current + stat * 4, now) || !SafeRead(status, off.max + stat * 4, most) || most <= 0) return -1;
    return std::clamp(now / most, 0.0f, 1.0f);
}

std::string NameOf(const void* character) {
    std::string name = ue::ReadFString(character, off.tamedName, 64);
    if (name.empty()) name = ue::ReadFString(character, off.name, 64);
    return name;
}

std::string Capital(std::string s) {
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = char(s[0] - 'a' + 'A');
    return s;
}

const char* Fights(int aggression) {
    switch (aggression) {
        case kPassive: return "peaceful";
        case kNeutral: return "defends itself";
        case kAggressive: return "attacks on sight";
        default: return "fights your target";
    }
}

// Ours to tag: a living tame or crew member of the player's, not a ship.
bool Taggable(void* actor, void* pawn) {
    return actor && pawn && ue::IsA(actor, "PrimalDinoCharacter") && !ue::IsA(actor, "PrimalRaft") &&
           Value<int32_t>(actor, off.team, -1) == Value<int32_t>(pawn, off.team, -2) && !Flag(actor, "bIsDead");
}

// Where its head is on screen.
bool Project(void* actor, void* controller, float at[2]) {
    Vec3 head{};
    __try {
        fnHudLocation(actor, &head);
        // As DrawDinoFloatingHUD does: over that point by 112 cm, more for a bigger one.
        void* root = *reinterpret_cast<void**>(static_cast<uint8_t*>(actor) + off.root);
        const float scaleZ = root ? *reinterpret_cast<const float*>(static_cast<uint8_t*>(root) + off.scale + 8) : 1.0f;
        head.z += (scaleZ + 1) * 0.5f * 112;
        fnProject(at, &head, controller, true);  // close up the head is above the screen: still where it is
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

Tag Make(void* actor, void* pawn, void* controller) {
    Tag t;
    t.name = NameOf(actor);
    t.health = Share(actor, 0);

    std::string doing = Capital(crew::Doing(actor));
    void* seat = ue::ReadWeakObject(actor, off.seat);
    void* following = ue::ReadWeakObject(actor, off.following);
    if (!doing.empty()) {
    } else if (seat && ue::IsA(seat, "PrimalStructureSeating")) {
        const std::string at = ue::ReadFString(seat, off.seatName, 64);
        doing = at.empty() ? "At a station" : "At the " + at;
    } else if (following == pawn) {
        doing = "Following you";
    } else if (following) {
        doing = "Following " + NameOf(following);
    } else {
        doing = "Staying here";
    }
    t.doing = doing + " \xC2\xB7 " + Fights(Value<int32_t>(actor, off.aggression, 3));

    const float food = Share(actor, 4);
    if (Flag(actor, "bNeedsGoldPayment")) t.warningKind = Warning::Unpaid, t.warning = "Unpaid";
    else if (t.health >= 0 && t.health < 0.35f) t.warningKind = Warning::Hurt, t.warning = "Badly hurt";
    else if (food >= 0 && food < 0.2f) t.warningKind = Warning::Hungry, t.warning = "Hungry";

    float at[2] = {-5000, -5000};
    static int complaints = 0;
    if (!Project(actor, controller, at)) return complaints++ < 5 ? log::Error("creature tag: projecting the head failed") : void(), Tag{};
    // You're looking at them, so they're in front: off screen only above or to the side, and the
    // tag stays at the edge (creature_tag_view).
    const bool lost = !std::isfinite(at[0]) || !std::isfinite(at[1]);
    void* canvas = Value<void*>(Value<void*>(controller, off.myHud), off.canvas);
    t.viewW = float(Value<int32_t>(canvas, off.sizeX));
    t.viewH = float(Value<int32_t>(canvas, off.sizeY));
    if (t.viewW <= 0 || t.viewH <= 0)
        return complaints++ < 5 ? log::Error("creature tag: no HUD canvas ({}x{})", t.viewW, t.viewH) : void(), Tag{};
    t.x = lost ? t.viewW / 2 : at[0];
    t.y = lost ? 0 : at[1];
    t.valid = true;
    t.timeMs = GetTickCount64();
    return t;
}

bool Enabled() { return config::UiEnabled() && config::GetBool("hud:creatureTag", true); }

}  // namespace

bool Claim(void* dino) {
    void *pawn = ue::LocalPawn(), *controller = ue::LocalPlayerController();
    if (!Enabled() || !controller || !Taggable(dino, pawn)) return false;
    Tag t = Make(dino, pawn, controller);
    static void* lastSeen = nullptr;
    if (dino != lastSeen) {  // once per creature looked at
        lastSeen = dino;
        log::Info("creature tag: {} ({}): {}", NameOf(dino), ue::ClassName(dino), t.valid ? "tagged" : "no tag");
    }
    if (!t.valid) return false;
    {
        std::lock_guard lock(g_mutex);
        g_latest = t;
    }
    g_tagged = dino;
    g_taggedMs = GetTickCount64();
    return true;
}

namespace {

bool Tagged(void* dino) { return dino && dino == g_tagged && GetTickCount64() - g_taggedMs < 250; }

void __fastcall FloatingDetour(void* dino, void* hud, bool flag) {
    if (Tagged(dino)) return;  // its name over its head: the tag has it
    origFloating(dino, hud, flag);
}


}  // namespace

bool Init() {
    struct {
        const char *type, *field;
        int32_t* out;
    } const fields[] = {
        {"AActor", "RootComponent", &off.root},
        {"USceneComponent", "RelativeScale3D", &off.scale},
        {"AActor", "TargetingTeam", &off.team},
        {"APrimalCharacter", "DescriptiveName", &off.name},
        {"APrimalCharacter", "SeatingStructure", &off.seat},
        {"APrimalDinoCharacter", "TamedName", &off.tamedName},
        {"APrimalDinoCharacter", "TamedFollowTarget", &off.following},
        {"APrimalDinoCharacter", "TamedAggressionLevel", &off.aggression},
        {"APrimalTargetableActor", "DescriptiveName", &off.seatName},
        {"APrimalCharacter", "MyCharacterStatusComponent", &off.status},
        {"UPrimalCharacterStatusComponent", "CurrentStatusValues", &off.current},
        {"UPrimalCharacterStatusComponent", "MaxStatusValues", &off.max},
        {"APlayerController", "MyHUD", &off.myHud},
        {"AHUD", "Canvas", &off.canvas},
        {"UCanvas", "SizeX", &off.sizeX},
        {"UCanvas", "SizeY", &off.sizeY},
    };
    for (const auto& f : fields)
        if ((*f.out = pdb::Offset(f.type, f.field)) < 0) return log::Error("creature tag: {}::{} not found", f.type, f.field), false;
    fnHudLocation = reinterpret_cast<HudLocationFn>(pdb::Address("APrimalDinoCharacter::GetFloatingHUDLocation", 0));
    fnProject = reinterpret_cast<ProjectFn>(pdb::Address("UVictoryCore::ProjectWorldToScreenPosition", 3));
    const uintptr_t floating = pdb::Address("APrimalDinoCharacter::DrawDinoFloatingHUD", 2);
    if (!fnHudLocation || !fnProject || !floating) return log::Error("creature tag: functions not found"), false;
    return hooks::Install("APrimalDinoCharacter::DrawDinoFloatingHUD", floating, &FloatingDetour, &origFloating);
}

bool Showing() { return g_tagged && GetTickCount64() - g_taggedMs < 250; }

Tag Latest() {
    std::lock_guard lock(g_mutex);
    return g_latest;
}

}  // namespace af::creature_tag
