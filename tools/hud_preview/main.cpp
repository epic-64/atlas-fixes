// Renders the replacement HUD (src/render/hud.cpp, unchanged) over a game screenshot,
// offscreen with D3D11, and writes a PNG, so the design can be iterated without the game.
//
//   hud_preview.exe <background.png> <out.png> [normal|danger|hot|idle|calm|stamina|sides|lefty] [classic|row]
//   hud_preview.exe <background.png> <out.png> talk[-listening|-thinking|-problem|-typing]   (talking to the crew)
//   hud_preview.exe <background.png> <out.png> inventory [<mouse x> <mouse y> [<drag to x> <drag to y>]]
//                                                                               (the inventory screen)
//   hud_preview.exe <background.png> <out.png> character [<mouse x> <mouse y>]   (its Character tab)
//   hud_preview.exe <background.png> <out.png> character-nopoints                 (... with no points to spend)
//   hud_preview.exe <background.png> <out.png> crafting [<mouse x> <mouse y>]    (its Crafting tab)
//   hud_preview.exe <background.png> <out.png> skills[:<skill name>] [<mouse x> <mouse y>]  (the skills screen;
//                                              "skills?<text>" searches; see skills_sample.h for real data)
//   hud_preview.exe <background.png> <out.png> crew-hud-a|crew-hud-b|cow-hud-a|cow-hud-b|crew-page-a|crew-page-b  (mock-ups)
//   hud_preview.exe <background.png> <out.png> notices   (the game's messages: skills, a level up, a hire, danger)
//   hud_preview.exe <background.png> <out.png> atlas[-logbook][-course][-world]...[?<text>]  (the world map; atlas_sample.h)

#include <d3d11.h>
#include <wincodec.h>
#include <windows.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#include <imgui.h>
#include <imgui_impl_dx11.h>

#include "game/state.h"
#include "atlas_sample.h"
#include "crew_mock.h"
#include "options_sample.h"
#include "start_sample.h"
#include "game_textures_stub.h"
#include "skills_sample.h"
#include "storage_sample.h"
#include "render/fonts.h"
#include "render/hud.h"
#include "render/hub_bar.h"
#include "render/skills_screen.h"
#include "render/options_screen.h"
#include "render/start_screen.h"
#include "render/talk_view.h"
#include "render/atlas_screen.h"
#include "render/map_tiles.h"
#include "render/inventory_screen.h"
#include "render/world_text.h"

