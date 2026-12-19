#include "game/vanilla_hud.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <set>
#include <unordered_map>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/creature_tag.h"
#include "game/inventory.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::vanilla_hud {
namespace {

// ESlateVisibility::Type
constexpr uint8_t kCollapsed = 1, kHidden = 2;
constexpr const char* kConfigPrefix = "hide:";
constexpr int kMaxDepth = 32;
constexpr size_t kMaxNodes = 4000;

// Paths hidden unless the user says otherwise (the config stores explicit 0s too).
// Found from the widget tree dump in atlas-fixes.log ("log:widgetTree").
const char* const kDefaultHidden[] = {
    // The wall of control hints, top left.
    "TopOverlay/CanvasPanel_0/TutorialHintLabel",
    "Tutorial",
    // The whole right-hand status column. Its own widget tick re-shows the individual
    // bars every frame, so hiding them one by one doesn't stick; the container does.
    "PlayerHUD/CanvasPanel_0/RightSideBottomAnchor",
    // The whole bar along the bottom: the item hotbar (ours replaces it), the F1-F10 feat
    // bar, gamepad prompts, the reload-all icon and the "[LeftAlt] (cursor)" lock-on hint.
    // The lock-on panel's own widget code re-shows it every frame, so hiding it alone
    // doesn't stick; the container does. The paths below stay for anyone who unticks it.
    "PlayerHUD/CanvasPanel_0/ItemSlotPanelChild",
    "PlayerHUD/CanvasPanel_0/ItemSlotPanelChild/ItemSlotDataList",
    "PlayerHUD/CanvasPanel_0/ItemSlotPanelChild/FeatIconWidget1",
    "PlayerHUD/CanvasPanel_0/ItemSlotPanelChild/FeatIconWidget2",
    "PlayerHUD/CanvasPanel_0/ItemSlotPanelChild/FeatIconWidget3",
    "PlayerHUD/CanvasPanel_0/ItemSlotPanelChild/FeatIconWidget4",
    "PlayerHUD/CanvasPanel_0/ItemSlotPanelChild/FeatIconWidget5",
    "PlayerHUD/CanvasPanel_0/ItemSlotPanelChild/FeatIconWidget6",
    "PlayerHUD/CanvasPanel_0/ItemSlotPanelChild/FeatIconWidget7",
    "PlayerHUD/CanvasPanel_0/ItemSlotPanelChild/FeatIconWidget8",
    "PlayerHUD/CanvasPanel_0/ItemSlotPanelChild/FeatIconWidget9",
    "PlayerHUD/CanvasPanel_0/ItemSlotPanelChild/FeatIconWidget10",
    // The crafting progress icon, bottom right: our HUD shows the craft queue itself.
    "PlayerHUD/CanvasPanel_0/CraftingButton",
    // The game's inventory page, all of it, while ours replaces it (see kInventoryRoot). The
    // page widget itself stays, so it keeps keyboard focus: its keys still close it.
    "Inventory/CanvasPanel_0",
    // "[LeftAlt] (cursor)": the lock-on hint, shown whenever a creature is in range.
    "PlayerHUD/CanvasPanel_0/ItemSlotPanelChild/LockOnPanel",
};

// Top-level widgets owned by AShooterHUD that we walk, with the root name used in paths.
struct Root {
    const char* field;
    const char* label;
    int32_t offset = -1;
};
Root g_roots[] = {
    {"MyPlayerHUD", "PlayerHUD"},
    {"MyOverlayHUD", "Overlay"},
    {"MyTopOverlayHUD", "TopOverlay"},
    {"TutorialUI", "Tutorial"},
    // The game's inventory screen (a page of the hub). Paths under it are hidden only
    // while our inventory screen replaces it (inventory::Replacing()).
    {"CurrentOpenedInventory", "Inventory"},
};
constexpr std::string_view kInventoryRoot = "Inventory/";

// UWidget::SetVisibility(TEnumAsByte<ESlateVisibility::Type>). TEnumAsByte has a
// user-declared copy constructor, so MSVC x64 passes it by hidden reference: the
// function reads the byte through a pointer (`movzx eax, byte ptr [rdx]`). Passing the
// value directly crashes. The PDB shows the parameter as by-value; the ABI doesn't.
using SetVisibilityFn = void(__fastcall*)(void* widget, const uint8_t* visibility);
SetVisibilityFn fnSetVisibility = nullptr;

void SetVisibility(void* widget, uint8_t visibility) { fnSetVisibility(widget, &visibility); }

struct {
    int32_t myHud = -1, visibility = -1, widgetTree = -1, rootWidget = -1, panelSlots = -1, slotContent = -1;
    int32_t health = -1, maxHealth = -1;      // APrimalTargetableActor
    int32_t topOverlay = -1, hintLabel = -1;  // AShooterHUD::MyTopOverlayHUD, UUI_HudOverlay::TutorialHintLabel
} off;

// Shared state.
std::mutex g_mutex;
std::set<std::string, std::less<>> g_hiddenPaths;  // guarded by g_mutex
std::vector<Node> g_tree;                           // guarded by g_mutex
std::atomic<bool> g_inspecting{false};

// Game-thread state: visibility each widget had before we collapsed it.
std::unordered_map<void*, uint8_t> g_original;
std::set<void*> g_loggedRoots;  // root widgets whose tree is in the log

struct Walker {
    const std::set<std::string, std::less<>>& hidden;
    bool enabled;  // master switch: when off, everything we hid is restored
    bool inventory;  // our inventory screen replaces the game's: its paths apply
    bool collect;
    std::vector<Node>* nodes;
    std::unordered_map<void*, uint8_t>* seen;  // widgets reached this tick
    size_t count = 0;

