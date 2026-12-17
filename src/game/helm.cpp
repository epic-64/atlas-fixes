#include "game/helm.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::helm {
namespace {

struct Vec {
    float x, y, z;
};

// void APrimalRaft::SimulatePhysics(float delta): calls CalculateSteeringVelocity, which pushes the
// bow sideways by the rudder. Below 50 cm/s that push is multiplied by
// GlobalSteeringStandForceMultiplier (above it too, for ships whose push is under 1100).
using SimulateFn = void(__fastcall*)(void* raft, float delta);
SimulateFn origSimulate = nullptr;
// FVector APrimalRaft::GetShipVelocity(), through a hidden pointer
using VelocityFn = Vec*(__fastcall*)(void* raft, Vec* out);
VelocityFn fnVelocity = nullptr;
// FVector UPrimitiveComponent::GetPhysicsAngularVelocity(FName bone), FName by value (8 bytes)
using GetSpinFn = Vec*(__fastcall*)(void* component, Vec* out, uint64_t bone);
GetSpinFn fnGetSpin = nullptr;
// void UPrimitiveComponent::SetAllPhysicsAngularVelocity(const FVector&, bool addToCurrent)
using SetSpinFn = void(__fastcall*)(void* component, const Vec* spin, bool add);
SetSpinFn fnSetSpin = nullptr;

struct {
    int32_t body = -1;       // APrimalRaft::VesselDynamicsComponent: the hull's physics body
    int32_t stand = -1;      // APrimalRaft::GlobalSteeringStandForceMultiplier
    int32_t rudder = -1;     // APrimalRaft::RudderAngle
    int32_t most = -1;       // APrimalRaft::RudderAngleThreshold: the rudder's furthest
    int32_t input = -1;      // APrimalRaft::SteeringInput
    int32_t force = -1;      // APrimalRaft::Sails_SteeringForce_AtVelocityMax (for the log)
    int32_t damping = -1;    // APrimalRaft::DefaultAngularDamping (for the log)
} off;

constexpr char kSloop[] = "Ship_BP_Sloop_FromNPC_C";
constexpr float kStandShare = 0.35f;  // of the game's stand-still steering force
constexpr float kWalk = 50;           // cm/s: from here on the game's own force
constexpr float kSettle = 1.5f;       // 1/s: how fast the spin dies away, rudder in the middle

std::unordered_map<void*, bool> g_isSloop;  // class -> whether it's the ramshackle sloop
bool g_told = false, g_toldSettle = false;

bool IsSloop(void* raft) {
    void* cls = ue::ClassOf(raft);
    if (!cls) return false;
    auto it = g_isSloop.find(cls);
    if (it == g_isSloop.end()) it = g_isSloop.emplace(cls, ue::IsA(raft, kSloop)).first;
    return it->second;
}

// --- Guarded calls (no C++ objects with destructors in here: __try needs that) ----------

bool Velocity(void* raft, Vec& out) {
    __try {
        fnVelocity(raft, &out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool GetSpin(void* body, Vec& out) {
    __try {
        fnGetSpin(body, &out, 0);  // NAME_None: the root body
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SetSpin(void* body, const Vec& spin) {
    __try {
        fnSetSpin(body, &spin, false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ----------------------------------------------------------------------------------------

// Lets the spin die away as the rudder comes back to the middle and the wheel is let go.
void Settle(void* raft, float delta) {
    float rudder = 0, most = 0, input = 0;
    void* body = nullptr;
    if (!SafeRead(raft, off.rudder, rudder) || !SafeRead(raft, off.most, most) || !SafeRead(raft, off.input, input) ||
        !SafeRead(raft, off.body, body) || !body || most <= 0)
        return;
    if (std::fabs(input) > 0.01f) return;  // still steering
    const float centred = 1 - std::clamp(std::fabs(rudder) / most, 0.0f, 1.0f);
    Vec spin{};
    if (!GetSpin(body, spin) || !std::isfinite(spin.x + spin.y + spin.z) || std::fabs(spin.z) < 0.01f) return;
    const float before = spin.z;
    spin.z *= std::exp(-kSettle * centred * delta);  // only the turning; the sea's rocking stays
    if (!SetSpin(body, spin)) return;
    if (!g_toldSettle) {
        g_toldSettle = true;
        log::Info("helm: settling the sloop's turn, rudder {:.2f} of {:.2f}: spin {:.2f} -> {:.2f}", rudder, most, before, spin.z);
    }
}

void __fastcall SimulateDetour(void* raft, float delta) {
    if (!raft || !config::GetBool("gameplay:sloopHelm", true) || !IsSloop(raft)) return origSimulate(raft, delta);

    float stand = 0;
    Vec velocity{};
    const bool scaled = SafeRead(raft, off.stand, stand) && Velocity(raft, velocity) && std::isfinite(stand);
    if (scaled) {
        const float speed = std::sqrt(velocity.x * velocity.x + velocity.y * velocity.y);
        const float share = kStandShare + (1 - kStandShare) * std::clamp(speed / kWalk, 0.0f, 1.0f);
        const float want = stand * share;
        SafeCopy(static_cast<uint8_t*>(raft) + off.stand, &want, sizeof(want));
        if (!g_told) {
            g_told = true;
            float force = 0, damping = 0;
            SafeRead(raft, off.force, force);
            SafeRead(raft, off.damping, damping);
            log::Info("helm: {} stand-still steering x{:.2f}, push {:.0f}, angular damping {:.2f}; at {:.0f} cm/s x{:.2f}",
                      ue::ObjectName(raft), stand, force, damping, speed, want);
        }
    }
    origSimulate(raft, delta);
    if (scaled) SafeCopy(static_cast<uint8_t*>(raft) + off.stand, &stand, sizeof(stand));  // the game's again
    Settle(raft, std::clamp(delta, 0.0f, 0.1f));
}

}  // namespace

bool Init() {
    struct {
        const char* field;
        int32_t* out;
    } const fields[] = {
        {"VesselDynamicsComponent", &off.body}, {"GlobalSteeringStandForceMultiplier", &off.stand},
        {"RudderAngle", &off.rudder},           {"RudderAngleThreshold", &off.most},
        {"SteeringInput", &off.input},          {"Sails_SteeringForce_AtVelocityMax", &off.force},
        {"DefaultAngularDamping", &off.damping},
    };
    bool ok = true;
    for (const auto& f : fields)
        if ((*f.out = pdb::Offset("APrimalRaft", f.field)) < 0) log::Error("helm: APrimalRaft::{} not found", f.field), ok = false;
    fnVelocity = reinterpret_cast<VelocityFn>(pdb::Address("APrimalRaft::GetShipVelocity", 0));
    fnGetSpin = reinterpret_cast<GetSpinFn>(pdb::Address("UPrimitiveComponent::GetPhysicsAngularVelocity", 1));
    fnSetSpin = reinterpret_cast<SetSpinFn>(pdb::Address("UPrimitiveComponent::SetAllPhysicsAngularVelocity", 2));
    const uintptr_t simulate = pdb::Address("APrimalRaft::SimulatePhysics", 1);
    if (!fnVelocity || !fnGetSpin || !fnSetSpin || !simulate) log::Error("helm: functions not found"), ok = false;
    return ok && hooks::Install("APrimalRaft::SimulatePhysics", simulate, &SimulateDetour, &origSimulate);
}

}  // namespace af::helm
