#include "core/save_backup.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <format>
#include <fstream>
#include <iterator>
#include <set>
#include <system_error>

#include "core/config.h"
#include "core/log.h"

namespace af::save_backup {
namespace {

namespace fs = std::filesystem;
using Error = std::error_code;

constexpr const wchar_t* kFolder = L"atlas-fixes-backups";
// Folders we work in. A world being replaced waits in kReplaced until the restored one is in
// its place.
constexpr const wchar_t* kUnfinished = L"unfinished";
constexpr const wchar_t* kReplaced = L"replaced";
constexpr std::string_view kDated = "0000-00-00 00.00.00";  // 0: any digit
constexpr std::string_view kKept = " kept";

std::string Utf8(const fs::path& p) {
    const std::wstring w = p.wstring();
    std::string out(size_t(WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), out.data(), int(out.size()), nullptr, nullptr);
    return out;
}
fs::path Path(const std::string& utf8) {
    std::wstring out(size_t(MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), out.data(), int(out.size()));
    return out;
}

bool StartsWithDate(const std::string& name) {
    return name.size() >= kDated.size() &&
           std::equal(kDated.begin(), kDated.end(), name.begin(), [](char p, char c) { return p == '0' ? c >= '0' && c <= '9' : c == p; });
}
// Only folders named exactly like this are ever deleted by themselves.
bool IsDated(const std::string& name) { return StartsWithDate(name) && name.size() == kDated.size(); }
bool IsKeptByUs(const std::string& name) { return StartsWithDate(name) && name.substr(kDated.size()) == kKept; }

bool IsWorld(const std::wstring& folder) { return folder.ends_with(L"SavedAtlasLocal"); }
// The worlds, and what goes with them for the player: the uncovered map.
bool IsSaveFolder(const std::wstring& folder) { return IsWorld(folder) || folder == L"LocalProfiles"; }

// A name that can only be a folder right where it's looked for.
bool IsPlainName(const std::string& name) {
    return !name.empty() && Path(name) != kUnfinished && Path(name) != kReplaced && name != "." && name != ".." && name.find_first_of("/\\:") == std::string::npos;
}

// Every file below `folder`, relative to `root`.
void AddFiles(const fs::path& root, const fs::path& folder, std::vector<fs::path>& out, Error& ec) {
    for (fs::recursive_directory_iterator f(folder, ec), end; !ec && f != end; f.increment(ec))
        if (f->is_regular_file(ec)) out.push_back(f->path().lexically_relative(root));
    std::sort(out.begin(), out.end());
}

// ... below all save folders in `root`.
std::vector<fs::path> SaveFiles(const fs::path& root, Error& ec) {
    std::vector<fs::path> out;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_directory(ec) && IsSaveFolder(it->path().filename().wstring())) AddFiles(root, it->path(), out, ec);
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
    return std::all_of(files.begin(), files.end(), [&](const fs::path& f) { return SameContent(a / f, b / f); });
}

bool SameFolder(const fs::path& a, const fs::path& b) {
    Error ea, eb;
    std::vector<fs::path> fa, fb;
    AddFiles(a, a, fa, ea);
    AddFiles(b, b, fb, eb);
    return !ea && !eb && fa == fb && SameFiles(a, b, fa);
}

bool CopyFiles(const fs::path& from, const fs::path& to, const std::vector<fs::path>& files, Error& ec) {
    for (const fs::path& f : files) {
        fs::create_directories((to / f).parent_path(), ec);
        if (!ec) fs::copy_file(from / f, to / f, ec);  // keeps the file's time
        if (ec) return false;
    }
    return true;
}

// A virus scanner may hold on to a file just written for a moment.
void Move(const fs::path& from, const fs::path& to, Error& ec) {
    for (int i = 0; i < 8; ++i) {
        if (i) Sleep(50);
        fs::rename(from, to, ec);
        if (!ec) return;
    }
}

std::string DatedName(time_t at) {
    tm t{};
    localtime_s(&t, &at);
    return std::format("{:04}-{:02}-{:02} {:02}.{:02}.{:02}", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
}

template <typename T>
T Failed(T result, const char* what, const Error& ec = {}) {
    log::Error("save backup: {} (error {})", what, ec.value());
    return result;
}

int64_t TimeInName(const std::string& name) {
    if (!StartsWithDate(name)) return 0;
    tm t{};
    auto number = [&](size_t at, size_t n) { return std::atoi(name.substr(at, n).c_str()); };
    t.tm_year = number(0, 4) - 1900;
    t.tm_mon = number(5, 2) - 1;
    t.tm_mday = number(8, 2);
    t.tm_hour = number(11, 2);
    t.tm_min = number(14, 2);
    t.tm_sec = number(17, 2);
    t.tm_isdst = -1;
    return std::max<int64_t>(std::mktime(&t), 0);
}

}  // namespace

fs::path SavedFolder() {  // two up from Binaries/Win64
    wchar_t path[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(nullptr, path, DWORD(std::size(path)));
    return fs::path(std::wstring(path, n)).parent_path().parent_path().parent_path() / L"Saved";
}

int Keep() { return std::clamp(int(config::GetFloat("saves:keepBackups", 10)), 0, 1000); }

Save ReadSave(const fs::path& worldFolder) {
    Save save;
    Error ec;
    fs::file_time_type newest{}, grid{};
    fs::path gridFile;
    for (fs::directory_iterator it(worldFolder, ec), end; !ec && it != end; it.increment(ec)) {
        Error bad;
        const auto time = it->last_write_time(bad);
        if (bad) continue;
        if (_wcsicmp(it->path().extension().c_str(), L".atlas") == 0) {
            if (!save.there || time > newest) newest = time;
            save.there = true;
        } else if (it->path().filename().wstring().rfind(L"LastGridCoord_", 0) == 0 && (gridFile.empty() || time > grid)) {
            grid = time;
            gridFile = it->path();
        }
    }
    if (!save.there) return save;
    // File times count from 1601 in 100 ns steps.
    save.at = std::chrono::duration_cast<std::chrono::seconds>(newest.time_since_epoch()).count() - 11644473600LL;
    if (gridFile.empty()) return save;
    std::ifstream in(gridFile, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), {});
    std::erase(text, '\0');  // in case it's UTF-16
    auto number = [&](const char* key) {  // "ServerX=1?ServerY=7?HomeServerX=..."
        const size_t at = text.find(key);
        return at == std::string::npos ? -1 : std::atoi(text.c_str() + at + std::strlen(key));
    };
    save.x = number("ServerX=");
    save.y = number("ServerY=");
    return save;
}

std::vector<Backup> List(const fs::path& saved, const std::string& world) {
    std::vector<Backup> out;
    if (!IsPlainName(world)) return out;
    Error ec;
    for (fs::directory_iterator it(saved / kFolder, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& folder = it->path();
        if (folder.filename() == kUnfinished || folder.filename() == kReplaced) continue;
        Backup b;
        b.save = ReadSave(folder / Path(world));
        if (!b.save.there) continue;
        b.name = Utf8(folder.filename());
        b.dated = IsDated(b.name) || IsKeptByUs(b.name);
        b.kept = !IsDated(b.name);
        b.madeAt = b.dated ? TimeInName(b.name) : 0;
        Error bad;
        std::set<fs::path> worlds;
        for (const fs::path& f : SaveFiles(folder, bad)) {
            Error unknown;
            const uintmax_t size = fs::file_size(folder / f, unknown);
            if (!unknown) b.bytes += size;
            if (IsWorld(f.begin()->wstring())) worlds.insert(*f.begin());
        }
        b.worlds = int(worlds.size());
        b.current = SameFolder(saved / Path(world), folder / Path(world));
        out.push_back(std::move(b));
    }
    std::sort(out.begin(), out.end(), [](const Backup& a, const Backup& b) {
        return a.save.at != b.save.at ? a.save.at > b.save.at : a.madeAt != b.madeAt ? a.madeAt > b.madeAt : a.name > b.name;
    });
    return out;
}

Made Make(const fs::path& saved, int keep, std::string* madeName, const std::string& spare) {
    Error ec;
    const std::vector<fs::path> files = SaveFiles(saved, ec);
    if (ec) return Failed(Made::Failed, "the saves can't be read", ec);
    if (files.empty()) return Made::NoSaves;

    const fs::path root = saved / kFolder, unfinished = root / kUnfinished;
    fs::create_directories(root, ec);
    if (ec) return Failed(Made::Failed, "the backup folder can't be made", ec);
    std::vector<std::string> dated;  // oldest first, as their names are dates
    std::string newest;              // of those kept too
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = Utf8(it->path().filename());
        if (IsDated(name)) dated.push_back(name);
        if ((IsDated(name) || IsKeptByUs(name)) && name > newest) newest = name;
    }
    if (ec) return Failed(Made::Failed, "the backup folder can't be read", ec);
    std::sort(dated.begin(), dated.end());

    // Starting the game a few times without playing mustn't push out the older ones.
    if (!newest.empty() && SaveFiles(root / Path(newest), ec) == files && !ec && SameFiles(saved, root / Path(newest), files)) {
        log::Info("save backup: nothing new since \"{}\"", newest);
        if (madeName) *madeName = newest;
        return Made::Already;
    }

    // Copied and checked under another name first, so a dated folder is always a whole copy.
    fs::remove_all(unfinished, ec);
    if (ec) return Failed(Made::Failed, "an unfinished copy can't be removed", ec);
    if (!CopyFiles(saved, unfinished, files, ec)) return Failed(Made::Failed, "copying failed", ec);
    if (!SameFiles(saved, unfinished, files)) return Failed(Made::Failed, "the copy isn't the same as the saves");
    time_t now = std::time(nullptr);
    std::string name = DatedName(now);
    while (name <= newest.substr(0, kDated.size()) && now < std::time(nullptr) + 60) name = DatedName(++now);  // two in one second
    Move(unfinished, root / Path(name), ec);
    if (ec) return Failed(Made::Failed, "the finished copy can't be named", ec);
    log::Info("save backup: {} files copied to \"{}\"", files.size(), name);
    if (madeName) *madeName = name;

    if (keep <= 0) return Made::New;
    int over = int(dated.size()) + 1 - keep;  // the new one counts too
    for (const std::string& old : dated) {
        if (over <= 0) break;
        if (old == spare) continue;
        --over;
        fs::remove_all(root / Path(old), ec);
        if (ec) log::Error("save backup: \"{}\" can't be deleted (error {})", old, ec.value());
        else log::Info("save backup: deleted the old \"{}\"", old);
    }
    return Made::New;
}

bool Restore(const fs::path& saved, const std::string& name, const std::string& world, int keep) {
    if (!IsPlainName(name) || !IsPlainName(world) || !IsWorld(Path(world).wstring())) return Failed(false, "no such backup");
    const fs::path root = saved / kFolder, from = root / Path(name) / Path(world), to = saved / Path(world);
    const fs::path unfinished = root / kUnfinished, replaced = root / kReplaced;
    if (!ReadSave(from).there) return Failed(false, "the backup to restore has no save");
    if (Make(saved, keep, nullptr, name) == Made::Failed) return Failed(false, "not restored, as the save there is now can't be backed up");

    Error ec;
    fs::remove_all(unfinished, ec);
    if (!ec) fs::remove_all(replaced, ec);  // Recover() has seen to it that it's not needed
    if (ec) return Failed(false, "the folders to restore with can't be removed", ec);
    std::vector<fs::path> files;
    AddFiles(from, from, files, ec);
    if (ec || !CopyFiles(from, unfinished / Path(world), files, ec)) return Failed(false, "copying the backup failed", ec);
    if (!SameFolder(from, unfinished / Path(world))) return Failed(false, "the copy isn't the same as the backup");

    // Two renames, so there's never half a save.
    const bool had = fs::exists(to, ec);
    if (had) {
        fs::create_directories(replaced, ec);
        if (!ec) Move(to, replaced / Path(world), ec);
        if (ec) return Failed(false, "the save can't be moved away", ec);
    }
    Move(unfinished / Path(world), to, ec);
    if (ec) {
        Failed(false, "the restored save can't be put in place", ec);
        if (had) Move(replaced / Path(world), to, ec);
        if (ec) Failed(false, "nor the old one back: that's tried again when the game starts", ec);
        return false;
    }
    fs::remove_all(replaced, ec);
    fs::remove_all(unfinished, ec);
    log::Info("save backup: {} restored from \"{}\"", world, name);
    return true;
}

bool SetKept(const fs::path& saved, const std::string& name, bool kept) {
    const bool is = IsKeptByUs(name);
    if (is == kept) return true;
    if (!is && !IsDated(name)) return kept;  // the player's own name: kept anyway
    Error ec;
    const fs::path root = saved / kFolder;
    const std::string to = kept ? name + std::string(kKept) : name.substr(0, kDated.size());
    if (fs::exists(root / Path(to), ec)) return Failed(false, "there's a backup of that name already");
    Move(root / Path(name), root / Path(to), ec);
    return ec ? Failed(false, "a backup can't be renamed", ec) : true;
}

bool Delete(const fs::path& saved, const std::string& name) {
    Error ec;
    const fs::path folder = saved / kFolder / Path(name);
    if (!IsPlainName(name) || SaveFiles(folder, ec).empty() || ec) return Failed(false, "no such backup to delete", ec);
    fs::remove_all(folder, ec);
    if (ec) return Failed(false, "a backup can't be deleted", ec);
    log::Info("save backup: deleted \"{}\", as asked", name);
    return true;
}

void Recover(const fs::path& saved) {
    const fs::path replaced = saved / kFolder / kReplaced;
    Error ec;
    if (!fs::exists(replaced, ec)) return;
    for (fs::directory_iterator it(replaced, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path to = saved / it->path().filename();
        Error bad;
        if (fs::exists(to, bad) || bad) continue;
        Move(it->path(), to, bad);
        if (bad) return void(Failed(false, "a save that was being replaced can't be put back", bad));
        log::Info("save backup: {} put back, its restore was cut short", Utf8(to.filename()));
        break;  // there's only ever one; the folder has changed under the iterator
    }
    fs::remove_all(replaced, ec);
}

void AtStartup() {
    try {
        const fs::path saved = SavedFolder();
        Recover(saved);
        if (Keep() > 0 && Make(saved, Keep()) == Made::NoSaves) log::Info("save backup: no saves yet");
    } catch (const std::exception& e) {
        log::Error("save backup: {}", e.what());
    }
}

}  // namespace af::save_backup
