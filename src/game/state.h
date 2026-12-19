#pragma once

// Game-state snapshot. The game thread fills it every tick (Update); the render thread
// reads a copy (Get). Render code never touches game objects directly.

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace af::state {

// EPrimalCharacterStatusValue::Type from the PDB, in order.
inline constexpr std::array<const char*, 17> kStatusNames = {
    "Health",      "Stamina",         "Torpidity",      "Oxygen",
    "Food",        "Water",           "Temperature",    "Weight",
    "Melee",       "Speed",           "Fortitude",      "Crafting speed",
    "Vitamin A",   "Vitamin B",       "Vitamin C",      "Vitamin D",
    "Stamina recovery"};

// EPrimalCharacterStatusState::Type from the PDB (subset we use).
enum class StatusState : int {
    Starvation = 2, Dehydration = 3, Suffocation = 4, Encumbered = 5,
    Hypothermia = 6, Hyperthermia = 7, Injured = 8, Cold = 11, Hot = 12,
    Overeat = 30,
    Exhausted = 31, LowStamina = 32, CombatState = 33, Overdrink = 36,
    Count = 39,
};

// Vitamin states: VitaminALowest = 14, then Low, High, Highest; B, C, D follow in blocks of 4.
inline int VitaminState(int vitamin /*0..3*/, int level /*0 lowest, 1 low, 2 high, 3 highest*/) {
    return 14 + vitamin * 4 + level;
}

// One hotbar slot. `icon` is a UTexture2D*: an opaque handle for the render thread, which
// turns it into a GPU view (render/game_textures); never dereference it elsewhere.
struct HotbarSlot {
    bool used = false;
    bool equipped = false;      // the item in hand
    const void* icon = nullptr;
    std::string name;
    int quantity = 0;
    int maxQuantity = 0;        // stack size; quantities show only when it's above 1
    float durability = -1;      // 0..1, or -1 if the item has none
    float wait = 0;             // seconds until it can be used, 0 = ready
    float waitTotal = 0;        // what that wait began with
    bool wanted = false;        // its key was pressed meanwhile: taken in hand when ready
};
inline constexpr int kHotbarSlots = 10;

// An active buff or debuff shown on the HUD (the game's own filter: it has an icon and
// isn't hidden from the HUD). Buffs with the same name and icon are merged into stacks.
struct Buff {
    const void* icon = nullptr;  // UTexture2D*, as in HotbarSlot
    std::string name;
    uint32_t color = 0;          // FColor packed as 0xAARRGGBB; 0 = none
    float remaining = -1;        // seconds left, or -1 if untimed / timer hidden
    float duration = 0;          // total seconds, if known (for the sweep)
    int stacks = 1;
    bool condition = false;      // not one of the game's buffs but a state it's in, also in Player::effects
    std::string about;           // the game's description, or empty
    std::string numbers;         // what it changes: "Speed +10%  \xC2\xB7  ..."; or empty
};

// An entry of the game's item log ("ADDED: 1x Stone"), newest last.
struct ItemNotice {
    const void* icon = nullptr;  // UTexture2D*, as in HotbarSlot
    std::string item;
    int quantity = 0;            // negative for items removed
    int type = 0;                // FHUDNotification::ItemMsgType (meaning still being learned)
    uint32_t color = 0;          // 0xAARRGGBB, the colour the game gives the verb
    float remaining = 0;         // seconds until the game drops it
    double started = 0;          // game's StartedTime: identifies the entry across ticks
};

// A message of the game's own (AShooterHUD::HUDNotifications: "Learned Skill: Handyman",
// "You're cold. ..."), which our HUD draws in place of the game's big texts. Newest last.
struct HudNotice {
    const void* icon = nullptr;  // UTexture2D*, as in HotbarSlot; may be none
    std::string text;
    uint32_t color = 0;          // 0xAARRGGBB, as the game would draw it
    float remaining = 0;         // seconds until the game drops it
    double started = 0;          // game's StartedTime: identifies the entry across ticks
};

// FItemNetID: identifies an item in its inventory, and is what the game's item calls take.
struct ItemId {
    uint32_t id1 = 0, id2 = 0;
    bool operator==(const ItemId&) const = default;
    bool Valid() const { return id1 || id2; }
};

// What the inventory is crafting, in queue order; the first one is in progress.
struct CraftJob {
    ItemId id;
    const void* icon = nullptr;
    std::string name;
    int count = 0;
    bool repair = false;  // repairing the item `id`, not making one
    bool running = false;  // being made now, not waiting; a campfire cooks several things at once
    float progress = 0;  // 0..1, of the one being made
};

struct Player {
    bool valid = false;
    std::string pawnClass;
    std::array<float, kStatusNames.size()> current{};
    std::array<float, kStatusNames.size()> max{};
    uint64_t states = 0;  // bit i = UPrimalCharacterStatusComponent::IsInStatusState(i)

    int level = 0;          // APrimalCharacter::GetCharacterLevel
    float xpFrac = 0;       // progress to the next level, 0..1 (1 at max level)
    int levelUpsAvailable = 0;
    float wetness = 0;      // AShooterCharacter::Wetness, 0..1
    bool indoors = false;   // AShooterCharacter::bIsIndoors

    std::array<HotbarSlot, kHotbarSlots> hotbar{};
    std::vector<Buff> buffs;
    // What conditions leave of health's and stamina's maximum (survival), and what they do.
    std::array<float, 2> usable{1, 1};
    struct Effect {
        int kind = 0;  // survival::Effect::Kind
        std::string name, what;
    };
    std::vector<Effect> effects;
    std::vector<ItemNotice> itemLog;
    std::vector<HudNotice> notices;
    std::vector<CraftJob> craftQueue;  // the player's own inventory

    bool In(StatusState s) const { return (states >> int(s)) & 1; }
    bool In(int state) const { return (states >> state) & 1; }
};

// EPrimalItemType::Type and EPrimalEquipmentType::Type.
enum class ItemType : int { Consumable, Equipment, Weapon, Ammo, Structure, Resource, Skin, Attachment, Artifact, Count };
enum class EquipSlot : int { Hat, Shirt, Pants, Boots, Gloves, Saddle, Trophy, Costume, Shield, Fuel, None };

// One ingredient of a recipe.
struct Ingredient {
    const void* icon = nullptr;  // UTexture2D*, as in HotbarSlot
    std::string name;
    int need = 0;  // for one craft
    int have = 0;  // in the inventory (any accepted type); at a station, what's inside it
    int carried = 0;  // at a station: what the player carries
};

// What using (eating, drinking) an item does: a stat it changes, or a buff it gives.
struct ItemEffect {
    std::string what;    // "Vitamin C", "Food"; a buff's name
    std::string amount;  // "+20", "+5% of max", "+30 over 60 s"; a buff's duration, or empty
    std::string about;   // a buff's description, or empty
    int good = 1;        // 1 good, -1 bad, 0 neither
};

// Whether an item can be repaired right now, or why not.
enum class Repair : int {
    No,       // whole, or not repairable at all
    Ready,
    Missing,  // not enough resources
    Worn,     // the game only repairs carried items
    Station,  // only at a crafting station
    Queued,   // being repaired, or waiting for it
};

// What an item is to the open crafting station. Fuel that's also an ingredient counts as fuel,
// and a product that goes into another recipe there as an ingredient.
enum class StationRole : int { Fuel, Ingredient, Product, Other, Count };

// An item in the player's own inventory (or worn), for the inventory screen.
struct InventoryItem {
    ItemId id;
    const void* icon = nullptr;  // UTexture2D*, as in HotbarSlot
    std::string name;
    std::string category;        // the game's own type line, e.g. "Consumable"
    std::string description;
    ItemType type = ItemType::Consumable;
    EquipSlot equipSlot = EquipSlot::None;
    int quantity = 1;
    int maxQuantity = 1;
    float weight = 0;            // the whole stack
    float durability = -1;       // 0..1, or -1 if the item has none
    float spoilLeft = -1;        // seconds until the next one spoils, or -1 if it doesn't
    float spoilTime = 0;         // seconds one takes to spoil, for the bar
    uint32_t qualityColor = 0;   // 0xAARRGGBB, 0 = none (plain items)
    int hotbarSlot = -1;         // 0..9 if it's on the hotbar
    bool equipped = false;       // worn (in the equipment slots)
    bool inHand = false;         // the weapon being held
    bool canEquip = false;
    bool canUse = false;         // usable from the inventory (eat, drink, place...)
    bool canSlot = false;        // can go on the hotbar
    // The hotbar slots it may go on now (bit i = slot i). Some kinds (weapons) are limited
    // in number: at the limit, only onto a slot that holds one of its kind (a swap).
    uint16_t hotbarSlots = 0;
    std::string slotType;        // that kind, if limited ("Weapon"...), for saying why not
    bool blueprint = false;
    Repair repair = Repair::No;
    std::vector<Ingredient> repairNeeds;  // for a full repair; only when Ready or Missing
    StationRole role = StationRole::Other;  // only while a station is open
    bool fixed = false;          // belongs to the open station, as a shipyard's own recipes do: not for taking
    const void* cls = nullptr;   // its UClass: the same for every stack of a kind
    bool accepted = true;        // the open storage box would take it now
    std::vector<ItemEffect> effects;  // of using it, for food, drink and medicine
    std::vector<ItemEffect> worn;     // of wearing it: armour, protection from cold and heat, fortitude...
};

// A recipe the player has learned (an engram in their inventory), for the crafting tab.
struct Recipe {
    ItemId id;                   // the engram item: what ServerCraftItem takes
    const void* icon = nullptr;  // UTexture2D*, as in HotbarSlot
    std::string name;
    std::string category;
    std::string description;
    ItemType type = ItemType::Consumable;
    float craftTime = 0;         // seconds for one
    int canMake = 0;             // crafts the inventory's resources allow (the game's count)
    bool needsStation = false;   // can't be crafted in the player's own inventory
    int queued = 0;              // in the craft queue
    std::vector<ItemEffect> worn;  // as InventoryItem::worn, of one made at plain quality
    bool automatic = false;      // the station makes it by itself once the ingredients are in
    std::vector<Ingredient> ingredients;
};

// The game's hub: the full-screen menu with the Inventory / Skills / ... tabs.
enum class HubTab : int { Inventory, Skills, Company, TameGroups, Discoveries, Tutorials, Atlas, Count };
struct Hub {
    bool open = false;  // the hub is up
    bool ours = false;  // ... and our tab bar replaces the game's
    int active = -1;    // HubTab
    int skillPoints = 0;  // unspent (the Skills tab shows them)
};

// The skill trees (the game's word is engrams). All of them, one tree per discipline.
struct SkillItem {
    std::string name;
    const void* icon = nullptr;  // UTexture2D*
};
struct Skill {
    const void* cls = nullptr;  // its UClass, which identifies it
    std::string name, description;
    const void* icon = nullptr;
    int discipline = 0;        // index into Skills::disciplines
    int cost = 0;              // points
    int level = 0;             // character level it needs
    bool manual = false;       // can be bought with points (quest skills can't)
    bool learned = false;
    bool available = false;    // everything but the points is there to learn it now
    std::vector<int> needs;    // skills it requires (indices into the list), all of them
    std::vector<int> opens;    // disciplines learning it opens
    std::vector<SkillItem> items;  // what it lets you craft
};
struct Discipline {
    std::string name;
    const void* icon = nullptr;
    bool shown = false;  // false for the game's hidden, unfinished ones
    bool open = false;   // its skills can be learned
};
struct Skills {
    bool open = false;  // the game's skill page is up
    bool ours = false;  // ... and our screen replaces it
    int points = 0;     // unspent
    std::vector<Discipline> disciplines;
    std::shared_ptr<const std::vector<Skill>> list;  // replaced whenever something changes
};

// What levelling up a stat looks like (for the character screen).
struct StatLevel {
    bool shown = false;     // the game shows this stat for players (not hidden or unused)
    bool levelable = false; // players can ever put points into it (CanLevelUpValue)
    bool canLevel = false;  // a point can go into it right now (CanLevelUp: has points, not at its cap)
    int points = 0;         // points spent on it
    float gain = 0;         // what the next point adds to its max
};

// A crafting station (campfire, smithy...) whose inventory is open.
struct Station {
    bool open = false;
    const void* key = nullptr;  // tells stations apart
    std::string name;
    bool usesFuel = false;
    bool canToggle = false;   // it can be lit and put out (or switched on and off)
    bool active = false;      // it's lit
    bool shop = false;        // paid from the player's inventory, where what's made goes too; nothing is kept inside
    float fuelLeft = 0;       // seconds the fuel inside lasts
    std::string fuelName;     // a fuel the player carries, "" if none
    ItemId fuelItem;
    int fuelCarried = 0;      // in that stack
    std::vector<InventoryItem> items;
    int maxItems = 0;
    std::vector<Recipe> recipes;  // canMake counts what's inside and what's carried
    std::vector<CraftJob> queue;
};

// A storage box (or any container that neither burns fuel nor makes anything) that's open.
struct Storage {
    bool open = false;
    const void* key = nullptr;   // tells boxes apart
    const void* icon = nullptr;  // UTexture2D*, of the item it was placed from
    std::string name;
    std::vector<InventoryItem> items;
    int maxItems = 0;  // slots, 0 if unlimited
};

// One of the player's ships, opened from its own menu.
struct ShipUpgrade {
    int stat = 0;                // EPrimalCharacterStatusValue, what a point goes into
    const void* icon = nullptr;  // UTexture2D*, the game's
    std::string name, value;     // in the game's words: "Additional weight", "110%"
    std::string gain;            // what the next point adds, "" if unknown
    bool canLevel = false;       // a point can go into it right now
};
struct ShipBox {  // a chest on board
    const void* icon = nullptr;  // UTexture2D*, of the item it was placed from
    std::string name;
    int items = 0, maxItems = 0;  // stacks inside, and slots (0 if unlimited)
    bool inReach = false;         // the game lets the player open it from where they stand
};
struct Ship {
    bool open = false;
    const void* key = nullptr;  // tells ships apart
    std::string name, condition;  // "Anchored"...
    float quality = 1;
    int level = 0, points = 0;  // points to spend
    float xp = 0, xpNext = 0;   // xpNext 0: no further level
    int levelPrice = 0;         // gold the next level can be bought for, 0 if it can't
    bool canPay = false;
    float cargo = 0, cargoMax = 0;  // weight
    int crew = 0, crewMax = 0;
    int planks = 0, plankPlaces = 0, planksDamaged = 0;
    int sails = 0, sailsDamaged = 0;
    float plankHealth = 1, sailHealth = 1;  // averages, 0..1
    std::vector<ShipUpgrade> upgrades;
    // Repairing: every damaged part of the ship, sails and furniture too
    bool canRepairAll = false;  // false when the world runs elsewhere (someone's server)
    int damaged = 0, repairing = 0;
    int affordable = 0;  // damaged parts there are materials for, each on its own
    int cooling = 0;     // hit too recently to be repaired yet
    bool fromShipBox = false;  // the ship's resource box pays too (a repair hammer is in hand)
    std::vector<Ingredient> repairNeeds;  // for all of them
    std::vector<ShipBox> boxes;
};

// A tame or crew member whose inventory is open: the page about them. Their things are in
// Inventory::storage, beside the player's, as at a box.
struct CreatureStat {
    int stat = 0;           // EPrimalCharacterStatusValue
    float value = 0;        // its maximum now
    float gain = 0;         // what the next point adds
    bool percent = false;   // shown as a percentage (melee, speed...)
    bool canLevel = false;  // a point can go into it right now
};
struct Creature {
    bool open = false;
    const void* key = nullptr;  // the creature
    std::string name, kind;     // "Feared Mary", "Crew member" or the creature's kind
    bool crew = false;          // a hired person, not an animal
    int level = 0, points = 0;  // points to spend
    float xp = 0, xpNext = 0;
    float health = 0, healthMax = 0, food = 0, foodMax = 0, weight = 0, weightMax = 0;
    bool followingYou = false;
    int stance = 1;             // TamedAggressionLevel: 0 peaceful, 1 defends itself, 2 attacks all, 3 your target
    std::string doing;          // "Following you", "At the helm"...
    bool wages = false, unpaid = false;
    int wageCoins = 0;          // gold coins per pay
    std::vector<CreatureStat> stats;
    std::vector<InventoryItem> equipped;
};

// The game's inventory screen, while it shows the player's own inventory, a station's, a box's or a ship's.
struct Inventory {
    bool open = false;    // the game's inventory screen is up
    bool remote = false;  // ... with another inventory: ours stays out unless it's one of these
    Station station;
    Storage storage;
    Ship ship;
    Creature creature;  // with storage: the creature's things
    bool ours = false;    // our screen is switched on for it
    std::vector<InventoryItem> items;     // carried, not worn, in the game's order
    std::vector<InventoryItem> equipped;  // worn
    int maxItems = 0;  // slots; weight is the Weight status value
    // Character screen: levelling per stat, and experience (level, progress and points to
    // spend are in Player).
    std::array<StatLevel, kStatusNames.size()> stats{};
    float xp = 0, xpNext = 0;  // experience points, and what the next level needs
    // Crafting tab (read only while it's visible).
    std::vector<Recipe> recipes;
    std::vector<CraftJob> craftQueue;
};

// The world map (the hub's Atlas tab). Positions are in regions from the world's top left
// corner, see world_map.h, which has everything about the world that doesn't change.
enum class AtlasKind : int { Ship, Bed, Marker, Treasure, Count };
struct AtlasThing {  // one of the player's own things
    AtlasKind kind = AtlasKind::Ship;
    uint64_t key = 0;  // tells things of a kind apart, and stays the same
    std::string name;
    std::string what;  // "Sloop", or what state a bed is in; may be empty
    float x = 0, y = 0;
    uint32_t color = 0;  // a marker's, 0xAARRGGBB, 0 if it has none
    int index = -1;      // a marker's place in the game's list
};
struct Fog {  // where the player has been: 255 there, 0 elsewhere, over the whole world
    int w = 0, h = 0;
    std::vector<uint8_t> seen;
};
struct Atlas {
    bool open = false;  // the game's map page is up
    bool ours = false;  // ... and hidden, for ours
    bool here = false;  // the player's position is known
    float x = 0, y = 0;
    float yaw = 0;  // degrees, 0 east and 90 south
    std::vector<AtlasThing> things;
    std::shared_ptr<const std::vector<int>> found;  // ids of the discovery zones found, sorted
    std::shared_ptr<const Fog> fog;                 // null: everything shows
};

// The single player menu (our start screen).
struct StartWorld {
    std::string name;     // as the game lists it
    std::string map;      // what it loads
    std::string mod;      // the mod it comes from, "" if it's the game's own
    bool selected = false;
    bool saved = false;
    int64_t savedAt = 0;  // seconds since 1970
    int x = -1, y = -1;   // the region last played in, if known
};
struct StartMod {
    uint64_t id = 0;
    std::string name;
};
struct StartBackup {  // of the chosen world
    std::string id;       // what host:: knows it by
    bool dated = false;   // named by us, not by the player
    bool kept = false;    // never deleted by itself
    int64_t madeAt = 0, savedAt = 0;  // seconds since 1970; madeAt 0: unknown
    uint64_t bytes = 0;
    int worlds = 1;       // how many are in it
    int x = -1, y = -1;   // the region last played in, if known
    bool current = false; // it's the same as the save there is now
};
struct Start {
    bool open = false;      // the game's menu is up
    bool ours = false;      // ... and our screen covers it
    bool starting = false;  // a world is about to load
    bool failed = false;    // it didn't
    std::vector<StartWorld> worlds;
    std::vector<float> rules;  // by rules::All(); NaN for one this menu doesn't have
    std::vector<StartMod> on, off;  // the ones that are on by priority
    std::string updating;      // how far updating the mods is, "" if it isn't
    std::string sessionName;   // for hosting, as last time
    std::vector<StartBackup> backups;  // the latest save first
    int keepBackups = 0;       // how many are kept by themselves, 0 if none are made
    std::string backupNote;    // how the last thing done with them went
    bool backupFailed = false;
    int maxPlayers = 0;
};

// The game's options menu (our options screen).
struct GamepadPage {  // what the buttons do in one situation
    std::string name;
    std::vector<std::pair<std::string, std::string>> buttons;  // the button, what it does
    std::string combos;  // of several buttons, one per line
};
struct Options {
    bool open = false;  // the game's menu is up
    bool ours = false;  // ... and our screen covers it
    std::vector<float> values;  // by options::All(); NaN for one the menu doesn't have
    std::shared_ptr<const std::vector<std::vector<std::string>>> choices;  // by options::All()
    std::shared_ptr<const std::vector<std::string>> keys;  // by options::KeyUses(): the game's name of the key, "None", or "" if it can't be set
    std::shared_ptr<const std::vector<GamepadPage>> gamepad;
    std::string keyNote;  // how setting the last key went, if there's something to say
    int pictureAsk = 0;   // seconds left to keep the new resolution or window; 0: nothing to ask
};

struct Snapshot {
    uint64_t tick = 0;
    int32_t objectCount = 0;
    std::string controllerClass;
    Player player;
    // False while the game hides its HUD (toggled off, menus, inventory, map open...).
    bool showHud = false;
    Inventory inventory;  // only filled while the game's inventory screen is open
    Hub hub;
    Skills skills;
    Atlas atlas;
    Start start;
    Options options;
};

bool Init();               // resolves offsets; call after ue::Resolve()
void Update(float delta);  // game thread
Snapshot Get();            // any thread

}  // namespace af::state
