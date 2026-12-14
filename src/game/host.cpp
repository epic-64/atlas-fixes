#include "game/host.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <exception>
#include <functional>
#include <iterator>
#include <limits>
#include <mutex>
#include <utility>
#include <vector>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "core/save_backup.h"
#include "game/rules.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::host {
namespace {

struct {
    int32_t closing = -1, visibility = -1;                                   // UPrimalUI, UWidget
    int32_t worlds = -1, mods = -1, activeMods = -1, loadedMods = -1;        // UUI_HostSession, arrays
    int32_t play = -1, listen = -1, accept = -1, cancel = -1;                // ... buttons
    int32_t pushMod = -1, popMod = -1, updateMods = -1;
    int32_t sessionName = -1, password = -1, maxPlayers = -1, progress = -1;  // ... text
    int32_t deleteIndex = -1, dialog = -1;                                   // ... what a dialog is about
    int32_t enName = -1, enMap = -1, enMod = -1, enId = -1, enButton = -1;   // UDataListEntryButton_HostSession
    int32_t boxText = -1, blockText = -1, displayString = -1;                // UEditableTextBox, UTextBlock, FText
} off;
std::vector<int32_t> g_fields, g_sliders;  // by rules::All()

struct GameString {  // FString
    wchar_t* data = nullptr;
    int32_t num = 0, max = 0;
};
struct alignas(8) GameText {  // FText
    uint8_t bytes[0x40] = {};
};

using TickFn = void(__fastcall*)(void* menu, void* geometry, float delta);
using MenuFn = void(__fastcall*)(void* menu);
using MenuWidgetFn = void(__fastcall*)(void* menu, void* widget);
using MenuStringFn = void(__fastcall*)(void* menu, GameString* out);
using MenuIndexFn = int(__fastcall*)(void* menu);
using GetNumberFn = float(__fastcall*)(void* menu, void* box);
using MallocFn = void*(__fastcall*)(size_t bytes, uint32_t align);
using FreeFn = void(__fastcall*)(void* memory);
// Strings and texts passed by value are hidden references, and freed by whoever gets them.
using TextFromStringFn = void*(__fastcall*)(GameText* out, GameString* string);
using SetTextFn = void(__fastcall*)(void* box, GameText* text);
using SetSliderFn = void(__fastcall*)(void* slider, float value);
using IsCheckedFn = bool(__fastcall*)(const void* box);
using SetCheckedFn = void(__fastcall*)(void* box, bool on);
using SetVisibilityFn = void(__fastcall*)(void* widget, const uint8_t* visibility);

TickFn origTick = nullptr;
MenuFn fnSaveSettings = nullptr, fnDialogAccepted = nullptr;
MenuWidgetFn fnClicked = nullptr, fnWorldSelected = nullptr, fnModSelected = nullptr, fnActiveModSelected = nullptr;
MenuStringFn fnUpdateSettings = nullptr;
MenuIndexFn fnSelectedWorld = nullptr;
GetNumberFn fnGetNumber = nullptr;
MallocFn fnMalloc = nullptr;
FreeFn fnFree = nullptr;
TextFromStringFn fnTextFromString = nullptr;
SetTextFn fnSetText = nullptr;
SetSliderFn fnSetSlider = nullptr;
IsCheckedFn fnIsChecked = nullptr;
SetCheckedFn fnSetChecked = nullptr;
SetVisibilityFn fnSetVisibility = nullptr;
bool g_ok = false;

constexpr uint8_t kHitTestInvisible = 3;    // drawn and ticking, but the mouse goes through it
constexpr int kDeleteSingleplayerSave = 3;  // UUI_HostSession::ConfirmationDialogHostSessionOptions

// Game thread only.
void* g_ticked = nullptr;  // the menu that ticked last
uint64_t g_frame = 0, g_tickedAt = 0;
void* g_menu = nullptr;  // the one we've been reading
bool g_passive = false;  // it's out of the mouse's reach
uint8_t g_visibility = 0;
std::vector<float> g_values;
ULONGLONG g_valuesAt = 0, g_savesAt = 0, g_startedAt = 0, g_updateAskedAt = 0;
bool g_failed = false;

using save_backup::Save;
std::vector<std::pair<std::string, Save>> g_saves;  // by map

// The chosen world's backups, read again when that or they change.
std::vector<state::StartBackup> g_backups;
std::string g_backupsOf;
bool g_backupsRead = false, g_backupFailed = false;
std::string g_backupNote;

std::mutex g_mutex;
std::vector<std::function<void(void* menu)>> g_requests;
std::vector<std::pair<int, float>> g_ruleRequests;  // the latest value of each

// --- Calls into the game -------------------------------------------------------------------

template <typename Fn>
bool Guarded(Fn fn) {
    __try {
        fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* Field(const void* object, int32_t offset) {
    void* p = nullptr;
    SafeRead(object, offset, p);
    return p;
}

bool Click(void* menu, int32_t button) {
    void* widget = Field(menu, button);
    return widget && Guarded([&] { fnClicked(menu, widget); });
}

bool SetText(void* box, const std::string& utf8) {
    if (!box) return false;
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);  // the terminator too
    if (n <= 0) return false;
    GameString string;
    string.data = static_cast<wchar_t*>(fnMalloc(size_t(n) * sizeof(wchar_t), 0));
    if (!string.data) return false;
    string.num = string.max = n;
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, string.data, n);
    GameText text;
    return Guarded([&] {
        fnTextFromString(&text, &string);
        fnSetText(box, &text);
    });
}

std::string ReadText(const void* widget, int32_t offset) {
    void* string = nullptr;
    if (offset < 0 || !SafeRead(widget, offset + off.displayString, string)) return {};
    return ue::ReadFString(string, 0, 200);
}

bool SaveSettings(void* menu) {  // writes what the menu shows to the game's ini files
    GameString unused;
    const bool ok = Guarded([&] { fnUpdateSettings(menu, &unused); }) && Guarded([&] { fnSaveSettings(menu); });
    if (unused.data) fnFree(unused.data);
    return ok;
}

// --- The menu ------------------------------------------------------------------------------

void __fastcall TickDetour(void* menu, void* geometry, float delta) {
    g_ticked = menu;
    g_tickedAt = g_frame;
    origTick(menu, geometry, delta);
}

// The menu, if it's on the screen: only then does it tick.
void* OpenMenu() {
    if (!g_ticked || g_frame - g_tickedAt > 2) return nullptr;
    uint8_t closing = 0;
    if (!ue::IsLive(g_ticked) || !ue::IsA(g_ticked, "UI_HostSession") || !SafeRead(g_ticked, off.closing, closing) || closing) return nullptr;
    return g_ticked;
}

// Our screen covers the menu. It has to stay visible to tick, so it only stops minding the mouse.
void SetPassive(void* menu, bool passive) {
    if (passive == g_passive) return;
    g_passive = passive;
    if (passive && (!SafeRead(menu, off.visibility, g_visibility) || g_visibility == kHitTestInvisible)) g_visibility = 0;
    const uint8_t to = passive ? kHitTestInvisible : g_visibility;
    if (!Guarded([&] { fnSetVisibility(menu, &to); })) log::Error("start screen: changing the menu's visibility failed");
}

std::vector<void*> Entries(void* menu, int32_t list) {
    ue::TArray<void*> array{};
    if (!SafeRead(menu, list, array) || !array.data || array.num <= 0 || array.num > 2000) return {};
    std::vector<void*> out(size_t(array.num));
    if (!SafeCopy(out.data(), array.data, out.size() * sizeof(void*))) return {};
    return out;
}

uint64_t IdOf(const void* entry) {
    uint64_t id = 0;
    SafeRead(entry, off.enId, id);
    return id;
}

std::vector<state::StartMod> Mods(void* menu, int32_t list) {
    std::vector<state::StartMod> out;
    for (void* entry : Entries(menu, list)) {
        state::StartMod mod{IdOf(entry), ue::ReadFString(entry, off.enName, 120)};
        if (mod.name.empty()) mod.name = ue::ReadFString(entry, off.enMod, 120);
        if (mod.name.empty()) mod.name = "Mod " + std::to_string(mod.id);
        out.push_back(std::move(mod));
    }
    return out;
}

void ReadValues(void* menu) {
    const auto& rules = rules::All();
    g_values.assign(rules.size(), std::numeric_limits<float>::quiet_NaN());
    for (size_t i = 0; i < rules.size(); ++i) {
        void* widget = Field(menu, g_fields[i]);
        if (!widget) continue;
        Guarded([&] { g_values[i] = rules[i].kind == rules::Kind::Switch ? (fnIsChecked(widget) ? 1.0f : 0.0f) : fnGetNumber(menu, widget); });
    }
}

void WriteRule(void* menu, int index, float value) {
    const rules::Rule& rule = rules::All()[size_t(index)];
    void* widget = Field(menu, g_fields[size_t(index)]);
    if (!widget) return;
    bool ok;
    if (rule.kind == rules::Kind::Switch) {
        ok = Guarded([&] { fnSetChecked(widget, value > 0.5f); });
    } else {
        ok = SetText(widget, rules::GameText(rule, value));  // the box is what the game goes by
        if (void* slider = Field(menu, g_sliders[size_t(index)]); slider && rule.high > rule.low)
            Guarded([&] { fnSetSlider(slider, std::clamp((value - rule.low) / (rule.high - rule.low), 0.0f, 1.0f)); });
    }
    if (!ok) log::Error("start screen: setting \"{}\" failed", rule.name);
}

// --- Saves ---------------------------------------------------------------------------------

// The game's own names: Ocean's folder has no prefix. "" if the map's name makes no sense.
std::string WorldFolder(const std::string& map) {
    const std::string folder = map == "Ocean" ? "SavedAtlasLocal" : map + "SavedAtlasLocal";
    if (map.empty() || folder.find_first_of("/\\:") != std::string::npos || std::any_of(folder.begin(), folder.end(), [](char c) { return c < 0; })) return {};
    return folder;
}

const Save& SaveOf(const std::string& map) {
    for (const auto& [of, save] : g_saves)
        if (of == map) return save;
    const std::string folder = WorldFolder(map);
    return g_saves.emplace_back(map, folder.empty() ? Save{} : save_backup::ReadSave(save_backup::SavedFolder() / folder)).second;
}

const std::vector<state::StartBackup>& BackupsOf(const std::string& map) {
    if (g_backupsRead && g_backupsOf == map) return g_backups;
    if (g_backupsOf != map) g_backupNote.clear();
    g_backupsRead = true;
    g_backupsOf = map;
    g_backups.clear();
    try {
        for (const save_backup::Backup& b : save_backup::List(save_backup::SavedFolder(), WorldFolder(map)))
            g_backups.push_back({b.name, b.dated, b.kept, b.madeAt, b.save.at, b.bytes, b.worlds, b.save.x, b.save.y, b.current});
    } catch (const std::exception& e) {
        log::Error("start screen: reading the backups failed: {}", e.what());
    }
    return g_backups;
}

// Runs on the game thread, so no world can start while files are being moved.
void WithBackups(const std::function<bool()>& action, const char* done, const char* failed) {
    bool ok = false;
    if (g_startedAt) {
        log::Error("start screen: a world is starting, the backups have to wait");
    } else {
        try {
            ok = action();
        } catch (const std::exception& e) {
            log::Error("start screen: {}", e.what());
        }
    }
    g_backupNote = ok ? done : failed;
    g_backupFailed = !ok;
    g_backupsRead = false;
    g_saves.clear();
}

// --- Requests ------------------------------------------------------------------------------

void Ask(std::function<void(void*)> request) {
    std::lock_guard lock(g_mutex);
    if (g_requests.size() < 64) g_requests.push_back(std::move(request));
}

void Started(bool ok) {
    g_startedAt = ok ? GetTickCount64() : 0;
    g_failed = !ok;
    if (!ok) log::Error("start screen: starting the world failed");
}

void RunSetMod(void* menu, uint64_t id, bool on) {
    for (void* entry : Entries(menu, on ? off.mods : off.activeMods)) {
        void* button = IdOf(entry) == id ? Field(entry, off.enButton) : nullptr;
        if (!button) continue;
        const bool ok = Guarded([&] { (on ? fnModSelected : fnActiveModSelected)(menu, button); }) && Click(menu, on ? off.pushMod : off.popMod);
        log::Info("start screen: mod {} {}: {}", id, on ? "on" : "off", ok ? "done" : "failed");
        return;
    }
    log::Error("start screen: mod {} not found", id);
}

// Moves one element of a game array, keeping all the others in order.
template <typename T>
void MoveElement(void* menu, int32_t list, int from, int to) {
    ue::TArray<T> array{};
    if (!SafeRead(menu, list, array) || !array.data || from < 0 || to < 0 || from >= array.num || to >= array.num) return;
    Guarded([&] {
        if (from < to) std::rotate(array.data + from, array.data + from + 1, array.data + to + 1);
        else std::rotate(array.data + to, array.data + from, array.data + from + 1);
    });
}

void RunMoveMod(void* menu, uint64_t id, int place) {
    const std::vector<void*> entries = Entries(menu, off.activeMods);
    const auto it = std::find_if(entries.begin(), entries.end(), [&](void* e) { return IdOf(e) == id; });
    if (it == entries.end()) return;
    place = std::clamp(place, 0, int(entries.size()) - 1);
    // The menu keeps the mods twice: the rows, which the world loads by, and the ids it fills
    // the rows from. The ids can hold mods that aren't installed, so their places may differ.
    ue::TArray<uint64_t> ids{};
    std::vector<uint64_t> known;
    if (SafeRead(menu, off.loadedMods, ids) && ids.data && ids.num > 0 && ids.num < 2000) {
        known.resize(size_t(ids.num));
        if (!SafeCopy(known.data(), ids.data, known.size() * sizeof(uint64_t))) known.clear();
    }
    const auto from = std::find(known.begin(), known.end(), id);
    const auto to = std::find(known.begin(), known.end(), IdOf(entries[size_t(place)]));
    if (from != known.end() && to != known.end()) MoveElement<uint64_t>(menu, off.loadedMods, int(from - known.begin()), int(to - known.begin()));
    MoveElement<void*>(menu, off.activeMods, int(it - entries.begin()), place);
}

}  // namespace