    void Visit(void* widget, const std::string& path, int depth) {
        if (!widget || depth > kMaxDepth || ++count > kMaxNodes) return;
        uint8_t vis = 0;
        if (!SafeRead(widget, off.visibility, vis)) return;

        bool hide = hidden.contains(path) && (inventory || !path.starts_with(kInventoryRoot));
        (*seen)[widget] = 1;
        Apply(widget, vis, hide && enabled);

        if (collect) {
            std::string name = path.substr(path.find_last_of('/') + 1);
            nodes->push_back({path, name, ue::ClassName(widget), depth,
                              vis != kCollapsed && vis != kHidden, hide});
        }
        // Children of panels (Canvas, VerticalBox, Overlay, ...).
        if (ue::IsA(widget, "PanelWidget")) {
            ue::TArray<void*> slots{};
            if (SafeRead(widget, off.panelSlots, slots) && slots.num > 0 && slots.num < 1024) {
                for (int32_t i = 0; i < slots.num; ++i) {
                    void *slot = nullptr, *child = nullptr;
                    if (!SafeRead(slots.data, i * int32_t(sizeof(void*)), slot)) continue;
                    if (!SafeRead(slot, off.slotContent, child)) continue;
                    Visit(child, path + "/" + ue::ObjectName(child), depth + 1);
                }
            }
        }
        // Nested user widgets have their own tree.
        if (ue::IsA(widget, "UserWidget")) {
            void *tree = nullptr, *root = nullptr;
            if (SafeRead(widget, off.widgetTree, tree) && SafeRead(tree, off.rootWidget, root))
                Visit(root, path + "/" + ue::ObjectName(root), depth + 1);
        }
    }

