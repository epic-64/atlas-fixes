#include "core/secrets.h"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>

namespace af::secrets {
namespace {

std::mutex g_mutex;
std::map<std::string, std::string, std::less<>> g_values;
std::filesystem::file_time_type g_read{};

std::filesystem::path File() {
    wchar_t base[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    return std::filesystem::path(base) / L"atlas-fixes" / L"keys.txt";
}

// Without spaces, quotes and line ends around it.
std::string Trim(std::string_view s) {
    auto outside = [](char c) { return static_cast<unsigned char>(c) <= ' ' || c == '"' || c == '\''; };
    while (!s.empty() && outside(s.front())) s.remove_prefix(1);
    while (!s.empty() && outside(s.back())) s.remove_suffix(1);
    return std::string(s);
}

void ReadLocked() {
    std::error_code error;
    const std::filesystem::path file = File();
    const auto changed = std::filesystem::last_write_time(file, error);
    if (error) return g_values.clear();
    if (changed == g_read) return;
    g_read = changed;
    g_values.clear();
    std::ifstream f(file);
    std::string line;
    while (std::getline(f, line)) {
        if (line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);  // Notepad's byte order mark
        const size_t eq = line.find('=');
        if (line.starts_with('#') || eq == std::string::npos) continue;
        std::string value = Trim(std::string_view(line).substr(eq + 1));
        if (!value.empty()) g_values[Trim(std::string_view(line).substr(0, eq))] = std::move(value);
    }
}

}  // namespace

std::string Get(std::string_view name) {
    std::lock_guard lock(g_mutex);
    ReadLocked();
    if (auto it = g_values.find(name); it != g_values.end()) return it->second;
    char value[512];
    const DWORD n = GetEnvironmentVariableA(std::string(name).c_str(), value, sizeof(value));
    return n > 0 && n < sizeof(value) ? std::string(value, n) : std::string();
}

std::string FileName() {
    const std::u8string s = File().u8string();
    return std::string(s.begin(), s.end());
}

}  // namespace af::secrets