bool Init() {
    off.closing = pdb::Offset("UPrimalUI", "bIsClosing");
    off.visibility = pdb::Offset("UWidget", "Visiblity");  // sic, the engine's spelling
    auto menu = [](const char* field) { return pdb::Offset("UUI_HostSession", field); };
    off.worlds = menu("EntryWidgets");
    off.mods = menu("ModEntryWidgets");
    off.activeMods = menu("ActiveModEntryWidgets");
    off.loadedMods = menu("LoadedActiveMods");
    off.play = menu("HostButton");
    off.listen = menu("HostListenButton");
    off.accept = menu("PasswordAcceptButton");
    off.cancel = menu("CancelButton");
    off.pushMod = menu("PushModButton");
    off.popMod = menu("PopModButton");
    off.updateMods = menu("UpdateModsButton");
    off.sessionName = menu("SessionNameTextField");
    off.password = menu("PasswordTextField");
    off.maxPlayers = menu("ListenServerMaxPlayersLabel");
    off.progress = menu("ProgressTextBlock");
    off.deleteIndex = menu("LastDeleteSelectedIndex");
    off.dialog = menu("CurrentDialogOption");
    auto entry = [](const char* field) { return pdb::Offset("UDataListEntryButton_HostSession", field); };
    off.enName = entry("DisplayName");
    off.enMap = entry("MapName");
    off.enMod = entry("ModName");
    off.enId = entry("ModItemId");
    off.enButton = entry("Button");
    off.boxText = pdb::Offset("UEditableTextBox", "Text");
    off.blockText = pdb::Offset("UTextBlock", "Text");
    off.displayString = pdb::Offset("FText", "DisplayString");

    auto find = [](auto& fn, const char* name, int params = -1) { fn = reinterpret_cast<std::decay_t<decltype(fn)>>(pdb::Address(name, params)); };
    find(fnClicked, "UUI_HostSession::ClickedButton", 1);
    find(fnWorldSelected, "UUI_HostSession::SlotButtonSelected");
    find(fnModSelected, "UUI_HostSession::ModSelected");
    find(fnActiveModSelected, "UUI_HostSession::ActiveModSelected");
    find(fnUpdateSettings, "UUI_HostSession::UpdateSettings");
    find(fnSaveSettings, "UUI_HostSession::SaveSettings");
    find(fnDialogAccepted, "UUI_HostSession::ConfirmationDialogAccepted");
    find(fnSelectedWorld, "UUI_HostSession::GetSelectedSlotButtonIndex");
    find(fnGetNumber, "UUI_HostSession::GetNumericValue");
    find(fnMalloc, "FMemory::Malloc");
    find(fnFree, "FMemory::Free", 1);
    find(fnTextFromString, "FText::FromString");
    find(fnSetText, "UEditableTextBox::SetText");
    find(fnSetSlider, "USlider::SetValue");
    find(fnIsChecked, "UCheckBox::IsChecked");
    find(fnSetChecked, "UCheckBox::SetIsChecked");
    find(fnSetVisibility, "UWidget::SetVisibility", 1);

    g_ok = fnClicked && fnWorldSelected && fnModSelected && fnActiveModSelected && fnUpdateSettings && fnSaveSettings && fnDialogAccepted &&
           fnSelectedWorld && fnGetNumber && fnMalloc && fnFree && fnTextFromString && fnSetText && fnSetSlider && fnIsChecked && fnSetChecked &&
           fnSetVisibility && pdb::SizeOf("FText") <= sizeof(GameText);
    if (!g_ok) log::Error("start screen: a function is missing");
    static_assert(sizeof(off) % sizeof(int32_t) == 0);
    const int32_t* fields = reinterpret_cast<const int32_t*>(&off);
    for (size_t i = 0; i < sizeof(off) / sizeof(int32_t); ++i)
        if (fields[i] < 0) {
            log::Error("start screen: field {} not found", i);
            g_ok = false;
        }
    for (const rules::Rule& r : rules::All()) {
        g_fields.push_back(menu(r.field));
        g_sliders.push_back(r.slider ? menu(r.slider) : -1);
        if (g_fields.back() < 0) log::Error("start screen: no field {}", r.field);
    }
    if (g_ok) g_ok = hooks::Install("UUI_HostSession::Tick_Implementation", pdb::Address("UUI_HostSession::Tick_Implementation"), &TickDetour, &origTick);
    return g_ok;
}

