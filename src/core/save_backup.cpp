#include "core/save_backup.h"

#include <windows.h>

#include <algorithm>
#include <format>
#include <fstream>
#include <exception>
#include <string>
#include <system_error>
#include <vector>

#include "core/config.h"
#include "core/log.h"

namespace af::save_backup {
namespace {

namespace fs = std::filesystem;
using Error = std::error_code;

constexpr const wchar_t* kFolder = L"atlas-fixes-backups";
constexpr const wchar_t* kUnfinished = L"unfinished";
constexpr std::wstring_view kNamePattern = L"0000-00-00 00.00.00";  // 0: any digit

// Only folders named like our copies are ever deleted: renaming one keeps it for good.
bool IsOurs(const std::wstring& name) {
    return name.size() == kNamePattern.size() &&
           std::equal(name.begin(), name.end(), kNamePattern.begin(),
                      [](wchar_t c, wchar_t p) { return p == L'0' ? c >= L'0' && c <= L'9' : c == p; });
}

// The worlds (SavedAtlasLocal, and <map>SavedAtlasLocal for other maps) and what goes with
// them for the player: the uncovered map.
bool IsSaveFolder(const std::wstring& name) { return name.ends_with(L"SavedAtlasLocal") || name == L"LocalProfiles"; }

// Every file below the save folders, as paths relative to `root`, sorted.
std::vector<fs::path> Files(const fs::path& root, Error& ec) {
    std::vector<fs::path> out;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec) || !IsSaveFolder(it->path().filename().wstring())) continue;
        for (fs::recursive_directory_iterator f(it->path(), ec), fend; !ec && f != fend; f.increment(ec))
            if (f->is_regular_file(ec)) out.push_back(f->path().lexically_relative(root));
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool SameContent(const fs::path& a, const fs::path& b) {
    Error ea, eb;
    if (fs::file_size(a, ea) != fs::file_size(b, eb) || ea || eb) return false;
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    if (!fa || !fb) return false;
    std::vector<char> ba(1 << 16), bb(1 << 16);
    while (true) {
        fa.read(ba.data(), std::streamsize(ba.size()));
        fb.read(bb.data(), std::streamsize(bb.size()));
        if (fa.bad() || fb.bad() || fa.gcount() != fb.gcount()) return false;
        if (!fa.gcount()) return true;
        if (!std::equal(ba.begin(), ba.begin() + fa.gcount(), bb.begin())) return false;
    }
}

bool SameFiles(const fs::path& a, const fs::path& b, const std::vector<fs::path>& files) {
    Error ec;
    if (Files(b, ec) != files || ec) return false;
    return std::all_of(files.begin(), files.end(), [&](const fs::path& f) { return SameContent(a / f, b / f); });
}

bool Failed(const char* what, const Error& ec) {
    log::Error("save backup: {} (error {}); older backups are kept", what, ec.value());
    return false;
}

}  // namespace

bool Run(const fs::path& saved, int keep) {
    Error ec;
    const std::vector<fs::path> files = Files(saved, ec);
    if (ec) return Failed("the saves can't be read", ec);
    if (files.empty()) {
        log::Info("save backup: no saves yet");
        return false;
    }

    const fs::path root = saved / kFolder, unfinished = root / kUnfinished;
    fs::create_directories(root, ec);
    if (ec) return Failed("the backup folder can't be made", ec);
    std::vector<fs::path> backups;  // oldest first, as their names are dates
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        if (IsOurs(it->path().filename().wstring())) backups.push_back(it->path());
    if (ec) return Failed("the backup folder can't be read", ec);
    std::sort(backups.begin(), backups.end());

    // Starting the game a few times without playing mustn't push out the older ones.
    if (!backups.empty() && SameFiles(saved, backups.back(), files)) {
        log::Info("save backup: nothing new since \"{}\"", backups.back().filename().string());
        return true;
    }

    // Copied and checked under another name first, so a dated folder is always a whole copy.
    fs::remove_all(unfinished, ec);
    if (ec) return Failed("an unfinished copy can't be removed", ec);
    for (const fs::path& f : files) {
        fs::create_directories((unfinished / f).parent_path(), ec);
        if (!ec) fs::copy_file(saved / f, unfinished / f, ec);
        if (ec) return Failed("copying failed", ec);
    }
    if (!SameFiles(saved, unfinished, files)) return Failed("the copy isn't the same as the saves", ec);
    SYSTEMTIME t;
    GetLocalTime(&t);
    const std::string name = std::format("{:04}-{:02}-{:02} {:02}.{:02}.{:02}", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    fs::rename(unfinished, root / name, ec);
    if (ec) return Failed("the finished copy can't be named", ec);
    log::Info("save backup: {} files copied to \"{}\"", files.size(), name);

    for (int i = 0; i + keep <= int(backups.size()); ++i) {  // the new one counts too
        fs::remove_all(backups[i], ec);
        if (ec) log::Error("save backup: \"{}\" can't be deleted (error {})", backups[i].filename().string(), ec.value());
        else log::Info("save backup: deleted the old \"{}\"", backups[i].filename().string());
    }
    return true;
}

void AtStartup() {
    const int keep = std::clamp(int(config::GetFloat("saves:keepBackups", 10)), 0, 1000);
    if (keep == 0) return;
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    // ShooterGame/Binaries/Win64/AtlasGame.exe
    const fs::path saved = fs::path(std::wstring(exe, n)).parent_path().parent_path().parent_path() / L"Saved";
    try {
        Run(saved, keep);
    } catch (const std::exception& e) {
        log::Error("save backup: {}", e.what());
    }
}

}  // namespace af::save_backup
