#include "game/survival.h"
#include "game/state.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <mutex>
#include <unordered_set>

#include "core/log.h"
#include "core/pdb.h"
#include "game/atlas.h"
#include "game/host.h"
#include "game/hotkeys.h"
#include "game/options.h"
#include "game/hub.h"
#include "game/inventory.h"
#include "game/safe_read.h"
#include "game/skills.h"
#include "game/ue.h"

namespace af::state {
namespace {

std::mutex g_mutex;
Snapshot g_snapshot;

struct {
    int32_t statusComponent = -1, current = -1, max = -1;
    int32_t myHud = -1;
    int32_t hudHidden[4] = {-1, -1, -1, -1};  // AShooterHUD bool flags
    int32_t openInventory = -1, openHub = -1, showMap = -1;
    int32_t wetness = -1, indoorsWord = -1;
    // Hotbar
    int32_t inventory = -1, itemSlots = -1, currentWeapon = -1, weaponItem = -1;
    int32_t itemIcon = -1, itemQuantity = -1, itemMaxQuantity = -1, itemName = -1, itemCustomName = -1;
    // Buffs
    int32_t singleton = -1, gameData = -1, gameDataOverride = -1, stateDefs = -1;
    int32_t buffs = -1, buffDesc = -1, buffDeactivateAfter = -1, buffStart = -1;
    int32_t descIcon = -1, descAbout = -1, buffGroups = -1, buffFortitude = -1, descName = -1, descColor = -1;
    // Item log (AShooterHUD::ItemHUDNotifications, TArray<FHUDNotification>)
    int32_t itemNotices = -1, noticeSize = 0, noticeString = -1, noticeTexture = -1, noticeRemaining = -1,
            noticeColor = -1, noticeStarted = -1, noticeItemName = -1, noticeQuantity = -1, noticeType = -1;
    int32_t hudNotices = -1, singletonNotices = -1;  // AShooterHUD::HUDNotifications, SingletonHUDNotifications
} off;

// bool UPrimalCharacterStatusComponent::IsInStatusState(EPrimalCharacterStatusState::Type) const.
// Plain enum, passed by value in edx (checked in the disassembly); read-only.
using IsInStatusStateFn = bool(__fastcall*)(const void* statusComponent, int state);
IsInStatusStateFn fnIsInStatusState = nullptr;

// It looks the state up in the game's data tables via GEngine; guard against those not
// being ready rather than trust timing. (No C++ objects here: __try needs that.)
uint64_t ReadStatusStates(const void* status) {
    uint64_t bits = 0;
    __try {
        for (int i = 0; i < int(StatusState::Count); ++i)
            if (fnIsInStatusState(status, i)) bits |= uint64_t(1) << i;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return bits;
}

// Level / XP. All take only `this` (checked in the disassembly). GetExperiencePercent
// clamps to 0..1 itself and returns 1 at max level.
using GetCharacterLevelFn = int(__fastcall*)(const void* character);
using GetExperiencePercentFn = float(__fastcall*)(void* statusComponent);
using GetNumLevelUpsAvailableFn = int(__fastcall*)(void* statusComponent);
GetCharacterLevelFn fnGetCharacterLevel = nullptr;
GetExperiencePercentFn fnGetExperiencePercent = nullptr;
GetNumLevelUpsAvailableFn fnGetNumLevelUpsAvailable = nullptr;

// GetNumLevelUpsAvailable reads the game's level ramp data; guard like ReadStatusStates.
bool ReadLevel(const void* pawn, void* status, Player& p) {
    __try {
        if (fnGetCharacterLevel) p.level = fnGetCharacterLevel(pawn);
        if (fnGetExperiencePercent) p.xpFrac = fnGetExperiencePercent(status);
        if (fnGetNumLevelUpsAvailable) p.levelUpsAvailable = fnGetNumLevelUpsAvailable(status);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// UTexture2D* UPrimalItem::GetItemIcon(AShooterPlayerController*): handles broken and
// skinned icons, may run a Blueprint override. float GetDurabilityPercentage(): 0..1.
using GetItemIconFn = void*(__fastcall*)(void* item, void* controller);
using GetDurabilityPercentageFn = float(__fastcall*)(void* item);
GetItemIconFn fnGetItemIcon = nullptr;
GetDurabilityPercentageFn fnGetDurabilityPercentage = nullptr;

void* CallGetItemIcon(void* item, void* controller) {
    __try {
        return fnGetItemIcon(item, controller);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

float CallGetDurabilityPercentage(void* item) {
    __try {
        return fnGetDurabilityPercentage(item);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// float UPrimalItem::GetRemainingCooldownTime() const: seconds until it can be used. Something just
// put on the hotbar has to wait, and some food has a time between two uses. The game writes
// the seconds on its own hotbar.
float (__fastcall* fnGetRemainingCooldown)(void* item) = nullptr;

float CallGetRemainingCooldown(void* item) {
    __try {
        return fnGetRemainingCooldown(item);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

constexpr const char* kHudHiddenFlags[] = {"bHudHidden", "bForceHUDHidden", "bExtraHideHUD",
                                           "bExtraConsoleHideHUD"};

bool ReadShowHud() {
    void* hud = nullptr;
    if (!SafeRead(ue::LocalPlayerController(), off.myHud, hud) || !ue::IsA(hud, "ShooterHUD")) return false;
    for (int32_t o : off.hudHidden) {
        bool hidden = false;
        if (o >= 0 && SafeRead(hud, o, hidden) && hidden) return false;
    }
    void* ui = nullptr;
    if (SafeRead(hud, off.openInventory, ui) || SafeRead(hud, off.openHub, ui)) return false;
    bool map = false;
    if (SafeRead(hud, off.showMap, map) && map) return false;
    return true;
}

void ReadHotbar(void* pawn, Player& p) {
    void* inventory = nullptr;
    ue::TArray<void*> slots{};
    if (!SafeRead(pawn, off.inventory, inventory) || !SafeRead(inventory, off.itemSlots, slots)) return;
    void *weapon = nullptr, *held = nullptr;
    if (SafeRead(pawn, off.currentWeapon, weapon)) SafeRead(weapon, off.weaponItem, held);
    void* controller = ue::LocalPlayerController();

    int n = std::clamp(slots.num, 0, kHotbarSlots);
    for (int i = 0; i < n; ++i) {
        void* item = nullptr;
        if (!SafeRead(slots.data, i * int32_t(sizeof(void*)), item)) continue;  // empty slot
        HotbarSlot& s = p.hotbar[i];
        s.used = true;
        s.equipped = item == held;
        s.icon = fnGetItemIcon ? CallGetItemIcon(item, controller) : nullptr;
        if (!s.icon) SafeRead(item, off.itemIcon, s.icon);
        SafeRead(item, off.itemQuantity, s.quantity);
        SafeRead(item, off.itemMaxQuantity, s.maxQuantity);
        s.name = ue::ReadFString(item, off.itemCustomName, 64);
        if (s.name.empty()) s.name = ue::ReadFString(item, off.itemName, 64);
        bool usesDurability = false;
        if (fnGetDurabilityPercentage && ue::ReadBoolProperty(item, "bUseItemDurability", usesDurability) &&
            usesDurability) {
            float d = CallGetDurabilityPercentage(item);
            if (d >= 0) s.durability = std::clamp(d, 0.0f, 1.0f);
        }
        static struct { void* item; float last, total; } waits[kHotbarSlots]{};
        auto& w = waits[i];
        const float wait = fnGetRemainingCooldown ? CallGetRemainingCooldown(item) : 0;
        s.wait = wait > 0 && wait < 3600 ? wait : 0;
        if (w.item != item || s.wait > w.last + 0.05f) {
            w.total = s.wait;
            if (s.wait > 0) log::Info("hotbar: {} in slot {} can be used in {:.1f} s", s.name, (i + 1) % 10, s.wait);
        }
        w.item = item;
        w.last = s.wait;
        s.waitTotal = w.total;
        s.wanted = s.wait > 0 && hotkeys::Wanted() == i;
    }
}

// What a buff changes, off its own fields. The description often leaves it vague.
std::string BuffNumbers(void* buff) {
    std::string out;
    auto add = [&](const std::string& s) {
        if (!s.empty()) out += (out.empty() ? "" : "  \xC2\xB7  ") + s;
    };
    struct Entry {  // FBuffStatEntry
        uint64_t group;
        float value;
        uint8_t flags[4];
    };
    static_assert(sizeof(Entry) == 0x10);
    ue::TArray<Entry> entries{};
    if (SafeRead(buff, off.buffGroups, entries) && entries.data)
        for (int i = 0; i < std::clamp(entries.num, 0, 16); ++i) {
            Entry e{};
            if (!SafeRead(entries.data, i * int32_t(sizeof(Entry)), e)) break;
            add(inventory::GroupBonus(e.group, e.value));
        }
    static const struct {
        int32_t at;
        const char* what;
    } multipliers[] = {{pdb::Offset("APrimalBuff", "MeleeDamageMultiplier"), "Melee damage"},
                       {pdb::Offset("APrimalBuff", "FireArmsDamageMultiplier"), "Firearm damage"},
                       {pdb::Offset("APrimalBuff", "FireArmsReloadSpeedMultiplier"), "Reload speed"},
                       {pdb::Offset("APrimalBuff", "ReceiveDamageMultiplier"), "Damage taken"},
                       {pdb::Offset("APrimalBuff", "MeleeDamageRecievedMultiplier"), "Melee damage taken"},
                       {pdb::Offset("APrimalBuff", "UnsubmergedMaxSpeedModifier"), "Speed"},
                       {pdb::Offset("APrimalBuff", "SubmergedMaxSpeedModifier"), "Swimming speed"},
                       {pdb::Offset("APrimalBuff", "XPEarningMultiplier"), "XP"}};
    for (const auto& m : multipliers) {
        float v = 1;
        if (SafeRead(buff, m.at, v) && std::isfinite(v) && v > 0 && std::fabs(v - 1) > 0.004f) add(std::format("{} {:+.0f}%", m.what, (v - 1) * 100));
    }
    float recovery = 1;  // of the balanced vitamins' Blueprint
    if (const int32_t at = ue::PropertyOffset(buff, "HealthRecoveryRateBoost"); at >= 0 && SafeRead(buff, at, recovery) && std::isfinite(recovery) && recovery > 1.004f)
        add(std::format("Health recovery {:+.0f}%", (recovery - 1) * 100));
    float fortitude = 0;
    if (SafeRead(buff, off.buffFortitude, fortitude) && std::isfinite(fortitude) && std::fabs(fortitude) > 0.05f) add(std::format("Fortitude {:+.0f}", fortitude));
    return out;
}

void ReadBuffs(void* pawn, Player& p) {
    ue::TArray<void*> buffs{};
    if (!SafeRead(pawn, off.buffs, buffs)) return;
    double now = ue::WorldTime();
    int n = std::clamp(buffs.num, 0, 256);
    for (int i = 0; i < n; ++i) {
        void* buff = nullptr;
        if (!SafeRead(buffs.data, i * int32_t(sizeof(void*)), buff)) continue;
        bool hidden = false, deactivated = false, hideTimer = false;
        if (ue::ReadBoolProperty(buff, "bHideBuffFromHUD", hidden) && hidden) continue;
        if (ue::ReadBoolProperty(buff, "bDeactivated", deactivated) && deactivated) continue;
        const uint8_t* desc = static_cast<const uint8_t*>(buff) + off.buffDesc;
        void* icon = nullptr;
        if (off.buffDesc < 0 || !SafeRead(desc, off.descIcon, icon)) continue;  // nothing to show

        Buff b;
        b.icon = icon;
        b.name = ue::ReadFString(desc, off.descName, 64);
        b.about = ue::ReadFString(desc, off.descAbout, 300);
        while (!b.about.empty() && (b.about.back() == ' ' || b.about.back() == '\n')) b.about.pop_back();
        b.numbers = BuffNumbers(buff);
        static std::unordered_set<const void*> told;
        if (const void* cls = ue::ClassOf(buff); told.insert(cls).second) log::Info("buff {} \"{}\": {} [{}]", ue::ObjectName(cls), b.name, b.about, b.numbers);
        uint8_t bgra[4] = {};  // FColor is stored B, G, R, A
        if (SafeRead(desc, off.descColor, bgra))
            b.color = (uint32_t(bgra[3]) << 24) | (uint32_t(bgra[2]) << 16) | (uint32_t(bgra[1]) << 8) | bgra[0];

        float after = 0;
        double start = 0;
        ue::ReadBoolProperty(buff, "bHideTimerFromHUD", hideTimer);
        if (!hideTimer && now >= 0 && SafeRead(buff, off.buffDeactivateAfter, after) && after > 0 &&
            SafeRead(buff, off.buffStart, start)) {
            b.duration = after;
            b.remaining = std::clamp(float(start + after - now), 0.0f, after);
        }

        auto same = std::find_if(p.buffs.begin(), p.buffs.end(),
                                 [&](const Buff& o) { return o.icon == b.icon && o.name == b.name; });
        if (same == p.buffs.end()) {
            p.buffs.push_back(std::move(b));
        } else {  // a stack: show the one that runs out last
            ++same->stacks;
            if (b.remaining > same->remaining) {
                same->remaining = b.remaining;
                same->duration = b.duration;
            }
        }
    }
}

// Ate or drank too much: the game says so once in passing, and then only the torpor (or the health)
// shows it. A tile on the HUD with the game's icon, and a line on the character screen.
void ReadTooFull(Player& p) {
    const struct {
        StatusState state;
        int kind;  // survival::Effect::Kind, for its picture
        const char *name, *what;
    } kinds[] = {{StatusState::Overeat, 0, "Overeaten", "Eat more and you'll pass out"},
                 {StatusState::Overdrink, 4, "Drank too much", "Drink more and it hurts you"}};
    static bool was[2] = {};
    for (int i = 0; i < 2; ++i) {
        const auto& k = kinds[i];
        const bool in = p.In(k.state);
        if (in != was[i]) log::Info("state: {} {} (food {:.0f}/{:.0f}, water {:.0f}/{:.0f}, torpor {:.0f})", k.name, in ? "begins" : "ends", p.current[4], p.max[4], p.current[5], p.max[5], p.current[2]);
        was[i] = in;
        if (!in) continue;
        p.effects.insert(p.effects.begin(), {k.kind, k.name, k.what});
        Buff b;
        void *singleton = nullptr, *data = nullptr, *icon = nullptr;
        if (off.stateDefs >= 0 && SafeRead(ue::Engine(), off.singleton, singleton)) {
            if (!SafeRead(singleton, off.gameDataOverride, data) || !data) SafeRead(singleton, off.gameData, data);
            if (data) SafeRead(data, off.stateDefs + int32_t(k.state) * 0x58 + 8, icon);  // FPrimalCharacterStatusStateDefinition::StatusStateIcon
        }
        b.icon = icon;
        b.name = k.name;
        b.color = 0xFFF2A33Au;  // amber
        b.condition = true;
        p.buffs.insert(p.buffs.begin(), std::move(b));
    }
}

void ReadItemLog(Player& p) {
    void* hud = nullptr;
    ue::TArray<uint8_t> notices{};
    if (off.itemNotices < 0 || off.noticeSize <= 0) return;
    if (!SafeRead(ue::LocalPlayerController(), off.myHud, hud) || !SafeRead(hud, off.itemNotices, notices)) return;
    int n = std::clamp(notices.num, 0, 32);
    for (int i = 0; i < n; ++i) {
        const uint8_t* e = notices.data + size_t(i) * off.noticeSize;
        ItemNotice it;
        if (!SafeRead(e, off.noticeRemaining, it.remaining)) continue;
        SafeRead(e, off.noticeTexture, it.icon);
        SafeRead(e, off.noticeType, it.type);
        it.item = ue::ReadFString(e, off.noticeItemName, 64);
        SafeRead(e, off.noticeQuantity, it.quantity);
        SafeRead(e, off.noticeStarted, it.started);
        uint8_t bgra[4] = {};
        if (SafeRead(e, off.noticeColor, bgra))
            it.color = (uint32_t(bgra[3]) << 24) | (uint32_t(bgra[2]) << 16) | (uint32_t(bgra[1]) << 8) | bgra[0];
        static int logged = 0;  // samples, to learn what the message types mean
        if (logged < 30 && it.started != 0) {
            static double last = 0;
            if (it.started != last) {
                last = it.started;
                ++logged;
                log::Info("item log: type {} \"{}\" item \"{}\" x{}", it.type, ue::ReadFString(e, off.noticeString, 60),
                          it.item, it.quantity);
            }
        }
        p.itemLog.push_back(std::move(it));
    }
}

// The game's own messages: both lists DrawHUDNotifications draws.
void ReadNotices(Player& p) {
    void* hud = nullptr;
    if (off.hudNotices < 0 || off.noticeSize <= 0 || !SafeRead(ue::LocalPlayerController(), off.myHud, hud)) return;
    for (int32_t list : {off.hudNotices, off.singletonNotices}) {
        ue::TArray<uint8_t> notices{};
        if (list < 0 || !SafeRead(hud, list, notices)) continue;
        const int n = std::clamp(notices.num, 0, 32);
        for (int i = 0; i < n; ++i) {
            const uint8_t* e = notices.data + size_t(i) * off.noticeSize;
            HudNotice it;
            if (!SafeRead(e, off.noticeRemaining, it.remaining)) continue;
            it.text = ue::ReadFString(e, off.noticeString, 300);
            if (it.text.empty()) continue;
            SafeRead(e, off.noticeTexture, it.icon);
            SafeRead(e, off.noticeStarted, it.started);
            uint8_t bgra[4] = {};
            if (SafeRead(e, off.noticeColor, bgra))
                it.color = (uint32_t(bgra[3]) << 24) | (uint32_t(bgra[2]) << 16) | (uint32_t(bgra[1]) << 8) | bgra[0];
            static std::unordered_set<std::string> seen;  // each kind of message once, to learn them
            if (seen.size() < 200 && seen.insert(it.text).second)
                log::Info("notice{}: \"{}\" ({:.0f} s, icon {})", list == off.singletonNotices ? " (single)" : "", it.text,
                          it.remaining, it.icon ? "yes" : "no");
            p.notices.push_back(std::move(it));
        }
    }
    std::stable_sort(p.notices.begin(), p.notices.end(), [](const HudNotice& a, const HudNotice& b) { return a.started < b.started; });
}

void ReadPlayer(Player& p) {
    void* pawn = ue::LocalPawn();
    if (!pawn) return;
    p.pawnClass = ue::ClassName(pawn);
    if (!ue::IsA(pawn, "PrimalCharacter")) return;  // e.g. piloting something else

    void* status = nullptr;
    if (!SafeRead(pawn, off.statusComponent, status)) return;
    if (!SafeRead(status, off.current, p.current)) return;
    if (!SafeRead(status, off.max, p.max)) return;
    p.usable = {survival::MaxShare(0), survival::MaxShare(1)};  // conditions lock the rest
    for (const survival::Effect& e : survival::Effects()) p.effects.push_back({int(e.kind), e.name, e.what});
    if (fnIsInStatusState) p.states = ReadStatusStates(status);
    ReadLevel(pawn, status, p);
    ReadHotbar(pawn, p);
    ReadBuffs(pawn, p);
    ReadTooFull(p);
    ReadItemLog(p);
    ReadNotices(p);
    if (ue::IsA(pawn, "ShooterCharacter")) {
        SafeRead(pawn, off.wetness, p.wetness);
        // bIsIndoors is bit 1 of a 32-bit bitfield word; DbgHelp doesn't report bit
        // positions, so this one is from the game's own read (`shr eax,1; and al,1`).
        uint32_t bits = 0;
        if (SafeRead(pawn, off.indoorsWord, bits)) p.indoors = (bits >> 1) & 1;
    }
    p.valid = true;
}

}  // namespace

bool Init() {
    off.statusComponent = pdb::Offset("APrimalCharacter", "MyCharacterStatusComponent");
    off.current = pdb::Offset("UPrimalCharacterStatusComponent", "CurrentStatusValues");
    off.max = pdb::Offset("UPrimalCharacterStatusComponent", "MaxStatusValues");
    fnIsInStatusState = reinterpret_cast<IsInStatusStateFn>(
        pdb::Address("UPrimalCharacterStatusComponent::IsInStatusState", 1));
    if (!fnIsInStatusState) log::Error("state: IsInStatusState not found; no status pills");
    fnGetCharacterLevel = reinterpret_cast<GetCharacterLevelFn>(pdb::Address("APrimalCharacter::GetCharacterLevel", 0));
    fnGetExperiencePercent = reinterpret_cast<GetExperiencePercentFn>(
        pdb::Address("UPrimalCharacterStatusComponent::GetExperiencePercent", 0));
    fnGetNumLevelUpsAvailable = reinterpret_cast<GetNumLevelUpsAvailableFn>(
        pdb::Address("UPrimalCharacterStatusComponent::GetNumLevelUpsAvailable", 0));
    off.wetness = pdb::Offset("AShooterCharacter", "Wetness");
    off.indoorsWord = pdb::Offset("AShooterCharacter", "bIsIndoors");
    off.myHud = pdb::Offset("APlayerController", "MyHUD");
    for (int i = 0; i < 4; ++i) off.hudHidden[i] = pdb::Offset("AShooterHUD", kHudHiddenFlags[i]);
    off.openInventory = pdb::Offset("AShooterHUD", "CurrentOpenedInventory");
    off.openHub = pdb::Offset("AShooterHUD", "CurrentlyOpenedHubUI");
    off.showMap = pdb::Offset("AShooterHUD", "bShowMap");

    off.inventory = pdb::Offset("APrimalCharacter", "MyInventoryComponent");
    off.itemSlots = pdb::Offset("UPrimalInventoryComponent", "ItemSlots");
    off.currentWeapon = pdb::Offset("APrimalCharacter", "CurrentWeapon");
    off.weaponItem = pdb::Offset("AShooterWeapon", "AssociatedPrimalItem");
    off.itemIcon = pdb::Offset("UPrimalItem", "ItemIcon");
    off.itemQuantity = pdb::Offset("UPrimalItem", "ItemQuantity");
    off.itemMaxQuantity = pdb::Offset("UPrimalItem", "MaxItemQuantity");
    off.itemName = pdb::Offset("UPrimalItem", "DescriptiveNameBase");
    off.itemCustomName = pdb::Offset("UPrimalItem", "CustomItemName");
    fnGetItemIcon = reinterpret_cast<GetItemIconFn>(pdb::Address("UPrimalItem::GetItemIcon", 1));
    fnGetDurabilityPercentage =
        reinterpret_cast<GetDurabilityPercentageFn>(pdb::Address("UPrimalItem::GetDurabilityPercentage", 0));
    fnGetRemainingCooldown =
        reinterpret_cast<decltype(fnGetRemainingCooldown)>(pdb::Address("UPrimalItem::GetRemainingCooldownTime", 0));
    if (off.inventory < 0 || off.itemSlots < 0) log::Error("state: inventory offsets unresolved; no hotbar");

    off.buffs = pdb::Offset("APrimalCharacter", "Buffs");
    off.singleton = pdb::Offset("UEngine", "GameSingleton");
    off.gameData = pdb::Offset("UPrimalGlobals", "PrimalGameData");
    off.gameDataOverride = pdb::Offset("UPrimalGlobals", "PrimalGameDataOverride");
    off.stateDefs = pdb::Offset("UPrimalGameData", "StatusStateDefinitions");
    off.buffDesc = pdb::Offset("APrimalBuff", "BuffDescription");
    off.buffDeactivateAfter = pdb::Offset("APrimalBuff", "DeactivateAfterTime");
    off.buffStart = pdb::Offset("APrimalBuff", "BuffStartTime");
    off.descIcon = pdb::Offset("FStatusValueModifierDescription", "ModifierIcon");
    off.descName = pdb::Offset("FStatusValueModifierDescription", "ModifierName");
    off.descAbout = pdb::Offset("FStatusValueModifierDescription", "ModifierDescription");
    off.buffGroups = pdb::Offset("APrimalBuff", "BuffStatGroupEntries");
    off.buffFortitude = pdb::Offset("APrimalBuff", "AdditionalFortitude");
    off.descColor = pdb::Offset("FStatusValueModifierDescription", "ModifierColor");
    if (off.buffs < 0 || off.buffDesc < 0 || off.descIcon < 0) log::Error("state: buff offsets unresolved; no buffs");

    off.itemNotices = pdb::Offset("AShooterHUD", "ItemHUDNotifications");
    off.noticeSize = int32_t(pdb::SizeOf("FHUDNotification"));
    off.hudNotices = pdb::Offset("AShooterHUD", "HUDNotifications");
    off.singletonNotices = pdb::Offset("AShooterHUD", "SingletonHUDNotifications");
    off.noticeString = pdb::Offset("FHUDNotification", "NotificationString");
    off.noticeTexture = pdb::Offset("FHUDNotification", "NotificationTexture");
    off.noticeRemaining = pdb::Offset("FHUDNotification", "RemainingDisplayTime");
    off.noticeColor = pdb::Offset("FHUDNotification", "NotificationColor");
    off.noticeStarted = pdb::Offset("FHUDNotification", "StartedTime");
    off.noticeItemName = pdb::Offset("FHUDNotification", "ItemName");
    off.noticeQuantity = pdb::Offset("FHUDNotification", "ItemQuantity");
    off.noticeType = pdb::Offset("FHUDNotification", "ItemMsgType");
    if (off.itemNotices < 0 || off.noticeSize <= 0) log::Error("state: item log offsets unresolved");

    bool ok = off.statusComponent >= 0 && off.current >= 0 && off.max >= 0 && off.myHud >= 0;
    if (!ok) log::Error("state: status component offsets unresolved");
    return ok;
}

void Update(float) {
    Snapshot s;
    s.objectCount = ue::ObjectCount();
    s.controllerClass = ue::ClassName(ue::LocalPlayerController());
    ReadPlayer(s.player);
    s.showHud = s.player.valid && ReadShowHud();
    if (s.player.valid) inventory::ReadQueue(s.player.craftQueue);
    s.inventory.craftQueue = s.player.craftQueue;
    inventory::Read(s.inventory);
    hub::Read(s.hub);
    skills::Read(s.skills);
    atlas::Read(s.atlas);
    host::Read(s.start);
    options::Read(s.options);

    std::lock_guard lock(g_mutex);
    s.tick = g_snapshot.tick + 1;
    g_snapshot = std::move(s);
}

Snapshot Get() {
    std::lock_guard lock(g_mutex);
    return g_snapshot;
}

}  // namespace af::state
