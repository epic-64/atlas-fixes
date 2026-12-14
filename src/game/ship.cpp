#include "game/ship.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/log.h"
#include "core/pdb.h"
#include "game/hub.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::ship {
namespace {

constexpr int kStats = int(state::kStatusNames.size());
constexpr int kWeightStat = 7;  // EPrimalCharacterStatusValue::Weight
constexpr uint8_t kAuthority = 3;  // ENetRole: this game runs the world the ship is in

struct {
    // APrimalRaft and its bases
    int32_t name = -1, tamedName = -1, quality = -1, status = -1, structures = -1, sails = -1, hull = -1, resourceBox = -1;
    int32_t crewAboard = -1, crew = -1, crewExtra = -1, baseWeight = -1, sailWeight = -1, weightMultiplier = -1;
    int32_t role = -1, team = -1;                          // AActor
    int32_t planks = -1, plankSize = -1, plankActor = -1;  // APrimalStructureShipHull
    // APrimalStructure, APrimalStructureSail, APrimalStructureItemContainer
    int32_t health = -1, maxHealth = -1, nextRepair = -1, placedFrom = -1;
    int32_t canvas = -1, maxCanvas = -1, canvasCost = -1;
    int32_t boxInventory = -1, boxName = -1, structureName = -1, fuelTypes = -1;
    // UPrimalInventoryComponent, UPrimalItem
    int32_t inventory = -1, inventoryItems = -1, maxItems = -1, quantity = -1, itemName = -1, itemIcon = -1;
    int32_t cost = -1, repairCost = -1, costMultiplier = -1;
    // UPrimalCharacterStatusComponent
    int32_t current = -1, additional = -1, max = -1, baseMax = -1, gain = -1, gainIsPercent = -1, extraHealth = -1;
    int32_t canLevel = -1, dontUse = -1, experience = -1, baseLevel = -1, extraLevel = -1;
    // The game's page, and how it shows each stat
    int32_t statsPanel = -1, shipPanel = -1, statWidgets = -1, visibility = -1, statIcon = -1;
    int32_t singleton = -1, gameData = -1, gameDataOverride = -1, statDefs = -1, statDefSize = -1, asPercent = -1;
    int32_t gameState = -1, networkTime = -1, weapon = -1, myHud = -1, openHub = -1;
} off;

using CanRepairFn = bool(__fastcall*)(void* part, void* controller, bool whileRepairing);
using MeetsFn = bool(__fastcall*)(void* item, int index, void* inventory, float percent, void* second);
using SailMeetsFn = bool(__fastcall*)(void* sail, void* inventory, float percent, void* second);
using TryUseFn = bool(__fastcall*)(void* structure, void* controller, int index);
using AllowViewingFn = bool(__fastcall*)(void* inventory, void* controller, float extraDistance);
using ShowInventoryFn = void*(__fastcall*)(void* hud, void* inventory);
using ClosePageFn = void(__fastcall*)(void* hub);
using LevelUpFn = void(__fastcall*)(void* controller, void* status, int stat);
using CanLevelUpFn = bool(__fastcall*)(void* status, int stat);
using IntFn = int(__fastcall*)(void* self);
using FloatFn = float(__fastcall*)(void* self);
using StatNameFn = ue::FString*(__fastcall*)(void* status, ue::FString* out, int stat);  // returned via rdx
using StatValueFn = ue::FString*(__fastcall*)(void* status, ue::FString* out, int stat, bool valueOnly);
using PriceFn = int(__fastcall*)(void* controller, void* raft, bool* canPay, float* experience);
using BuyFn = void(__fastcall*)(void* controller, void* raft);
using FreeFn = void(__fastcall*)(void* memory);
CanRepairFn fnCanRepairSail = nullptr;
MeetsFn fnMeets = nullptr;
SailMeetsFn fnSailMeets = nullptr;
AllowViewingFn fnAllowViewing = nullptr;
ShowInventoryFn fnShowInventory = nullptr;
LevelUpFn fnLevelUp = nullptr;
CanLevelUpFn fnCanLevelUp = nullptr;
IntFn fnPoints = nullptr;
FloatFn fnExperienceForNext = nullptr, fnWeightFactor = nullptr, fnWeightExtra = nullptr;
StatNameFn fnStatName = nullptr;
StatValueFn fnStatValue = nullptr;
PriceFn fnPrice = nullptr;
BuyFn fnBuy = nullptr;
FreeFn fnFree = nullptr;
// Virtual ones are called through the vtable, as parts override them.
uintptr_t addrCanRepair = 0, addrTryUse = 0, addrClosePage = 0;
int g_canRepairSlot = -1, g_tryUseSlot = -1;  // -1: not looked for yet

// The entries of the game's own use menu (APrimalStructure::TryMultiUse, and the sail's).
constexpr int kUseRepair = 0xCA, kUseRepairSail = 0x2313;

// --- Guarded calls (no C++ objects with destructors in here: __try needs that) ----------

template <typename R, typename Fn, typename... Args>
R Ask(R failed, Fn fn, Args... args) {
    if (!fn) return failed;
    __try {
        return fn(args...);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return failed;
    }
}

template <typename Fn, typename... Args>
bool Tell(Fn fn, Args... args) {  // whether it ran
    if (!fn) return false;
    __try {
        fn(args...);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename Fn>
Fn Virtual(const void* object, int slot) {
    void** table = nullptr;
    Fn fn = nullptr;
    if (slot < 0 || !SafeRead(object, 0, table) || !SafeRead(table, slot * int32_t(sizeof(void*)), fn)) return nullptr;
    return fn;
}

// --- Reading ---------------------------------------------------------------------------

bool Flag(const void* object, const char* property) {
    bool v = false;
    return object && ue::ReadBoolProperty(object, property, v) && v;
}

template <typename T>
T Value(const void* base, int32_t offset, T otherwise = {}) {
    T v{};
    return SafeRead(base, offset, v) ? v : otherwise;
}

void* Pointer(const void* base, int32_t offset) { return Value<void*>(base, offset); }

std::vector<void*> Pointers(const void* base, int32_t offset, int limit) {
    std::vector<void*> out;
    ue::TArray<void*> a{};
    if (!SafeRead(base, offset, a) || !a.data) return out;
    for (int i = 0; i < std::min(a.num, limit); ++i)
        if (void* p = Pointer(a.data, i * int32_t(sizeof(void*)))) out.push_back(p);
    return out;
}

// What a part is, by its class: asked once for each.
struct Kind {
    bool structure = false, sail = false, box = false;
};
const Kind& KindOf(const void* part) {
    static std::unordered_map<void*, Kind> kinds;
    void* cls = ue::ClassOf(part);
    if (auto it = kinds.find(cls); it != kinds.end()) return it->second;
    Kind k;
    k.structure = ue::IsA(part, "PrimalStructure");
    k.sail = ue::IsA(part, "PrimalStructureSail");
    // Sails, the wheel, cannons and beds are containers too, to the game.
    k.box = ue::IsA(part, "PrimalStructureItemContainer") && !k.sail && !ue::IsA(part, "PrimalStructureSeating") &&
            !ue::IsA(part, "PrimalStructureTurret") && !ue::IsA(part, "PrimalStructureBed");
    return kinds.emplace(cls, k).first->second;
}

std::vector<void*> Planks(void* raft, int* places = nullptr) {
    std::vector<void*> out;
    ue::TArray<uint8_t> data{};
    if (off.plankSize <= 0 || !SafeRead(Pointer(raft, off.hull), off.planks, data) || !data.data) return out;
    const int n = std::clamp(data.num, 0, 400);
    for (int i = 0; i < n; ++i)
        if (void* p = Pointer(data.data, i * off.plankSize + off.plankActor)) out.push_back(p);
    if (places) *places = n;
    return out;
}

// Everything built on the ship, each part once: the list the ship keeps, and the planks and
// sails from theirs.
std::vector<void*> Parts(void* raft, const std::vector<void*>& planks) {
    std::vector<void*> out;
    std::unordered_set<void*> seen;
    const std::vector<void*> structures = Pointers(raft, off.structures, 4000), sails = Pointers(raft, off.sails, 100);
    for (const auto* list : {&structures, &planks, &sails})
        for (void* p : *list)
            if (seen.insert(p).second && KindOf(p).structure) out.push_back(p);
    if (g_tryUseSlot == -1 && !out.empty()) {
        g_canRepairSlot = ue::FindVirtualSlot(out[0], "PrimalStructure", addrCanRepair);
        g_tryUseSlot = ue::FindVirtualSlot(out[0], "PrimalStructure", addrTryUse);
        log::Info("ship: vtable entries: CanBeRepaired {}, TryMultiUse {}", g_canRepairSlot, g_tryUseSlot);
    }
    return out;
}

struct Requirement {  // FCraftingResourceRequirement
    float amount;
    int32_t pad0;
    void* type;  // TSubclassOf<UPrimalItem>
    uint8_t exact;
    uint8_t pad1[15];
};
static_assert(sizeof(Requirement) == 0x20);

// Who pays for repairs, as the game has it: the player, and with a repair hammer in hand the
// ship's resource box too.
struct Payers {
    void *bag = nullptr, *box = nullptr;
};
Payers WhoPays(void* raft) {
    Payers p;
    void* pawn = ue::LocalPawn();
    p.bag = Pointer(pawn, off.inventory);
    if (Flag(Pointer(pawn, off.weapon), "bWeaponAllowsUsingRepairBoxResources"))
        p.box = Pointer(Pointer(raft, off.resourceBox), off.boxInventory);
    return p;
}

// One thing to repair on a part: its structure, or a sail's canvas.
struct Damage {
    void* part = nullptr;
    bool canvas = false;
    float missing = 0;     // 0..1
    bool cooling = false;  // hit too recently
    bool affordable = false;
};

double NetworkTime() { return Value<double>(Pointer(ue::World(), off.gameState), off.networkTime); }

bool Affordable(const Damage& d, const Payers& pay) {
    if (!pay.bag) return false;
    if (d.canvas) return Ask(false, fnSailMeets, d.part, pay.bag, d.missing, pay.box);
    void* type = ue::DefaultObject(Pointer(d.part, off.placedFrom));
    return type && Ask(false, fnMeets, type, 0, pay.bag, d.missing, pay.box);
}

// Adds what can be repaired on a part, and counts in `repairing` what's being repaired.
void FindDamage(void* part, void* controller, const Payers& pay, double now, std::vector<Damage>& out, int& repairing) {
    const bool cooling = Value<double>(part, off.nextRepair) > now;
    auto add = [&](bool canvas, float missing) {
        Damage d{part, canvas, missing, cooling};
        d.affordable = Affordable(d, pay);
        out.push_back(d);
    };
    void* nobody = nullptr;  // without a controller, it leaves out whose ship it is: checked already
    const float health = Value<float>(part, off.health), maxHealth = Value<float>(part, off.maxHealth);
    if (health > 0 && health < maxHealth) {
        auto canRepair = Virtual<CanRepairFn>(part, g_canRepairSlot);
        if (Ask(false, canRepair, part, nobody, false)) add(false, 1 - health / maxHealth);
        else if (Ask(false, canRepair, part, nobody, true)) ++repairing;
    }
    if (!KindOf(part).sail) return;
    const float canvas = std::max(Value<float>(part, off.canvas), 0.0f), maxCanvas = Value<float>(part, off.maxCanvas);
    if (canvas >= maxCanvas) return;
    if (Ask(false, fnCanRepairSail, part, controller, false)) add(true, 1 - canvas / maxCanvas);
    else if (Ask(false, fnCanRepairSail, part, controller, true)) ++repairing;
}

struct TypeInfo {
    std::string name;
    const void* icon = nullptr;
};
const TypeInfo& InfoOf(void* cls) {
    static std::unordered_map<void*, TypeInfo> cache;
    if (auto it = cache.find(cls); it != cache.end()) return it->second;
    TypeInfo info;
    if (void* item = ue::DefaultObject(cls)) {
        info.name = ue::ReadFString(item, off.itemName, 64);
        SafeRead(item, off.itemIcon, info.icon);
    }
    if (info.name.empty()) info.name = ue::ObjectName(cls);
    return cache.emplace(cls, std::move(info)).first->second;
}

// What repairing all of it takes, against what there is. Each part rounds up its own share, as
// UPrimalItem::TestMeetsCraftingRequirementsPercent does.
std::vector<state::Ingredient> Needs(const std::vector<Damage>& damage, const Payers& pay) {
    struct Need {
        void* type;
        bool exact;
        int amount;
    };
    std::vector<Need> needs;
    for (const Damage& d : damage) {
        const void* from = d.part;
        int32_t list = off.canvasCost;
        float factor = d.missing;
        if (!d.canvas) {
            from = ue::DefaultObject(Pointer(d.part, off.placedFrom));
            list = Value<ue::TArray<uint8_t>>(from, off.repairCost).num > 0 ? off.repairCost : off.cost;
            factor *= Value<float>(from, off.costMultiplier, 1) / float(std::max(Value<int32_t>(from, off.quantity), 1));
        }
        ue::TArray<Requirement> reqs{};
        if (!SafeRead(from, list, reqs) || !reqs.data) continue;
        for (int i = 0; i < std::clamp(reqs.num, 0, 32); ++i) {
            Requirement r{};
            if (!SafeRead(reqs.data, i * int32_t(sizeof(r)), r) || !r.type) continue;
            const int amount = int(std::ceil(r.amount * factor - 0.001f));
            if (amount <= 0) continue;
            auto it = std::find_if(needs.begin(), needs.end(), [&](const Need& n) { return n.type == r.type; });
            if (it == needs.end()) needs.push_back({r.type, r.exact != 0, amount});
            else it->amount += amount;
        }
    }
    std::vector<state::Ingredient> out;
    for (const Need& n : needs) {
        const TypeInfo& info = InfoOf(n.type);
        state::Ingredient ing;
        ing.name = info.name;
        ing.icon = info.icon;
        ing.need = n.amount;
        for (void* inventory : {pay.bag, pay.box})
            for (void* item : Pointers(inventory, off.inventoryItems, 4000)) {
                void* cls = ue::ClassOf(item);
                if (!(n.exact ? cls == n.type : ue::IsChildOf(cls, n.type)) || Flag(item, "bIsEngram")) continue;
                ing.have += std::max(Value<int32_t>(item, off.quantity), 1);
            }
        out.push_back(std::move(ing));
    }
    return out;
}

std::vector<void*> g_boxes;  // the structures behind Ship::boxes, in its order

void ReadBoxes(const std::vector<void*>& parts, void* controller, std::vector<state::ShipBox>& out) {
    std::vector<std::pair<state::ShipBox, void*>> found;
    for (void* p : parts) {
        if (!KindOf(p).box) continue;
        void* inventory = Pointer(p, off.boxInventory);
        // Lamps and stoves are for their fuel, and some containers never show what's inside.
        if (!inventory || Value<ue::TArray<void*>>(p, off.fuelTypes).num > 0 || !Flag(inventory, "bAllowRemoteInventory") ||
            Flag(inventory, "bHideRemoteInventoryPanel"))
            continue;
        state::ShipBox box;
        box.name = ue::ReadFString(p, off.boxName, 64);
        if (box.name.empty()) box.name = ue::ReadFString(p, off.structureName, 64);
        if (box.name.empty()) box.name = "Chest";
        if (void* type = Pointer(p, off.placedFrom)) box.icon = InfoOf(type).icon;
        for (void* item : Pointers(inventory, off.inventoryItems, 4000)) box.items += !Flag(item, "bIsEngram");
        SafeRead(inventory, off.maxItems, box.maxItems);
        box.inReach = Ask(false, fnAllowViewing, inventory, controller, 0.0f);
        found.emplace_back(std::move(box), p);
    }
    // What can be opened comes first, then the fullest.
    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
        return a.first.inReach != b.first.inReach ? a.first.inReach : a.first.items > b.first.items;
    });
    g_boxes.clear();
    for (auto& [box, structure] : found) {
        out.push_back(std::move(box));
        g_boxes.push_back(structure);
    }
}

// A string the game made for us: read, then freed.
std::string Take(ue::FString& s) {
    std::string out = ue::ReadFString(&s, 0, 64);
    if (s.chars.data) Tell(fnFree, static_cast<void*>(s.chars.data));
    s = {};
    return out;
}

// "ADDITIONAL WEIGHT:" reads "Additional weight"; mixed case stays as it is.
std::string Tidy(std::string s) {
    while (!s.empty() && (s.back() == ':' || s.back() == ' ')) s.pop_back();
    const bool shouting = std::none_of(s.begin(), s.end(), [](unsigned char c) { return std::islower(c); });
    for (size_t i = 1; shouting && i < s.size(); ++i) s[i] = char(std::tolower(static_cast<unsigned char>(s[i])));
    return s;
}

// "110.0 %" reads "110%", and "25.0" reads "25".
std::string TidyNumber(std::string s) {
    for (size_t at; (at = s.find(" %")) != std::string::npos;) s.erase(at, 1);
    for (size_t at = 0; (at = s.find(".0", at)) != std::string::npos;) {
        if (at + 2 < s.size() && std::isdigit(static_cast<unsigned char>(s[at + 2]))) at += 2;
        else s.erase(at, 2);
    }
    return s;
}

// What the ship can be upgraded with: the stats the game's page has a widget for.
void ReadUpgrades(void* status, void* inventoryUi, state::Ship& out) {
    uint8_t canLevel[kStats] = {}, dontUse[kStats] = {}, isPercent[kStats] = {};
    float gain[kStats] = {}, base[kStats] = {};
    SafeRead(status, off.canLevel, canLevel);
    SafeRead(status, off.dontUse, dontUse);
    SafeRead(status, off.gainIsPercent, isPercent);
    SafeRead(status, off.gain, gain);
    SafeRead(status, Flag(status, "bInitializedBaseLevelMaxStatusValues") ? off.baseMax : off.max, base);

    void* widgets[kStats] = {};
    void* panel = Pointer(Pointer(inventoryUi, off.statsPanel), off.shipPanel);
    const bool havePanel = panel && ue::IsA(panel, "StatsPanelWidget_Character") && SafeRead(panel, off.statWidgets, widgets);
    void* globals = Pointer(ue::Engine(), off.singleton);
    void* data = Pointer(globals, off.gameDataOverride);
    if (!data) data = Pointer(globals, off.gameData);

    static const void* logged = nullptr;  // the raw numbers once for each ship, to check them against the game
    for (int i = 0; i < kStats; ++i) {
        if (!canLevel[i] || dontUse[i]) continue;
        if (havePanel) {
            const uint8_t vis = Value<uint8_t>(widgets[i], off.visibility, 1);  // ESlateVisibility: 1 Collapsed, 2 Hidden
            if (!widgets[i] || vis == 1 || vis == 2) continue;
        }
        state::ShipUpgrade u;
        u.stat = i;
        u.icon = Pointer(widgets[i], off.statIcon);
        ue::FString text{};
        if (Tell(fnStatName, status, &text, i)) u.name = Tidy(Take(text));
        if (u.name.empty()) u.name = state::kStatusNames[i];
        if (Tell(fnStatValue, status, &text, i, true)) u.value = TidyNumber(Take(text));
        // As UPrimalCharacterStatusComponent::ServerApplyLevelUp does it for a ship: the amount
        // for tames, of the base value for "percent" stats.
        float add = gain[i] * (i == 0 ? Value<float>(status, off.extraHealth, 1) : 1.0f);
        if (isPercent[i]) {
            const bool onTopOfOne = off.statDefSize > 0 && Value<uint8_t>(data, off.statDefs + i * off.statDefSize + off.asPercent);
            add *= base[i] + (onTopOfOne ? 1.0f : 0.0f);
        }
        const bool percent = u.value.find('%') != std::string::npos;  // it shows 1 + the value
        if (add > 0) u.gain = TidyNumber(std::format(percent ? "+{:.1f} %" : "+{:.1f}", percent ? add * 100 : add));
        u.canLevel = Ask(false, fnCanLevelUp, status, i);
        if (logged != status)
            log::Info("ship upgrade {} \"{}\" {}: gain {} percent {} base {} -> {} can {}", i, u.name, u.value, gain[i], isPercent[i],
                      base[i], u.gain, u.canLevel);
        out.upgrades.push_back(std::move(u));
    }
    logged = status;
}

// Repairing calls the use menu's handler directly, which only works where the world runs.
bool CanRepairAll(void* raft, void* controller) {
    return Value<uint8_t>(raft, off.role) == kAuthority && Value<int32_t>(raft, off.team) == Value<int32_t>(controller, off.team) &&
           g_canRepairSlot >= 0 && g_tryUseSlot >= 0 && fnMeets && fnSailMeets && off.networkTime >= 0;
}

void ReadAll(void* raft, void* status, void* inventoryUi, void* controller, state::Ship& out) {
    out.open = true;
    out.key = raft;
    out.name = ue::ReadFString(raft, off.tamedName, 64);
    if (out.name.empty()) out.name = ue::ReadFString(raft, off.name, 64);
    if (out.name.empty()) out.name = "Ship";
    SafeRead(raft, off.quality, out.quality);
    void* hull = Pointer(raft, off.hull);
    out.condition = Flag(raft, "bIsInDrydock")   ? "In dry dock"
                    : Flag(raft, "bIsInWetDock") ? "In wet dock"
                    : Flag(hull, "IsAnchoring")  ? "Moving the anchor"
                    : Flag(hull, "IsAnchored")   ? "Anchored"
                                                 : "Not anchored";

    out.level = Value<int32_t>(status, off.baseLevel) + Value<uint16_t>(status, off.extraLevel);
    SafeRead(status, off.experience, out.xp);
    out.xpNext = std::max(Ask(0.0f, fnExperienceForNext, status), 0.0f);
    out.points = std::max(Ask(0, fnPoints, status), 0);
    float missing = 0;
    out.levelPrice = std::max(Ask(0, fnPrice, controller, raft, &out.canPay, &missing), 0);

    // The numbers the game's page shows for weight and crew.
    const int32_t weight = kWeightStat * int32_t(sizeof(float));
    const float carried = Value<float>(status, off.current + weight) + Value<float>(status, off.additional + weight);
    out.cargo = carried * Ask(1.0f, fnWeightFactor, raft) + Ask(0.0f, fnWeightExtra, raft);
    out.cargoMax = (Value<float>(raft, off.sailWeight) + Value<float>(raft, off.baseWeight)) * Value<float>(raft, off.weightMultiplier, 1);
    out.crew = Value<int32_t>(raft, off.crewAboard);
    out.crewMax = Value<int32_t>(raft, off.crew) + Value<int32_t>(raft, off.crewExtra);

    const std::vector<void*> planks = Planks(raft, &out.plankPlaces), parts = Parts(raft, planks);
    auto condition = [](void* part, int32_t have, int32_t full, int& damaged) {  // 0..1
        const float max = Value<float>(part, full);
        const float frac = max > 0 ? std::clamp(Value<float>(part, have) / max, 0.0f, 1.0f) : 1.0f;
        damaged += frac < 0.999f;
        return frac;
    };
    float sum = 0;
    for (void* p : planks) sum += condition(p, off.health, off.maxHealth, out.planksDamaged);
    out.planks = int(planks.size());
    if (out.planks) out.plankHealth = sum / float(out.planks);
    sum = 0;
    for (void* p : parts) {
        if (!KindOf(p).sail) continue;
        ++out.sails;
        sum += condition(p, off.canvas, off.maxCanvas, out.sailsDamaged);
    }
    if (out.sails) out.sailHealth = sum / float(out.sails);

    ReadUpgrades(status, inventoryUi, out);
    ReadBoxes(parts, controller, out.boxes);

    out.canRepairAll = CanRepairAll(raft, controller);
    const Payers pay = WhoPays(raft);
    out.fromShipBox = pay.box != nullptr;
    std::vector<Damage> damage;
    const double now = NetworkTime();
    for (void* p : parts) FindDamage(p, controller, pay, now, damage, out.repairing);
    out.damaged = int(damage.size());
    for (const Damage& d : damage) {
        out.cooling += d.cooling;
        out.affordable += d.affordable && !d.cooling;
    }
    out.repairNeeds = Needs(damage, pay);

    static const void* logged = nullptr;
    if (logged != raft) {
        logged = raft;
        log::Info("ship \"{}\" [{}]: weight {:.1f}/{:.1f}, crew {}/{}, {} parts, {}/{} planks, {} sails, {} damaged ({} affordable, {} cooling), "
                  "{} chests, role {}, level price {}",
                  out.name, ue::ClassName(raft), out.cargo, out.cargoMax, out.crew, out.crewMax, parts.size(), out.planks, out.plankPlaces,
                  out.sails, out.damaged, out.affordable, out.cooling, out.boxes.size(), int(Value<uint8_t>(raft, off.role)), out.levelPrice);
    }
}

// The part's own use menu handler, only if that is what its vtable entry really is: calling
// anything else there can destroy the part.
TryUseFn UseHandler(const void* part) {
    static std::unordered_map<uintptr_t, bool> known;
    TryUseFn fn = Virtual<TryUseFn>(part, g_tryUseSlot);
    const uintptr_t address = reinterpret_cast<uintptr_t>(fn);
    if (!address) return nullptr;
    auto it = known.find(address);
    if (it == known.end()) {
        const pdb::Function f = pdb::FunctionAt(address);
        const bool right = f.start == address && f.name.ends_with("::TryMultiUse");
        log::Info("ship: {} is used through {}{}", ue::ClassName(part), f.name, right ? "" : ": not the use menu's handler, left alone");
        it = known.emplace(address, right).first;
    }
    return it->second ? fn : nullptr;
}

// Each part goes through what the game's use menu runs for it. That takes the materials
// without asking (the menu greys the entry out instead), so what's left is asked before each.
bool RepairAll(void* raft, void* controller) {
    if (!CanRepairAll(raft, controller)) return false;
    const Payers pay = WhoPays(raft);
    const double now = NetworkTime();
    int started = 0, skipped = 0, repairing = 0;
    for (void* p : Parts(raft, Planks(raft))) {
        std::vector<Damage> damage;
        FindDamage(p, controller, pay, now, damage, repairing);
        for (const Damage& d : damage) {
            if (d.cooling || !Affordable(d, pay)) ++skipped;
            else {
                const int32_t healthAt = d.canvas ? off.canvas : off.health;
                const float before = Value<float>(p, healthAt);
                const bool ran = Tell(UseHandler(p), p, controller, d.canvas ? kUseRepairSail : kUseRepair);
                // Stop at the first part that isn't being repaired now, before harming another.
                std::vector<Damage> left;
                int going = 0;
                if (ue::IsLive(p)) FindDamage(p, controller, pay, now, left, going);
                const float after = ue::IsLive(p) ? Value<float>(p, healthAt) : 0;
                const bool waiting = std::any_of(left.begin(), left.end(), [&](const Damage& l) { return l.canvas == d.canvas; });
                if (!ran || waiting || after < before) {
                    log::Error("ship: repairing {} didn't work (ran {}, health {} -> {}): stopped after {} parts", ue::ClassName(p), ran,
                               before, after, started);
                    return false;
                }
                ++started;
            }
        }
    }
    log::Info("ship: repair all: {} started, {} skipped, {} going already", started, skipped, repairing);
    return true;
}

double g_readAgain = 0;
void* g_opening = nullptr;  // the chest to open once the ship's page is gone
double g_openUntil = 0, g_openNext = 0;

bool OpenBox(int index, void* controller) {
    if (index < 0 || index >= int(g_boxes.size()) || !fnShowInventory || !ue::IsLive(g_boxes[index])) return false;
    void* hub = Pointer(Pointer(controller, off.myHud), off.openHub);
    static int slot = -2;
    if (slot < 0) slot = ue::FindVirtualSlot(hub, "UI_Hub", addrClosePage);
    if (!Tell(Virtual<ClosePageFn>(hub, slot), hub)) return false;
    g_opening = g_boxes[index];
    g_openNext = ue::WorldTime() + 0.1;
    g_openUntil = g_openNext + 3;
    return true;
}

}  // namespace

