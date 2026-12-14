#include "game/hub.h"

#include <windows.h>

#include <algorithm>
#include <format>
#include <string>
#include <mutex>
#include <set>
#include <vector>

#include "core/config.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::hub {
namespace {

constexpr int kTabs = int(state::HubTab::Count);

struct {
    int32_t myHud = -1, openHub = -1;                 // APlayerController::MyHUD, AShooterHUD
    int32_t fullScreenWidget = -1, closing = -1;      // UUserWidget, UPrimalUI
    int32_t activeType = -1, switcher = -1, activePage = -1;  // UUI_Hub
    int32_t buttons[kTabs + 1] = {};                  // UUI_Hub tab buttons, then the close button
    int32_t widgetSlot = -1, slotParent = -1;         // UWidget::Slot, UPanelSlot::Parent
    int32_t playerState = -1, freeEngramPoints = -1;  // AController, AShooterPlayerState
} off;

// The tab buttons by EHubSubMenu (from UUI_Hub::GetButtonForSubMenu's jump table), then close.
constexpr const char* kButtonFields[kTabs + 1] = {
    "InventoryMenuButton",        // 0 Inventory
    "EngramsMenuButton",          // 1 Skills
    "TribeManagerMenuButton",     // 2 Company
    "TameGroupsMenuButton",       // 3 Tame Groups
    "DiscoveryProfileMenuButton", // 4 Discoveries
    "GamepediaButton",            // 5 Tutorials
    "WorldMapButton",             // 6 Atlas
    "CloseHubButton",
};

using ClickedButtonFn = void(__fastcall*)(void* hub, void* button);
ClickedButtonFn fnClickedButton = nullptr;

std::vector<void*> g_barWidgets;
void* g_barFor = nullptr;  // the hub g_barWidgets were worked out for
void* g_barKey = nullptr;  // ... and its first tab button
std::vector<std::pair<void*, uint8_t>> g_hidden;  // bar widgets we collapsed, with their visibility

// UWidget::SetVisibility takes its TEnumAsByte by hidden reference (see vanilla_hud.cpp).
using SetVisibilityFn = void(__fastcall*)(void* widget, const uint8_t* visibility);
SetVisibilityFn fnSetVisibility = nullptr;
int32_t offVisibility = -1;
constexpr uint8_t kCollapsed = 1;

bool CallSetVisibility(void* widget, uint8_t visibility) {
    __try {
        fnSetVisibility(widget, &visibility);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Collapse the game's bar while ours replaces it; give it back its own visibility after.
// Rechecked every tick: the hub may show its widgets again itself.
void HideBar(bool hide) {
    if (!fnSetVisibility || offVisibility < 0) return;
    if (!hide) {
        for (auto& [w, vis] : g_hidden) CallSetVisibility(w, vis);
        g_hidden.clear();
        return;
    }
    for (void* w : g_barWidgets) {
        uint8_t vis = 0;
        if (!SafeRead(w, offVisibility, vis) || vis == kCollapsed) continue;
        auto it = std::find_if(g_hidden.begin(), g_hidden.end(), [&](auto& e) { return e.first == w; });
        if (it == g_hidden.end()) g_hidden.emplace_back(w, vis);
        else it->second = vis;  // the game changed it: keep its latest wish
        CallSetVisibility(w, kCollapsed);
    }
}

std::mutex g_mutex;
std::vector<int> g_requests;  // tab to show, or -1 to close
constexpr int kClose = -1;

// The hub's own click handler, given its own button: it opens pages that aren't loaded yet,
// asks before leaving an open trade, plays the sound and, for the close button, closes.
bool CallClickedButton(void* hub, void* button) {
    __try {
        fnClickedButton(hub, button);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// On screen: FullScreenWidget (a TWeakPtr: object, reference controller) is alive, the test
// UUserWidget::AddToViewport makes itself. (UPrimalUI::bAddedToViewportClient isn't it:
// AddToViewport doesn't set it.)
bool HasWidget(void* hub) {
    void *widget = nullptr, *controller = nullptr;
    int32_t sharedRefs = 0;
    return SafeRead(hub, off.fullScreenWidget, widget) && SafeRead(hub, off.fullScreenWidget + int32_t(sizeof(void*)), controller) &&
           SafeRead(controller, 0, sharedRefs) && sharedRefs > 0;
}

// Why the hub doesn't count as open, or null if it does.
const char* WhyClosed(void* hub) {
    // The HUD can keep its pointer after the hub is deleted.
    if (!ue::IsLive(hub)) return "deleted";
    if (!ue::IsA(hub, "UI_Hub")) return "not a UI_Hub";
    uint8_t closing = 0;
    if (!SafeRead(hub, off.closing, closing) || closing) return "closing";
    return HasWidget(hub) ? nullptr : "not on screen";
}

void* OpenHub() {
    void *hud = nullptr, *hub = nullptr;
    if (!SafeRead(ue::LocalPlayerController(), off.myHud, hud) || !SafeRead(hud, off.openHub, hub) || !hub) return nullptr;
    const char* why = WhyClosed(hub);
    static const char* lastWhy = "";
    static int logged = 0;  // the first few changes, to see what it makes of the hub
    if (why != lastWhy && logged < 20) {
        ++logged;
        log::Info("hub: {}", why ? why : "open");
    }
    lastWhy = why;
    return why ? nullptr : hub;
}

void* ParentOf(void* widget) {
    void *slot = nullptr, *parent = nullptr;
    if (!SafeRead(widget, off.widgetSlot, slot) || !SafeRead(slot, off.slotParent, parent)) return nullptr;
    return parent;
}

bool IsWidget(void* object) { return object && ue::IsA(object, "Widget"); }

std::string Describe(void* object) {
    if (!object) return "null";
    return std::format("{} [{}]", ue::ObjectName(object), ue::ClassName(object));
}

// The game's tab bar, without knowing its layout: from each button, climb to the highest
// ancestor that doesn't also hold the page area (the sub-menu switcher). Hiding those hides
// the bar and nothing else. Every step must be a real widget, or nothing is hidden (and
// the game's bar stays): the result is logged once per hub.
void FindBar(void* hub) {
    static int searches = 0;
    const bool say = ++searches <= 10;  // the first few, to see what it found
    g_barWidgets.clear();
    g_barFor = hub;
    bool valid = ue::IsA(hub, "UI_Hub");
    if (say) log::Info("hub: {}{}", Describe(hub), valid ? "" : ": not a UI_Hub, keeping the game's tab bar");
    void* switcher = nullptr;
    SafeRead(hub, off.switcher, switcher);
    if (valid && !IsWidget(switcher)) {
        if (say) log::Info("hub: page switcher {} is not a widget, keeping the game's tab bar", Describe(switcher));
        valid = false;
    }
    std::set<void*> pageAncestors;
    for (void* w = switcher; valid && w && pageAncestors.size() < 64; w = ParentOf(w)) pageAncestors.insert(w);
    std::vector<void*> found;
    for (int i = 0; valid && i <= kTabs; ++i) {
        void* button = nullptr;
        SafeRead(hub, off.buttons[i], button);
        if (!button) continue;  // not on this hub (some builds lack a tab)
        if (!IsWidget(button)) {
            if (say) log::Info("hub: {} is {}, not a widget, keeping the game's tab bar", kButtonFields[i], Describe(button));
            valid = false;
            break;
        }
        void* top = button;
        std::string chain = Describe(button);
        for (int depth = 0; depth < 32; ++depth) {
            void* parent = ParentOf(top);
            if (!parent || pageAncestors.contains(parent)) break;
            if (!IsWidget(parent)) {
                if (say) log::Info("hub: parent {} of {} is not a widget, keeping the game's tab bar", Describe(parent),
                          kButtonFields[i]);
                valid = false;
                break;
            }
            top = parent;
            chain += " < " + Describe(parent);
        }
        if (say) log::Info("hub: {}: {}", kButtonFields[i], chain);
        if (std::find(found.begin(), found.end(), top) == found.end()) found.push_back(top);
    }
    if (!valid || found.empty()) return;
    g_barWidgets = std::move(found);
    for (void* w : g_barWidgets) if (say) log::Info("hub: hiding {}", Describe(w));
}

}  // namespace

bool Init() {
    off.myHud = pdb::Offset("APlayerController", "MyHUD");
    off.openHub = pdb::Offset("AShooterHUD", "CurrentlyOpenedHubUI");
    off.fullScreenWidget = pdb::Offset("UUserWidget", "FullScreenWidget");
    off.closing = pdb::Offset("UPrimalUI", "bIsClosing");
    off.activeType = pdb::Offset("UUI_Hub", "ActiveSubMenuType");
    off.switcher = pdb::Offset("UUI_Hub", "SubMenuSwitcher");
    off.activePage = pdb::Offset("UUI_Hub", "ActiveSubMenu");
    for (int i = 0; i <= kTabs; ++i) off.buttons[i] = pdb::Offset("UUI_Hub", kButtonFields[i]);
    off.widgetSlot = pdb::Offset("UWidget", "Slot");
    off.slotParent = pdb::Offset("UPanelSlot", "Parent");
    off.playerState = pdb::Offset("AController", "PlayerState");
    off.freeEngramPoints = pdb::Offset("AShooterPlayerState", "FreeEngramPoints");
    fnClickedButton = reinterpret_cast<ClickedButtonFn>(pdb::Address("UUI_Hub::ClickedButton", 1));
    fnSetVisibility = reinterpret_cast<SetVisibilityFn>(pdb::Address("UWidget::SetVisibility", 1));
    offVisibility = pdb::Offset("UWidget", "Visiblity");  // sic, the engine's spelling
    bool ok = off.myHud >= 0 && off.openHub >= 0 && off.fullScreenWidget >= 0 && off.closing >= 0 && off.activeType >= 0 &&
              off.widgetSlot >= 0 && off.slotParent >= 0 && fnClickedButton;
    if (!ok) log::Error("hub: required symbols missing");
    return ok;
}

bool OnScreen() {
    void *hud = nullptr, *hub = nullptr;
    return SafeRead(ue::LocalPlayerController(), off.myHud, hud) && SafeRead(hud, off.openHub, hub) && ue::IsLive(hub) &&
           ue::IsA(hub, "UI_Hub") && HasWidget(hub);
}

void Read(state::Hub& out) {
    void* hub = OpenHub();
    if (!hub) return;  // closed: its bar is out of sight anyway; kept for when it reopens
    out.open = true;
    int active = -1;
    if (SafeRead(hub, off.activeType, active) && active >= 0 && active < kTabs) out.active = active;
    void* ps = nullptr;
    SafeRead(ue::LocalPlayerController(), off.playerState, ps);
    if (ps && ue::IsA(ps, "ShooterPlayerState")) SafeRead(ps, off.freeEngramPoints, out.skillPoints);

    // A different hub (or a new one at the old address: its first button differs) means the
    // old bar widgets are gone: work it out again.
    void* firstButton = nullptr;
    SafeRead(hub, off.buttons[0], firstButton);
    if (hub != g_barFor || firstButton != g_barKey) {
        g_hidden.clear();
        FindBar(hub);
        g_barKey = firstButton;
    }
    bool ours = config::UiEnabled() && config::GetBool("hub:enabled", true) && !g_barWidgets.empty();
    HideBar(ours);
    out.ours = ours;
}

void* OpenPage(state::HubTab tab) {
    void *hub = OpenHub(), *page = nullptr;
    int active = -1;
    if (!hub || !SafeRead(hub, off.activeType, active) || active != int(tab)) return nullptr;
    return SafeRead(hub, off.activePage, page) && ue::IsLive(page) ? page : nullptr;
}

void ShowTab(int tab) {
    if (tab < 0 || tab >= kTabs) return;
    std::lock_guard lock(g_mutex);
    if (g_requests.size() < 8) g_requests.push_back(tab);
}

void Close() {
    std::lock_guard lock(g_mutex);
    if (g_requests.size() < 8) g_requests.push_back(kClose);
}

void Update() {
    std::vector<int> requests;
    {
        std::lock_guard lock(g_mutex);
        requests.swap(g_requests);
    }
    if (requests.empty()) return;
    for (int r : requests) {
        void *hub = OpenHub(), *button = nullptr;  // each time: a click may close the hub
        if (!hub) return;
        bool ok = SafeRead(hub, off.buttons[r == kClose ? kTabs : r], button) && IsWidget(button) &&
                  CallClickedButton(hub, button);
        if (!ok) log::Error("hub: {} failed", r == kClose ? "closing" : "switching tab");
    }
}

}  // namespace af::hub
