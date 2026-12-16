#include "game/options.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <type_traits>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/option_list.h"
#include "game/safe_read.h"
#include "game/ue.h"
#include "game/widgets.h"

namespace af::options {
namespace {

using namespace af::widgets;

constexpr int kCustom = 4;              // "Custom" in the list of overall qualities
constexpr int kKeysPage = 2;            // of the menu's pages
constexpr ULONGLONG kApplyAfter = 400;  // ms without another change
constexpr ULONGLONG kPictureWait = 15000;  // ms to say that the new picture is fine

struct {
    int32_t closing = -1, tree = -1, root = -1;  // UPrimalUI, UUserWidget, UWidgetTree
    int32_t apply = -1, cancel = -1, width = -1, height = -1, pages = -1, keys = -1, pads = -1;
    int32_t kiWidget = -1, kiAction = -1, kiScale = -1, kiAssigned = -1;  // FKeyBindingItem
    int32_t actions = -1, axes = -1, consoleKeys = -1;                    // UInputSettings
    int32_t acName = -1, acKey = -1, axName = -1, axKey = -1, axScale = -1;
    int32_t paContext = -1, paCombos = -1;  // FGamepadInputContext
} off;

struct PadField {
    const char* field;
    const char* name;
    int32_t offset = -1;
};
PadField g_padFields[] = {
    {"FaceBottom", "A"},
    {"FaceRight", "B"},
    {"FaceLeft", "X"},
    {"FaceTop", "Y"},
    {"LeftStick", "Left stick"},
    {"RightStick", "Right stick"},
    {"DPad", "D-pad"},
    {"LeftBumper", "Left bumper"},
    {"RightBumper", "Right bumper"},
    {"LeftTrigger", "Left trigger"},
    {"RightTrigger", "Right trigger"},
    {"SpecialLeft", "View button"},
    {"SpecialRight", "Menu button"},
};

struct Key {  // FKey: the engine looks its details up when it needs them
    ue::FName name{};
    void* details = nullptr;
    void* owners = nullptr;
};
static_assert(sizeof(Key) == 0x18);

using TickFn = void(__fastcall*)(void* menu, void* geometry, float delta);
using ClickedFn = void(__fastcall*)(void* menu, void* widget);
using QualityFn = void(__fastcall*)(void* menu, GameString* unused);
using MenuFn = void(__fastcall*)(void* menu);
using BindFn = bool(__fastcall*)(void* menu, void* widget, Key* key);  // frees the key's details
using PageFn = void(__fastcall*)(void* switcher, int page);
using GetPageFn = int(__fastcall*)(const void* switcher);
using SettingsFn = void*(__fastcall*)();
using KeysFn = void*(__fastcall*)();
using KeyOfFn = Key*(__fastcall*)(void* keys, Key* out, uint16_t code, uint16_t character);

TickFn origTick = nullptr;
ClickedFn fnClicked = nullptr;
QualityFn fnQuality = nullptr;
MenuFn fnReset = nullptr;
BindFn fnBind = nullptr;
PageFn fnSetPage = nullptr;
GetPageFn fnGetPage = nullptr;
SettingsFn fnInputSettings = nullptr;
KeysFn fnKeys = nullptr;
KeyOfFn fnKeyOf = nullptr;

bool g_ok = false;
std::vector<int32_t> g_fields;  // by All()
int g_quality = -1, g_resolution = -1, g_window = -1, g_renderScale = -1;

void* g_ticked = nullptr;  // the menu that ticked last, and when
uint64_t g_tickedAt = 0, g_frame = 0;

void* g_menu = nullptr;   // the one we've been reading
bool g_covered = false;   // it isn't drawn, and out of the mouse's reach
bool g_cantHide = false;  // it stopped when it wasn't drawn
uint64_t g_coveredAt = 0;
uint8_t g_visibility = 0, g_rootVisibility = 0;
ULONGLONG g_valuesAt = 0, g_changedAt = 0;

using Choices = std::vector<std::vector<std::string>>;
std::vector<float> g_values;
std::shared_ptr<const Choices> g_choices;
std::shared_ptr<const std::vector<std::string>> g_keys;
std::shared_ptr<const std::vector<state::GamepadPage>> g_pads;
std::string g_keyNote;

struct Picture {
    int resolution = -1, window = -1;
    std::string width, height;
};
Picture g_before;           // to go back to
ULONGLONG g_pictureAt = 0;  // when the new one was set; 0 if there's nothing to ask

std::mutex g_mutex;
std::vector<std::function<void(void* menu)>> g_requests;
std::vector<std::pair<int, float>> g_wanted;  // the latest value of each

// --- The menu ------------------------------------------------------------------------------

void __fastcall TickDetour(void* menu, void* geometry, float delta) {
    g_ticked = menu;
    g_tickedAt = g_frame;
    origTick(menu, geometry, delta);
}

bool StillThere(void* menu) {
    uint8_t closing = 0;
    return menu && ue::IsLive(menu) && ue::IsA(menu, "UI_OptionsMenu") && SafeRead(menu, off.closing, closing) && !closing;
}

// The menu, if it's on the screen: only then does it tick.
void* OpenMenu() { return g_ticked && g_frame - g_tickedAt <= 2 && StillThere(g_ticked) ? g_ticked : nullptr; }

void* RootOf(void* menu) { return Field(Field(menu, off.tree), off.root); }

// Our screen covers the menu. It has to stay visible to tick, so it's what's in it that goes.
void Cover(void* menu, bool cover) {
    if (cover == g_covered) return;
    g_covered = cover;
    void* root = RootOf(menu);
    if (cover) {
        if (!Visibility(menu, g_visibility) || g_visibility == kHitTestInvisible) g_visibility = kVisible;
        if (!Visibility(root, g_rootVisibility) || g_rootVisibility == kCollapsed) g_rootVisibility = kVisible;
        g_coveredAt = g_frame;
    }
    bool ok = SetVisibility(menu, cover ? kHitTestInvisible : g_visibility);
    if (!g_cantHide) ok &= SetVisibility(root, cover ? kCollapsed : g_rootVisibility);
    if (!ok) log::Error("options: changing the menu's visibility failed");
}

bool Click(void* menu, int32_t button) {
    void* widget = Field(menu, button);
    return widget && Guarded([&] { fnClicked(menu, widget); });
}

void Apply(void* menu) {
    g_changedAt = 0;
    if (!Click(menu, off.apply)) log::Error("options: applying failed");
}

// --- Values --------------------------------------------------------------------------------

void* WidgetOf(void* menu, int option) { return Field(menu, g_fields[size_t(option)]); }

float ReadValue(void* menu, int index) {
    const Option& o = All()[size_t(index)];
    const float none = std::numeric_limits<float>::quiet_NaN();
    if (o.store == Store::Setting) return none;  // the screen reads those itself
    void* widget = WidgetOf(menu, index);
    uint8_t shown = 0;
    if (!widget || !Visibility(widget, shown) || shown == kCollapsed || shown == kHidden) return none;  // what can't be had
    if (o.kind == Kind::Action) return 0;
    if (o.store == Store::Box) {
        const std::string text = BoxText(widget);
        char* end = nullptr;
        const float value = std::strtof(text.c_str(), &end);
        return end == text.c_str() ? none : value;
    }
    if (o.store == Store::OnOff || o.kind == Kind::Choice) {
        const int at = Selected(widget);
        if (at < 0) return none;
        return o.kind == Kind::Choice ? float(at) : at == 0 ? 1.0f : 0.0f;
    }
    if (o.kind == Kind::Slider) return o.low + SliderValue(widget, none) * (o.high - o.low);
    return IsChecked(widget) == (o.store == Store::Widget) ? 1.0f : 0.0f;
}

bool WriteValue(void* menu, int index, float value) {
    const Option& o = All()[size_t(index)];
    void* widget = WidgetOf(menu, index);
    if (!widget) return false;
    if (o.store == Store::Box) {
        char text[32];
        snprintf(text, sizeof(text), "%.2f", std::clamp(value, o.low, o.high));
        return SetText(widget, text);
    }
    if (o.store == Store::OnOff) return Select(widget, value > 0.5f ? 0 : 1);
    if (o.kind == Kind::Choice) return Select(widget, int(std::lround(value)));
    if (o.kind == Kind::Slider) return SetSlider(widget, std::clamp((std::max(value, o.least) - o.low) / (o.high - o.low), 0.0f, 1.0f));
    return SetChecked(widget, (value > 0.5f) == (o.store == Store::Widget));
}

// The menu's answer to a new overall quality: it sets the others, and remembers which it was.
// For "High" it gives the render scale slider 90 where 0.9 is meant (Low 0.55, Medium 0.73,
// Epic 1), which is 9000%: put right here.
void QualityChosen(void* menu) {
    GameString unused;
    if (!Guarded([&] { fnQuality(menu, &unused); })) log::Error("options: setting the overall quality failed");
    void* scale = WidgetOf(menu, g_renderScale);
    const float value = SliderValue(scale, 0);
    if (scale && value > 1) {
        SetSlider(scale, value > 10 ? value / 100 : 1.0f);
        log::Info("options: render scale {:.0f}% from the quality preset put right to {:.0f}%", value * 100, SliderValue(scale, 0) * 100);
    }
}

// The two numbers of "1920x1080".
bool Numbers(const std::string& text, std::string& width, std::string& height) {
    std::vector<std::string> numbers;
    bool digit = false;
    for (const char c : text) {
        const bool was = digit;
        digit = c >= '0' && c <= '9';
        if (digit && !was) numbers.emplace_back();
        if (digit) numbers.back() += c;
    }
    if (numbers.size() < 2) return false;
    width = numbers[0];
    height = numbers[1];
    return true;
}

// Before the first change of the resolution or the window.
void RememberPicture(void* menu) {
    if (g_pictureAt) return;  // not kept yet: what's to go back to is from before that
    g_before.resolution = Selected(WidgetOf(menu, g_resolution));
    g_before.window = Selected(WidgetOf(menu, g_window));
    g_before.width = BoxText(Field(menu, off.width));
    g_before.height = BoxText(Field(menu, off.height));
}

void RestorePicture(void* menu) {
    g_pictureAt = 0;
    Select(WidgetOf(menu, g_resolution), g_before.resolution);
    Select(WidgetOf(menu, g_window), g_before.window);
    SetText(Field(menu, off.width), g_before.width);  // these are what the game goes by
    SetText(Field(menu, off.height), g_before.height);
    Apply(menu);
    g_valuesAt = 0;
    log::Info("options: the picture is back to {} x {}", g_before.width, g_before.height);
}

void Write(void* menu, int index, float value) {
    const Option& o = All()[size_t(index)];
    const bool picture = index == g_resolution || index == g_window;
    if (picture) RememberPicture(menu);
    bool ok = WriteValue(menu, index, value);
    if (ok && index == g_resolution) {
        const size_t at = size_t(std::lround(value));
        std::string width, height;
        ok = g_choices && at < (*g_choices)[size_t(index)].size() && Numbers((*g_choices)[size_t(index)][at], width, height) &&
             SetText(Field(menu, off.width), width) && SetText(Field(menu, off.height), height);
    }
    if (!ok) {
        log::Error("options: setting \"{}\" failed", o.name);
        return;
    }
    if (index == g_quality) {
        QualityChosen(menu);
    } else if (o.preset) {
        void* quality = WidgetOf(menu, g_quality);
        if (Selected(quality) != kCustom && Select(quality, kCustom)) QualityChosen(menu);
    }
    g_changedAt = GetTickCount64();
    if (picture) g_pictureAt = g_changedAt;
}

// --- Keys ----------------------------------------------------------------------------------

// A copy of a game array's contents.
std::vector<uint8_t> Items(const void* base, int32_t array, uint32_t size, int& count) {
    ue::TArray<uint8_t> items{};
    count = 0;
    if (!base || !size || !SafeRead(base, array, items) || !items.data || items.num <= 0 || items.num > 4000) return {};
    std::vector<uint8_t> out(size_t(items.num) * size);
    if (!SafeCopy(out.data(), items.data, out.size())) return {};
    count = items.num;
    return out;
}

template <typename T>
T At(const uint8_t* item, int32_t offset) {
    T value;
    memcpy(&value, item + offset, sizeof(T));
    return value;
}

bool Same(const std::string& a, const std::string& b) { return _stricmp(a.c_str(), b.c_str()) == 0; }

struct Binding {
    bool axis = false;
    std::string action;
    float scale = 0;
    void* widget = nullptr;
};

// The menu's keys, by KeyUses(); without a widget if this menu doesn't have it.
std::vector<Binding> Bindings(void* menu) {
    const auto& uses = KeyUses();
    std::vector<Binding> out(uses.size());
    int count = 0;
    const uint32_t size = pdb::SizeOf("FKeyBindingItem");
    const std::vector<uint8_t> items = Items(menu, off.keys, size, count);
    for (int i = 0; i < count; ++i) {
        const uint8_t* item = items.data() + size_t(i) * size;
        const std::string widget = ue::NameToString(At<ue::FName>(item, off.kiWidget));
        const auto use = std::find_if(uses.begin(), uses.end(), [&](const KeyUse& u) { return Same(u.widget, widget); });
        if (use == uses.end()) continue;
        Binding& b = out[size_t(use - uses.begin())];
        b.axis = At<uint32_t>(item, 0) & 1;
        b.action = ue::ReadFString(item, off.kiAction, 80);
        b.scale = At<float>(item, off.kiScale);
        b.widget = At<void*>(item, off.kiAssigned);
    }
    return out;
}

// The game's name of the key each use has; "None" without one, "" if it can't be set here.
std::vector<std::string> ReadKeys(void* menu) {
    const std::vector<Binding> bindings = Bindings(menu);
    std::vector<std::string> out(bindings.size());
    void* settings = nullptr;
    Guarded([&] { settings = fnInputSettings(); });
    if (!settings) return out;

    struct Mapping {
        std::string name, key;
        float scale;
    };
    auto read = [&](int32_t array, const char* type, int32_t name, int32_t key, int32_t scale) {
        std::vector<Mapping> list;
        int count = 0;
        const uint32_t size = pdb::SizeOf(type);
        const std::vector<uint8_t> items = Items(settings, array, size, count);
        for (int i = 0; i < count; ++i) {
            const uint8_t* item = items.data() + size_t(i) * size;
            std::string k = ue::NameToString(At<ue::FName>(item, key));
            if (k == "None" || k.starts_with("Gamepad") || k.starts_with("Global_") || k == "MouseX" || k == "MouseY") continue;
            list.push_back({ue::NameToString(At<ue::FName>(item, name)), std::move(k), scale < 0 ? 0.0f : At<float>(item, scale)});
        }
        return list;
    };
    const auto actions = read(off.actions, "FInputActionKeyMapping", off.acName, off.acKey, -1);
    const auto axes = read(off.axes, "FInputAxisKeyMapping", off.axName, off.axKey, off.axScale);
    int consoleCount = 0;
    const std::vector<uint8_t> console = Items(settings, off.consoleKeys, sizeof(Key), consoleCount);
    for (size_t i = 0; i < bindings.size(); ++i) {
        const Binding& b = bindings[i];
        if (!b.widget) continue;
        out[i] = "None";
        if (Same(KeyUses()[i].widget, "ToggleConsole")) {  // the engine keeps that one apart
            if (consoleCount > 0) out[i] = ue::NameToString(At<ue::FName>(console.data(), 0));
            continue;
        }
        for (const Mapping& m : b.axis ? axes : actions)
            if (Same(m.name, b.action) && (!b.axis || std::fabs(m.scale - b.scale) < 0.001f)) {
                out[i] = m.key;
                break;
            }
    }
    return out;
}

bool KeyFor(int code, Key& key) {
    const char* mouse = nullptr;
    switch (code) {
        case kWheelUp: mouse = "EKeys::MouseScrollUp"; break;
        case kWheelDown: mouse = "EKeys::MouseScrollDown"; break;
        case VK_LBUTTON: mouse = "EKeys::LeftMouseButton"; break;
        case VK_RBUTTON: mouse = "EKeys::RightMouseButton"; break;
        case VK_MBUTTON: mouse = "EKeys::MiddleMouseButton"; break;
        case VK_XBUTTON1: mouse = "EKeys::ThumbMouseButton"; break;
        case VK_XBUTTON2: mouse = "EKeys::ThumbMouseButton2"; break;
    }
    if (mouse) {
        const uintptr_t at = pdb::Address(mouse);
        return at && SafeRead(reinterpret_cast<const void*>(at), 0, key.name) && ue::NameToString(key.name) != "None";
    }
    // As the game turns what Windows says into its own keys. What it returns shares the key's
    // details; only the name is taken, so nothing is freed twice.
    Key found;
    const auto character = uint16_t(MapVirtualKeyW(UINT(code), MAPVK_VK_TO_CHAR));
    const bool ok = Guarded([&] {
        if (void* keys = fnKeys()) fnKeyOf(keys, &found, uint16_t(code), character);
    });
    key.name = found.name;
    return ok && ue::NameToString(key.name) != "None";
}

void RunSetKey(void* menu, int use, int code) {
    const std::vector<Binding> bindings = Bindings(menu);
    if (use < 0 || use >= int(bindings.size()) || !bindings[size_t(use)].widget) return;
    Key key;
    if (!KeyFor(code, key)) {
        g_keyNote = "The game doesn't know that key.";
        return;
    }
    const std::string name = ue::NameToString(key.name);
    const std::vector<std::string> before = ReadKeys(menu);
    bool said = false;
    const bool ran = Guarded([&] { said = fnBind(menu, bindings[size_t(use)].widget, &key); });
    const std::vector<std::string> after = ReadKeys(menu);
    log::Info("options: \"{}\" from {} to {}: {} {}, now {}", KeyUses()[size_t(use)].name, before[size_t(use)], name, ran, said, after[size_t(use)]);
    g_keyNote.clear();
    if (after[size_t(use)] == name) {
        std::string lost;
        for (size_t i = 0; i < after.size(); ++i)
            if (int(i) != use && before[i] == name && after[i] != name) lost += (lost.empty() ? "\"" : " and \"") + std::string(KeyUses()[i].name) + "\"";
        if (!lost.empty()) g_keyNote = KeyName(name) + " was the key for " + lost + ", which has none now.";
        g_changedAt = GetTickCount64();  // saved along with the rest
    } else {
        g_keyNote = "That didn't work. The key is still the old one.";
    }
    g_keys = std::make_shared<const std::vector<std::string>>(after);
}

// The menu's own "reset", which goes by the page that's open.
void RunResetKeys(void* menu) {
    void* pages = Field(menu, off.pages);
    if (!pages) return;
    if (g_changedAt) Apply(menu);  // it reads all the settings again
    int page = 0, now = -1;
    Guarded([&] {
        page = fnGetPage(pages);
        fnSetPage(pages, kKeysPage);
        now = fnGetPage(pages);
    });
    const bool ok = now == kKeysPage && Guarded([&] { fnReset(menu); });  // on another page it would reset that
    Guarded([&] { fnSetPage(pages, page); });
    log::Info("options: reset the keys: {}", ok ? "done" : "failed");
    g_keyNote = ok ? "All keys are back to the game's own." : "Resetting the keys failed.";
    g_keys = std::make_shared<const std::vector<std::string>>(ReadKeys(menu));
    g_valuesAt = 0;
}

// --- What doesn't change while the menu is open --------------------------------------------

std::vector<state::GamepadPage> ReadPads(void* menu) {
    std::vector<state::GamepadPage> out;
    int count = 0;
    const uint32_t size = pdb::SizeOf("FGamepadInputContext");
    const std::vector<uint8_t> contexts = Items(menu, off.pads, size, count);
    for (int i = 0; i < count; ++i) {
        const uint8_t* context = contexts.data() + size_t(i) * size;
        state::GamepadPage page;
        page.name = ue::ReadFString(context, off.paContext, 80);
        for (const PadField& f : g_padFields) {
            std::string use = PlainGamepadText(ue::ReadFString(context, f.offset, 200));
            if (!use.empty()) page.buttons.emplace_back(f.name, std::move(use));
        }
        page.combos = PlainGamepadText(ue::ReadFString(context, off.paCombos, 2000));
        out.push_back(std::move(page));
    }
    return out;
}

void Opened(void* menu) {
    const auto& all = All();
    Choices choices(all.size());
    for (size_t i = 0; i < all.size(); ++i) {
        if (all[i].kind != Kind::Choice) continue;
        const bool ours_ = all[i].store == Store::Setting;  // ours have no widget in the game's menu
        if (!ours_) choices[i] = ListTexts(WidgetOf(menu, int(i)));
        if (!all[i].choices) continue;
        const std::string names = all[i].choices;
        std::vector<std::string> ours;
        for (size_t at = 0; at <= names.size();) {
            const size_t next = std::min(names.find('|', at), names.size());
            ours.push_back(names.substr(at, next - at));
            at = next + 1;
        }
        if (ours_ || ours.size() <= choices[i].size()) choices[i] = std::move(ours);
        else log::Error("options: \"{}\" has only {} choices", all[i].name, choices[i].size());
    }
    g_choices = std::make_shared<const Choices>(std::move(choices));
    g_keys = std::make_shared<const std::vector<std::string>>(ReadKeys(menu));
    g_pads = std::make_shared<const std::vector<state::GamepadPage>>(ReadPads(menu));
    g_keyNote.clear();
    g_changedAt = g_pictureAt = g_valuesAt = 0;
    static int opened = 0;
    if (++opened <= 5) {
        int without = 0;
        for (const std::string& key : *g_keys) without += key.empty();
        log::Info("options: menu open, {} sizes, {} of {} keys not in it, {} gamepad pages", (*g_choices)[size_t(g_resolution)].size(), without,
                  g_keys->size(), g_pads->size());
        for (size_t i = 0; i < all.size(); ++i)
            if (all[i].store != Store::Setting && std::isnan(ReadValue(menu, int(i)))) log::Info("options: \"{}\" isn't in this menu", all[i].name);
    }
}

void Ask(std::function<void(void*)> request) {
    std::lock_guard lock(g_mutex);
    if (g_requests.size() < 64) g_requests.push_back(std::move(request));
}

}  // namespace

std::string KeyOf(std::string_view action) {
    void* settings = nullptr;
    if (!fnInputSettings) return {};
    Guarded([&] { settings = fnInputSettings(); });
    int count = 0;
    const uint32_t size = pdb::SizeOf("FInputActionKeyMapping");
    const std::vector<uint8_t> items = Items(settings, off.actions, size, count);
    for (int i = 0; i < count; ++i) {
        const uint8_t* item = items.data() + size_t(i) * size;
        if (!Same(ue::NameToString(At<ue::FName>(item, off.acName)), std::string(action))) continue;
        const std::string key = ue::NameToString(At<ue::FName>(item, off.acKey));
        if (key != "None" && !key.starts_with("Gamepad")) return KeyName(key);
    }
    return {};
}

bool Init() {
    off.closing = pdb::Offset("UPrimalUI", "bIsClosing");
    off.tree = pdb::Offset("UUserWidget", "WidgetTree");
    off.root = pdb::Offset("UWidgetTree", "RootWidget");
    auto menu = [](const char* field) { return pdb::Offset("UUI_OptionsMenu", field); };
    off.apply = menu("ApplyButton");
    off.cancel = menu("CancelButton");
    off.width = menu("ResolutionWidthTextBox");
    off.height = menu("ResolutionHeightTextBox");
    off.pages = menu("SubMenuSwitcher");
    off.keys = menu("KeyBindings");
    off.pads = menu("GamepadInputDefinitions");
    off.kiWidget = pdb::Offset("FKeyBindingItem", "WidgetName");
    off.kiAction = pdb::Offset("FKeyBindingItem", "ActionName");
    off.kiScale = pdb::Offset("FKeyBindingItem", "Scale");
    off.kiAssigned = pdb::Offset("FKeyBindingItem", "AssignedWidget");
    off.actions = pdb::Offset("UInputSettings", "ActionMappings");
    off.axes = pdb::Offset("UInputSettings", "AxisMappings");
    off.consoleKeys = pdb::Offset("UInputSettings", "ConsoleKeys");
    off.acName = pdb::Offset("FInputActionKeyMapping", "ActionName");
    off.acKey = pdb::Offset("FInputActionKeyMapping", "Key");
    off.axName = pdb::Offset("FInputAxisKeyMapping", "AxisName");
    off.axKey = pdb::Offset("FInputAxisKeyMapping", "Key");
    off.axScale = pdb::Offset("FInputAxisKeyMapping", "Scale");
    off.paContext = pdb::Offset("FGamepadInputContext", "ContextName");
    off.paCombos = pdb::Offset("FGamepadInputContext", "Combos");

    auto find = [](auto& fn, const char* name, int params = -1) { fn = reinterpret_cast<std::decay_t<decltype(fn)>>(pdb::Address(name, params)); };
    find(fnClicked, "UUI_OptionsMenu::ClickedButton", 1);
    find(fnQuality, "UUI_OptionsMenu::OnGraphicsQualityComboBoxChanged");
    find(fnReset, "UUI_OptionsMenu::ConfirmationDialogAccepted");
    find(fnBind, "UUI_OptionsMenu::OnKeyBinding");
    find(fnSetPage, "UWidgetSwitcher::SetActiveWidgetIndex");
    find(fnGetPage, "UWidgetSwitcher::GetActiveWidgetIndex");
    find(fnInputSettings, "GetDefault<UInputSettings>");
    find(fnKeys, "FInputKeyManager::Get");
    find(fnKeyOf, "FInputKeyManager::GetKeyFromCodes");

    g_ok = fnClicked && fnQuality && fnReset && fnBind && fnSetPage && fnGetPage && fnInputSettings && fnKeys && fnKeyOf && widgets::Init() &&
           pdb::SizeOf("FKey") == sizeof(Key);
    if (!g_ok) log::Error("options: a function is missing");
    static_assert(sizeof(off) % sizeof(int32_t) == 0);
    const int32_t* fields = reinterpret_cast<const int32_t*>(&off);
    for (size_t i = 0; i < sizeof(off) / sizeof(int32_t); ++i)
        if (fields[i] < 0) {
            log::Error("options: field {} not found", i);
            g_ok = false;
        }
    for (PadField& f : g_padFields) {
        f.offset = pdb::Offset("FGamepadInputContext", f.field);
        if (f.offset < 0) g_ok = false;
    }
    for (const Option& o : All()) {
        g_fields.push_back(o.store == Store::Setting ? -1 : menu(o.field));
        if (o.store != Store::Setting && g_fields.back() < 0) log::Error("options: no field {}", o.field);
    }
    g_quality = Find("GraphicsQualityComboBox");
    g_resolution = Find("ResolutionsComboBox");
    g_renderScale = Find("ResolutionScaleSlider");
    g_window = Find("WindowModeComboBox");
    for (const int i : {g_quality, g_resolution, g_window})
        if (i < 0 || g_fields[size_t(i)] < 0) g_ok = false;
    if (g_ok) g_ok = hooks::Install("UUI_OptionsMenu::Tick_Implementation", pdb::Address("UUI_OptionsMenu::Tick_Implementation"), &TickDetour, &origTick);
    return g_ok;
}

void Read(state::Options& out) {
    if (!g_ok) return;
    ++g_frame;
    void* menu = OpenMenu();
    if (!menu) {
        // It stopped as soon as it wasn't drawn: then nobody could close it. Show it again.
        if (g_menu && g_covered && !g_cantHide && g_frame - g_coveredAt < 30 && StillThere(g_menu)) {
            log::Error("options: the menu stops when it's hidden; only covering it from now on");
            g_cantHide = true;
            SetVisibility(RootOf(g_menu), g_rootVisibility);
        } else if (g_frame - g_tickedAt > 10) {
            g_menu = nullptr;
        }
        return;
    }
    if (menu != g_menu) {
        g_menu = menu;
        g_covered = false;
        Opened(menu);
    }
    out.open = true;
    out.ours = config::UiEnabled() && config::GetBool("options:enabled", true);
    if (!out.ours && g_covered && g_changedAt) Apply(menu);
    Cover(menu, out.ours);
    if (!out.ours) {
        g_pictureAt = 0;
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (!g_valuesAt || now - g_valuesAt > 500) {
        g_valuesAt = now;
        g_values.resize(All().size());
        for (size_t i = 0; i < g_values.size(); ++i) g_values[i] = ReadValue(menu, int(i));
    }
    out.values = g_values;
    out.choices = g_choices;
    out.keys = g_keys;
    out.gamepad = g_pads;
    out.keyNote = g_keyNote;
    if (g_pictureAt && !g_changedAt) out.pictureAsk = std::max(1, int((kPictureWait - std::min(now - g_pictureAt, kPictureWait) + 999) / 1000));
}

void Set(int option, float value) {
    if (option < 0 || option >= int(All().size()) || !std::isfinite(value) || All()[size_t(option)].store == Store::Setting) return;
    std::lock_guard lock(g_mutex);
    for (auto& [i, v] : g_wanted)
        if (i == option) {
            v = value;
            return;
        }
    g_wanted.emplace_back(option, value);
}

void Press(int option) {
    if (option < 0 || option >= int(All().size()) || All()[size_t(option)].kind != Kind::Action) return;
    Ask([=](void* menu) { log::Info("options: \"{}\": {}", All()[size_t(option)].name, Click(menu, g_fields[size_t(option)]) ? "done" : "failed"); });
}

void KeepPicture(bool keep) {
    Ask([=](void* menu) {
        if (g_pictureAt && !keep) RestorePicture(menu);
        g_pictureAt = 0;
    });
}

void SetKey(int use, int key) {
    Ask([=](void* menu) { RunSetKey(menu, use, key); });
}

void ResetKeys() { Ask(RunResetKeys); }

void Close() {
    Ask([](void* menu) {
        if (g_changedAt) Apply(menu);  // "Cancel" goes back to what was applied last
        Cover(menu, false);
        if (!Click(menu, off.cancel)) log::Error("options: closing failed");
    });
}

void Update() {
    std::vector<std::function<void(void*)>> requests;
    std::vector<std::pair<int, float>> wanted;
    {
        std::lock_guard lock(g_mutex);
        requests.swap(g_requests);
        wanted.swap(g_wanted);
    }
    if (!g_ok) return;
    void* menu = OpenMenu();
    if (!menu || menu != g_menu || !g_covered) return;
    // The overall quality first: it sets others.
    std::stable_sort(wanted.begin(), wanted.end(), [](const auto& a, const auto& b) { return (a.first == g_quality) > (b.first == g_quality); });
    for (const auto& [option, value] : wanted) Write(menu, option, value);
    if (!wanted.empty()) g_valuesAt = 0;
    for (const auto& request : requests) {
        request(menu);
        if (!g_covered || !StillThere(menu)) return;  // that one closed it
    }
    const ULONGLONG now = GetTickCount64();
    if (g_changedAt && now - g_changedAt >= kApplyAfter) {
        Apply(menu);
        if (g_pictureAt) g_pictureAt = GetTickCount64();  // the wait starts when it's on the screen
        g_valuesAt = 0;
    } else if (g_pictureAt && !g_changedAt && now - g_pictureAt >= kPictureWait) {
        RestorePicture(menu);
    }
}

}  // namespace af::options