void Init() {
    off.name = pdb::Offset("APrimalCharacter", "DescriptiveName");
    off.tamedName = pdb::Offset("APrimalDinoCharacter", "TamedName");
    off.quality = pdb::Offset("APrimalRaft", "ShipQuality");
    off.status = pdb::Offset("APrimalCharacter", "MyCharacterStatusComponent");
    off.structures = pdb::Offset("APrimalDinoCharacter", "SaddledStructures");
    off.sails = pdb::Offset("APrimalRaft", "AttachedSails");
    off.hull = pdb::Offset("APrimalRaft", "MyShipHull");
    off.resourceBox = pdb::Offset("APrimalRaft", "MyRepairBox");
    off.crewAboard = pdb::Offset("APrimalRaft", "NumBasedCharacters");
    off.crew = pdb::Offset("APrimalRaft", "NumberOfCrew");
    off.crewExtra = pdb::Offset("APrimalRaft", "AdditionalNumberOfCrew");
    off.baseWeight = pdb::Offset("APrimalRaft", "BaseMovementWeight");
    off.sailWeight = pdb::Offset("APrimalRaft", "Sails_MaxMovementWeight");
    off.weightMultiplier = pdb::Offset("APrimalRaft", "MaxWeightMultiplier");
    off.role = pdb::Offset("AActor", "Role");
    off.team = pdb::Offset("AActor", "TargetingTeam");
    off.planks = pdb::Offset("APrimalStructureShipHull", "SnappedPlankData");
    off.plankActor = pdb::Offset("FHullPlankData", "PlankActor");
    off.plankSize = int32_t(pdb::SizeOf("FHullPlankData"));
    off.health = pdb::Offset("APrimalTargetableActor", "Health");
    off.maxHealth = pdb::Offset("APrimalTargetableActor", "MaxHealth");
    off.nextRepair = pdb::Offset("APrimalTargetableActor", "NextAllowRepairTime");
    off.placedFrom = pdb::Offset("APrimalStructure", "ConsumesPrimalItem");
    off.canvas = pdb::Offset("APrimalStructureSail", "Sail_CanvasHealth");
    off.maxCanvas = pdb::Offset("APrimalStructureSail", "Sail_CanvasMaxHealth");
    off.canvasCost = pdb::Offset("APrimalStructureSail", "SailRepairResourceRequirements");
    off.boxInventory = pdb::Offset("APrimalStructureItemContainer", "MyInventoryComponent");
    off.boxName = pdb::Offset("APrimalStructureItemContainer", "BoxName");
    off.fuelTypes = pdb::Offset("APrimalStructureItemContainer", "ActiveRequiresFuelItems");
    off.structureName = pdb::Offset("APrimalTargetableActor", "DescriptiveName");
    off.inventory = pdb::Offset("APrimalCharacter", "MyInventoryComponent");
    off.weapon = pdb::Offset("APrimalCharacter", "CurrentWeapon");
    off.inventoryItems = pdb::Offset("UPrimalInventoryComponent", "InventoryItems");
    off.maxItems = pdb::Offset("UPrimalInventoryComponent", "MaxInventoryItems");
    off.quantity = pdb::Offset("UPrimalItem", "ItemQuantity");
    off.itemName = pdb::Offset("UPrimalItem", "DescriptiveNameBase");
    off.itemIcon = pdb::Offset("UPrimalItem", "ItemIcon");
    off.cost = pdb::Offset("UPrimalItem", "BaseCraftingResourceRequirements");
    off.repairCost = pdb::Offset("UPrimalItem", "OverrideRepairingRequirements");
    off.costMultiplier = pdb::Offset("UPrimalItem", "RepairResourceRequirementMultiplier");

    const char* status = "UPrimalCharacterStatusComponent";
    off.current = pdb::Offset(status, "CurrentStatusValues");
    off.additional = pdb::Offset(status, "AdditionalStatusValues");
    off.max = pdb::Offset(status, "MaxStatusValues");
    off.baseMax = pdb::Offset(status, "BaseLevelMaxStatusValues");
    off.gain = pdb::Offset(status, "AmountMaxGainedPerLevelUpValueTamed");
    off.gainIsPercent = pdb::Offset(status, "MaxGainedPerLevelUpValueIsPercent");
    off.extraHealth = pdb::Offset(status, "ExtraTamedHealthMultiplier");
    off.canLevel = pdb::Offset(status, "CanLevelUpValue");
    off.dontUse = pdb::Offset(status, "DontUseValue");
    off.experience = pdb::Offset(status, "ExperiencePoints");
    off.baseLevel = pdb::Offset(status, "BaseCharacterLevel");
    off.extraLevel = pdb::Offset(status, "ExtraCharacterLevel");

    off.statsPanel = pdb::Offset("UUI_Inventory", "StatsPanel");
    off.shipPanel = pdb::Offset("UInventoryStatsPanel", "RemoteStatsPanel");
    off.statWidgets = pdb::Offset("UStatsPanelWidget_Character", "Stats");
    off.visibility = pdb::Offset("UWidget", "Visiblity");  // sic, the engine's spelling
    off.statIcon = pdb::Offset("UStatWidget", "StatIcon");
    off.singleton = pdb::Offset("UEngine", "GameSingleton");
    off.gameData = pdb::Offset("UPrimalGlobals", "PrimalGameData");
    off.gameDataOverride = pdb::Offset("UPrimalGlobals", "PrimalGameDataOverride");
    off.statDefs = pdb::Offset("UPrimalGameData", "StatusValueDefinitions");
    off.statDefSize = int32_t(pdb::SizeOf("FPrimalCharacterStatusValueDefinition"));
    off.asPercent = pdb::Offset("FPrimalCharacterStatusValueDefinition", "bDisplayAsPercent");
    off.gameState = pdb::Offset("UWorld", "GameState");
    off.networkTime = pdb::Offset("AShooterGameState", "NetworkTime");
    off.myHud = pdb::Offset("APlayerController", "MyHUD");
    off.openHub = pdb::Offset("AShooterHUD", "CurrentlyOpenedHubUI");

    auto find = [](auto& fn, const char* name, int params) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(pdb::Address(name, params));
    };
    find(fnCanRepairSail, "APrimalStructureSail::CanSailBeRepaired", 2);
    find(fnMeets, "UPrimalItem::TestMeetsCraftingRequirementsPercent", 4);
    find(fnSailMeets, "APrimalStructureSail::TestMeetsSailRepairRequirementsPercent", 3);
    find(fnAllowViewing, "UPrimalInventoryComponent::RemoteInventoryAllowViewing", 2);
    find(fnShowInventory, "AShooterHUD::ShowInventory", 1);
    // It only asks that the ship is the player's company's, then applies the point.
    find(fnLevelUp, "AShooterPlayerController::ServerRequestLevelUp_Implementation", 2);
    find(fnCanLevelUp, "UPrimalCharacterStatusComponent::CanLevelUp", 1);
    find(fnPoints, "UPrimalCharacterStatusComponent::GetNumLevelUpsAvailable", 0);
    find(fnExperienceForNext, "UPrimalCharacterStatusComponent::GetExperienceRequiredForNextLevelUp", 0);
    find(fnWeightFactor, "APrimalRaft::GetWeightReductionBuffMultiplier", 0);
    find(fnWeightExtra, "APrimalRaft::GetWeightAdditionalBuff", 0);
    find(fnStatName, "UPrimalCharacterStatusComponent::GetStatusNameString", 1);
    find(fnStatValue, "UPrimalCharacterStatusComponent::GetStatusValueString", 2);
    find(fnPrice, "AShooterPlayerController::GetRequiredGoldToPurchaseShipNextLevel", 3);
    find(fnBuy, "AShooterPlayerController::ServerPurchaseShipNextLevel_Implementation", 1);
    find(fnFree, "FMemory::Free", 1);
    addrCanRepair = pdb::Address("APrimalStructure::CanBeRepaired", 2);
    addrTryUse = pdb::Address("APrimalStructure::TryMultiUse", 2);
    addrClosePage = pdb::Address("UUI_Hub::CloseWithAnimation", 0);
    if (!fnMeets || !fnSailMeets || !fnCanRepairSail || !addrCanRepair || !addrTryUse || off.networkTime < 0 || off.role < 0)
        log::Error("ship: repairing unresolved");
    if (!fnShowInventory || !fnAllowViewing || !addrClosePage) log::Error("ship: opening chests unresolved");
    if (!fnStatName || !fnStatValue || !fnLevelUp || !fnFree || off.gain < 0) log::Error("ship: upgrades unresolved");
}