    void Apply(void* widget, uint8_t vis, bool hide) {
        auto it = g_original.find(widget);
        if (hide) {
            if (vis == kCollapsed) return;
            g_original[widget] = vis;  // the game may change it itself; keep its latest wish
            SetVisibility(widget, kCollapsed);
        } else if (it != g_original.end()) {
            SetVisibility(widget, it->second);
            g_original.erase(it);
        }
    }
};

// The tutorial label, top left (the fists' wall of combat controls, how a shop works...). Its
// text comes from what's in hand, aimed at, ridden or open, and UUI_HudOverlay's tick sets it
// and shows the label every frame, so hiding the label isn't enough. That tick leaves it alone
// when its pointer to the label is null, though, and nothing else uses the pointer: so it's
// null while the label is hidden. (The label lives on in the widget tree.)
constexpr const char* kTutorialLabel = "TopOverlay/CanvasPanel_0/TutorialHintLabel";

struct {
    void *overlay = nullptr, *label = nullptr;
} g_detached;

void UpdateTutorialHint(void* hud, bool hide) {
    void *overlay = nullptr, *label = nullptr;
    if (off.topOverlay < 0 || off.hintLabel < 0) return;
    if (!SafeRead(hud, off.topOverlay, overlay) || !overlay || !ue::IsA(overlay, "UI_HudOverlay") || !SafeRead(overlay, off.hintLabel, label)) return;
    void** field = reinterpret_cast<void**>(static_cast<uint8_t*>(overlay) + off.hintLabel);
    if (hide && label) {
        g_detached = {overlay, label};
        *field = nullptr;
        log::Info("vanilla_hud: tutorial hints off");
    } else if (!hide && g_detached.overlay) {
        if (!label && g_detached.overlay == overlay && ue::IsLive(g_detached.label)) *field = g_detached.label;
        g_detached = {};
    }
}

// The box a ship shows when you look at it (name, weight, level, XP, planks, crew): the ship's
// own page has all of it. It's an overlay tooltip that APrimalDinoCharacter::DrawHUD asks for
// every frame, and that fades by itself once nobody asks. Creatures keep theirs, and so does
// the spyglass, which uses another tooltip class.
//
// The arguments we don't read are passed on as they came: `padding` is an FVector2D by value,
// 8 bytes in one slot either way.
using ShowOverlayTooltipFn = void(__fastcall*)(void* overlay, void* controller, void* object, void* tooltipClass, uint64_t padding,
                                               int alignX, int alignY, const void* scale, const void* offset, bool project,
                                               const void* worldPosition, const void* screenOffset, int priority);
ShowOverlayTooltipFn origShowOverlayTooltip = nullptr;

// The window with what repairing a structure takes. The game shows it at the slightest scratch when
// you look at the structure, and also when you point at Repair on its wheel (`onWheel`), where it's
// always wanted.
using DrawStructureTooltipFn = void(__fastcall*)(void* structure, void* hud, bool onWheel);
DrawStructureTooltipFn origDrawStructureTooltip = nullptr;
bool g_lightDamage = false;  // while drawing the tooltip of a structure that isn't worth repairing yet

void __fastcall DrawStructureTooltipDetour(void* structure, void* hud, bool onWheel) {
    float health = 0, maxHealth = 0;
    g_lightDamage = !onWheel && config::UiEnabled() && SafeRead(structure, off.health, health) &&
                    SafeRead(structure, off.maxHealth, maxHealth) && maxHealth > 0 &&
                    health > maxHealth * config::GetFloat("text:repairFrom", 75) / 100;
    origDrawStructureTooltip(structure, hud, onWheel);
    g_lightDamage = false;
}

void __fastcall ShowOverlayTooltipDetour(void* overlay, void* controller, void* object, void* tooltipClass, uint64_t padding, int alignX,
                                         int alignY, const void* scale, const void* offset, bool project, const void* worldPosition,
                                         const void* screenOffset, int priority) {
    if (object && tooltipClass && config::UiEnabled() && config::GetBool("text:hideShipInfo", true) && ue::IsA(object, "PrimalRaft") &&
        ue::IsA(ue::DefaultObject(tooltipClass), "PrimalDinoToolTipWidget")) {
        static bool logged = false;
        if (!logged) log::Info("vanilla_hud: ship info box hidden ({})", ue::ClassName(object));
        logged = true;
        return;
    }
    // Our own crew and tames: the tag over their head instead (creature_tag).
    if (object && tooltipClass && ue::IsA(ue::DefaultObject(tooltipClass), "PrimalDinoToolTipWidget") && creature_tag::Claim(object))
        return;
    if (g_lightDamage && tooltipClass && ue::IsA(ue::DefaultObject(tooltipClass), "PrimalStructureToolTipWidget")) {
        static bool logged = false;
        if (!logged) log::Info("vanilla_hud: repair window hidden, the damage is light ({})", ue::ClassName(object));
        logged = true;
        return;
    }
    origShowOverlayTooltip(overlay, controller, object, tooltipClass, padding, alignX, alignY, scale, offset, project, worldPosition,
                           screenOffset, priority);
}

// Opening an inventory, the game's inventory panel (UInventoryPanelWidget::ShowCraftables) saves
// all the game's settings to GameUserSettings.ini, whether or not anything changed. That write
// has been seen to hold the game for 5 seconds and more while Windows opened the file. Skipped
// there: what the panel remembers (show craftables or not) is written with the next real save.
using VoidFn = void(__fastcall*)(void* self);
VoidFn origShowCraftables = nullptr, origSaveSettings = nullptr;
bool g_inCraftables = false;  // game thread

void __fastcall ShowCraftablesDetour(void* panel) {
    g_inCraftables = true;
    origShowCraftables(panel);
    g_inCraftables = false;
}

void __fastcall SaveSettingsDetour(void* settings) {
    if (g_inCraftables) {
        static bool logged = false;
        if (!logged) log::Info("vanilla_hud: the inventory panel's settings save skipped (it froze the game)");
        logged = true;
        return;
    }
    origSaveSettings(settings);
}

void LogTree(const std::vector<Node>& nodes) {
    log::Info("HUD widget tree ({} widgets):", nodes.size());
    for (const Node& n : nodes)
        log::Info("  {}{} [{}]{}", std::string(size_t(n.depth) * 2, ' '), n.path, n.cls, n.visible ? "" : " (not visible)");
}

}  // namespace