namespace {

template <typename T>
void Release(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

#define CHECK(hr, what)                                                \
    do {                                                               \
        if (FAILED(hr)) {                                              \
            fprintf(stderr, "%s failed: 0x%08lX\n", what, long(hr));   \
            return 1;                                                  \
        }                                                              \
    } while (0)

af::state::Snapshot MakeScenario(const std::string& name) {
    af::state::Snapshot s;
    s.showHud = true;
    auto& p = s.player;
    p.valid = true;
    for (size_t i = 0; i < p.max.size(); ++i) p.max[i] = 100;
    p.max[7] = 300;  // weight
    p.level = 23;
    p.xpFrac = 0.58f;
    float vit[] = {74, 66, 81, 58};
    for (int i = 0; i < 4; ++i) p.current[12 + i] = vit[i];
    // Hotbar: {slot, name, quantity, stack size, durability}; slot 1 is in hand.
    struct Item { int slot; const char* name; int qty, max; float dur; };
    for (Item it : {Item{0, "Sword", 1, 1, 0.82f}, Item{1, "Pistol", 1, 1, 0.34f}, Item{2, "Bow", 1, 1, 0.0f},
                    Item{3, "Arrow", 47, 100, -1}, Item{4, "Cooked meat", 12, 40, -1}, Item{6, "Water jar", 1, 1, 0.6f},
                    Item{8, "Torch", 1, 1, 0.95f}}) {
        auto& slot = p.hotbar[it.slot];
        slot.used = true;
        slot.name = it.name;
        slot.quantity = it.qty;
        slot.maxQuantity = it.max;
        slot.durability = it.dur;
    }
    p.hotbar[1].equipped = true;
    p.hotbar[0].wait = 3.2f, p.hotbar[0].waitTotal = 5, p.hotbar[0].wanted = true;  // can't be used yet
    p.hotbar[4].wait = 1.4f, p.hotbar[4].waitTotal = 5;
    // Buffs: {name, colour 0xAARRGGBB, remaining, duration, stacks}
    struct B { const char* name; uint32_t color; float rem, dur; int stacks; };
    for (B b : {B{"Well fed", 0xFF7EDB6Au, 1520, 1800, 1}, B{"Bleeding", 0xFFF04848u, 7, 30, 3},
                B{"Hydrated", 0xFF55A8F5u, -1, 0, 1}, B{"Shield", 0u, 42, 60, 1}}) {
        af::state::Buff buff;
        buff.name = b.name;
        buff.color = b.color;
        buff.remaining = b.rem;
        buff.duration = b.dur;
        buff.stacks = b.stacks;
        if (buff.name == "Well fed")
            buff.name = "Vitamin Equilibrium Boost", buff.remaining = -1,
            buff.about = "Your vitamins are balanced! You feel great, with gains in movement speed, damage, fortitude, HP regen, and XP.",
            buff.numbers = "Melee +10%  \xC2\xB7  Fortitude +30  \xC2\xB7  Speed +10%  \xC2\xB7  Stamina recovery +20%  \xC2\xB7  Damage taken -20%  \xC2\xB7  XP +20%";
        if (buff.name == "Bleeding") buff.about = "You're losing blood";
        p.buffs.push_back(buff);
    }
    if (name.ends_with("-effects")) {  // conditions locking part of health and stamina (survival)
        p.usable = {0.7f, 0.55f};
        p.current[0] = 62, p.current[1] = 48, p.current[4] = 18;
        p.buffs.insert(p.buffs.begin(), {nullptr, "Overeaten", 0xFFF2A33Au, -1, 0, 1, true});
        p.effects = {{0, "Overeaten", "Eat more and you'll pass out"}, {0, "Hungry", "Stamina tops out at 70%"}, {1, "Very low on vitamin B", "Health tops out 20% lower"},
                     {1, "High on vitamin D", "Health tops out 10% lower"}, {2, "Heatstroke", "Stamina tops out 15% lower, and you get thirsty"}};
    }
    // Item log, oldest first: {item, quantity, seconds left}
    struct N { const char* item; int qty; float rem; };
    double started = 1;
    for (N n : {N{"Blackberry", -1, 3.5f}, N{"Stone", 1, 5}, N{"Wood", 12, 6}, N{"Thatch", -3, 7}}) {
        af::state::ItemNotice in;
        in.item = n.item;
        in.quantity = n.qty;
        in.remaining = n.rem;
        in.started = started++;
        p.itemLog.push_back(in);
    }
    if (name == "notices") {  // the game's messages, as it words them; the cold one is left out
        p.itemLog.clear();
        double at = 100;
        for (const char* text : {"You're cold. You should find some warmth soon.", "Feared Mary the Wanderer has joined your crew!",
                                 "Level Up! You are now level 14", "Learned Skill: Advanced Tools", "Learned Skill: Handyman",
                                 "Learned Skill: Secrets of Building", "Your Ramshackle Sloop is under attack!"}) {
            af::state::HudNotice n;
            n.text = text;
            n.remaining = 10;
            n.started = at++;
            p.notices.push_back(n);
        }
    }
    if (name == "inventory" || name.starts_with("character") || name == "crafting" ||
        name.starts_with("station")) {
        s.hub.open = s.hub.ours = true;
        s.hub.active = 0;
        s.hub.skillPoints = 4;
        auto& inv = s.inventory;
        // Recipes: {name, category, type, seconds, can make, station, queued, {ingredient, need, have}...}
        using RT = af::state::ItemType;
        struct R {
            const char* name; const char* cat; RT type; float t; int make; bool station; int queued;
            std::vector<std::tuple<const char*, int, int>> ing;
        };
        std::vector<R> recipes = {
            {"Wooden Club", "Weapon", RT::Weapon, 6, 4, false, 2, {{"Wood", 8, 34}, {"Fiber", 4, 61}}},
            {"Stone Pick", "Tool", RT::Weapon, 8, 2, false, 0, {{"Wood", 1, 34}, {"Stone", 1, 2}, {"Thatch", 10, 26}}},
            {"Torch", "Tool", RT::Weapon, 4, 3, false, 0, {{"Stone", 1, 2}, {"Fiber", 3, 61}, {"Wood", 3, 34}}},
            {"Cloth Shirt", "Armour", RT::Equipment, 12, 1, false, 0, {{"Fiber", 40, 61}}},
            {"Cloth Pants", "Armour", RT::Equipment, 12, 0, false, 0, {{"Fiber", 50, 61}, {"Hide", 5, 0}}},
            {"Hide Boots", "Armour", RT::Equipment, 15, 0, false, 0, {{"Hide", 12, 0}, {"Fiber", 6, 61}}},
            {"Bandage", "Consumable", RT::Consumable, 3, 6, false, 0, {{"Fiber", 10, 61}}},
            {"Waterskin", "Consumable", RT::Consumable, 10, 0, false, 0, {{"Hide", 4, 0}, {"Fiber", 12, 61}}},
            {"Campfire", "Structure", RT::Structure, 5, 1, false, 0, {{"Thatch", 12, 26}, {"Flint", 1, 9}, {"Stone", 16, 2}}},
            {"Storage Box", "Structure", RT::Structure, 20, 0, false, 0, {{"Wood", 25, 34}, {"Thatch", 20, 26}, {"Fiber", 10, 61}}},
            {"Wooden Wall", "Structure", RT::Structure, 15, 1, false, 0, {{"Wood", 30, 34}, {"Thatch", 5, 26}}},
            {"Smithy", "Structure", RT::Structure, 30, 0, false, 0, {{"Stone", 50, 2}, {"Wood", 40, 34}, {"Hide", 20, 0}}},
            {"Iron Ingot", "Resource", RT::Resource, 20, 0, true, 0, {{"Metal", 2, 0}}},
            {"Pistol", "Weapon", RT::Weapon, 40, 0, true, 0, {{"Iron Ingot", 30, 0}, {"Wood", 6, 34}, {"Hide", 10, 0}}},
            {"Spyglass", "Tool", RT::Weapon, 10, 1, false, 0, {{"Wood", 5, 34}, {"Stone", 1, 2}, {"Fiber", 5, 61}}},
        };
        uint32_t rid = 500;
        for (const R& r : recipes) {
            af::state::Recipe rec;
            rec.id = {rid++, 7};
            rec.name = r.name;
            rec.category = r.cat;
            rec.type = r.type;
            rec.craftTime = r.t;
            rec.canMake = r.make;
            rec.needsStation = r.station;
            rec.queued = r.queued;
            rec.description = "A sample recipe for the preview, with a line of description that wraps.";
            for (auto [n, need, have] : r.ing) rec.ingredients.push_back({nullptr, n, need, have});
            inv.recipes.push_back(rec);
        }
        inv.craftQueue.push_back({{500, 7}, nullptr, "Wooden Club", 2, false, true, 0.62f});
        inv.craftQueue.push_back({{506, 7}, nullptr, "Bandage", 3});
        inv.craftQueue.push_back({{4, 7}, nullptr, "Bow", 1, true});
        inv.open = inv.ours = true;
        inv.maxItems = 300;
        s.showHud = false;
        using T = af::state::ItemType;
        using E = af::state::EquipSlot;
        // {name, category, type, slot, qty, max, weight, durability, spoil left, spoil time, quality, hotbar}
        struct I { const char* name; const char* cat; T type; E slot; int qty, max; float w, dur, spoil, spoilT; uint32_t q; int hot; };
        uint32_t id = 1;
        for (I i : {I{"Spear", "Weapon", T::Weapon, E::None, 1, 1, 3, 0.9f, -1, 0, 0, -1},  // off the hotbar, at the limit
                    I{"Sword", "Weapon", T::Weapon, E::None, 1, 1, 6, 0.82f, -1, 0, 0xFF5DA9F0u, 0},
                    I{"Pistol", "Weapon", T::Weapon, E::None, 1, 1, 4, 0.34f, -1, 0, 0, 1},
                    I{"Bow", "Weapon", T::Weapon, E::None, 1, 1, 2, 0.0f, -1, 0, 0, 2},
                    I{"Arrow", "Ammo", T::Ammo, E::None, 47, 100, 1.4f, -1, -1, 0, 0, 3},
                    I{"Cooked Meat", "Consumable", T::Consumable, E::None, 12, 40, 1.2f, -1, 312, 600, 0, 4},
                    I{"Berries", "Consumable", T::Consumable, E::None, 31, 100, 3.1f, -1, 41, 300, 0, -1},
                    I{"Water Jar", "Consumable", T::Consumable, E::None, 1, 1, 1, 0.6f, -1, 0, 0, 6},
                    I{"Wood", "Resource", T::Resource, E::None, 212, 300, 106, -1, -1, 0, 0, -1},
                    I{"Stone", "Resource", T::Resource, E::None, 87, 100, 43.5f, -1, -1, 0, 0, -1},
                    I{"Thatch", "Resource", T::Resource, E::None, 140, 200, 28, -1, -1, 0, 0, -1},
                    I{"Fiber", "Resource", T::Resource, E::None, 300, 300, 6, -1, -1, 0, 0, -1},
                    I{"Flint", "Resource", T::Resource, E::None, 22, 100, 2.2f, -1, -1, 0, 0, -1},
                    I{"Metal Ingot", "Resource", T::Resource, E::None, 9, 100, 9, -1, -1, 0, 0, -1},
                    I{"Hide", "Resource", T::Resource, E::None, 33, 200, 3.3f, -1, -1, 0, 0, -1},
                    I{"Torch", "Weapon", T::Weapon, E::None, 1, 1, 1, 0.95f, -1, 0, 0, 8},
                    I{"Wooden Foundation", "Structure", T::Structure, E::None, 4, 100, 16, -1, -1, 0, 0, -1},
                    I{"Bed", "Structure", T::Structure, E::None, 1, 1, 8, -1, -1, 0, 0, -1},
                    I{"Hide Boots", "Equipment", T::Equipment, E::Boots, 1, 1, 2, 0.7f, -1, 0, 0xFF6ED46Au, -1},
                    I{"Cloth Hat", "Equipment", T::Equipment, E::Hat, 1, 1, 1, 0.9f, -1, 0, 0, -1},
                    I{"Spyglass", "Tool", T::Consumable, E::None, 1, 1, 1, -1, -1, 0, 0, -1},
                    I{"Raw Meat", "Consumable", T::Consumable, E::None, 5, 40, 0.5f, -1, 18, 120, 0, -1},
                    I{"Sap", "Resource", T::Resource, E::None, 3, 100, 0.3f, -1, -1, 0, 0, -1}}) {
            af::state::InventoryItem it;
            it.id = {id++, 7};
            it.name = i.name;
            it.category = i.cat;
            if (i.type == T::Equipment) it.worn = {{"Armour", "+14", "", 1}, {"Cold protection", "+22", "", 1}, {"Heat protection", "-6", "", -1}, {"Fortitude", "+8", "", 0}};
            it.description = "A sample description, as the game writes it for the item: what it does and how to use it.";
            it.type = i.type;
            it.equipSlot = i.slot;
            it.quantity = i.qty;
            it.maxQuantity = i.max;
            it.weight = i.w;
            it.durability = i.dur;
            it.spoilLeft = i.spoil;
            it.spoilTime = i.spoilT;
            it.qualityColor = i.q;
            it.hotbarSlot = i.hot;
            it.inHand = i.hot == 1;
            it.canSlot = true;
            it.canUse = i.type == T::Consumable || i.type == T::Structure || i.type == T::Weapon;
            it.canEquip = i.type == T::Equipment;
            it.hotbarSlots = 0x3FF;
            using Rep = af::state::Repair;  // a damaged item in each state
            if (it.name == "Sword" || it.name == "Pistol") {
                it.repair = it.name == "Sword" ? Rep::Ready : Rep::Missing;
                it.repairNeeds = {{nullptr, "Metal Ingot", it.name == "Sword" ? 3 : 14, 9}, {nullptr, "Wood", 2, 212}};
            } else if (it.name == "Bow") it.repair = Rep::Queued;
            else if (it.name == "Water Jar") it.repair = Rep::Station;
            inv.items.push_back(it);
        }
        // Weapons at the hotbar limit: off the hotbar, they may only swap with one on it.
        uint16_t weaponSlots = 0;
        for (auto& it : inv.items)
            if (it.type == T::Weapon && it.hotbarSlot >= 0) weaponSlots |= uint16_t(1u << it.hotbarSlot);
        for (auto& it : inv.items)
            if (it.type == T::Weapon && it.hotbarSlot < 0) {
                it.hotbarSlots = weaponSlots;
                it.slotType = "Weapon";
            }
        // Levelling: {stat, points, gain}; the "percent" stats gain a fraction.
        for (auto [st, pts, gain] : {std::tuple{0, 6, 10.0f}, std::tuple{1, 4, 10.0f}, std::tuple{3, 0, 20.0f},
                                     std::tuple{4, 2, 10.0f}, std::tuple{5, 1, 10.0f}, std::tuple{7, 9, 10.0f},
                                     std::tuple{8, 3, 0.05f}, std::tuple{9, 0, 0.02f}, std::tuple{10, 1, 2.0f},
                                     std::tuple{11, 0, 0.1f}}) {
            inv.stats[st].shown = inv.stats[st].levelable = inv.stats[st].canLevel = st != 3 && st != 5 && st != 9 && st != 11;
            inv.stats[st].points = pts;
            inv.stats[st].gain = gain;
        }
        p.max[8] = 0.15f;  // melee +15%
        p.max[9] = 0;
        p.max[10] = 2;
        p.max[11] = 0.2f;
        p.current[6] = 18;
        p.levelUpsAvailable = 3;
        inv.xp = 1840;
        inv.xpNext = 2600;
        p.xpFrac = 0.62f;
        p.states |= uint64_t(1) << af::state::VitaminState(2, 1);  // vitamin C low
        for (auto [n, slot, q] : {std::tuple{"Cloth Shirt", E::Shirt, 0u}, std::tuple{"Hide Pants", E::Pants, 0xFFB57CF0u},
                                  std::tuple{"Wooden Shield", E::Shield, 0u}}) {
            af::state::InventoryItem it;
            it.worn = {{"Armour", "+14", "", 1}, {"Cold protection", "+7.5", "", 1}, {"Heat protection", "-6", "", -1}, {"Fortitude", "+8", "", 0}};
            it.id = {id++, 7};
            it.name = n;
            it.category = "Equipment";
            it.type = T::Equipment;
            it.equipSlot = slot;
            it.equipped = it.canEquip = true;
            it.durability = 0.55f;
            it.repair = af::state::Repair::Worn;
            it.weight = 2;
            it.qualityColor = q;
            inv.equipped.push_back(it);
        }
    }
    if (name.starts_with("station")) {  // a lit campfire; "station-out": without fuel; "station-smithy"
        const bool shop = name == "station-shop", smithy = shop || name.starts_with("station-smithy"), out = name == "station-out";
        auto& st = s.inventory.station;
        s.inventory.remote = st.open = true;
        st.name = shop ? "Shipyardsman" : smithy ? "Smithy" : "Campfire";
        st.shop = shop;
        st.usesFuel = st.canToggle = !smithy;
        st.active = !smithy && !out;
        st.fuelLeft = smithy || out ? 0.0f : 112.0f;
        st.maxItems = smithy ? 60 : 16;
        st.fuelName = "Wood";
        st.fuelItem = {9, 7};
        st.fuelCarried = 212;
        struct R {
            const char* name; float t; int make; bool automatic;
            std::vector<std::tuple<const char*, int, int, int>> ing;  // need, inside, carried
        };
        std::vector<R> list;
        if (shop) {
            list = {{"Dinghy", 0, 1, false, {{"Wood", 40, 0, 212}, {"Fiber", 45, 0, 300}}},
                    {"Raft", 0, 1, false, {{"Wood", 100, 0, 212}, {"Thatch", 60, 0, 140}}},
                    {"Ramshackle Sloop", 0, 0, false, {{"Wood", 250, 0, 212}, {"Fiber", 225, 0, 300}, {"Hide", 60, 0, 33}}}};
        } else if (smithy) {
            list = {{"Metal Pick", 12, 7, false, {{"Metal Ingot", 2, 6, 9}, {"Wood", 4, 3, 212}}},
                    {"Sword", 20, 1, false, {{"Metal Ingot", 14, 6, 9}, {"Wood", 2, 3, 212}, {"Hide", 4, 0, 33}}},
                    {"Cannon", 60, 0, false, {{"Metal Ingot", 240, 6, 9}, {"Wood", 80, 3, 212}}}};
            for (int i = 0; i < 14; ++i) list.push_back({"Smithy recipe with a long name", 8, i % 3, false, {{"Metal Ingot", 3, 6, 9}}});
        } else {
            list = {{"Cooked Meat", 20, 5, true, {{"Raw Meat", 1, 4, 5}}},
                    {"Cooked Fish", 15, 0, true, {{"Raw Fish", 1, 3, 0}}},
                    {"Cooked Prime Meat", 30, 2, true, {{"Prime Meat", 1, 0, 2}}}};
        }
        uint32_t id = 900;
        for (const R& r : list) {
            af::state::Recipe rec;
            rec.id = {id++, 7};
            rec.name = r.name;
            rec.craftTime = r.t;
            rec.canMake = r.make;
            rec.automatic = r.automatic;
            for (auto [n, need, have, carried] : r.ing) rec.ingredients.push_back({nullptr, n, need, have, carried});
            st.recipes.push_back(rec);
        }
        using Role = af::state::StationRole;
        for (auto& it : s.inventory.items)
            it.role = it.name == "Wood" && !smithy ? Role::Fuel
                      : it.name == "Raw Meat" || (smithy && (it.name == "Wood" || it.name == "Metal Ingot" || it.name == "Hide")) ? Role::Ingredient
                      : it.name == (smithy ? "Sword" : "Cooked Meat") ? Role::Product : Role::Other;
        struct I { const char* name; int qty; Role role; };
        for (I i : {I{"Wood", out ? 0 : 3, smithy ? Role::Ingredient : Role::Fuel},
                    I{smithy ? "Metal Ingot" : "Raw Meat", smithy ? 6 : 4, Role::Ingredient},
                    I{smithy ? "Nails" : "Cooked Meat", 2, Role::Product}}) {
            if (i.qty == 0) continue;
            af::state::InventoryItem it;
            it.id = {id++, 7};
            it.name = i.name;
            it.quantity = i.qty;
            it.maxQuantity = 100;
            it.role = i.role;
            st.items.push_back(it);
        }
        if (!out) st.queue.push_back({{900, 7}, nullptr, list[0].name, smithy ? 2 : 1, false, true, 0.4f});
        if (!out && !smithy) st.queue.push_back({{901, 7}, nullptr, list[1].name, 1, false, true, 0.7f});
        if (smithy) st.queue.push_back({{901, 7}, nullptr, "Sword", 1});
    }
    // Health, Stamina, Torpidity, Oxygen, Food, Water, Temperature, Weight
    auto set = [&](af::state::StatusState st) { p.states |= uint64_t(1) << int(st); };
    using SS = af::state::StatusState;
    if (name == "danger") {
        float v[] = {21, 14, 35, 48, 18, 9, 50, 306};
        for (int i = 0; i < 8; ++i) p.current[i] = v[i];
        set(SS::Cold);
        set(SS::Hypothermia);
        set(SS::CombatState);
        set(SS::Dehydration);
        set(SS::Injured);
        p.wetness = 0.64f;
        set(af::state::StatusState(af::state::VitaminState(1, 0)));  // B lowest
        set(af::state::StatusState(af::state::VitaminState(2, 1)));  // C low
        float dvit[] = {62, 4, 21, 80};
        for (int i = 0; i < 4; ++i) p.current[12 + i] = dvit[i];
    } else if (name == "hot") {
        float v[] = {66, 40, 0, 100, 55, 28, 50, 90};
        for (int i = 0; i < 8; ++i) p.current[i] = v[i];
        set(SS::Hot);
        set(SS::Hyperthermia);
        p.levelUpsAvailable = 2;
        p.xpFrac = 1.0f;
    } else if (name == "stamina") {  // just sprinted: only stamina has something to say
        float v[] = {100, 60, 0, 100, 90, 85, 50, 60};
        for (int i = 0; i < 8; ++i) p.current[i] = v[i];
    } else if (name == "sides") {  // middle empty, needs left and a status right
        float v[] = {100, 100, 0, 100, 30, 85, 50, 60};
        for (int i = 0; i < 8; ++i) p.current[i] = v[i];
        set(SS::Cold);
    } else if (name == "lefty") {  // middle empty, only needs
        float v[] = {100, 100, 0, 100, 30, 85, 50, 60};
        for (int i = 0; i < 8; ++i) p.current[i] = v[i];
    } else if (name == "crafting-hud" || name == "repair-hud") {  // full bars, a job running
        float v[] = {name == "repair-hud" ? 70.0f : 100.0f, 100, 0, 100, 90, 85, 50, 60};
        for (int i = 0; i < 8; ++i) p.current[i] = v[i];
        if (name == "repair-hud") {
            set(SS::Cold);
            p.craftQueue.push_back({{4, 7}, nullptr, "Bow", 1, true, true, 0.35f});
        } else {
            p.craftQueue.push_back({{500, 7}, nullptr, "Wooden Club", 2, false, true, 0.62f});
            p.craftQueue.push_back({{506, 7}, nullptr, "Bandage", 3});
        }
    } else if (name == "calm") {  // nothing to report: full bars, needs fine, no statuses
        float v[] = {100, 100, 0, 100, 90, 85, 50, 60};
        for (int i = 0; i < 8; ++i) p.current[i] = v[i];
    } else {
        set(SS::Cold);
        p.indoors = true;
        p.wetness = 0.21f;
        float v[] = {84, 62, 0, 100, 71, 44, 50, 118};
        for (int i = 0; i < 8; ++i) p.current[i] = v[i];
    }
    return s;
}

// An image file -> RGBA pixels.
HRESULT LoadPixels(IWICImagingFactory* wic, const wchar_t* file, std::vector<uint8_t>& px, UINT& w, UINT& h) {
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    HRESULT hr = wic->CreateDecoderFromFilename(file, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec);
    if (SUCCEEDED(hr)) hr = dec->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = wic->CreateFormatConverter(&conv);
    if (SUCCEEDED(hr))
        hr = conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr)) hr = conv->GetSize(&w, &h);
    if (FAILED(hr)) return hr;
    px.resize(size_t(w) * h * 4);
    return conv->CopyPixels(nullptr, w * 4, UINT(px.size()), px.data());
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: hud_preview <background.png> <out.png> [normal|danger]\n");
        return 2;
    }
    std::wstring scenarioW = argc > 3 ? argv[3] : L"normal";
    if (argc > 4 && std::wstring(argv[4]) == L"row") af::hud::SetLayout(af::hud::Layout::SingleRow);
    std::string scenario;
    for (wchar_t c : scenarioW) scenario += char(c);  // ASCII scenario names

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* wic = nullptr;
    CHECK(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)), "WIC");

    UINT w = 0, h = 0;
    std::vector<uint8_t> bg;
    CHECK(LoadPixels(wic, argv[1], bg, w, h), "background screenshot");

    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev,
                            nullptr, &ctx), "device");

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{bg.data(), w * 4, 0};
    ID3D11Texture2D* bgTex = nullptr;
    CHECK(dev->CreateTexture2D(&td, &init, &bgTex), "bg texture");
    ID3D11ShaderResourceView* bgSrv = nullptr;
    CHECK(dev->CreateShaderResourceView(bgTex, nullptr, &bgSrv), "bg srv");
    D3D11_TEXTURE2D_DESC pictureDesc = td;  // for icons, below

    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D* rt = nullptr;
    CHECK(dev->CreateTexture2D(&td, nullptr, &rt), "rt");
    ID3D11RenderTargetView* rtv = nullptr;
    CHECK(dev->CreateRenderTargetView(rt, nullptr, &rtv), "rtv");
    td.BindFlags = 0;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging = nullptr;
    CHECK(dev->CreateTexture2D(&td, nullptr, &staging), "staging");

    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(float(w), float(h));
    io.DeltaTime = 1.0f / 60;
    ImGui_ImplDX11_Init(dev, ctx);
    af::fonts::Build(GetModuleHandleW(nullptr), std::clamp(h / 1080.0f, 0.75f, 3.0f), 1.3f);  // hud:size default

    af::state::Snapshot snap = MakeScenario(scenario);
    std::map<const void*, std::string> icons;  // pictures to load: key, file
    auto loadIcons = [&] {
        for (auto& [key, file] : icons) {
            std::vector<uint8_t> px;
            UINT iw = 0, ih = 0;
            if (FAILED(LoadPixels(wic, std::wstring(file.begin(), file.end()).c_str(), px, iw, ih))) continue;
            pictureDesc.Width = iw;
            pictureDesc.Height = ih;
            D3D11_SUBRESOURCE_DATA data{px.data(), iw * 4, 0};
            ID3D11Texture2D* tex = nullptr;
            ID3D11ShaderResourceView* srv = nullptr;
            if (SUCCEEDED(dev->CreateTexture2D(&pictureDesc, &data, &tex)) && SUCCEEDED(dev->CreateShaderResourceView(tex, nullptr, &srv)))
                af::preview::SetPicture(key, reinterpret_cast<ImTextureID>(srv));
        }
    };
    if (scenario.starts_with("storage")) {
        af::preview::LoadStorage(scenario, snap, icons);
        loadIcons();
    }
    if (scenario.starts_with("crew") || scenario.starts_with("cow")) {
        af::preview::LoadCrew(scenario, snap, icons);
        loadIcons();
    }
    if (scenario.starts_with("ship")) {
        af::preview::LoadShip(scenario, snap, icons);
        loadIcons();
    }
    if (scenario.starts_with("skills")) {  // "skills", "skills:<skill>", "skills?<search>"
        af::preview::LoadSkills(snap.skills, icons);
        snap.hub.open = snap.hub.ours = true;
        snap.hub.active = int(af::state::HubTab::Skills);
        snap.hub.skillPoints = snap.skills.points;
        loadIcons();
        if (scenario[std::min<size_t>(6, scenario.size() - 1)] == '?') af::skills_screen::Search(scenario.c_str() + 7);
        if (scenario.size() > 7 && scenario[6] == ':')
            for (const auto& k : *snap.skills.list)
                if (k.name == scenario.substr(7)) af::skills_screen::Select(k.cls);
    }
    if (scenario.starts_with("character")) af::inventory_screen::ShowCharacter();
    if (scenario == "character-nopoints") {  // as the game reports it: CanLevelUp is false for all
        snap.player.levelUpsAvailable = 0;
        for (auto& st : snap.inventory.stats) st.canLevel = false;
    }
    if (scenario == "crafting") af::inventory_screen::ShowCrafting();
    if (scenario == "storage-creature-items") af::inventory_screen::ShowCreatureItems();
    if (scenario == "station-bag" || scenario == "station-smithy-bag") af::inventory_screen::ShowStationInventory();
    if (scenario.starts_with("atlas")) {  // with any of: logbook, course, marker, crowd; world, far, near; "?<search>" at the end
        af::map_tiles::Init(dev);
        CHECK(af::preview::LoadAtlas(scenario, snap) ? S_OK : E_FAIL, "the game's world map");
        snap.hub.open = snap.hub.ours = true;
        snap.hub.active = int(af::state::HubTab::Atlas);
    }
    if (scenario.starts_with("start")) {  // with any of: rules, changed, mods, host, delete, blackwood, new, many, plain, updating, failed, loading; "#<category>"; "?<search>" at the end
        af::map_tiles::Init(dev);
        CHECK(af::preview::LoadStart(scenario, snap) ? S_OK : E_FAIL, "the game's world map");
    }
    if (scenario.starts_with("options")) af::preview::LoadOptions(scenario, snap);
    af::talk::View talkView;  // "talk", "talk-listening", "talk-typing"
    if (scenario.starts_with("talk")) {
        const double now = af::talk::Now();
        talkView.lines = {{"", "Mary, come with me. And what do you make of that island?", now},
                          {"Feared Mary the Wanderer", "Aye, Captain, right behind you. Island like that, I'd keep the powder dry: last time I went ashore on one we came back three short, and the cook was one of them.", now},
                          {"Bawdy Joe Nine Fingers", "Best cook we ever had, too.", now}};
        if (scenario == "talk-listening") talkView.phase = af::talk::Phase::Listening, talkView.level = 0.7f;
        if (scenario == "talk-thinking") talkView.phase = af::talk::Phase::Thinking, talkView.lines.resize(1);
        if (scenario == "talk-problem") talkView.problem = "ElevenLabs: the key isn't accepted (401)", talkView.problemAt = now, talkView.lines.resize(1);
        if (scenario == "talk-typing") af::talk_view::Preview("Joe, open the sails");
    }
    // Start from full values so the bars animate down like real damage, then settle.
    af::state::Snapshot start = snap;
    for (size_t i = 0; i < 2; ++i) start.player.current[i] = start.player.max[i];

    // 2.5 s: fade-in done, damage trail mid-drain. "idle" runs 8 s, so full bars have folded away.
    const int kFrames = scenario == "idle" || scenario == "calm" || scenario == "stamina" || scenario == "sides" || scenario == "lefty" ? 480 : 150;
    float mouseX = argc > 5 ? float(_wtof(argv[4])) : -FLT_MAX, mouseY = argc > 5 ? float(_wtof(argv[5])) : -FLT_MAX;
    // Optional drag: press at the mouse position on frame 60, move to <x2> <y2> over 30
    // frames, release on frame 100 (to test drag and drop; actions are printed).
    // Or "right" in their place: a right click, to see the context menu. Or "click", "double",
    // or "wheel" (also after a drag's numbers): four notches up, before the drag.
    // "click <x2> <y2>": a click, then another one there, where the mouse stays.
    const bool second = argc == 9 && std::wstring(argv[6]) == L"click";
    const float nextX = second ? float(_wtof(argv[7])) : 0, nextY = second ? float(_wtof(argv[8])) : 0;
    bool drag = argc > 7 && !second, right = argc == 7 && std::wstring(argv[6]) == L"right";
    bool twice = argc == 7 && std::wstring(argv[6]) == L"double", click = twice || second || (argc == 7 && std::wstring(argv[6]) == L"click");
    const bool wheel = (argc == 7 || argc == 9) && std::wstring(argv[argc - 1]) == L"wheel";
    float dragX = drag ? float(_wtof(argv[6])) : 0, dragY = drag ? float(_wtof(argv[7])) : 0;
    for (int i = 0; i < kFrames; ++i) {
        float t = drag ? std::clamp((i - 65) / 30.0f, 0.0f, 1.0f) : 0.0f;
        io.AddMousePosEvent(mouseX + (dragX - mouseX) * t, mouseY + (dragY - mouseY) * t);
        if (second && i > 70) io.AddMousePosEvent(nextX, nextY);
        if (second && (i == 100 || i == 102)) io.AddMouseButtonEvent(0, i == 100);
        if (right && (i == 60 || i == 62)) io.AddMouseButtonEvent(1, i == 60);
        if (click && (i == 60 || i == 62)) io.AddMouseButtonEvent(0, i == 60);
        if (wheel && i >= 40 && i < 44) io.AddMouseWheelEvent(0, 1);
        if (twice && (i == 64 || i == 66)) io.AddMouseButtonEvent(0, i == 64);
        if (drag && i == 60) io.AddMouseButtonEvent(0, true);
        if (drag && i == 100) io.AddMouseButtonEvent(0, false);
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        ImGui::GetBackgroundDrawList()->AddImage(reinterpret_cast<ImTextureID>(bgSrv), ImVec2(0, 0), io.DisplaySize);
        af::world_text::Draw();
        af::hud::Draw(i < 30 ? start : snap);
        af::inventory_screen::Draw(snap);
        af::skills_screen::Draw(snap);
        af::preview::ApplyLearned(snap.skills);
        af::atlas_screen::Draw(snap);
        af::preview::ApplyMarkers(snap.atlas);
        af::start_screen::Draw(snap);
        if (!scenario.ends_with("loading") || i < 10 || i > kFrames - 10) ++snap.tick;  // the game stands still
        af::preview::ApplyStart(snap.start);
        af::options_screen::Draw(snap);
        af::preview::ApplyOptions(snap.options);
        if (scenario.starts_with("crew") || scenario.starts_with("cow")) af::preview::DrawCrew(scenario);
        af::hub_bar::Draw(snap);
        if (scenario.starts_with("talk")) af::talk_view::Draw(talkView);
        ImGui::Render();
        const float clear[4] = {0, 0, 0, 1};
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->ClearRenderTargetView(rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        af::map_tiles::EndFrame();
        for (int wait = 0; i == kFrames - 10 && af::map_tiles::Loading() && wait < 1000; ++wait) {  // the map's pictures
            Sleep(10);
            af::map_tiles::EndFrame();
        }
    }

    ctx->CopyResource(staging, rt);
    D3D11_MAPPED_SUBRESOURCE map;
    CHECK(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map), "map");

    IWICStream* stream = nullptr;
    CHECK(wic->CreateStream(&stream), "stream");
    CHECK(stream->InitializeFromFilename(argv[2], GENERIC_WRITE), "open out");
    IWICBitmapEncoder* enc = nullptr;
    CHECK(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc), "encoder");
    CHECK(enc->Initialize(stream, WICBitmapEncoderNoCache), "enc init");
    IWICBitmapFrameEncode* out = nullptr;
    CHECK(enc->CreateNewFrame(&out, nullptr), "enc frame");
    CHECK(out->Initialize(nullptr), "frame init");
    CHECK(out->SetSize(w, h), "size");
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppRGBA;
    CHECK(out->SetPixelFormat(&fmt), "format");
    // The PNG encoder may substitute BGRA for RGBA; swap channels to match what it picked.
    std::vector<uint8_t> px(size_t(map.RowPitch) * h);
    memcpy(px.data(), map.pData, px.size());
    if (fmt != GUID_WICPixelFormat32bppRGBA)
        for (UINT y = 0; y < h; ++y)
            for (UINT x = 0; x < w; ++x) std::swap(px[y * map.RowPitch + x * 4], px[y * map.RowPitch + x * 4 + 2]);
    CHECK(out->WritePixels(h, map.RowPitch, UINT(px.size()), px.data()), "write");
    CHECK(out->Commit(), "commit");
    CHECK(enc->Commit(), "enc commit");
    ctx->Unmap(staging, 0);

    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
    printf("wrote %ls (%ux%u, %s)\n", argv[2], w, h, scenario.c_str());
    return 0;
}
