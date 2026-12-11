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

// Master switch for everything we change about the UI ("ui:enabled"): off shows the game's
// own UI untouched, for comparisons. Cheap (an atomic), so it can be checked per draw call.
bool UiEnabled();
void SetUiEnabled(bool on);

// All keys starting with `prefix`, prefix included.
std::vector<std::string> Keys(std::string_view prefix);

}  // namespace af::config