void Read(state::Start& out) {
    if (!g_ok) return;
    ++g_frame;
    void* menu = OpenMenu();
    if (!menu) {
        g_menu = nullptr;
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (menu != g_menu) {
        g_menu = menu;
        g_passive = false;
        g_failed = false;
        g_startedAt = g_valuesAt = g_updateAskedAt = 0;
        g_saves.clear();
        g_backupsRead = false;
        g_backupNote.clear();
        static int opened = 0;
        if (++opened <= 5)
            log::Info("start screen: menu open, {} worlds, {} mods, {} on", Entries(menu, off.worlds).size(), Entries(menu, off.mods).size(),
                      Entries(menu, off.activeMods).size());
    }
    out.open = true;
    out.ours = config::UiEnabled() && config::GetBool("start:enabled", true);
    SetPassive(menu, out.ours);
    if (!out.ours) return;

    if (g_startedAt && now - g_startedAt > 15000) {  // it should be gone by now
        g_startedAt = 0;
        g_failed = true;
        log::Error("start screen: the world didn't start");
    }
    out.starting = g_startedAt != 0;
    out.failed = g_failed;

    int selected = -1;
    Guarded([&] { selected = fnSelectedWorld(menu); });
    for (void* entry : Entries(menu, off.worlds)) {
        state::StartWorld w;
        w.name = ue::ReadFString(entry, off.enName, 80);
        w.map = ue::ReadFString(entry, off.enMap, 120);
        w.mod = ue::ReadFString(entry, off.enMod, 80);
        if (w.name.empty()) w.name = w.map;
        w.selected = int(out.worlds.size()) == selected;
        const Save& save = SaveOf(w.map);
        w.saved = save.there;
        w.savedAt = save.at;
        w.x = save.x;
        w.y = save.y;
        out.worlds.push_back(std::move(w));
    }
    if (selected >= 0 && selected < int(out.worlds.size())) {
        out.backups = BackupsOf(out.worlds[size_t(selected)].map);
        out.backupNote = g_backupNote;
        out.backupFailed = g_backupFailed;
    }
    out.keepBackups = save_backup::Keep();
    if (!g_valuesAt || now - g_valuesAt > 500) {
        g_valuesAt = now;
        ReadValues(menu);
    }
    out.rules = g_values;
    out.on = Mods(menu, off.activeMods);
    out.off = Mods(menu, off.mods);
    std::erase_if(out.off, [&](const state::StartMod& m) { return std::any_of(out.on.begin(), out.on.end(), [&](const auto& o) { return o.id == m.id; }); });
    if (g_updateAskedAt) {
        void* progress = Field(menu, off.progress);
        uint8_t shown = 1;  // the game hides it once it's done
        if (SafeRead(progress, off.visibility, shown) && shown != 1 && shown != 2) out.updating = ReadText(progress, off.blockText);
        if (out.updating.empty() && now - g_updateAskedAt < 2000) out.updating = "Looking for updates";
    }
    out.sessionName = ReadText(Field(menu, off.sessionName), off.boxText);
    if (void* box = Field(menu, off.maxPlayers)) Guarded([&] { out.maxPlayers = int(fnGetNumber(menu, box)); });
}

void SelectWorld(int index) {
    Ask([=](void* menu) {
        const auto worlds = Entries(menu, off.worlds);
        if (index < 0 || index >= int(worlds.size())) return;
        void* button = Field(worlds[size_t(index)], off.enButton);
        if (!button || !Guarded([&] { fnWorldSelected(menu, button); })) log::Error("start screen: choosing a world failed");
    });
}

void SetRule(int rule, float value) {
    if (rule < 0 || rule >= int(rules::All().size()) || !std::isfinite(value)) return;
    std::lock_guard lock(g_mutex);
    for (auto& [i, v] : g_ruleRequests)
        if (i == rule) {
            v = value;
            return;
        }
    g_ruleRequests.emplace_back(rule, value);
}

void SetMod(uint64_t id, bool on) {
    Ask([=](void* menu) { RunSetMod(menu, id, on); });
}

void MoveMod(uint64_t id, int place) {
    Ask([=](void* menu) { RunMoveMod(menu, id, place); });
}

void UpdateMods() {
    Ask([](void* menu) {
        g_updateAskedAt = GetTickCount64();
        if (!Click(menu, off.updateMods)) log::Error("start screen: updating the mods failed");
    });
}

void Play() {
    Ask([](void* menu) {
        log::Info("start screen: play");
        Started(Click(menu, off.play));
    });
}

void HostGame(std::string name, std::string password, int maxPlayers) {
    Ask([=](void* menu) {
        log::Info("start screen: host a session for {}", maxPlayers);
        if (maxPlayers > 0) SetText(Field(menu, off.maxPlayers), std::to_string(maxPlayers));
        // As by hand: the button opens the form, which is then filled in and accepted.
        Started(Click(menu, off.listen) && SetText(Field(menu, off.sessionName), name) && SetText(Field(menu, off.password), password) &&
                Click(menu, off.accept));
    });
}

void DeleteSave(int index, std::string map) {
    Ask([=](void* menu) {
        const auto worlds = Entries(menu, off.worlds);
        // Only ever the world the player said yes to.
        if (index < 0 || index >= int(worlds.size()) || ue::ReadFString(worlds[size_t(index)], off.enMap, 120) != map) {
            log::Error("start screen: the world to delete has moved");
            return;
        }
        // What the game's own "are you sure" does: it remembers the world, and this is the yes.
        const bool ok = Guarded([&] {
            auto* bytes = static_cast<uint8_t*>(menu);
            *reinterpret_cast<int32_t*>(bytes + off.deleteIndex) = index;
            *reinterpret_cast<int32_t*>(bytes + off.dialog) = kDeleteSingleplayerSave;
            fnDialogAccepted(menu);
        });
        g_saves.clear();
        g_backupsRead = false;
        log::Info("start screen: delete the save of {}: {}", map, ok && !SaveOf(map).there ? "done" : "failed");
    });
}

void BackUp() {
    Ask([](void*) {
        WithBackups(
            [] {
                std::string name;
                const auto saved = save_backup::SavedFolder();
                const auto made = save_backup::Make(saved, save_backup::Keep(), &name);
                return (made == save_backup::Made::New || made == save_backup::Made::Already) && save_backup::SetKept(saved, name, true);
            },
            "Backed up, and locked so it stays.", "The backup failed. The log says why.");
    });
}

void RestoreBackup(std::string id, std::string map) {
    Ask([=](void*) {
        WithBackups([&] { return save_backup::Restore(save_backup::SavedFolder(), id, WorldFolder(map), save_backup::Keep()); },
                    "Restored. What you had before is in the list too.", "Not restored. The log says why.");
    });
}

void KeepBackup(std::string id, bool keep) {
    Ask([=](void*) {
        WithBackups([&] { return save_backup::SetKept(save_backup::SavedFolder(), id, keep); }, "", "That didn't work. The log says why.");
    });
}

void DeleteBackup(std::string id) {
    Ask([=](void*) {
        WithBackups([&] { return save_backup::Delete(save_backup::SavedFolder(), id); }, "Backup deleted.", "The backup couldn't be deleted. The log says why.");
    });
}

void Back() {
    Ask([](void* menu) {
        if (!SaveSettings(menu)) log::Error("start screen: saving the rules failed");
        SetPassive(menu, false);
        if (!Click(menu, off.cancel)) log::Error("start screen: closing failed");
    });
}

void Update() {
    std::vector<std::function<void(void*)>> requests;
    std::vector<std::pair<int, float>> values;
    {
        std::lock_guard lock(g_mutex);
        requests.swap(g_requests);
        values.swap(g_ruleRequests);
    }
    if (!g_ok || (requests.empty() && values.empty())) return;
    void* menu = OpenMenu();
    if (!menu) return;
    for (const auto& [rule, value] : values) WriteRule(menu, rule, value);  // first: "Play" may be among the others
    if (!values.empty()) g_valuesAt = 0;
    for (const auto& request : requests) {
        if (!OpenMenu()) return;  // the one before may have closed it
        request(menu);
    }
}

}  // namespace af::host
