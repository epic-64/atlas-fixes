#include "game/vanilla_hud.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <set>
#include <unordered_map>

#include "core/config.h"
#include "core/log.h"
#include "core/pdb.h"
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
// Found from the widget tree dump in atlas-fixes.log.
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
    // The game's inventory screen, hidden only while ours replaces it (see kInventoryRoot):
    // the item list on the left (the crafting list under it stays), the character view on
    // the right (ours takes its place: only its content goes, so it keeps its layout and
    // tells us where it is), and the hotbar along the bottom.
    "Inventory/CanvasPanel_0/LeftPanelBorder/SizeBox_542/PanelContainerLeft/PlayerInventoryPanel/CanvasPanel_0/"
    "Border_40/[SizeBox]/VerticalBox_0/InventoryPanelBox",
    "Inventory/CanvasPanel_0/RightPanelBorder/SizeBox_630/PanelContainerRight/WidgetSwitcherRight/CharacterViewPanel/"
    "SizeBox_14",
    "Inventory/CanvasPanel_0/QuickActionSlotPanel",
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
// Where our inventory screen goes: the game's character view (see inventory::SetAnchor).
constexpr std::string_view kInventoryAnchor =
    "Inventory/CanvasPanel_0/RightPanelBorder/SizeBox_630/PanelContainerRight/WidgetSwitcherRight/CharacterViewPanel";

// UWidget::SetVisibility(TEnumAsByte<ESlateVisibility::Type>). TEnumAsByte has a
// user-declared copy constructor, so MSVC x64 passes it by hidden reference: the
// function reads the byte through a pointer (`movzx eax, byte ptr [rdx]`). Passing the
// value directly crashes. The PDB shows the parameter as by-value; the ABI doesn't.
using SetVisibilityFn = void(__fastcall*)(void* widget, const uint8_t* visibility);
SetVisibilityFn fnSetVisibility = nullptr;

void SetVisibility(void* widget, uint8_t visibility) { fnSetVisibility(widget, &visibility); }

struct {
    int32_t myHud = -1, visibility = -1, widgetTree = -1, rootWidget = -1, panelSlots = -1, slotContent = -1;
    int32_t currentWeapon = -1;                      // APrimalCharacter::CurrentWeapon
    int32_t weaponHint = -1, weaponGamepadHint = -1;  // AShooterWeapon::(OverrideGamepad)TutorialHintString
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
    void* anchor = nullptr;  // the inventory anchor widget, if reached

    void Visit(void* widget, const std::string& path, int depth) {
        if (!widget || depth > kMaxDepth || ++count > kMaxNodes) return;
        uint8_t vis = 0;
        if (!SafeRead(widget, off.visibility, vis)) return;

        bool hide = hidden.contains(path) && (inventory || !path.starts_with(kInventoryRoot));
        if (path == kInventoryAnchor) anchor = widget;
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

// The tutorial label's text (e.g. the fists' wall of combat controls) comes from the held
// weapon's TutorialHintString, and the label re-shows itself when it changes, so hiding the
// label isn't enough. While it's hidden we swap the weapon's strings for empty ones and keep
// the originals, to put back if the user turns hiding (or the master switch) off while that
// weapon is still in hand. A weapon put away is destroyed, so then the stash is just dropped:
// writing into it could hit freed memory (a few bytes leak instead).
constexpr const char* kTutorialLabel = "TopOverlay/CanvasPanel_0/TutorialHintLabel";

struct {
    void* weapon = nullptr;
    ue::FString hint{}, gamepadHint{};
} g_stash;

ue::FString* WeaponString(void* weapon, int32_t offset) {
    return reinterpret_cast<ue::FString*>(static_cast<uint8_t*>(weapon) + offset);
}

void UpdateTutorialHint(bool hide) {
    if (off.currentWeapon < 0 || off.weaponHint < 0 || off.weaponGamepadHint < 0) return;
    void* weapon = nullptr;
    SafeRead(ue::LocalPawn(), off.currentWeapon, weapon);
    if (g_stash.weapon && (g_stash.weapon != weapon || !hide)) {
        if (g_stash.weapon == weapon) {  // still in hand: give it its text back
            *WeaponString(weapon, off.weaponHint) = g_stash.hint;
            *WeaponString(weapon, off.weaponGamepadHint) = g_stash.gamepadHint;
        }
        g_stash = {};
    }
    if (!hide || !weapon || g_stash.weapon == weapon) return;
    ue::FString hint{}, gamepadHint{};
    if (!SafeRead(weapon, off.weaponHint, hint) || !SafeRead(weapon, off.weaponGamepadHint, gamepadHint)) return;
    if (hint.chars.num <= 1 && gamepadHint.chars.num <= 1) return;  // nothing to hide
    log::Info("vanilla_hud: hiding tutorial hint of {}: \"{}\"", ue::ClassName(weapon),
              ue::ReadFString(weapon, off.weaponHint, 60));
    g_stash = {weapon, hint, gamepadHint};
    *WeaponString(weapon, off.weaponHint) = ue::FString{};
    *WeaponString(weapon, off.weaponGamepadHint) = ue::FString{};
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
    off.currentWeapon = pdb::Offset("APrimalCharacter", "CurrentWeapon");
    off.weaponHint = pdb::Offset("AShooterWeapon", "TutorialHintString");
    off.weaponGamepadHint = pdb::Offset("AShooterWeapon", "OverrideGamepadTutorialHintString");
    if (off.currentWeapon < 0 || off.weaponHint < 0 || off.weaponGamepadHint < 0)
        log::Error("vanilla_hud: weapon tutorial hint offsets unresolved");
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
    for (const Root& r : g_roots) {
        void* widget = nullptr;
        if (!SafeRead(hud, r.offset, widget)) continue;
        // Each root's tree goes into the log once (new HUD, first time the inventory opens...).
        bool logTree = !g_loggedRoots.contains(widget);
        size_t first = nodes.size();
        w.collect = g_inspecting || logTree;
        w.Visit(widget, r.label, 0);
        if (logTree && nodes.size() > first) {
            LogTree(std::vector<Node>(nodes.begin() + first, nodes.end()));
            g_loggedRoots.insert(widget);
        }
        if (!g_inspecting) nodes.resize(first);
    }
    inventory::SetAnchor(w.anchor);
    UpdateTutorialHint(config::UiEnabled() && hidden.contains(kTutorialLabel));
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
