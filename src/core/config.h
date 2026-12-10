#pragma once

#include <string>
#include <string_view>

// Tiny persistent key=value settings, stored in atlas-fixes.ini next to our DLL.
// Thread-safe. Values are saved on every Set.
namespace af::config {

void Init(void* dllModule);

bool GetBool(std::string_view key, bool fallback);
void SetBool(std::string_view key, bool value);

}  // namespace af::config
