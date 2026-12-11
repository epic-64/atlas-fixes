#pragma once

#include <string>
#include <string_view>
#include <vector>

// Tiny persistent key=value settings, stored in atlas-fixes.ini next to our DLL.
// Thread-safe. Values are saved on every Set.
namespace af::config {

void Init(void* dllModule);

bool GetBool(std::string_view key, bool fallback);
void SetBool(std::string_view key, bool value);
float GetFloat(std::string_view key, float fallback);
void SetFloat(std::string_view key, float value);

// The HUD's size on top of the screen scale (hud:size, percent; 1 = as designed at 1080p).
inline float HudSize() {
    float percent = GetFloat("hud:size", 130.0f);
    return (percent < 70.0f ? 70.0f : percent > 200.0f ? 200.0f : percent) / 100.0f;
}

// Master switch for everything we change about the UI ("ui:enabled"): off shows the game's
// own UI untouched, for comparisons. Cheap (an atomic), so it can be checked per draw call.
bool UiEnabled();
void SetUiEnabled(bool on);

// All keys starting with `prefix`, prefix included.
std::vector<std::string> Keys(std::string_view prefix);

}  // namespace af::config