bool Init() {
    fnSetVisibility = reinterpret_cast<SetVisibilityFn>(pdb::Address("UWidget::SetVisibility", 1));
    off.myHud = pdb::Offset("APlayerController", "MyHUD");
    off.visibility = pdb::Offset("UWidget", "Visiblity");  // sic, the engine's spelling
    off.widgetTree = pdb::Offset("UUserWidget", "WidgetTree");
    off.rootWidget = pdb::Offset("UWidgetTree", "RootWidget");
    off.panelSlots = pdb::Offset("UPanelWidget", "Slots");
    off.slotContent = pdb::Offset("UPanelSlot", "Content");
    off.topOverlay = pdb::Offset("AShooterHUD", "MyTopOverlayHUD");
    off.hintLabel = pdb::Offset("UUI_HudOverlay", "TutorialHintLabel");
    if (off.topOverlay < 0 || off.hintLabel < 0) log::Error("vanilla_hud: tutorial hint label not found");
    bool ok = fnSetVisibility && off.myHud >= 0 && off.visibility >= 0 && off.widgetTree >= 0 &&
              off.rootWidget >= 0 && off.panelSlots >= 0 && off.slotContent >= 0;
    for (Root& r : g_roots) {
        r.offset = pdb::Offset("AShooterHUD", r.field);
        if (r.offset < 0) log::Error("vanilla_hud: AShooterHUD::{} not found", r.field);
    }

    std::lock_guard lock(g_mutex);
    for (const char* path : kDefaultHidden)
        if (config::GetBool(std::string(kConfigPrefix) + path, true)) g_hiddenPaths.insert(path);
    for (const std::string& key : config::Keys(kConfigPrefix))
        if (config::GetBool(key, false)) g_hiddenPaths.insert(key.substr(std::char_traits<char>::length(kConfigPrefix)));
    if (!ok) log::Error("vanilla_hud: required symbols missing");
    return ok;
}

