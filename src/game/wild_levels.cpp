#include "game/wild_levels.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_set>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::wild_levels {
namespace {

// int APrimalDinoCharacter::GetRandomBaseLevel(). Called from BeginPlay for creatures
// without a fixed AbsoluteBaseLevel; BeginPlay then applies the spawner's offset and
// multiplier (zone scaling), the game's DifficultyValue and the MaxDinoBaseLevel cap.
using GetRandomBaseLevelFn = int(__fastcall*)(void* dino);
GetRandomBaseLevelFn origGetRandomBaseLevel = nullptr;

struct {
    int32_t weightEntries = -1;   // APrimalDinoCharacter::DinoBaseLevelWeightEntries
    int32_t npcLerp = -1;         // APrimalDinoCharacter::NPCLerpToMaxRandomBaseLevel
    int32_t alphaFlags = -1;      // bitfield word holding bIsAlpha
    int32_t alphaMin = -1, alphaMax = -1;
    int32_t spawnerOffset = -1;   // NPCSpawnerExtraLevelOffset
    int32_t spawnerMult = -1;     // NPCSpawnerLevelMultiplier
    int32_t persistentLevel = -1; // UWorld
    int32_t levelActors = -1;     // ULevelBase::Actors; Actors[0] is the WorldSettings
    int32_t worldLerp = -1;       // APrimalWorldSettings::DinosLerpToMaxRandomBaseLevel
} off;

// bIsAlpha's bit in its bitfield word, from GetRandomBaseLevel's own test (`test [rcx+2150h],800h`).
constexpr uint32_t kAlphaBit = 0x800;

struct Entry {
    float weight, minLevel, maxLevel;
};

// The world's DinosLerpToMaxRandomBaseLevel, which biases rolls toward each range's top.
bool ReadWorldLerp(float& out) {
    void *level = nullptr, *worldSettings = nullptr;
    ue::TArray<void*> actors{};
    if (!SafeRead(ue::World(), off.persistentLevel, level)) return false;
    if (!SafeRead(level, off.levelActors, actors) || actors.num < 1) return false;
    if (!SafeRead(actors.data, 0, worldSettings)) return false;
    return SafeRead(worldSettings, off.worldLerp, out);
}

// The mean of the game's roll, using the same formula (see GetRandomBaseLevel):
//   d       = lerp(worldLerp, max(worldLerp, 1), dino.NPCLerpToMaxRandomBaseLevel)
//   weight' = lerp(weight, 1, d), pick an entry by weight'
//   level   = uniform in [lerp(min, max, d), max]
bool TypicalLevel(void* dino, int& level) {
    uint32_t flags = 0;
    if (SafeRead(dino, off.alphaFlags, flags) && (flags & kAlphaBit)) {
        float lo = 0, hi = 0;
        if (!SafeRead(dino, off.alphaMin, lo) || !SafeRead(dino, off.alphaMax, hi)) return false;
        level = int(std::lround((lo + hi) / 2));
        return true;
    }

    ue::TArray<Entry> entries{};
    if (!SafeRead(dino, off.weightEntries, entries) || entries.num <= 0 || entries.num > 64) return false;
    Entry buf[64];
    if (!SafeCopy(buf, entries.data, sizeof(Entry) * entries.num)) return false;

    float worldLerp = 0, npcLerp = 0;
    if (!ReadWorldLerp(worldLerp)) return false;
    SafeRead(dino, off.npcLerp, npcLerp);
    float d = (1 - npcLerp) * worldLerp + npcLerp * std::max(worldLerp, 1.0f);

    double weightSum = 0, sum = 0;
    for (int i = 0; i < entries.num; ++i) {
        const Entry& e = buf[i];
        double w = (1 - d) * e.weight + d;
        double lo = (1 - d) * e.minLevel + d * e.maxLevel;
        weightSum += w;
        sum += w * (lo + e.maxLevel) / 2;
    }
    if (weightSum <= 0) return false;
    level = std::max(1, int(std::lround(sum / weightSum)));
    return true;
}

int __fastcall GetRandomBaseLevelDetour(void* dino) {
    if (!config::GetBool("gameplay:fixedWildLevels", true)) return origGetRandomBaseLevel(dino);
    // NPC ships are "dinos" too (APrimalRaft); their level is ship difficulty, leave it alone.
    if (ue::IsA(dino, "PrimalRaft")) return origGetRandomBaseLevel(dino);
    int level = 0;
    if (!TypicalLevel(dino, level)) return origGetRandomBaseLevel(dino);

    // Same strength everywhere: BeginPlay reads these right after this call to scale the
    // level per spawn zone, so neutralise them.
    float one = 1.0f;
    int32_t zero = 0;
    if (off.spawnerOffset >= 0) SafeCopy(static_cast<uint8_t*>(dino) + off.spawnerOffset, &zero, sizeof(zero));
    if (off.spawnerMult >= 0) SafeCopy(static_cast<uint8_t*>(dino) + off.spawnerMult, &one, sizeof(one));

    static std::unordered_set<std::string> logged;  // one line per species
    std::string cls = ue::ClassName(dino);
    if (logged.size() < 300 && logged.insert(cls).second)
        log::Info("wild level: {} spawns at {}", cls, level);
    return level;
}

}  // namespace

bool Init() {
    off.weightEntries = pdb::Offset("APrimalDinoCharacter", "DinoBaseLevelWeightEntries");
    off.npcLerp = pdb::Offset("APrimalDinoCharacter", "NPCLerpToMaxRandomBaseLevel");
    off.alphaFlags = pdb::Offset("APrimalDinoCharacter", "bIsAlpha");
    off.alphaMin = pdb::Offset("APrimalDinoCharacter", "AlphaLevelMin");
    off.alphaMax = pdb::Offset("APrimalDinoCharacter", "AlphaLevelMax");
    off.spawnerOffset = pdb::Offset("APrimalDinoCharacter", "NPCSpawnerExtraLevelOffset");
    off.spawnerMult = pdb::Offset("APrimalDinoCharacter", "NPCSpawnerLevelMultiplier");
    off.persistentLevel = pdb::Offset("UWorld", "PersistentLevel");
    off.levelActors = pdb::Offset("ULevelBase", "Actors");
    off.worldLerp = pdb::Offset("APrimalWorldSettings", "DinosLerpToMaxRandomBaseLevel");
    for (int32_t o : {off.weightEntries, off.npcLerp, off.alphaFlags, off.alphaMin, off.alphaMax,
                      off.persistentLevel, off.levelActors, off.worldLerp}) {
        if (o < 0) {
            log::Error("wild levels: missing field offsets");
            return false;
        }
    }
    uintptr_t fn = pdb::Address("APrimalDinoCharacter::GetRandomBaseLevel", 0);
    if (!fn) {
        log::Error("wild levels: GetRandomBaseLevel not found");
        return false;
    }
    return hooks::Install("APrimalDinoCharacter::GetRandomBaseLevel", fn, &GetRandomBaseLevelDetour,
                          &origGetRandomBaseLevel);
}

}  // namespace af::wild_levels
