#pragma once

// Game-state snapshot. The game thread fills it every tick (Update); the render thread
// reads a copy (Get). Render code never touches game objects directly.

#include <array>
#include <cstdint>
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
    Exhausted = 31, LowStamina = 32, CombatState = 33,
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
    std::vector<ItemNotice> itemLog;

    bool In(StatusState s) const { return (states >> int(s)) & 1; }
    bool In(int state) const { return (states >> state) & 1; }
};

struct Snapshot {
    uint64_t tick = 0;
    int32_t objectCount = 0;
    std::string controllerClass;
    Player player;
    // False while the game hides its HUD (toggled off, menus, inventory, map open...).
    bool showHud = false;
};

bool Init();               // resolves offsets; call after ue::Resolve()
void Update(float delta);  // game thread
Snapshot Get();            // any thread

}  // namespace af::state
