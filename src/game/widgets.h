#pragma once

// Reading and working the game's own widgets (check boxes, sliders, lists, text boxes), for the
// screens we put over its menus. Game thread only. Every call into the game is guarded: false or
// a fallback if the widget is null or the call fails.

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace af::widgets {

bool Init();  // after ue::Resolve(); false if something is missing

constexpr uint8_t kVisible = 0, kCollapsed = 1, kHidden = 2;
constexpr uint8_t kHitTestInvisible = 3;  // drawn and ticking, but the mouse goes through it

template <typename Fn>
bool Guarded(Fn fn) {
    __try {
        fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* Field(const void* object, int32_t offset);  // the pointer there, or null

bool Visibility(const void* widget, uint8_t& out);
bool SetVisibility(void* widget, uint8_t visibility);

bool IsChecked(const void* box);
bool SetChecked(void* box, bool on);
float SliderValue(const void* slider, float fallback);  // 0..1
bool SetSlider(void* slider, float value);

std::string BoxText(const void* box);    // of a UEditableTextBox
std::string BlockText(const void* block);  // of a UTextBlock
bool SetText(void* box, const std::string& utf8);

int Selected(const void* list);  // of a UComboBoxString; -1 if nothing is
bool Select(void* list, int index);
std::vector<std::string> ListTexts(const void* list);

struct GameString {  // FString
    wchar_t* data = nullptr;
    int32_t num = 0, max = 0;
};
void Free(GameString& string);

}  // namespace af::widgets
