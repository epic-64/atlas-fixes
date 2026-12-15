#include "game/survival.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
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

constexpr int kHealth = 0, kStamina = 1, kFood = 4, kWater = 5, kTemperature = 6;
constexpr int kHypothermia = 6, kHyperthermia = 7, kVitaminStates = 14;  // EPrimalCharacterStatusState
constexpr int kStateCount = 39;
constexpr size_t kDefinitionSize = 0x58, kBuffToGive = 0x50;  // FPrimalCharacterStatusStateDefinition

// bool UPrimalCharacterStatusComponent::IsInStatusState(EPrimalCharacterStatusState::Type) const
using IsInStateFn = bool(__fastcall*)(const void* status, int state);
using DeactivateFn = void(__fastcall*)(void* buff);
IsInStateFn fnIsInState = nullptr;
DeactivateFn fnDeactivate = nullptr;

struct {
    int32_t status = -1, current = -1, max = -1, buffs = -1, recovery = -1;
    int32_t starvation = -1, thirst = -1, coldBase = -1, coldPerDegree = -1, heatBase = -1, heatPerDegree = -1, hotAt = -1, coldAt = -1, receive = -1;
    int32_t singleton = -1, gameData = -1, gameDataOverride = -1, definitions = -1;
} off;

// The status component's own values, as the game set them, to put back when switched off.
struct Original {
    float starvation, thirst, coldBase, coldPerDegree, heatBase, heatPerDegree;
};
std::unordered_map<void*, Original> g_original;
void* g_status = nullptr;  // the local player's, while changed

std::array<void*, kStateCount> g_buffs{};  // the game's buff per vitamin state, taken out
std::unordered_set<void*> g_buffClasses;
bool g_buffsOut = false;

float g_share[2] = {1, 1};
std::vector<Effect> g_effects;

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

// Health and stamina recover at the cost of food and water. Held under the top by us, they would
// recover forever and eat everything (and a hungrier player gets a lower stamina top: a spiral).
// So while a stat sits at our top, its recovery rate is 0; the game's own rate otherwise.
struct Recovery {
    void* status = nullptr;
    float base = 0, written = -1;
};
std::array<Recovery, 2> g_recovery{};

void Recover(void* status, int stat, bool paused) {
    Recovery& r = g_recovery[stat];
    const int32_t at = off.recovery + stat * 4;
    float now = 0;
    if (!status || !SafeRead(status, at, now)) return;
    if (status != r.status || now != r.written) r.base = now, r.status = status;  // the game's own, or changed by it
    const float want = paused ? 0.0f : r.base;
    if (now != want) {
        static int logs = 0;
        if (logs < 20 && ++logs)
            log::Info("survival: {} recovery {} (rate {})", stat == kHealth ? "health" : "stamina", paused ? "paused at our top" : "back", r.base);
        Write(status, at, want);
    }
    r.written = want;
}

void RecoverAsUsual() {
    for (int stat = 0; stat < 2; ++stat) {
        Recovery& r = g_recovery[stat];
        if (r.status && ue::IsLive(r.status)) Recover(r.status, stat, false);
        r = {};
    }
}

// While health goes down, what the player is in and has on them: to find what still hurts.
void Watch(void* pawn, void* status, float health) {
    static float last = -1;
    static double next = 0, quietUntil = 0;
    const double now = double(GetTickCount64()) / 1000;
    if (now < next) return;
    next = now + 2;
    const float was = last;
    last = health;
    if (was < 0 || health >= was - 0.05f || now < quietUntil) return;
    quietUntil = now + 20;
    std::string states, buffs;
    const char* names[] = {"dead", "winded", "starving", "dehydrated", "suffocating", "encumbered", "hypothermia", "hyperthermia", "injured"};
    for (int s = 0; s < 9; ++s)
        if (InState(status, s)) states += std::string(states.empty() ? "" : ", ") + names[s];
    for (int s = kVitaminStates; s < kVitaminStates + 16; ++s)
        if (InState(status, s)) states += (states.empty() ? "" : ", ") + std::string("vitamin ") + char('A' + (s - kVitaminStates) / 4) + "-" + "0123"[(s - kVitaminStates) % 4];
    ue::TArray<void*> list{};
    if (SafeRead(pawn, off.buffs, list) && list.data && list.num > 0 && list.num < 200)
        for (int i = 0; i < list.num; ++i) {
            void* buff = nullptr;
            if (SafeRead(list.data, i * int32_t(sizeof(void*)), buff) && ue::IsLive(buff))
                buffs += (buffs.empty() ? "" : ", ") + ue::ClassName(buff);
        }
    log::Info("survival: health went from {:.1f} to {:.1f} in 2 s; states: {}; buffs: {}", was, health, states.empty() ? "none" : states,
              buffs.empty() ? "none" : buffs);
}

void Restore(void* status) {
    auto it = g_original.find(status);
    if (it == g_original.end()) return;
    if (ue::IsLive(status)) {
        const Original& o = it->second;
        Write(status, off.starvation, o.starvation);
        Write(status, off.thirst, o.thirst);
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
    RecoverAsUsual();
    if (g_status) Restore(g_status);
    g_status = nullptr;
    VitaminBuffs(false);
    g_share[0] = g_share[1] = 1;
    g_effects.clear();
}

}  // namespace

float MaxShare(int stat) { return stat == kHealth || stat == kStamina ? g_share[stat] : 1.0f; }
const std::vector<Effect>& Effects() { return g_effects; }

