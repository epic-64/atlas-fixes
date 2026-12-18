#include "game/meals.h"

#include <algorithm>
#include <cmath>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::meals {
namespace {

constexpr int kFood = 4, kVitaminA = 12, kVitaminD = 15;  // EPrimalCharacterStatusValue

// UPrimalItem::Use(bool): eating, drinking and the like. For each thing the item gives over time
// it calls UPrimalCharacterStatusComponent::AddStatusValueModifier with the whole amount and how
// much of it to add per second. (GetUseItemAddStatusValueSkillMultiplier looks like the better
// place, but Use calls it without saying which stat: the compiler dropped the unused argument.)
using UseFn = void(__fastcall*)(void* item, bool flag);
using AddFn = void(__fastcall*)(void* status, uint8_t stat, float amount, float speed, bool continueUnchanged, bool setValue, int description,
                                bool resetDescription, float limit, bool setAdditional, uint8_t stopNearMax, bool untameable, void* damageType,
                                bool moveToBalance, bool addToBalance);
UseFn origUse = nullptr;
AddFn origAdd = nullptr;
thread_local void* t_item = nullptr;  // being used right now

struct {
    int32_t status = -1, current = -1, max = -1, balance = -1;                                   // the character's stats
    int32_t pending = -1, pendingSize = -1, pendingType = -1, pendingAmount = -1;      // still being digested
} off;

bool Scaled(int stat) { return stat == kFood || (stat >= kVitaminA && stat <= kVitaminD); }

// How much food is missing until full, or of a vitamin until it's in balance, counting what's still being digested.
float Missing(void* status, int stat) {
    float now = 0, balance = 0;
    if (!SafeRead(status, off.current + stat * 4, now) || !(stat == kFood ? SafeRead(status, off.max + stat * 4, balance) : SafeRead(status, off.balance, balance))) return 0;
    ue::TArray<uint8_t> list{};
    if (SafeRead(status, off.pending, list) && list.data && list.num > 0 && list.num < 500)
        for (int i = 0; i < list.num; ++i) {
            const uint8_t* m = list.data + ptrdiff_t(i) * off.pendingSize;
            float amount = 0;
            uint8_t type = 0xFF;
            if (SafeRead(m, off.pendingType, type) && type == stat && SafeRead(m, off.pendingAmount, amount)) now += amount;
        }
    return balance - now;
}

void __fastcall UseDetour(void* item, bool flag) {
    void* before = t_item;
    t_item = item;
    origUse(item, flag);
    t_item = before;
}

// How many times `amount` the local player gets. 1 for anyone and anything else.
float TimesNow(void* status, int stat, float amount) {
    float times = Times(stat, amount);
    void *pawn = ue::LocalPawn(), *own = nullptr;
    if (times <= 1 || !std::isfinite(amount) || !pawn || !SafeRead(pawn, off.status, own) || own != status) return 1;
    times = std::clamp(Missing(status, stat) / amount, 1.0f, times);  // too much food knocks you out
    static int logs = 0;
    if (logs < 40 && ++logs)
        log::Info("meals: {} gives {:.1f} {} instead of {:.1f}", ue::ClassName(t_item), amount * times,
                  stat == kFood ? std::string("food") : std::string("vitamin ") + char('A' + stat - kVitaminA), amount);
    return times;
}

void __fastcall AddDetour(void* status, uint8_t stat, float amount, float speed, bool continueUnchanged, bool setValue, int description,
                          bool resetDescription, float limit, bool setAdditional, uint8_t stopNearMax, bool untameable, void* damageType,
                          bool moveToBalance, bool addToBalance) {
    if (t_item && !setValue && !setAdditional) {
        const float times = TimesNow(status, stat, amount);
        amount *= times;
        speed *= times;  // takes no longer than in the game
    }
    origAdd(status, stat, amount, speed, continueUnchanged, setValue, description, resetDescription, limit, setAdditional, stopNearMax, untameable,
            damageType, moveToBalance, addToBalance);
}

}  // namespace

float Times(int stat, float amount) {
    if (!origAdd || !Scaled(stat) || !(amount > 0)) return 1;
    return std::clamp(config::GetFloat("gameplay:foodTimes", 6), 1.0f, 10.0f);
}

bool Init() {
    const struct {
        const char *type, *field;
        int32_t* out;
    } fields[] = {
        {"APrimalCharacter", "MyCharacterStatusComponent", &off.status},
        {"UPrimalCharacterStatusComponent", "CurrentStatusValues", &off.current},
        {"UPrimalCharacterStatusComponent", "MaxStatusValues", &off.max},
        {"UPrimalCharacterStatusComponent", "VitaminEquilibriumValue", &off.balance},
        {"UPrimalCharacterStatusComponent", "StatusValueModifiers", &off.pending},
        {"FPrimalCharacterStatusValueModifier", "ValueType", &off.pendingType},
        {"FPrimalCharacterStatusValueModifier", "AmountToAdd", &off.pendingAmount},
    };
    bool ok = true;
    for (const auto& f : fields)
        if ((*f.out = pdb::Offset(f.type, f.field)) < 0) {
            log::Error("meals: {}::{} not found", f.type, f.field);
            ok = false;
        }
    off.pendingSize = int32_t(pdb::SizeOf("FPrimalCharacterStatusValueModifier"));
    const uintptr_t use = pdb::Address("UPrimalItem::Use", 1), add = pdb::Address("UPrimalCharacterStatusComponent::AddStatusValueModifier", 14);
    if (!ok || off.pendingSize <= 0 || !use || !add) {
        log::Error("meals: symbols missing");
        return false;
    }
    return hooks::Install("UPrimalItem::Use", use, &UseDetour, &origUse) &&
           hooks::Install("UPrimalCharacterStatusComponent::AddStatusValueModifier", add, &AddDetour, &origAdd);
}

}  // namespace af::meals
