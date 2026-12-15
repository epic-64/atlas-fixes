#include "game/survival.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "core/config.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::survival {
namespace {

constexpr int kHealth = 0, kStamina = 1, kFood = 4, kTemperature = 6;
constexpr int kHypothermia = 6, kHyperthermia = 7, kVitaminStates = 14;  // EPrimalCharacterStatusState
constexpr int kStateCount = 39;
constexpr size_t kDefinitionSize = 0x58, kBuffToGive = 0x50;  // FPrimalCharacterStatusStateDefinition

// bool UPrimalCharacterStatusComponent::IsInStatusState(EPrimalCharacterStatusState::Type) const
using IsInStateFn = bool(__fastcall*)(const void* status, int state);
using DeactivateFn = void(__fastcall*)(void* buff);
IsInStateFn fnIsInState = nullptr;
DeactivateFn fnDeactivate = nullptr;

struct {
    int32_t status = -1, current = -1, max = -1, buffs = -1;
    int32_t starvation = -1, coldBase = -1, coldPerDegree = -1, heatBase = -1, heatPerDegree = -1, hotAt = -1, coldAt = -1, receive = -1;
    int32_t singleton = -1, gameData = -1, gameDataOverride = -1, definitions = -1;
} off;

// The status component's own values, as the game set them, to put back when switched off.
struct Original {
    float starvation, coldBase, coldPerDegree, heatBase, heatPerDegree;
};
std::unordered_map<void*, Original> g_original;
void* g_status = nullptr;  // the local player's, while changed

std::array<void*, kStateCount> g_buffs{};  // the game's buff per vitamin state, taken out
std::unordered_set<void*> g_buffClasses;
bool g_buffsOut = false;

float g_share[2] = {1, 1};

bool InState(void* status, int state) {
    __try {
        return fnIsInState(status, state);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void Deactivate(void* buff) {
    __try {
        fnDeactivate(buff);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void* GameData() {
    void *singleton = nullptr, *data = nullptr;
    if (!SafeRead(ue::Engine(), off.singleton, singleton)) return nullptr;
    if (!SafeRead(singleton, off.gameDataOverride, data) || !data) SafeRead(singleton, off.gameData, data);
    return data;
}

template <class T>
void Write(void* base, int32_t offset, T value) {
    SafeCopy(static_cast<uint8_t*>(base) + offset, &value, sizeof(value));
}

// The vitamin states give buffs, and those are what hurt: take them out of the game's table (and
// put them back when switched off).
void VitaminBuffs(bool out) {
    if (out == g_buffsOut) return;
    void* data = GameData();
    if (!data) return;
    auto* defs = static_cast<uint8_t*>(data) + off.definitions;
    for (int state = kVitaminStates; state < kVitaminStates + 16; ++state) {
        uint8_t* slot = defs + state * kDefinitionSize + kBuffToGive;
        if (out) {
            void* buff = nullptr;
            if (!SafeRead(slot, 0, buff) || !buff) continue;
            g_buffs[state] = buff;
            g_buffClasses.insert(buff);
            log::Info("survival: vitamin state {} gave {}; not any more", state, ue::ObjectName(buff));
            Write<void*>(slot, 0, nullptr);
        } else if (g_buffs[state]) {
            Write<void*>(slot, 0, g_buffs[state]);
            g_buffs[state] = nullptr;
        }
    }
    g_buffsOut = out;
}

// Vitamin buffs the player already has, from before.
void EndVitaminBuffs(void* pawn) {
    if (g_buffClasses.empty() || !fnDeactivate) return;
    ue::TArray<void*> buffs{};
    if (!SafeRead(pawn, off.buffs, buffs) || !buffs.data || buffs.num <= 0 || buffs.num > 200) return;
    for (int i = 0; i < buffs.num; ++i) {
        void* buff = nullptr;
        if (!SafeRead(buffs.data, i * int32_t(sizeof(void*)), buff) || !ue::IsLive(buff)) continue;
        if (!g_buffClasses.count(ue::ClassOf(buff))) continue;
        log::Info("survival: ended {}", ue::ObjectName(buff));
        Deactivate(buff);
    }
}

// Damage taken: the game's multiplier (buffs change it too) times ours while freezing.
void* g_frailPawn = nullptr;
float g_frailBase = 1, g_frailWritten = -1;

void Frail(void* pawn, float times) {
    float now = 1;
    if (!pawn || !SafeRead(pawn, off.receive, now)) return;
    if (pawn != g_frailPawn || now != g_frailWritten) g_frailBase = now, g_frailPawn = pawn;  // the game's own, or changed by it
    const float want = g_frailBase * times;
    if (now != want) Write(pawn, off.receive, want);
    g_frailWritten = want;
}

void Restore(void* status) {
    auto it = g_original.find(status);
    if (it == g_original.end()) return;
    if (ue::IsLive(status)) {
        const Original& o = it->second;
        Write(status, off.starvation, o.starvation);
        Write(status, off.coldBase, o.coldBase);
        Write(status, off.coldPerDegree, o.coldPerDegree);
        Write(status, off.heatBase, o.heatBase);
        Write(status, off.heatPerDegree, o.heatPerDegree);
    }
    g_original.erase(it);
}

void Off() {
    if (g_frailPawn && ue::IsLive(g_frailPawn)) Frail(g_frailPawn, 1);
    g_frailPawn = nullptr;
    if (g_status) Restore(g_status);
    g_status = nullptr;
    VitaminBuffs(false);
    g_share[0] = g_share[1] = 1;
}

}  // namespace

float MaxShare(int stat) { return stat == kHealth || stat == kStamina ? g_share[stat] : 1.0f; }

bool Init() {
    const struct {
        const char *type, *field;
        int32_t* out;
    } fields[] = {
        {"APrimalCharacter", "MyCharacterStatusComponent", &off.status},
        {"APrimalCharacter", "Buffs", &off.buffs},
        {"UPrimalCharacterStatusComponent", "CurrentStatusValues", &off.current},
        {"UPrimalCharacterStatusComponent", "MaxStatusValues", &off.max},
        {"UPrimalCharacterStatusComponent", "StarvationHealthConsumptionRate", &off.starvation},
        {"UPrimalCharacterStatusComponent", "HypothermicHealthDecreaseRateBase", &off.coldBase},
        {"UPrimalCharacterStatusComponent", "HypothermicHealthDecreaseRatePerDegree", &off.coldPerDegree},
        {"UPrimalCharacterStatusComponent", "HyperthermicHealthDecreaseRateBase", &off.heatBase},
        {"UPrimalCharacterStatusComponent", "HyperthermicHealthDecreaseRatePerDegree", &off.heatPerDegree},
        {"UPrimalCharacterStatusComponent", "HyperthermiaTemperatureThreshold", &off.hotAt},
        {"UPrimalCharacterStatusComponent", "HypothermiaTemperatureThreshold", &off.coldAt},
        {"APrimalCharacter", "ExtraReceiveDamageMultiplier", &off.receive},
        {"UEngine", "GameSingleton", &off.singleton},
        {"UPrimalGlobals", "PrimalGameData", &off.gameData},
        {"UPrimalGlobals", "PrimalGameDataOverride", &off.gameDataOverride},
        {"UPrimalGameData", "StatusStateDefinitions", &off.definitions},
    };
    bool ok = true;
    for (const auto& f : fields)
        if ((*f.out = pdb::Offset(f.type, f.field)) < 0) {
            log::Error("survival: {}::{} not found", f.type, f.field);
            ok = false;
        }
    fnIsInState = reinterpret_cast<IsInStateFn>(pdb::Address("UPrimalCharacterStatusComponent::IsInStatusState", 1));
    fnDeactivate = reinterpret_cast<DeactivateFn>(pdb::Address("APrimalBuff::Deactivate", 0));
    if (!fnIsInState) log::Error("survival: IsInStatusState not found");
    return ok && fnIsInState;
}

void Update() {
    if (!fnIsInState || off.status < 0) return;
    if (!config::GetBool("gameplay:gentleSurvival", true)) return Off();
    void* pawn = ue::LocalPawn();
    void* status = nullptr;
    if (!pawn || !ue::IsA(pawn, "PrimalCharacter") || !SafeRead(pawn, off.status, status) || !status) return;

    VitaminBuffs(true);
    if (status != g_status) {  // a new character, or a new world
        if (g_status) Restore(g_status);
        Original o{};
        SafeRead(status, off.starvation, o.starvation);
        SafeRead(status, off.coldBase, o.coldBase);
        SafeRead(status, off.coldPerDegree, o.coldPerDegree);
        SafeRead(status, off.heatBase, o.heatBase);
        SafeRead(status, off.heatPerDegree, o.heatPerDegree);
        g_original[status] = o;
        g_status = status;
        Write(status, off.starvation, 0.0f);
        Write(status, off.coldBase, 0.0f);
        Write(status, off.coldPerDegree, 0.0f);
        Write(status, off.heatBase, 0.0f);
        Write(status, off.heatPerDegree, 0.0f);
        EndVitaminBuffs(pawn);
        log::Info("survival: no more harm from hunger, vitamins, heat and cold (starvation was {}/s)", o.starvation);
    }

    std::array<float, 17> current{}, max{};
    if (!SafeRead(status, off.current, current) || !SafeRead(status, off.max, max)) return;

    // Hunger: stamina tops out lower below half full.
    const float fed = max[kFood] > 0 ? std::clamp(current[kFood] / max[kFood], 0.0f, 1.0f) : 1.0f;
    g_share[kStamina] = fed >= 0.5f ? 1.0f : 0.3f + 0.7f * fed / 0.5f;

    // Vitamins: a tenth off the top of health for each too low or too high, a fifth for very.
    float lost = 0;
    for (int v = 0; v < 4; ++v) {
        const int first = kVitaminStates + v * 4;  // lowest, low, high, highest
        if (InState(status, first) || InState(status, first + 3)) lost += 0.2f;
        else if (InState(status, first + 1) || InState(status, first + 2)) lost += 0.1f;
    }
    g_share[kHealth] = std::max(0.4f, 1.0f - lost);

    // Heatstroke takes from stamina's top, 15% and 2% more for every degree past where it starts, up
    // to 40%. Freezing makes you take that much more damage.
    auto extreme = [&](int state, int32_t thresholdAt, float sign) {
        if (!InState(status, state)) return 0.0f;
        float threshold = current[kTemperature];
        SafeRead(status, thresholdAt, threshold);
        return std::min(0.4f, 0.15f + 0.02f * std::max(0.0f, (current[kTemperature] - threshold) * sign));
    };
    g_share[kStamina] = std::max(0.2f, g_share[kStamina] - extreme(kHyperthermia, off.hotAt, 1));
    Frail(pawn, 1 + extreme(kHypothermia, off.coldAt, -1));

    for (const int stat : {kHealth, kStamina}) {
        const float cap = max[stat] * g_share[stat];
        if (current[stat] > cap + 0.01f) Write(status, off.current + stat * 4, cap);
    }
}

}  // namespace af::survival
