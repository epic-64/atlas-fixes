#include "core/config.h"

#include <cstdio>
#include <cstdlib>

#include <windows.h>

#include <atomic>
#include <fstream>
#include <map>
#include <mutex>

namespace af::config {
namespace {

std::mutex g_mutex;
std::wstring g_path;
std::map<std::string, std::string, std::less<>> g_values;
std::atomic<bool> g_uiEnabled{true};

void SaveLocked() {
    if (g_path.empty()) return;
    std::ofstream f(g_path, std::ios::trunc);
    f << "# atlas-fixes settings (edited from the Insert overlay)\n";
    for (auto& [k, v] : g_values) f << k << '=' << v << '\n';
}

}  // namespace

void Init(void* dllModule) {
    std::lock_guard lock(g_mutex);
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(static_cast<HMODULE>(dllModule), path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    g_path.assign(path, n);
    g_path = g_path.substr(0, g_path.find_last_of(L"\\/") + 1) + L"atlas-fixes.ini";

    std::ifstream f(g_path);
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        auto eq = line.find('=');
        if (eq != std::string::npos) g_values[line.substr(0, eq)] = line.substr(eq + 1);
    }
    auto ui = g_values.find("ui:enabled");
    g_uiEnabled = ui == g_values.end() || ui->second == "1";
}

bool UiEnabled() { return g_uiEnabled; }

void SetUiEnabled(bool on) {
    g_uiEnabled = on;
    SetBool("ui:enabled", on);
}

bool GetBool(std::string_view key, bool fallback) {
    std::lock_guard lock(g_mutex);
    auto it = g_values.find(key);
    return it == g_values.end() ? fallback : it->second == "1";
}

void SetBool(std::string_view key, bool value) {
    std::lock_guard lock(g_mutex);
    g_values[std::string(key)] = value ? "1" : "0";
    SaveLocked();
}

float GetFloat(std::string_view key, float fallback) {
    std::lock_guard lock(g_mutex);
    auto it = g_values.find(key);
    if (it == g_values.end()) return fallback;
    char* end = nullptr;
    float v = std::strtof(it->second.c_str(), &end);
    return end != it->second.c_str() ? v : fallback;
}

void SetFloat(std::string_view key, float value) {
    std::lock_guard lock(g_mutex);
    char buf[32];
    snprintf(buf, sizeof(buf), "%.3g", value);
    g_values[std::string(key)] = buf;
    SaveLocked();
}

std::vector<std::string> Keys(std::string_view prefix) {
    std::lock_guard lock(g_mutex);
    std::vector<std::string> out;
    for (auto it = g_values.lower_bound(prefix); it != g_values.end() && it->first.starts_with(prefix); ++it)
        out.push_back(it->first);
    return out;
}

}  // namespace af::config
