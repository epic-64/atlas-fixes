#include "game/costs.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/config.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::costs {
namespace {

struct Requirement {  // FCraftingResourceRequirement
    float amount;
    uint8_t pad[4];
    void* item;
    uint8_t rest[0x10];
};
static_assert(sizeof(Requirement) == 0x20);

int32_t g_requirements = -1;  // UPrimalItem::BaseCraftingResourceRequirements

struct Cheaper {
    const char* classPart;  // in the item's class name, or the whole of it if it ends in "_C"
    const char *enabled, *percent;
    float fallback;         // percent of the game's cost
};
const Cheaper kCheaper[] = {{"Smithy", "gameplay:cheapSmithy", "gameplay:smithyCost", 30},
                            {"PrimalItem_Ship_Sloop_C", "gameplay:cheapShips", "gameplay:shipCost", 30},
                            {"PrimalItem_Ship_Schooner_C", "gameplay:cheapShips", "gameplay:shipCost", 30},
                            {"PrimalItem_Ship_Brigantine_C", "gameplay:cheapShips", "gameplay:shipCost", 30},
                            {"PrimalItem_Ship_Galleon_C", "gameplay:cheapShips", "gameplay:shipCost", 30},
                            {nullptr, "gameplay:cheapBuilding", "gameplay:buildingCost", 30}};  // IsBuildingPiece
constexpr int kBuilding = int(std::size(kCheaper)) - 1;

// The pieces houses and walls are made of, in any material, also those of building mods
// (PrimalItemStructure_Wall_Wood_C, ..._SPUK_Wall_Large_Stone_Child_C, ..._Ceiling_Beam_D5_C).
bool IsBuildingPiece(std::string_view name) {
    if (!name.starts_with("PrimalItemStructure_")) return false;
    for (const char* not_ : {"Monument", "Sign"})  // Floor_Monument_..., WoodSign_Wall_C
        if (name.find(not_) != std::string_view::npos) return false;
    for (const char* part : {"_Wall_", "_Ceiling_", "_Roof_", "_Floor_", "_Foundation_", "FenceFoundation", "_Fence_Support_", "_Pillar_", "_Slab_",
                             "_Door_", "_Gate_", "_Gateway_", "_Staircase_", "_Stairs_", "_Railing_", "_Ladder_Static_", "_Platform_Cliff_", "_CliffPlatform_"})
        if (name.find(part) != std::string_view::npos) return true;
    return false;
}

// The game's own amounts, per item class: read off its default object before it's changed.
std::unordered_map<void*, std::vector<float>> g_original;
std::unordered_map<void*, int> g_which;  // item class -> index into kCheaper, -1 for the rest
double g_next = 0;

int Which(void* cls, const void* object) {
    auto it = g_which.find(cls);
    if (it != g_which.end()) return it->second;
    int which = -1;
    if (ue::IsA(object, "PrimalItem")) {
        const std::string name = ue::ClassName(object);
        if (IsBuildingPiece(name)) which = kBuilding;
        for (int i = 0; i < kBuilding; ++i) {
            const std::string_view part = kCheaper[i].classPart;
            const bool exact = part.ends_with("_C");  // a whole class name: not ..._Sloop_Cheat_C
            if (exact ? name == part : name.find(part) != std::string::npos) which = i;
        }
    }
    return g_which.emplace(cls, which).first->second;
}

// Sets the item's amounts to `share` of the game's. True if anything changed.
bool Apply(void* item, const std::vector<float>& original, float share) {
    ue::TArray<Requirement> reqs{};
    if (!SafeRead(item, g_requirements, reqs) || !reqs.data || reqs.num != int(original.size())) return false;
    bool changed = false;
    for (int i = 0; i < reqs.num; ++i) {
        const float want = share >= 0.999f ? original[i] : std::max(1.0f, std::round(original[i] * share));
        float now = 0;
        auto* at = reinterpret_cast<uint8_t*>(reqs.data) + size_t(i) * sizeof(Requirement);
        if (!SafeRead(at, 0, now) || now == want) continue;
        changed |= SafeCopy(at, &want, sizeof(want));
    }
    return changed;
}

std::vector<float> Amounts(const void* item, std::string& list) {
    std::vector<float> out;
    ue::TArray<Requirement> reqs{};
    if (!SafeRead(item, g_requirements, reqs) || !reqs.data || reqs.num <= 0 || reqs.num > 32) return out;
    for (int i = 0; i < reqs.num; ++i) {
        Requirement r{};
        if (!SafeRead(reqs.data, i * int32_t(sizeof(Requirement)), r)) return {};
        out.push_back(r.amount);
        list += (list.empty() ? "" : ", ") + std::to_string(int(r.amount)) + " " + (r.item ? ue::ObjectName(r.item) : std::string("?"));
    }
    return out;
}

// A class loaded after the one it derives from was changed starts out with the changed amounts,
// unless it has its own. Then the game's amounts are those of the class it derives from.
void UndoInherited(void* cls, std::vector<float>& amounts) {
    for (void* base = ue::SuperOf(cls); base; base = ue::SuperOf(base)) {
        auto it = g_original.find(base);
        if (it == g_original.end()) continue;
        std::string unused;
        if (Amounts(ue::DefaultObject(base), unused) == amounts) amounts = it->second;
        return;
    }
}

}  // namespace

bool Init() {
    g_requirements = pdb::Offset("UPrimalItem", "BaseCraftingResourceRequirements");
    if (g_requirements < 0) log::Error("costs: UPrimalItem::BaseCraftingResourceRequirements not found");
    return g_requirements >= 0;
}

// Every few seconds over all objects: blueprints are made as engrams are learned and worlds load.
void Update() {
    if (g_requirements < 0) return;
    const double now = double(GetTickCount64()) / 1000;
    if (now < g_next) return;
    g_next = now + 10;
    int changed = 0;
    const int32_t count = ue::ObjectCount();
    for (int32_t i = 0; i < count; ++i) {
        void* object = ue::ObjectAt(i);
        void* cls = object ? ue::ClassOf(object) : nullptr;
        if (!cls) continue;
        const int which = Which(cls, object);
        if (which < 0) continue;
        auto orig = g_original.find(cls);
        if (orig == g_original.end()) {  // first seen: the class's own amounts, before any change
            std::string list;
            std::vector<float> amounts = Amounts(ue::DefaultObject(cls), list);
            if (amounts.empty()) continue;
            UndoInherited(cls, amounts);
            log::Info("costs: {} costs {}", ue::ObjectName(cls), list);
            orig = g_original.emplace(cls, std::move(amounts)).first;
        }
        const Cheaper& c = kCheaper[which];
        const float share = config::GetBool(c.enabled, true) ? std::clamp(config::GetFloat(c.percent, c.fallback), 1.0f, 100.0f) / 100 : 1.0f;
        changed += Apply(ue::DefaultObject(cls), orig->second, share);
        changed += Apply(object, orig->second, share);
    }
    if (changed) log::Info("costs: {} recipes changed", changed);
}

}  // namespace af::costs