bool Read(void* raft, void* inventoryUi, void* controller, state::Ship& out) {
    static state::Ship cached;
    void* status = Pointer(raft, off.status);
    if (!status) return false;
    const double now = ue::WorldTime();
    if (cached.key != raft || now >= g_readAgain || now < g_readAgain - 1) {  // a big ship has hundreds of parts
        cached = {};
        ReadAll(raft, status, inventoryUi, controller, cached);
        g_readAgain = now + 0.5;
    }
    out = cached;
    return true;
}

bool Run(inventory::Op op, int slot, void* raft, void* controller) {
    g_readAgain = 0;
    void* status = Pointer(raft, off.status);
    switch (op) {
    case inventory::Op::ShipLevelUp: return slot >= 0 && slot < kStats && status && Tell(fnLevelUp, controller, status, slot);
    case inventory::Op::ShipBuyLevel: return Tell(fnBuy, controller, raft);
    case inventory::Op::ShipRepairAll: return RepairAll(raft, controller);
    case inventory::Op::ShipOpenBox: return OpenBox(slot, controller);
    default: return false;
    }
}

void Update() {
    if (!g_opening) return;
    const double now = ue::WorldTime();
    if (now < g_openNext && now > g_openNext - 1) return;
    g_openNext = now + 0.1;
    void* controller = ue::LocalPlayerController();
    if (!controller || now > g_openUntil || now < g_openUntil - 4 || !ue::IsLive(g_opening)) {
        log::Error("ship: the chest didn't open");
        g_opening = nullptr;
        return;
    }
    if (hub::OnScreen()) return;  // the ship's page is still closing
    void *hud = Pointer(controller, off.myHud), *inventory = Pointer(g_opening, off.boxInventory);
    // Null while the game isn't ready for another page yet.
    if (hud && inventory && Ask<void*>(nullptr, fnShowInventory, hud, inventory)) g_opening = nullptr;
}

}  // namespace af::ship