bool InstallHooks() {
    uintptr_t show = pdb::Address("UUI_HudOverlay::ShowOverlayTooltip", 12);
    if (!show || !hooks::Install("UUI_HudOverlay::ShowOverlayTooltip", show, &ShowOverlayTooltipDetour, &origShowOverlayTooltip)) return false;
    off.health = pdb::Offset("APrimalTargetableActor", "Health");
    off.maxHealth = pdb::Offset("APrimalTargetableActor", "MaxHealth");
    const uintptr_t craftables = pdb::Address("UInventoryPanelWidget::ShowCraftables", 0);
    const uintptr_t save = pdb::Address("UGameUserSettings::SaveSettings", 0);
    if (!craftables || !save || !hooks::Install("UGameUserSettings::SaveSettings", save, &SaveSettingsDetour, &origSaveSettings) ||
        !hooks::Install("UInventoryPanelWidget::ShowCraftables", craftables, &ShowCraftablesDetour, &origShowCraftables))
        log::Error("vanilla_hud: the inventory panel still saves the settings when it opens");
    uintptr_t draw = pdb::Address("APrimalStructure::DrawStructureTooltip", 2);
    if (off.health < 0 || off.maxHealth < 0 || !draw ||
        !hooks::Install("APrimalStructure::DrawStructureTooltip", draw, &DrawStructureTooltipDetour, &origDrawStructureTooltip))
        log::Error("vanilla_hud: the repair window stays as the game has it");
    return true;
}

void Update() {
    void* hud = nullptr;
    if (!SafeRead(ue::LocalPlayerController(), off.myHud, hud) || !ue::IsA(hud, "ShooterHUD")) {
        g_original.clear();
        return;
    }

    std::set<std::string, std::less<>> hidden;
    {
        std::lock_guard lock(g_mutex);
        hidden = g_hiddenPaths;
    }
    std::vector<Node> nodes;
    std::unordered_map<void*, uint8_t> seen;
    Walker w{hidden, config::UiEnabled(), inventory::Replacing(), g_inspecting, &nodes, &seen};
    UpdateTutorialHint(hud, config::UiEnabled() && hidden.contains(kTutorialLabel));  // before the label is collapsed below
    const bool logTrees = config::GetBool("log:widgetTree", false);
    for (const Root& r : g_roots) {
        void* widget = nullptr;
        if (!SafeRead(hud, r.offset, widget)) continue;
        // If asked for, each root's tree goes into the log once (new HUD, first time the inventory opens...).
        bool logTree = logTrees && !g_loggedRoots.contains(widget);
        size_t first = nodes.size();
        w.collect = g_inspecting || logTree;
        w.Visit(widget, r.label, 0);
        if (logTree && nodes.size() > first) {
            LogTree(std::vector<Node>(nodes.begin() + first, nodes.end()));
            g_loggedRoots.insert(widget);
        }
        if (!g_inspecting) nodes.resize(first);
    }
    // Forget widgets that are gone (HUD rebuilt on respawn, level change...).
    std::erase_if(g_original, [&](const auto& kv) { return !seen.contains(kv.first); });

    if (g_inspecting) {
        std::lock_guard lock(g_mutex);
        g_tree = std::move(nodes);
    }
}

void SetInspecting(bool on) { g_inspecting = on; }

std::vector<Node> Tree() {
    std::lock_guard lock(g_mutex);
    return g_tree;
}

void SetHidden(const std::string& path, bool hidden) {
    {
        std::lock_guard lock(g_mutex);
        if (hidden) g_hiddenPaths.insert(path);
        else g_hiddenPaths.erase(path);
    }
    config::SetBool(kConfigPrefix + path, hidden);
}

}  // namespace af::vanilla_hud
