#include "game/atlas.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <iterator>
#include <mutex>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/config.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/hub.h"
#include "game/safe_read.h"
#include "game/ue.h"
#include "game/world_map.h"

namespace af::atlas {
namespace {

constexpr int kMaxThings = 2000;
constexpr uint8_t kCollapsed = 1;  // ESlateVisibility

struct {
    // Where the player is
    int32_t gameInstance = -1, gridInfo = -1, serverId = -1, columns = -1, rows = -1, gridSize = -1, mainRegion = -1;
    int32_t rootComponent = -1, componentToWorld = -1;
    // The player's things
    int32_t playerState = -1, hud = -1, spawnPoints = -1, playerData = -1, discovered = -1;
    int32_t spSize = -1, spId = -1, spName = -1, spType = -1, spShip = -1, spServer = -1, spAt = -1, spNext = -1, spDead = -1;
    int32_t profile = -1, markers = -1, maxMarkers = -1;
    int32_t mkSize = -1, mkX = -1, mkY = -1, mkName = -1, mkHasColor = -1, mkColor = -1;
    int32_t inventory = -1, items = -1, itemId = -1, itemName = -1, customData = -1, cdSize = -1, cdFloats = -1;
    // Fog of war
    int32_t gameState = -1, noFog = -1, fog = -1, fogRegions = -1, fogSize = -1, fogBuffer = -1, fogW = -1, fogH = -1;
    // The game's page
    int32_t map = -1, atlasKey = -1, widgetTree = -1, rootWidget = -1, visibility = -1;
} off;

struct Vector2 {
    float x, y;
};
struct Color {  // FLinearColor
    float r, g, b, a;
};
struct GameString {  // FString
    wchar_t* data;
    int32_t num, max;
};

using PlainFn = void(__fastcall*)(void* self);
using MallocFn = void*(__fastcall*)(size_t bytes, uint32_t align);
// Strings and the colour are passed by hidden reference (its code reads them through rdx and
// the stack); it frees both strings itself.
using AddMarkerFn = bool(__fastcall*)(void* profile, GameString* name, float x, float y, const Color* color, GameString* subAtlas,
                                      bool isShip, uint32_t shipId);
using RemoveMarkerFn = void(__fastcall*)(void* profile, int index);
// SetVisibility takes its TEnumAsByte by hidden reference (see vanilla_hud.cpp).
using SetVisibilityFn = void(__fastcall*)(void* widget, const uint8_t* visibility);
PlainFn fnRequestSpawnPoints = nullptr;
MallocFn fnMalloc = nullptr;
AddMarkerFn fnAddMarker = nullptr;
RemoveMarkerFn fnRemoveMarker = nullptr;
SetVisibilityFn fnSetVisibility = nullptr;
bool g_ok = false;

bool CallPlain(PlainFn fn, void* self) {
    __try {
        fn(self);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* CallMalloc(size_t bytes) {
    __try {
        return fnMalloc(bytes, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool CallAddMarker(void* profile, GameString* name, float x, float y, const Color* color, GameString* subAtlas) {
    __try {
        return fnAddMarker(profile, name, x, y, color, subAtlas, false, 0xFFFFFFFF);  // as the game's marker window does
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallRemoveMarker(void* profile, int index) {
    __try {
        fnRemoveMarker(profile, index);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallSetVisibility(void* widget, uint8_t visibility) {
    __try {
        fnSetVisibility(widget, &visibility);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// An object pointer field, null if it is or can't be read.
void* Pointer(const void* base, int32_t offset) {
    void* p = nullptr;
    return SafeRead(base, offset, p) ? p : nullptr;
}

// --- The game's page ---------------------------------------------------------------------------

void* g_hiddenRoot = nullptr;  // the page's root widget while collapsed, and what it was before
uint8_t g_hiddenWas = 0;

void ShowGamePage() {
    if (g_hiddenRoot && ue::IsLive(g_hiddenRoot) && ue::IsA(g_hiddenRoot, "Widget")) CallSetVisibility(g_hiddenRoot, g_hiddenWas);
    g_hiddenRoot = nullptr;
}

// Only what's inside the page is hidden, so the page keeps the focus and its keys still
// close it. Rechecked every tick: the page may show it again itself. The same class also
// asks where to respawn and fast travel, but then it isn't a page of the hub.
bool HideGamePage(void* page) {
    void* root = Pointer(Pointer(page, off.widgetTree), off.rootWidget);
    uint8_t vis = 0;
    if (!root || !ue::IsA(root, "Widget") || !SafeRead(root, off.visibility, vis)) return false;
    if (vis == kCollapsed) return true;
    g_hiddenRoot = root;
    g_hiddenWas = vis;
    return CallSetVisibility(root, kCollapsed);
}

// --- Reading -----------------------------------------------------------------------------------

// What's read twice a second, or less often.
struct {
    void* page = nullptr;  // the page it was read for
    ULONGLONG things = 0, asked = 0, fog = 0;
    std::vector<state::AtlasThing> list;
    std::shared_ptr<const std::vector<int>> found;
    std::shared_ptr<const state::Fog> seen;
} g;

void* PlayerState() {
    void* ps = Pointer(ue::LocalPlayerController(), off.playerState);
    return ps && ue::IsA(ps, "ShooterPlayerState") ? ps : nullptr;
}

void* Profile() {
    void* p = Pointer(ue::LocalPlayerController(), off.profile);
    return p && ue::IsA(p, "PrimalLocalProfile") ? p : nullptr;
}

void* GridInfo() { return Pointer(Pointer(ue::World(), off.gameInstance), off.gridInfo); }

// A server id is the region's column and row. False for one that isn't on the world map.
bool RegionOf(int32_t serverId, const world_map::World& world, int& x, int& y) {
    x = serverId >> 16;
    y = serverId & 0xFFFF;
    return serverId >= 0 && x < world.columns && y < world.rows;
}

bool ReadPlayer(const world_map::World& world, state::Atlas& out) {
    void* grid = GridInfo();
    int32_t server = -1, columns = 0, rows = 0;
    float size = 0;
    if (!SafeRead(grid, off.serverId, server) || !SafeRead(grid, off.columns, columns) || !SafeRead(grid, off.rows, rows)) return false;
    SafeRead(grid, off.gridSize, size);
    int x = 0, y = 0;
    if (columns != world.columns || rows != world.rows || !RegionOf(server, world, x, y)) return false;
    if (!(size > 1000 && size < 1e9f)) size = world.regionMetres * 100;
    float transform[8] = {};  // FTransform: the rotation as a quaternion, then the position
    void* root = Pointer(ue::LocalPawn(), off.rootComponent);
    if (!root || !SafeCopy(transform, static_cast<uint8_t*>(root) + off.componentToWorld, sizeof(transform))) return true;
    const float qx = transform[0], qy = transform[1], qz = transform[2], qw = transform[3];
    // The middle of the region is at the level's origin (UMapInfo::GetMapLocation).
    const float rx = transform[4] / size + 0.5f, ry = transform[5] / size + 0.5f;
    if (!std::isfinite(rx) || !std::isfinite(ry) || std::fabs(rx) > 2 || std::fabs(ry) > 2) return true;
    out.here = true;
    out.x = float(x) + rx;
    out.y = float(y) + ry;
    out.yaw = std::atan2(2 * (qw * qz + qx * qy), 1 - 2 * (qy * qy + qz * qz)) * 57.2957795f;
    return true;
}

const char* ShipName(uint8_t type) {
    constexpr const char* kNames[] = {"Ship", "Brigantine", "Raft", "Dinghy", "Sloop", "Schooner", "Galleon", "Trade ship", "Ramming galley",
                                      "Kraken ship", "Mortar ship", "Turtle ship", "Carrack", "Cog", "Tramp freighter", "Broadsider",
                                      "Harrier", "Pegasus", "Schooner", "Brigantine", "Galleon"};  // EShipType
    return type < std::size(kNames) ? kNames[type] : "Ship";
}

// Ships and beds. The game keeps a list for its own map (AShooterPlayerState::
// CachedSpawnPointInfos), filled by AShooterHUD::RequestSpawnPointInfos.
void ReadSpawnPoints(void* ps, const world_map::World& world, bool say) {
    ue::TArray<uint8_t> points{};
    if (!SafeRead(ps, off.spawnPoints, points) || !points.data || points.num < 0 || points.num > kMaxThings) points.num = 0;
    if (say) log::Info("atlas: {} ships and beds", points.num);
    std::unordered_set<uint32_t> ids;
    for (int i = 0; i < points.num; ++i) {
        const uint8_t* p = points.data + ptrdiff_t(i) * off.spSize;
        uint32_t id = 0;
        uint32_t next = 0;
        int32_t server = -1;
        uint8_t type = 0, ship = 0, dead = 0;
        Vector2 at{};
        if (!SafeRead(p, off.spId, id) || !SafeRead(p, off.spType, type) || !SafeRead(p, off.spServer, server) || !SafeRead(p, off.spAt, at)) continue;
        SafeRead(p, off.spShip, ship);
        SafeRead(p, off.spNext, next);
        SafeRead(p, off.spDead, dead);
        const std::string name = ue::ReadFString(p, off.spName, 64);
        if (say && i < 12)
            log::Info("atlas:   {} \"{}\" type {} ship {} region {},{} at {:.3f} {:.3f} next {} dead {}", id, name, type, ship, server >> 16,
                      server & 0xFFFF, at.x, at.y, next, dead);
        int x = 0, y = 0;
        if (dead || type > 1 || !RegionOf(server, world, x, y) || !(std::fabs(at.x) < 2 && std::fabs(at.y) < 2) || !ids.insert(id).second) continue;
        state::AtlasThing t;
        t.kind = type == 0 ? state::AtlasKind::Ship : state::AtlasKind::Bed;
        t.key = id;
        t.name = name.empty() ? (type == 0 ? ShipName(ship) : "Bed") : name;
        if (type == 0) t.what = ShipName(ship);
        t.x = float(x) + at.x;
        t.y = float(y) + at.y;
        g.list.push_back(std::move(t));
    }
}

// The marker's coordinates are degrees from the middle of the world, east and north, 100 at
// its edges (UMapInfo::UpdateMarkers turns them back like this).
void ReadMarkers(const world_map::World& world, bool say) {
    void* profile = Profile();
    ue::TArray<uint8_t> markers{};
    if (!SafeRead(profile, off.markers, markers) || !markers.data || markers.num < 0 || markers.num > kMaxThings) markers.num = 0;
    if (say) log::Info("atlas: {} markers", markers.num);
    for (int i = 0; i < markers.num; ++i) {
        const uint8_t* m = markers.data + ptrdiff_t(i) * off.mkSize;
        float east = 0, north = 0;
        bool colored = false;
        if (!SafeRead(m, off.mkX, east) || !SafeRead(m, off.mkY, north) || !std::isfinite(east) || !std::isfinite(north)) continue;
        state::AtlasThing t;
        t.kind = state::AtlasKind::Marker;
        t.name = ue::ReadFString(m, off.mkName, 64);
        if (t.name.empty()) t.name = "Marker";
        t.x = (east + 100) / 200 * float(world.columns);
        t.y = (100 - north) / 200 * float(world.rows);
        if (SafeRead(m, off.mkHasColor, colored) && colored) SafeRead(m, off.mkColor, t.color);
        t.index = i;
        uint32_t bits[2];
        std::memcpy(&bits[0], &east, 4);
        std::memcpy(&bits[1], &north, 4);
        t.key = uint64_t(bits[0]) << 32 | bits[1];
        if (say && i < 6) log::Info("atlas:   \"{}\" at {:.2f} {:.2f} colour {:08X}", t.name, east, north, t.color);
        g.list.push_back(std::move(t));
    }
}

// Treasure maps in the player's inventory: where the chest is comes as the item's own data,
// "ChestGlobalLocation", in centimetres from the world's corner.
void ReadTreasure(const world_map::World& world, bool say) {
    ue::TArray<void*> items{};
    if (!SafeRead(Pointer(ue::LocalPawn(), off.inventory), off.items, items) || !items.data || items.num < 0 || items.num > 4000) return;
    for (int i = 0; i < items.num; ++i) {
        void* item = nullptr;
        if (!SafeRead(items.data, i * int32_t(sizeof(void*)), item) || !item || !ue::IsA(item, "PrimalItem_TreasureMap")) continue;
        ue::TArray<uint8_t> data{};
        if (!SafeRead(item, off.customData, data) || !data.data || data.num <= 0 || data.num > 64) continue;
        for (int k = 0; k < data.num; ++k) {
            ue::TArray<float> floats{};
            Vector2 at{};
            if (!SafeRead(data.data, k * off.cdSize + off.cdFloats, floats) || floats.num < 3 || !SafeRead(floats.data, 0, at)) continue;
            const float size = world.regionMetres * 100;
            state::AtlasThing t;
            t.kind = state::AtlasKind::Treasure;
            t.x = at.x / size;
            t.y = at.y / size;
            if (say) log::Info("atlas: treasure at {:.3f} {:.3f}", t.x, t.y);
            if (!world.At({t.x, t.y})) continue;
            t.name = ue::ReadFString(item, off.itemName, 64);
            if (t.name.empty()) t.name = "Treasure map";
            SafeRead(item, off.itemId, t.key);
            g.list.push_back(std::move(t));
            break;
        }
    }
}

void ReadFound(void* ps, bool say) {
    ue::TArray<int16_t> ids{};
    std::vector<int> found;
    if (SafeRead(ps, off.playerData + off.discovered, ids) && ids.data && ids.num > 0 && ids.num <= 20000) {
        std::vector<int16_t> raw(static_cast<size_t>(ids.num));
        if (SafeCopy(raw.data(), ids.data, raw.size() * sizeof(int16_t))) found.assign(raw.begin(), raw.end());
    }
    std::sort(found.begin(), found.end());
    if (say) log::Info("atlas: {} places discovered", found.size());
    if (!g.found || *g.found != found) g.found = std::make_shared<const std::vector<int>>(std::move(found));
}

// UFogOfWar::RegionFOWDataMap: per atlas a grid of bytes over the whole of it, not 0 where
// the player has been (UFogOfWar::IsLocationVisible). Keyed by the atlas's name; the main one's
// may be empty. It's large (5632 square for 11 by 11 regions), so only every few are read.
void ReadFog(bool say) {
    bool none = false;
    std::shared_ptr<state::Fog> fog;
    SafeRead(Pointer(ue::World(), off.gameState), off.noFog, none);
    void* source = none ? nullptr : Pointer(ue::LocalPlayerController(), off.fog);
    ue::TArray<uint8_t> map{};  // the TMap's sparse array: pairs of FString and FRegionFOWData, then two ints
    const int32_t stride = int32_t(sizeof(GameString)) + off.fogSize + 8;
    if (source && SafeRead(source, off.fogRegions, map) && map.data && map.num > 0 && map.num <= 64) {
        const std::string main = ue::ReadFString(GridInfo(), off.mainRegion, 64);
        for (int i = 0; i < map.num; ++i) {
            const uint8_t* pair = map.data + ptrdiff_t(i) * stride;
            const uint8_t* data = pair + sizeof(GameString);
            ue::TArray<uint8_t> buffer{};
            int w = 0, h = 0;
            const std::string name = ue::ReadFString(pair, 0, 64);
            if (!SafeRead(data, off.fogBuffer, buffer) || !SafeRead(data, off.fogW, w) || !SafeRead(data, off.fogH, h)) continue;
            if (say) log::Info("atlas: fog \"{}\" {}x{}, {} bytes", name, w, h, buffer.num);
            if (fog || name != main || w <= 0 || h <= 0 || w > 16384 || h > 16384 || buffer.num != w * h) continue;
            const int step = (std::max(w, h) + 767) / 768;
            fog = std::make_shared<state::Fog>();
            fog->w = w / step;
            fog->h = h / step;
            fog->seen.resize(size_t(fog->w) * size_t(fog->h));
            std::vector<uint8_t> row(static_cast<size_t>(w));
            for (int y = 0; y < fog->h && fog; ++y) {
                if (!SafeCopy(row.data(), buffer.data + ptrdiff_t(y * step + step / 2) * w, row.size())) {
                    fog.reset();
                    break;
                }
                for (int x = 0; x < fog->w; ++x) fog->seen[size_t(y) * size_t(fog->w) + size_t(x)] = row[size_t(x * step + step / 2)] ? 255 : 0;
            }
        }
    }
    if (say && fog)
        log::Info("atlas: fog read, {:.2f}% of the world seen", 100.0 * double(std::count(fog->seen.begin(), fog->seen.end(), 255)) / double(fog->seen.size()));
    else if (say) log::Info("atlas: fog {}", none ? "switched off by the world" : "not found: everything shows");
    if (!fog != !g.seen || (fog && fog->seen != g.seen->seen)) g.seen = std::move(fog);
}

// --- Markers -----------------------------------------------------------------------------------

struct Request {
    bool add = false;
    float x = 0, y = 0;
    std::string name;
    uint32_t color = 0;
    uint64_t key = 0;
    int index = -1;
};
std::mutex g_mutex;
std::vector<Request> g_requests;  // guarded by g_mutex

// A string the game may free.
bool MakeString(const std::string& text, GameString& out) {
    out = {};
    wchar_t wide[128];
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide, int(std::size(wide)));
    if (n <= 1) return text.empty();
    out.data = static_cast<wchar_t*>(CallMalloc(size_t(n) * sizeof(wchar_t)));
    if (!out.data) return false;
    std::memcpy(out.data, wide, size_t(n) * sizeof(wchar_t));
    out.num = out.max = n;
    return true;
}

void Run(const Request& r, const world_map::World& world) {
    void* profile = Profile();
    ue::TArray<uint8_t> markers{};
    if (!profile || !SafeRead(profile, off.markers, markers)) return;
    if (!r.add) {
        // It must still be the same one: the list may have changed since it was drawn.
        Vector2 at{};
        if (r.index < 0 || r.index >= markers.num || !SafeRead(markers.data, r.index * off.mkSize + off.mkX, at.x) ||
            !SafeRead(markers.data, r.index * off.mkSize + off.mkY, at.y))
            return;
        uint32_t bits[2];
        std::memcpy(bits, &at, sizeof(bits));
        if ((uint64_t(bits[0]) << 32 | bits[1]) != r.key) return;
        const bool ok = CallRemoveMarker(profile, r.index);
        log::Info("atlas: marker \"{}\" removed{}", r.name, ok ? "" : " (the call failed)");
        return;
    }
    int most = 0;
    if (SafeRead(ue::LocalPlayerController(), off.maxMarkers, most) && most > 0 && markers.num >= most) {
        log::Info("atlas: no more than {} markers", most);
        return;
    }
    // Which atlas it's on, as the game's map names the one it shows; may be empty.
    const std::string atlas = g.page ? ue::ReadFString(Pointer(g.page, off.map), off.atlasKey, 64) : std::string();
    GameString name{}, sub{};
    if (!MakeString(r.name, name) || !MakeString(atlas, sub)) return;
    auto part = [&](int shift) { return std::pow(float(r.color >> shift & 0xFF) / 255, 2.2f); };
    const Color color{part(16), part(8), part(0), 1};
    const float east = r.x / float(world.columns) * 200 - 100, north = 100 - r.y / float(world.rows) * 200;
    const bool ok = CallAddMarker(profile, &name, east, north, &color, &sub);
    log::Info("atlas: marker \"{}\" at {:.2f} {:.2f} on \"{}\": {}", r.name, east, north, atlas, ok ? "added" : "refused");
}

std::wstring GameFolder() {  // ShooterGame, two up from Binaries/Win64
    wchar_t path[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(nullptr, path, DWORD(std::size(path)));
    std::wstring folder(path, n);
    for (int i = 0; i < 3; ++i) folder = folder.substr(0, folder.find_last_of(L"\\/"));
    return folder;
}

}  // namespace

bool Init() {
    off.gameInstance = pdb::Offset("UWorld", "OwningGameInstance");
    off.gameState = pdb::Offset("UWorld", "GameState");
    off.gridInfo = pdb::Offset("UShooterGameInstance", "GridInfo");
    off.serverId = pdb::Offset("FSeamlessGridInfo", "CurrentServerId");
    off.columns = pdb::Offset("FSeamlessGridInfo", "TotalGridsX");
    off.rows = pdb::Offset("FSeamlessGridInfo", "TotalGridsY");
    off.gridSize = pdb::Offset("FSeamlessGridInfo", "GridSize");
    off.mainRegion = pdb::Offset("FSeamlessGridInfo", "MainRegionName");
    off.rootComponent = pdb::Offset("AActor", "RootComponent");
    off.componentToWorld = pdb::Offset("USceneComponent", "ComponentToWorld");
    off.playerState = pdb::Offset("AController", "PlayerState");
    off.hud = pdb::Offset("APlayerController", "MyHUD");
    off.spawnPoints = pdb::Offset("AShooterPlayerState", "CachedSpawnPointInfos");
    off.playerData = pdb::Offset("AShooterPlayerState", "MyPlayerDataStruct");
    off.discovered = pdb::Offset("FPrimalPlayerDataStruct", "DiscoveredZonesNew");
    off.spSize = int32_t(pdb::SizeOf("FSpawnPointInfo"));
    off.spId = pdb::Offset("FSpawnPointInfo", "EntityID");
    off.spName = pdb::Offset("FSpawnPointInfo", "EntityName");
    off.spType = pdb::Offset("FSpawnPointInfo", "EntityType");
    off.spShip = pdb::Offset("FSpawnPointInfo", "ShipType");
    off.spServer = pdb::Offset("FSpawnPointInfo", "ServerId");
    off.spAt = pdb::Offset("FSpawnPointInfo", "RelativeLocationInServer");
    off.spNext = pdb::Offset("FSpawnPointInfo", "NextAllowedUseTime");
    off.spDead = pdb::Offset("FSpawnPointInfo", "bIsDead");
    off.profile = pdb::Offset("AShooterPlayerController", "PrimalLocalProfile");
    off.maxMarkers = pdb::Offset("AShooterPlayerController", "MaxMapMarkers");
    off.markers = pdb::Offset("UPrimalLocalProfile", "MapMarkers");
    off.mkSize = int32_t(pdb::SizeOf("FPrimalMapMarkerEntryData"));
    off.mkX = 0;  // the two coordinates come first, then the name
    off.mkY = 4;
    off.mkName = 8;
    off.mkHasColor = pdb::Offset("FPrimalMapMarkerEntryData", "bOverrideMarkerTextColor");
    off.mkColor = off.mkHasColor >= 0 ? off.mkHasColor + 4 : -1;
    off.inventory = pdb::Offset("APrimalCharacter", "MyInventoryComponent");
    off.items = pdb::Offset("UPrimalInventoryComponent", "InventoryItems");
    off.itemId = pdb::Offset("UPrimalItem", "ItemID");
    off.itemName = pdb::Offset("UPrimalItem", "DescriptiveNameBase");
    off.customData = pdb::Offset("UPrimalItem", "CustomItemDatas");
    off.cdSize = int32_t(pdb::SizeOf("FCustomItemData"));
    off.cdFloats = pdb::Offset("FCustomItemData", "CustomDataFloats");
    off.noFog = pdb::Offset("AShooterGameState", "bDisableFogOfWar");
    off.fog = pdb::Offset("AShooterPlayerController", "FogOfWar");
    off.fogRegions = pdb::Offset("UFogOfWar", "RegionFOWDataMap");
    off.fogSize = int32_t(pdb::SizeOf("FRegionFOWData"));
    off.fogBuffer = pdb::Offset("FRegionFOWData", "WideVisibilityBuffer");
    off.fogW = pdb::Offset("FRegionFOWData", "WideGridSizeX");
    off.fogH = pdb::Offset("FRegionFOWData", "WideGridSizeY");
    off.map = pdb::Offset("UUI_Spawn", "RespawnPanelMap");
    off.atlasKey = pdb::Offset("USpawnMapWidget", "CurrentActiveAtlasKey");
    off.widgetTree = pdb::Offset("UUserWidget", "WidgetTree");
    off.rootWidget = pdb::Offset("UWidgetTree", "RootWidget");
    off.visibility = pdb::Offset("UWidget", "Visiblity");  // sic, the engine's spelling

    fnRequestSpawnPoints = reinterpret_cast<PlainFn>(pdb::Address("AShooterHUD::RequestSpawnPointInfos"));
    fnMalloc = reinterpret_cast<MallocFn>(pdb::Address("FMemory::Malloc"));
    fnAddMarker = reinterpret_cast<AddMarkerFn>(pdb::Address("UPrimalLocalProfile::AddMapMarker"));
    fnRemoveMarker = reinterpret_cast<RemoveMarkerFn>(pdb::Address("UPrimalLocalProfile::RemoveMapMarkerAt"));
    fnSetVisibility = reinterpret_cast<SetVisibilityFn>(pdb::Address("UWidget::SetVisibility", 1));

    g_ok = fnRequestSpawnPoints && fnMalloc && fnAddMarker && fnRemoveMarker && fnSetVisibility;
    static_assert(sizeof(off) % sizeof(int32_t) == 0);
    const int32_t* fields = reinterpret_cast<const int32_t*>(&off);
    for (size_t i = 0; i < sizeof(off) / sizeof(int32_t); ++i)
        if (fields[i] < 0) {
            log::Error("atlas: field {} not found", i);
            g_ok = false;
        }
    for (int32_t size : {off.spSize, off.mkSize, off.cdSize, off.fogSize}) g_ok &= size > 0;
    if (g_ok) world_map::Start(GameFolder());
    else log::Error("atlas: required symbols missing; the game's map stays");
    return g_ok;
}

void Read(state::Atlas& out) {
    if (!g_ok) return;
    const bool enabled = config::UiEnabled() && config::GetBool("atlas:enabled", true);
    if (!enabled) ShowGamePage();
    void* page = hub::OpenPage(state::HubTab::Atlas);
    if (!page || !ue::IsA(page, "UI_Spawn")) {
        g.page = nullptr;
        return;
    }
    out.open = true;
    const auto world = world_map::Get();
    void* ps = PlayerState();
    if (!enabled || !world || !ps || !ReadPlayer(*world, out)) {  // on a map of its own, say: the game's page has it
        if (enabled && g.page != page) {
            log::Info("atlas: not our map here (world {}, player {})", bool(world), ps != nullptr);
            ShowGamePage();
        }
        g.page = page;
        g.things = 0;
        return;
    }

    const ULONGLONG now = GetTickCount64();
    const bool fresh = g.page != page || !g.things;
    g.page = page;
    if (fresh || now - g.asked > 5000) {  // the page only asks when it opens, and ships move
        g.asked = now;
        void* hud = Pointer(ue::LocalPlayerController(), off.hud);
        if (hud && ue::IsA(hud, "ShooterHUD") && !CallPlain(fnRequestSpawnPoints, hud)) log::Error("atlas: asking for ships and beds failed");
    }
    if (fresh || now - g.things > 500) {
        // Said the first few times it opens, and again after a moment: the answer may take one.
        static int opened = 0;
        static ULONGLONG since = 0;
        static bool again = false;
        if (fresh) {
            since = now;
            again = ++opened <= 3;
        }
        const bool later = again && now - since > 2000, say = (fresh && again) || later;
        if (later) again = false;
        if (say) log::Info("atlas: player {} at {:.3f} {:.3f}, yaw {:.0f}", out.here ? "is" : "unknown", out.x, out.y, out.yaw);
        g.things = now;
        g.list.clear();
        ReadSpawnPoints(ps, *world, say);
        ReadMarkers(*world, say);
        ReadTreasure(*world, say);
        ReadFound(ps, say);
        if (say || now - g.fog > 5000) {
            g.fog = now;
            ReadFog(say);
        }
    }
    out.things = g.list;
    out.found = g.found;
    out.fog = g.seen;
    out.ours = HideGamePage(page);
}

bool Brief(state::Atlas& out) {
    const auto world = world_map::Get();
    void* ps = PlayerState();
    if (!g_ok || !world || !ps || !ReadPlayer(*world, out)) return false;
    static ULONGLONG asked = 0;  // the list of ships and beds only comes when asked for
    if (const ULONGLONG now = GetTickCount64(); !asked || now - asked > 60000) {
        asked = now;
        void* hud = Pointer(ue::LocalPlayerController(), off.hud);
        if (hud && ue::IsA(hud, "ShooterHUD")) CallPlain(fnRequestSpawnPoints, hud);
    }
    g.list.clear();
    ReadSpawnPoints(ps, *world, false);
    ReadMarkers(*world, false);
    ReadTreasure(*world, false);
    ReadFound(ps, false);
    out.things = g.list;
    out.found = g.found;
    return true;
}

bool Here(state::Atlas& out) {
    const auto world = world_map::Get();
    return g_ok && world && ReadPlayer(*world, out) && out.here;
}

void AddMarker(float x, float y, std::string name, uint32_t color) {
    std::lock_guard lock(g_mutex);
    g_requests.push_back({true, x, y, std::move(name), color});
}

void RemoveMarker(const state::AtlasThing& marker) {
    std::lock_guard lock(g_mutex);
    g_requests.push_back({false, 0, 0, marker.name, 0, marker.key, marker.index});
}

void Update() {
    std::vector<Request> requests;
    {
        std::lock_guard lock(g_mutex);
        requests.swap(g_requests);
    }
    const auto world = world_map::Get();
    if (requests.empty() || !g_ok || !world) return;
    for (const Request& r : requests) Run(r, *world);
    if (g.things > 1) g.things = 1;  // read again at once
}

}  // namespace af::atlas
