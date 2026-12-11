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

// All keys starting with `prefix`, prefix included.
std::vector<std::string> Keys(std::string_view prefix);

}  // namespace af::config