bool Init() {
    const struct {
        const char *type, *field;
        int32_t* out;
    } fields[] = {
        {"APrimalCharacter", "MyCharacterStatusComponent", &off.status},
        {"APrimalCharacter", "Buffs", &off.buffs},
        {"UPrimalCharacterStatusComponent", "CurrentStatusValues", &off.current},
        {"UPrimalCharacterStatusComponent", "MaxStatusValues", &off.max},
        {"UPrimalCharacterStatusComponent", "RecoveryRateStatusValue", &off.recovery},
        {"UPrimalCharacterStatusComponent", "StarvationHealthConsumptionRate", &off.starvation},
        {"UPrimalCharacterStatusComponent", "DehyrdationHealthConsumptionRate", &off.thirst},  // sic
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
        SafeRead(status, off.thirst, o.thirst);
        SafeRead(status, off.coldBase, o.coldBase);
        SafeRead(status, off.coldPerDegree, o.coldPerDegree);
        SafeRead(status, off.heatBase, o.heatBase);
        SafeRead(status, off.heatPerDegree, o.heatPerDegree);
        g_original[status] = o;
        g_status = status;
        Write(status, off.starvation, 0.0f);
        Write(status, off.thirst, 0.0f);
        Write(status, off.coldBase, 0.0f);
        Write(status, off.coldPerDegree, 0.0f);
        Write(status, off.heatBase, 0.0f);
        Write(status, off.heatPerDegree, 0.0f);
        EndVitaminBuffs(pawn);
        log::Info("survival: no more harm from hunger, thirst, vitamins, heat and cold (starvation was {}/s, thirst {}/s)", o.starvation, o.thirst);
    }

    std::array<float, 17> current{}, max{};
    if (!SafeRead(status, off.current, current) || !SafeRead(status, off.max, max)) return;

    g_effects.clear();
    auto pct = [](float share) { return std::to_string(int(std::lround(share * 100))) + "%"; };

    // Hunger: stamina tops out lower below half full.
    const float fed = max[kFood] > 0 ? std::clamp(current[kFood] / max[kFood], 0.0f, 1.0f) : 1.0f;
    g_share[kStamina] = fed >= 0.5f ? 1.0f : 0.3f + 0.7f * fed / 0.5f;
    if (fed < 0.5f) g_effects.push_back({Effect::Hunger, fed < 0.05f ? "Starving" : "Hungry", "Stamina tops out at " + pct(g_share[kStamina])});

    // Thirst: health tops out lower below half full, down to half when parched.
    const float watered = max[kWater] > 0 ? std::clamp(current[kWater] / max[kWater], 0.0f, 1.0f) : 1.0f;
    float lost = watered >= 0.5f ? 0.0f : 0.5f * (1 - watered / 0.5f);
    if (watered < 0.5f)
        g_effects.push_back({Effect::Thirst, watered < 0.05f ? "Parched" : "Thirsty", "Health tops out at " + pct(1 - lost)});

    // Vitamins: a tenth off the top of health for each too low or too high, a fifth for very.
    for (int v = 0; v < 4; ++v) {
        const int first = kVitaminStates + v * 4;  // lowest, low, high, highest
        const char* vitamin[] = {"A", "B", "C", "D"};
        const bool very = InState(status, first) || InState(status, first + 3), low = InState(status, first) || InState(status, first + 1);
        const bool bad = very || InState(status, first + 1) || InState(status, first + 2);
        if (!bad) continue;
        lost += very ? 0.2f : 0.1f;
        g_effects.push_back({Effect::Vitamin, std::string(very ? "Very " : "") + (low ? "low" : "high") + " on vitamin " + vitamin[v],
                             std::string("Health tops out ") + (very ? "20%" : "10%") + " lower"});
    }
    for (Effect& e : g_effects) e.name[0] = char(std::toupper(e.name[0]));
    g_share[kHealth] = std::max(0.3f, 1.0f - lost);

    // Heatstroke takes from stamina's top, 15% and 2% more for every degree past where it starts, up
    // to 40%. Freezing makes you take that much more damage.
    auto extreme = [&](int state, int32_t thresholdAt, float sign) {
        if (!InState(status, state)) return 0.0f;
        float threshold = current[kTemperature];
        SafeRead(status, thresholdAt, threshold);
        return std::min(0.4f, 0.15f + 0.02f * std::max(0.0f, (current[kTemperature] - threshold) * sign));
    };
    const float heat = extreme(kHyperthermia, off.hotAt, 1), cold = extreme(kHypothermia, off.coldAt, -1);
    g_share[kStamina] = std::max(0.2f, g_share[kStamina] - heat);
    Frail(pawn, 1 + cold);
    if (heat > 0) g_effects.push_back({Effect::Heat, "Heatstroke", "Stamina tops out " + pct(heat) + " lower, and you get thirsty"});
    if (cold > 0) g_effects.push_back({Effect::Cold, "Freezing", "You take " + pct(cold) + " more damage, and get hungry"});

    Watch(pawn, status, current[kHealth]);

    for (const int stat : {kHealth, kStamina}) {
        const float cap = max[stat] * g_share[stat];
        if (current[stat] > cap + 0.01f) Write(status, off.current + stat * 4, cap);
        Recover(status, stat, g_share[stat] < 0.999f && current[stat] >= cap - 0.5f);
    }
}

}  // namespace af::survival
