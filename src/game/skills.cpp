#include "game/skills.h"

#include <windows.h>

#include <algorithm>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "core/config.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/hub.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::skills {
namespace {

constexpr int kDisciplines = 24;  // EEngramDiscipline::MAX, the custom ones for mods included
constexpr int kMaxSkills = 4000, kMaxArray = 512;
constexpr uint8_t kCollapsed = 1;  // ESlateVisibility

struct {
    int32_t singleton = -1, gameData = -1, gameDataOverride = -1;  // UEngine, UPrimalGlobals
    int32_t entries = -1, definitions = -1, defaultOpen = -1;      // UPrimalGameData
    int32_t hidden = -1, moreHidden = -1;
    int32_t defSize = -1, defName = -1, defIcon = -1, defHide = -1;  // FDisciplineDefinition
    // UPrimalEngramEntry
    int32_t name = -1, description = -1, icon = -1, sets = -1, items = -1, disciplines = -1, opens = -1;
    int32_t setEntries = -1, itemSize = -1, itemClass = -1;  // FEngramEntries, FEngramItemEntry
    int32_t itemName = -1, itemIcon = -1;                    // UPrimalItem
    int32_t playerState = -1, points = -1;                   // AController, AShooterPlayerState
    int32_t widgetTree = -1, rootWidget = -1, visibility = -1;
} off;

// A TSubclassOf parameter is just the class pointer here (HasSkill tests rdx itself).
using HasSkillFn = bool(__fastcall*)(void* playerState, const void* cls);
using HasDisciplineFn = bool(__fastcall*)(void* playerState, int discipline);
// (entry, playerState, only requirements: ignore points and already learned, ignore the
// required skills, ignore the discipline)
using MeetsFn = bool(__fastcall*)(void* entry, void* playerState, bool onlyRequirements, bool skipSkills, bool skipDiscipline);
using EntryIntFn = int(__fastcall*)(void* entry);
using LearnFn = void(__fastcall*)(void* playerState, const void* cls, int discipline);
// SetVisibility takes its TEnumAsByte by hidden reference (see vanilla_hud.cpp).
using SetVisibilityFn = void(__fastcall*)(void* widget, const uint8_t* visibility);
HasSkillFn fnHasSkill = nullptr;
HasDisciplineFn fnHasDiscipline = nullptr;
MeetsFn fnMeets = nullptr;
EntryIntFn fnCost = nullptr, fnLevel = nullptr;
LearnFn fnLearn = nullptr;
SetVisibilityFn fnSetVisibility = nullptr;
bool g_ok = false;

bool CallHasSkill(void* ps, const void* cls) {
    __try {
        return fnHasSkill(ps, cls);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallHasDiscipline(void* ps, int discipline) {
    __try {
        return fnHasDiscipline(ps, discipline);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallMeets(void* entry, void* ps, bool onlyRequirements) {
    __try {
        return fnMeets(entry, ps, onlyRequirements, false, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int CallInt(EntryIntFn fn, void* entry) {
    __try {
        return fn(entry);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool CallLearn(void* ps, const void* cls, int discipline) {
    __try {
        fnLearn(ps, cls, discipline);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallSetVisibility(void* widget, uint8_t visibility) {
    __try {
        fnSetVisibility(widget, &visibility);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// --- What doesn't change while the page is up ------------------------------------------------

struct Entry {
    void* object;  // UPrimalEngramEntry
    bool hideUnlessLearned;
};
std::vector<Entry> g_entries;      // parallel to g_list
std::vector<state::Skill> g_list;  // the latest state of every skill
std::vector<state::Discipline> g_disciplines;
std::vector<uint8_t> g_alwaysOpen;                          // disciplines open from the start
std::shared_ptr<const std::vector<state::Skill>> g_shared;  // g_list as last handed out
void* g_page = nullptr;                                     // the page all this was read for

template <typename T>
std::vector<T> ReadArray(const void* base, int32_t offset, int maxNum) {
    ue::TArray<T> a{};
    std::vector<T> out;
    if (!SafeRead(base, offset, a) || !a.data || a.num <= 0 || a.num > maxNum) return out;
    out.resize(size_t(a.num));
    if (!SafeCopy(out.data(), a.data, out.size() * sizeof(T))) out.clear();
    return out;
}

void* GameData() {
    void *singleton = nullptr, *data = nullptr;
    if (!SafeRead(ue::Engine(), off.singleton, singleton)) return nullptr;
    if (!SafeRead(singleton, off.gameDataOverride, data)) SafeRead(singleton, off.gameData, data);
    return data;
}

std::string Trim(std::string s) {
    auto space = [](char c) { return c == ' ' || c == '\n' || c == '\t'; };
    std::erase(s, '\r');
    while (!s.empty() && space(s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && space(s[i])) ++i;
    return s.substr(i);
}

bool Flag(const void* object, const char* property) {
    bool on = false;
    return ue::ReadBoolProperty(object, property, on) && on;
}

// An object pointer field, null if it is or can't be read.
void* Pointer(const void* base, int32_t offset) {
    void* p = nullptr;
    return SafeRead(base, offset, p) ? p : nullptr;
}

void ReadTrees() {
    g_entries.clear();
    g_list.clear();
    g_disciplines.clear();
    void* data = GameData();
    if (!data) return;

    // A plain C array inside the game data, one definition per EEngramDiscipline.
    for (int i = 0; i < kDisciplines; ++i) {
        const uint8_t* def = static_cast<const uint8_t*>(data) + off.definitions + i * off.defSize;
        state::Discipline d;
        uint8_t hide = 1;
        SafeRead(def, off.defHide, hide);
        d.name = Trim(ue::ReadFString(def, off.defName, 64));
        d.icon = Pointer(def, off.defIcon);
        d.shown = !hide && !d.name.empty();
        g_disciplines.push_back(std::move(d));
    }
    g_alwaysOpen = ReadArray<uint8_t>(data, off.defaultOpen, kDisciplines);

    std::unordered_set<void*> hidden;
    for (int32_t o : {off.hidden, off.moreHidden})
        for (void* cls : ReadArray<void*>(data, o, kMaxSkills)) hidden.insert(cls);

    std::unordered_map<const void*, int> byClass;
    std::vector<std::vector<void*>> needs;
    for (void* entry : ReadArray<void*>(data, off.entries, kMaxSkills)) {
        if (!entry || !ue::IsA(entry, "PrimalEngramEntry")) continue;
        void* cls = ue::ClassOf(entry);
        if (!cls || hidden.contains(cls) || byClass.contains(cls)) continue;
        // Its tree: the first one the game shows.
        int tree = -1;
        for (uint8_t d : ReadArray<uint8_t>(entry, off.disciplines, kDisciplines))
            if (tree < 0 && d < g_disciplines.size() && g_disciplines[d].shown) tree = d;
        if (tree < 0) continue;

        state::Skill s;
        s.cls = cls;
        s.discipline = tree;
        s.name = Trim(ue::ReadFString(entry, off.name, 128));
        if (s.name.empty()) s.name = ue::ObjectName(cls);
        s.description = Trim(ue::ReadFString(entry, off.description, 2000));
        s.icon = Pointer(entry, off.icon);
        s.cost = CallInt(fnCost, entry);
        s.level = CallInt(fnLevel, entry);
        s.manual = Flag(entry, "bCanBeManuallyUnlocked");
        for (uint8_t d : ReadArray<uint8_t>(entry, off.opens, kDisciplines))
            if (d < g_disciplines.size()) s.opens.push_back(d);

        ue::TArray<uint8_t> items{};
        if (SafeRead(entry, off.items, items) && items.data && items.num > 0 && items.num <= kMaxArray)
            for (int i = 0; i < items.num; ++i) {
                void* item = ue::DefaultObject(Pointer(items.data, i * off.itemSize + off.itemClass));
                state::SkillItem it{Trim(ue::ReadFString(item, off.itemName, 128)), Pointer(item, off.itemIcon)};
                if (!it.name.empty()) s.items.push_back(std::move(it));
            }

        // One set of required skills, all needed. The game allows several alternative sets
        // but its data has none; `available` would still be right for them, as the game
        // itself is asked.
        std::vector<void*> required;
        ue::TArray<uint8_t> sets{};
        if (SafeRead(entry, off.sets, sets) && sets.data && sets.num > 0 && sets.num <= kMaxArray)
            required = ReadArray<void*>(sets.data, off.setEntries, kMaxArray);

        byClass[cls] = int(g_list.size());
        g_list.push_back(std::move(s));
        g_entries.push_back({entry, Flag(entry, "bHideUnlessUnlocked")});
        needs.push_back(std::move(required));
    }
    for (size_t i = 0; i < g_list.size(); ++i)
        for (void* cls : needs[i])
            if (auto it = byClass.find(cls); it != byClass.end() && it->second != int(i)) g_list[i].needs.push_back(it->second);

    auto count = [](size_t d) {
        return std::count_if(g_list.begin(), g_list.end(), [&](const state::Skill& s) { return s.discipline == int(d); });
    };
    static int logged = 0;
    const bool say = ++logged <= 3;
    if (say) log::Info("skills: {} skills", g_list.size());
    for (size_t d = 0; d < g_disciplines.size(); ++d) {
        if (!g_disciplines[d].shown) continue;
        auto n = count(d);
        g_disciplines[d].shown = n > 0;  // a discipline without skills isn't worth a tab
        if (say) log::Info("skills:   {} {}: {}", d, g_disciplines[d].name, n);
    }
}

// What's learned and what can be. Only handed out anew when something changed.
void Refresh(void* ps) {
    bool changed = !g_shared;
    for (size_t d = 0; d < g_disciplines.size(); ++d)
        g_disciplines[d].open = std::find(g_alwaysOpen.begin(), g_alwaysOpen.end(), uint8_t(d)) != g_alwaysOpen.end() ||
                                CallHasDiscipline(ps, int(d));
    for (size_t i = 0; i < g_list.size(); ++i) {
        state::Skill& s = g_list[i];
        bool learned = CallHasSkill(ps, s.cls);
        bool available = !learned && s.manual && CallMeets(g_entries[i].object, ps, true);
        changed |= learned != s.learned || available != s.available;
        s.learned = learned;
        s.available = available;
    }
    if (!changed) return;
    // Secret skills stay out until they're learned, so the indices in `needs` move up.
    auto copy = std::make_shared<std::vector<state::Skill>>();
    std::vector<int> index(g_list.size(), -1);
    for (size_t i = 0; i < g_list.size(); ++i) {
        if (g_entries[i].hideUnlessLearned && !g_list[i].learned) continue;
        index[i] = int(copy->size());
        copy->push_back(g_list[i]);
    }
    for (state::Skill& s : *copy) {
        for (int& n : s.needs) n = index[size_t(n)];
        std::erase(s.needs, -1);
    }
    g_shared = std::move(copy);
}

// --- The game's page ---------------------------------------------------------------------------

void* g_hiddenRoot = nullptr;  // the page's root widget while collapsed, and what it was before
uint8_t g_hiddenWas = 0;

void ShowGamePage() {
    if (g_hiddenRoot && ue::IsLive(g_hiddenRoot) && ue::IsA(g_hiddenRoot, "Widget")) CallSetVisibility(g_hiddenRoot, g_hiddenWas);
    g_hiddenRoot = nullptr;
}

// Only what's inside the page is hidden, so the page keeps the focus and its keys still
// close it. Rechecked every tick: the page may show it again itself.
bool HideGamePage(void* page) {
    void* root = Pointer(Pointer(page, off.widgetTree), off.rootWidget);
    uint8_t vis = 0;
    if (!root || !ue::IsA(root, "Widget") || !SafeRead(root, off.visibility, vis)) return false;
    if (vis == kCollapsed) return true;
    g_hiddenRoot = root;
    g_hiddenWas = vis;
    return CallSetVisibility(root, kCollapsed);
}

void* PlayerState() {
    void* ps = Pointer(ue::LocalPlayerController(), off.playerState);
    return ps && ue::IsA(ps, "ShooterPlayerState") ? ps : nullptr;
}

// --- Learning ----------------------------------------------------------------------------------

std::mutex g_mutex;
std::vector<const void*> g_requested;  // guarded by g_mutex
std::deque<const void*> g_queue;       // game thread
bool g_sent = false;                   // the front one has been asked for
ULONGLONG g_since = 0;                 // when the front one came up

}  // namespace

bool Init() {
    off.singleton = pdb::Offset("UEngine", "GameSingleton");
    off.gameData = pdb::Offset("UPrimalGlobals", "PrimalGameData");
    off.gameDataOverride = pdb::Offset("UPrimalGlobals", "PrimalGameDataOverride");
    off.entries = pdb::Offset("UPrimalGameData", "EngramBlueprintEntries");
    off.definitions = pdb::Offset("UPrimalGameData", "EngramDisciplineDefinitions");
    off.defaultOpen = pdb::Offset("UPrimalGameData", "DefaultUnlockedDisciplines");
    off.hidden = pdb::Offset("UPrimalGameData", "HiddenEngramBlueprintClasses");
    off.moreHidden = pdb::Offset("UPrimalGameData", "AdditionalHiddenEngramBlueprintClasses");
    off.defSize = int32_t(pdb::SizeOf("FDisciplineDefinition"));
    off.defName = pdb::Offset("FDisciplineDefinition", "DisciplineName");
    off.defIcon = pdb::Offset("FDisciplineDefinition", "DisciplineIcon");
    off.defHide = pdb::Offset("FDisciplineDefinition", "bHideDiscipline");
    off.name = pdb::Offset("UPrimalEngramEntry", "DescriptiveNameBase");
    off.description = pdb::Offset("UPrimalEngramEntry", "ExtraEngramDescription");
    off.icon = pdb::Offset("UPrimalEngramEntry", "EngramIcon");
    off.sets = pdb::Offset("UPrimalEngramEntry", "EngramRequirementSets");
    off.items = pdb::Offset("UPrimalEngramEntry", "EngramItems");
    off.disciplines = pdb::Offset("UPrimalEngramEntry", "EngramDisciplines");
    off.opens = pdb::Offset("UPrimalEngramEntry", "EngramDisciplinesToUnlock");
    off.setEntries = pdb::Offset("FEngramEntries", "EngramEntries");
    off.itemSize = int32_t(pdb::SizeOf("FEngramItemEntry"));
    off.itemClass = pdb::Offset("FEngramItemEntry", "EngramItem");
    off.itemName = pdb::Offset("UPrimalItem", "DescriptiveNameBase");
    off.itemIcon = pdb::Offset("UPrimalItem", "ItemIcon");
    off.playerState = pdb::Offset("AController", "PlayerState");
    off.points = pdb::Offset("AShooterPlayerState", "FreeEngramPoints");
    off.widgetTree = pdb::Offset("UUserWidget", "WidgetTree");
    off.rootWidget = pdb::Offset("UWidgetTree", "RootWidget");
    off.visibility = pdb::Offset("UWidget", "Visiblity");  // sic, the engine's spelling

    fnHasSkill = reinterpret_cast<HasSkillFn>(pdb::Address("AShooterPlayerState::HasSkill", 1));
    fnHasDiscipline = reinterpret_cast<HasDisciplineFn>(pdb::Address("AShooterPlayerState::HasDiscipline", 1));
    fnMeets = reinterpret_cast<MeetsFn>(pdb::Address("UPrimalEngramEntry::MeetsEngramRequirements", 4));
    fnCost = reinterpret_cast<EntryIntFn>(pdb::Address("UPrimalEngramEntry::GetRequiredEngramPoints", 0));
    fnLevel = reinterpret_cast<EntryIntFn>(pdb::Address("UPrimalEngramEntry::GetRequiredLevel", 0));
    fnLearn = reinterpret_cast<LearnFn>(pdb::Address("AShooterPlayerState::ServerRequestApplyEngramPoints", 2));
    fnSetVisibility = reinterpret_cast<SetVisibilityFn>(pdb::Address("UWidget::SetVisibility", 1));

    g_ok = fnHasSkill && fnHasDiscipline && fnMeets && fnCost && fnLevel && fnLearn && fnSetVisibility && off.defSize > 0 &&
           off.itemSize > 0;
    for (int32_t o : {off.singleton,  off.gameData,    off.gameDataOverride, off.entries,    off.definitions, off.defaultOpen,
                      off.defName,    off.defIcon,     off.defHide,          off.name,       off.description, off.icon,
                      off.sets,       off.items,       off.disciplines,      off.opens,      off.setEntries,  off.itemClass,
                      off.itemName,   off.itemIcon,    off.playerState,      off.points,     off.widgetTree,  off.rootWidget,
                      off.visibility, off.hidden})
        g_ok &= o >= 0;
    if (!g_ok) log::Error("skills: required symbols missing; the game's skill page stays");
    return g_ok;
}

void Read(state::Skills& out) {
    if (!g_ok) return;
    const bool enabled = config::UiEnabled() && config::GetBool("skills:enabled", true);
    if (!enabled) ShowGamePage();
    void* page = hub::OpenPage(state::HubTab::Skills);
    if (!page || !ue::IsA(page, "UI_SkillTreeMenu")) {
        g_page = nullptr;
        return;
    }
    out.open = true;
    void* ps = PlayerState();
    if (!enabled || !ps) {
        g_page = nullptr;
        return;
    }

    // The trees are read once per visit; what's learned twice a second, and at once when the
    // points change.
    static ULONGLONG refreshed = 0;
    static int lastPoints = -1;
    SafeRead(ps, off.points, out.points);
    const ULONGLONG now = GetTickCount64();
    if (page != g_page) {
        g_page = page;
        g_shared.reset();
        ReadTrees();
    }
    if (g_list.empty()) return;  // nothing to show: the game's page stays
    if (!g_shared || now - refreshed > 500 || out.points != lastPoints) {
        Refresh(ps);
        refreshed = now;
        lastPoints = out.points;
    }
    out.disciplines = g_disciplines;
    out.list = g_shared;
    out.ours = HideGamePage(page);
}

void Learn(std::vector<const void*> classes) {
    std::lock_guard lock(g_mutex);
    g_requested = std::move(classes);
}

void Update() {
    std::vector<const void*> requested;
    {
        std::lock_guard lock(g_mutex);
        requested.swap(g_requested);
    }
    const ULONGLONG now = GetTickCount64();
    if (!requested.empty() && g_queue.empty()) {
        g_queue.assign(requested.begin(), requested.end());
        g_sent = false;
        g_since = now;
    }
    if (g_queue.empty()) return;
    void* ps = PlayerState();
    if (!g_page || !ps) {  // the page was closed
        g_queue.clear();
        return;
    }
    // In single player a request is carried out on the spot, so the whole path goes in one
    // tick; from a server the answer takes a moment.
    while (!g_queue.empty()) {
        const void* cls = g_queue.front();
        auto it = std::find_if(g_list.begin(), g_list.end(), [&](const state::Skill& s) { return s.cls == cls; });
        if (it == g_list.end()) {  // not one of the current skills
            g_queue.clear();
            return;
        }
        if (CallHasSkill(ps, cls)) {
            if (g_sent) log::Info("skills: learned {}", it->name);
            g_queue.pop_front();
            g_sent = false;
            g_since = now;
            continue;
        }
        if (!g_sent && CallMeets(g_entries[size_t(it - g_list.begin())].object, ps, false)) {
            g_sent = true;
            if (!CallLearn(ps, cls, it->discipline)) {
                log::Error("skills: the request to learn {} failed", it->name);
                g_queue.clear();
                return;
            }
            if (CallHasSkill(ps, cls)) continue;
        } else if (now - g_since > 3000) {
            log::Error("skills: {} {}", it->name, g_sent ? "wasn't learned" : "can't be learned");
            g_queue.clear();
        }
        return;
    }
}

}  // namespace af::skills
