#pragma once

#include <format>
#include <string_view>

namespace af::log {

// Opens atlas-fixes.log next to our DLL. Safe to call more than once.
void Init(void* dllModule);
void Write(std::string_view line);

// Runtime-checked format strings: MSVC 14.29 has std::vformat but not std::format_string.
template <typename... Args>
void Info(std::string_view fmt, const Args&... args) {
    Write(std::vformat(fmt, std::make_format_args(args...)));
}

template <typename... Args>
void Error(std::string_view fmt, const Args&... args) {
    Write("ERROR " + std::vformat(fmt, std::make_format_args(args...)));
}

}  // namespace af::log
