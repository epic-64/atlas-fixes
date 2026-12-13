#include "storage_sample.h"

#include <windows.h>

#include <filesystem>
#include <vector>

namespace af::preview {
namespace {

using T = state::ItemType;
struct Row {
    const char *name, *icon;
    T type;
    float weight;                // of one
    std::vector<int> bag, box;  // stacks
    float durability;
    int hotbar;
};
const Row kRows[] = {
    {"Oak", "Oak_Icon", T::Resource, 0.3f, {212}, {400, 186}, -1.0f, -1},
    {"Pine", "Pine_Icon", T::Resource, 0.3f, {}, {264}, -1.0f, -1},
    {"Granite", "Granite_Icon", T::Resource, 0.5f, {87}, {400, 52}, -1.0f, -1},
    {"Limestone", "Limestone_Icon", T::Resource, 0.5f, {}, {118}, -1.0f, -1},
    {"Reeds", "Reed_Icon", T::Resource, 0.1f, {140}, {310}, -1.0f, -1},
    {"Hemp", "Hemp_Icon", T::Resource, 0.08f, {300}, {455}, -1.0f, -1},
    {"Cotton", "Cotton_Icon", T::Resource, 0.08f, {}, {96}, -1.0f, -1},
    {"Leather", "Leather_Icon", T::Resource, 0.2f, {33}, {148}, -1.0f, -1},
    {"Fur", "Fur_Icon", T::Resource, 0.2f, {}, {27}, -1.0f, -1},
    {"Basalt", "Basalt_Icon", T::Resource, 0.12f, {22}, {90}, -1.0f, -1},
    {"Iron", "Iron_Icon", T::Resource, 0.5f, {64}, {210}, -1.0f, -1},
    {"Iron Ingot", "Item_IronIngot_Icon", T::Resource, 1.5f, {}, {72}, -1.0f, -1},
    {"Copper Ingot", "Item_CopperIngot_Icon", T::Resource, 1.5f, {}, {18}, -1.0f, -1},
    {"Nitre", "Nitre_Icon", T::Resource, 0.2f, {45}, {160}, -1.0f, -1},
    {"Sulfur", "Sulfur_Icon", T::Resource, 0.2f, {18}, {}, -1.0f, -1},
    {"Resin", "Resin_Icon", T::Resource, 0.2f, {}, {41}, -1.0f, -1},
    {"Organic Paste", "Item_OrganicPaste_Icon", T::Resource, 0.1f, {}, {60}, -1.0f, -1},
    {"Gunpowder", "Item_GunPowder_Icon", T::Resource, 0.15f, {}, {120}, -1.0f, -1},
    {"Cooked Meat", "Item_CookedMeat_Icon", T::Consumable, 0.1f, {12}, {30}, -1.0f, -1},
    {"Salted Meat", "Item_SaltedMeat_Icon", T::Consumable, 0.1f, {}, {24}, -1.0f, -1},
    {"Blackberry", "Blackberry_Icon", T::Consumable, 0.1f, {31}, {}, -1.0f, -1},
    {"Preserving Salt", "Item_PreservingSalt_Icon", T::Consumable, 0.1f, {}, {55}, -1.0f, -1},
    {"Waterskin", "Item_WaterskinFull_Icon", T::Consumable, 0.3f, {1}, {}, 0.8f, 6},
    {"Sword", "Item_Sword_Icon", T::Weapon, 10.0f, {1}, {}, 0.82f, 0},
    {"Flintlock", "Item_Pistol_Icon", T::Weapon, 2.5f, {1}, {1}, 0.55f, 1},
    {"Metal Pick", "Item_ForgedPick_Icon", T::Weapon, 2.0f, {1}, {1}, 0.4f, 2},
    {"Metal Hatchet", "HUD_MetalAxe_Colorize_d", T::Weapon, 2.0f, {1}, {}, 0.65f, 3},
    {"Spyglass", "Item_Spyglass_Icon", T::Weapon, 1.0f, {1}, {}, 0.9f, 4},
    {"Bow", "Item_Bow_Icon", T::Weapon, 10.0f, {}, {1}, 0.7f, -1},
    {"Crossbow", "Item_Crossbow_Icon", T::Weapon, 10.0f, {}, {1}, 0.35f, -1},
    {"Simple Bullet", "Item_Ammo1_Icon", T::Weapon, 0.05f, {47}, {100}, -1.0f, -1},
    {"Stone Arrow", "Item_Arrow_Icon", T::Weapon, 0.1f, {}, {60}, -1.0f, -1},
    {"Medium Cannon Ball", "Item_CannonBall_Icon", T::Weapon, 3.0f, {}, {24}, -1.0f, -1},
    {"Hide Shirt", "Item_MediumShirt_Icon", T::Equipment, 7.0f, {}, {1}, 0.5f, -1},
    {"Hide Pants", "Item_MediumPants_Icon", T::Equipment, 9.0f, {}, {1}, 0.6f, -1},
    {"Plate Helmet", "Item_HeavyArmorHelmet_Icon", T::Equipment, 6.0f, {}, {1}, 0.95f, -1},
    {"Wooden Shield", "Item_WoodenShield_Icon", T::Equipment, 15.0f, {1}, {}, 0.3f, -1},
    {"Gold Coin", "Item_GoldCoin_Icon", T::Resource, 0.01f, {340}, {1850}, -1.0f, -1},
    {"Ruby", "Ruby_Icon", T::Resource, 0.25f, {3}, {11}, -1.0f, -1},
    {"Emerald", "Emerald_Icon", T::Resource, 0.25f, {}, {6}, -1.0f, -1},
    {"Wood Wall", "Item_WoodWall_Icon", T::Structure, 4.0f, {6}, {14}, -1.0f, -1},
    {"Wood Door", "Item_WoodDoor_Icon", T::Structure, 8.0f, {}, {2}, -1.0f, -1},
};

}  // namespace

void LoadStorage(const std::string& scenario, state::Snapshot& out, std::map<const void*, std::string>& icons) {
    std::string folder;
    char path[MAX_PATH];
    if (DWORD n = GetEnvironmentVariableA("ATLAS_ICONS", path, MAX_PATH); n > 0 && n < MAX_PATH) folder = path;
    uintptr_t nextKey = 0x100000;  // stand-ins for object addresses
    auto icon = [&](const std::string& name) -> const void* {
        const std::string file = folder + "/" + name + ".png";
        if (folder.empty() || !std::filesystem::exists(file)) return nullptr;
        const void* key = reinterpret_cast<const void*>(nextKey += 16);
        icons[key] = file;
        return key;
    };

    state::Inventory& inv = out.inventory;
    state::Storage& box = inv.storage;
    out.hub.open = out.hub.ours = true;
    out.hub.active = int(state::HubTab::Inventory);
    inv = {};
    inv.open = inv.ours = inv.remote = box.open = true;
    inv.maxItems = 300;
    box.key = &box;
    box.name = "Large Storage Box";
    box.icon = icon("Item_StorageBoxLarge_Icon");
    box.maxItems = scenario == "storage-full" ? 100 : 60;
    uint32_t id = 1;
    float weight = 26;  // worn
    for (const Row& row : kRows) {
        state::InventoryItem it;
        it.icon = icon(row.icon);
        it.cls = &row;
        it.name = row.name;
        it.type = row.type;
        it.durability = row.durability;
        it.maxQuantity = row.durability < 0 ? 1000 : 1;
        if (it.name == "Blackberry") it.spoilLeft = 420, it.spoilTime = 1200;
        if (it.name == "Wooden Shield") it.accepted = false;
        for (int n : row.bag) {
            it.id = {id++, 7};
            it.quantity = n;
            it.weight = row.weight * float(n);
            it.hotbarSlot = row.hotbar;
            it.canSlot = true;
            it.hotbarSlots = 0x3FF;
            inv.items.push_back(it);
            weight += it.weight;
        }
        it.hotbarSlot = -1;
        if (scenario == "storage-empty") continue;
        for (int copy = 0; copy < (scenario == "storage-full" ? 3 : 1); ++copy)
            for (int n : row.box) {
                it.id = {id++, 7};
                it.quantity = n;
                it.weight = row.weight * float(n);
                if (int(box.items.size()) < box.maxItems) box.items.push_back(it);
            }
    }
    out.showHud = false;
    out.player.current[7] = weight;
    out.player.max[7] = 300;
}

}  // namespace af::preview
