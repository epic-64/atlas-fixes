#include "game/widgets.h"

#include <type_traits>

#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::widgets {
namespace {

struct alignas(8) GameText {  // FText
    uint8_t bytes[0x40] = {};
};
struct SharedString {  // TSharedPtr<FString>
    void* string;
    void* owners;
};

using MallocFn = void*(__fastcall*)(size_t bytes, uint32_t align);
using FreeFn = void(__fastcall*)(void* memory);
// Strings and texts passed by value are hidden references, and freed by whoever gets them.
using TextFromStringFn = void*(__fastcall*)(GameText* out, GameString* string);
using SetTextFn = void(__fastcall*)(void* box, GameText* text);
using SetSliderFn = void(__fastcall*)(void* slider, float value);
using GetSliderFn = float(__fastcall*)(const void* slider);
using IsCheckedFn = bool(__fastcall*)(const void* box);
using SetCheckedFn = void(__fastcall*)(void* box, bool on);
using SetVisibilityFn = void(__fastcall*)(void* widget, const uint8_t* visibility);
using GetSelectedFn = int(__fastcall*)(const void* list);
using SetSelectedFn = void(__fastcall*)(void* list, int index);

MallocFn fnMalloc = nullptr;
FreeFn fnFree = nullptr;
TextFromStringFn fnTextFromString = nullptr;
SetTextFn fnSetText = nullptr;
SetSliderFn fnSetSlider = nullptr;
GetSliderFn fnGetSlider = nullptr;
IsCheckedFn fnIsChecked = nullptr;
SetCheckedFn fnSetChecked = nullptr;
SetVisibilityFn fnSetVisibility = nullptr;
GetSelectedFn fnGetSelected = nullptr;
SetSelectedFn fnSetSelected = nullptr;

int32_t offVisibility = -1, offBoxText = -1, offBlockText = -1, offDisplayString = -1, offListOptions = -1;

std::string TextAt(const void* widget, int32_t offset) {
    void* string = nullptr;
    if (!widget || !SafeRead(widget, offset + offDisplayString, string)) return {};
    return ue::ReadFString(string, 0, 200);
}

}  // namespace

bool Init() {
    static int done = -1;
    if (done >= 0) return done != 0;
    offVisibility = pdb::Offset("UWidget", "Visiblity");  // sic, the engine's spelling
    offBoxText = pdb::Offset("UEditableTextBox", "Text");
    offBlockText = pdb::Offset("UTextBlock", "Text");
    offDisplayString = pdb::Offset("FText", "DisplayString");
    offListOptions = pdb::Offset("UComboBoxString", "Options");
    auto find = [](auto& fn, const char* name, int params = -1) { fn = reinterpret_cast<std::decay_t<decltype(fn)>>(pdb::Address(name, params)); };
    find(fnMalloc, "FMemory::Malloc");
    find(fnFree, "FMemory::Free", 1);
    find(fnTextFromString, "FText::FromString");
    find(fnSetText, "UEditableTextBox::SetText");
    find(fnSetSlider, "USlider::SetValue");
    find(fnGetSlider, "USlider::GetValue");
    find(fnIsChecked, "UCheckBox::IsChecked");
    find(fnSetChecked, "UCheckBox::SetIsChecked");
    find(fnSetVisibility, "UWidget::SetVisibility", 1);
    find(fnGetSelected, "UComboBoxString::GetSelectedIndex");
    find(fnSetSelected, "UComboBoxString::SetSelectedIndex");
    const bool ok = offVisibility >= 0 && offBoxText >= 0 && offBlockText >= 0 && offDisplayString >= 0 && offListOptions >= 0 && fnMalloc && fnFree &&
                    fnTextFromString && fnSetText && fnSetSlider && fnGetSlider && fnIsChecked && fnSetChecked && fnSetVisibility && fnGetSelected &&
                    fnSetSelected && pdb::SizeOf("FText") <= sizeof(GameText);
    if (!ok) log::Error("widgets: a function or field is missing");
    done = ok;
    return ok;
}

void* Field(const void* object, int32_t offset) {
    void* p = nullptr;
    if (offset >= 0) SafeRead(object, offset, p);
    return p;
}

bool Visibility(const void* widget, uint8_t& out) { return widget && SafeRead(widget, offVisibility, out); }

bool SetVisibility(void* widget, uint8_t visibility) {
    return widget && Guarded([&] { fnSetVisibility(widget, &visibility); });
}

bool IsChecked(const void* box) {
    bool on = false;
    if (box) Guarded([&] { on = fnIsChecked(box); });
    return on;
}

bool SetChecked(void* box, bool on) {
    return box && Guarded([&] { fnSetChecked(box, on); });
}

float SliderValue(const void* slider, float fallback) {
    float value = fallback;
    if (slider) Guarded([&] { value = fnGetSlider(slider); });
    return value;
}

bool SetSlider(void* slider, float value) {
    return slider && Guarded([&] { fnSetSlider(slider, value); });
}

std::string BoxText(const void* box) { return TextAt(box, offBoxText); }
std::string BlockText(const void* block) { return TextAt(block, offBlockText); }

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

int Selected(const void* list) {
    int index = -1;
    if (list) Guarded([&] { index = fnGetSelected(list); });
    return index;
}

bool Select(void* list, int index) {
    ue::TArray<SharedString> options{};
    if (!list || !SafeRead(list, offListOptions, options) || index < 0 || index >= options.num) return false;
    return Guarded([&] { fnSetSelected(list, index); });
}

std::vector<std::string> ListTexts(const void* list) {
    std::vector<std::string> out;
    ue::TArray<SharedString> options{};
    if (!list || !SafeRead(list, offListOptions, options) || !options.data) return out;
    for (int i = 0; i < options.num && i < 200; ++i) {
        SharedString s{};
        SafeCopy(&s, options.data + i, sizeof(s));
        out.push_back(s.string ? ue::ReadFString(s.string, 0, 80) : std::string());
    }
    return out;
}

void Free(GameString& string) {
    if (string.data) fnFree(string.data);
    string = {};
}

}  // namespace af::widgets
