#include "game/world_map.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <utility>

#include "core/log.h"

namespace af::world_map {
namespace {

// Walks through JSON text once, handing out what's asked for and skipping the rest: the file
// is large and nearly all of it is of no use here. Anything malformed stops it (`ok`).
class Json {
public:
    explicit Json(const std::string& text) : p_(text.data()), end_(text.data() + text.size()) {
        if (text.starts_with("\xEF\xBB\xBF")) p_ += 3;
    }
    bool ok = true;

    // `member` is called with each key and has to read or Skip() the value.
    template <typename F>
    void Object(F&& member) {
        if (!Take('{')) return Fail();
        if (Take('}')) return;
        do {
            const std::string key = String();
            if (!Take(':')) return Fail();
            member(key);
        } while (ok && Take(','));
        if (!Take('}')) Fail();
    }
    template <typename F>
    void Array(F&& element) {
        if (!Take('[')) return Fail();
        if (Take(']')) return;
        do element();
        while (ok && Take(','));
        if (!Take(']')) Fail();
    }
    std::string String() {
        std::string out;
        if (!Take('"')) return Fail(), out;
        while (p_ < end_ && *p_ != '"') {
            if (*p_ != '\\') {
                out += *p_++;
                continue;
            }
            if (++p_ >= end_) break;
            const char c = *p_++;
            if (c == 'u') {
                char hex[5] = {};
                for (int i = 0; i < 4 && p_ < end_; ++i) hex[i] = *p_++;
                const unsigned code = unsigned(std::strtoul(hex, nullptr, 16));
                if (code < 0x80) {
                    out += char(code);
                } else if (code < 0x800) {
                    out += char(0xC0 | code >> 6);
                    out += char(0x80 | (code & 0x3F));
                } else {
                    out += char(0xE0 | code >> 12);
                    out += char(0x80 | (code >> 6 & 0x3F));
                    out += char(0x80 | (code & 0x3F));
                }
            } else {
                out += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' || c == 'f' ? ' ' : c;
            }
        }
        if (p_ >= end_) return Fail(), out;
        ++p_;
        return out;
    }
    double Number() {
        Space();
        char* after = nullptr;
        const double v = std::strtod(p_, &after);  // the text ends in a zero
        if (after == p_) return Fail(), 0;
        p_ = after;
        return v;
    }
    bool Bool() {
        Space();
        const bool yes = p_ < end_ && *p_ == 't';
        Skip();
        return yes;
    }
    void Skip() {
        Space();
        if (p_ >= end_) return Fail();
        if (*p_ == '{') return Object([&](const std::string&) { Skip(); });
        if (*p_ == '[') return Array([&] { Skip(); });
        if (*p_ == '"') return void(String());
        const char* start = p_;  // a number, true, false or null
        while (p_ < end_ && *p_ != ',' && *p_ != '}' && *p_ != ']' && *p_ > ' ') ++p_;
        if (p_ == start) Fail();
    }

private:
    const char *p_, *end_;

    void Space() {
        while (p_ < end_ && (*p_ == ' ' || *p_ == '\n' || *p_ == '\r' || *p_ == '\t')) ++p_;
    }
    bool Take(char c) {
        Space();
        if (!ok || p_ >= end_ || *p_ != c) return false;
        ++p_;
        return true;
    }
    void Fail() { ok = false; }
};

struct Zone {
    int id = 0;
    std::string name;
    double x = 0, y = 0, size = 0;  // centimetres
};

// A smooth line through the points.
std::vector<Point> Smooth(const std::vector<Point>& nodes, bool loop) {
    const int n = int(nodes.size());
    if (n < 2) return {};
    auto at = [&](int i) { return nodes[size_t(loop ? (i + n) % n : std::clamp(i, 0, n - 1))]; };
    std::vector<Point> out;
    constexpr int kSteps = 16;
    for (int i = 0; i < (loop ? n : n - 1); ++i) {
        const Point a = at(i - 1), b = at(i), c = at(i + 1), d = at(i + 2);
        for (int s = 0; s < kSteps; ++s) {
            const float t = float(s) / kSteps, t2 = t * t, t3 = t2 * t;
            auto mix = [&](float p, float q, float r, float u) {
                return 0.5f * (2 * q + (r - p) * t + (2 * p - 5 * q + 4 * r - u) * t2 + (3 * q - p - 3 * r + u) * t3);
            };
            out.push_back({mix(a.x, b.x, c.x, d.x), mix(a.y, b.y, c.y, d.y)});
        }
    }
    out.push_back(loop ? nodes.front() : nodes.back());
    return out;
}

bool ReadFile(const std::wstring& path, std::string& out) {
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"rb") != 0 || !file) return false;
    fseek(file, 0, SEEK_END);
    const long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    out.resize(size > 0 ? size_t(size) : 0);
    const bool ok = !out.empty() && fread(out.data(), 1, out.size(), file) == out.size();
    fclose(file);
    return ok;
}

std::mutex g_mutex;
std::shared_ptr<const World> g_world;  // guarded by g_mutex

}  // namespace

const Region* World::At(Point p) const {
    const int x = int(std::floor(p.x)), y = int(std::floor(p.y));
    return x >= 0 && y >= 0 && x < columns && y < rows ? &regions[size_t(y * columns + x)] : nullptr;
}

std::shared_ptr<const World> Load(const std::wstring& folder) {
    std::string text;
    if (!ReadFile(folder + L"\\ServerGrid.json", text)) return nullptr;
    auto world = std::make_shared<World>();
    world->pictures = folder + L"\\ServerGrid\\";
    double grid = 0;
    struct Server {
        int x = -1, y = -1;
        std::string name, climate;
        std::vector<Zone> zones;
    };
    std::vector<Server> servers;
    struct Path {
        std::vector<std::pair<double, double>> nodes;
        double width = 0;
        bool loop = false;
    };
    std::vector<Path> paths;

    Json json(text);
    json.Object([&](const std::string& key) {
        if (key == "gridSize") grid = json.Number();
        else if (key == "totalGridsX") world->columns = int(json.Number());
        else if (key == "totalGridsY") world->rows = int(json.Number());
        else if (key == "servers") json.Array([&] {
            Server& s = servers.emplace_back();
            json.Object([&](const std::string& k) {
                if (k == "gridX") s.x = int(json.Number());
                else if (k == "gridY") s.y = int(json.Number());
                else if (k == "name") s.name = json.String();
                else if (k == "serverTemplateName") s.climate = json.String();
                else if (k == "discoZones") json.Array([&] {
                    Zone& z = s.zones.emplace_back();
                    json.Object([&](const std::string& f) {
                        if (f == "name") z.name = json.String();
                        else if (f == "id") z.id = int(json.Number());
                        else if (f == "worldX") z.x = json.Number();
                        else if (f == "worldY") z.y = json.Number();
                        else if (f == "sizeX") z.size = json.Number();
                        else json.Skip();
                    });
                });
                else json.Skip();
            });
        });
        else if (key == "tradeWinds") json.Array([&] {
            Path& path = paths.emplace_back();
            json.Object([&](const std::string& k) {
                if (k == "isLooping") path.loop = json.Bool();
                else if (k == "Nodes") json.Array([&] {
                    auto& node = path.nodes.emplace_back();
                    json.Object([&](const std::string& f) {
                        if (f == "worldX") node.first = json.Number();
                        else if (f == "worldY") node.second = json.Number();
                        else if (f == "width") path.width = std::max(path.width, json.Number());
                        else json.Skip();
                    });
                });
                else json.Skip();
            });
        });
        else json.Skip();
    });
    if (!json.ok || grid <= 0 || world->columns <= 0 || world->rows <= 0 || world->columns > 64 || world->rows > 64) return nullptr;
    world->regionMetres = float(grid / 100);

    world->regions.resize(size_t(world->columns) * size_t(world->rows));
    for (int y = 0; y < world->rows; ++y)
        for (int x = 0; x < world->columns; ++x) {
            Region& r = world->regions[size_t(y * world->columns + x)];
            r.x = x;
            r.y = y;
            r.id = (x >= 26 ? std::string(1, char('A' + x / 26 - 1)) : std::string()) + char('A' + x % 26) + std::to_string(y + 1);
        }
    for (const Server& s : servers) {
        if (s.x < 0 || s.y < 0 || s.x >= world->columns || s.y >= world->rows) continue;
        world->regions[size_t(s.y * world->columns + s.x)].name = s.name.empty() ? s.climate : s.name;
        const size_t first = world->places.size();
        std::vector<const Zone*> zones;
        for (const Zone& z : s.zones) zones.push_back(&z);
        std::stable_sort(zones.begin(), zones.end(), [](const Zone* a, const Zone* b) { return a->size > b->size; });
        for (const Zone* z : zones) {
            const Point at{float(z->x / grid), float(z->y / grid)};
            auto same = std::find_if(world->places.begin() + ptrdiff_t(first), world->places.end(), [&](const Place& p) {
                return std::hypot(p.at.x - at.x, p.at.y - at.y) < 0.03f;
            });
            if (same == world->places.end()) same = world->places.insert(same, {z->name, {}, at, float(z->size / grid)});
            same->zones.push_back(z->id);
        }
    }
    for (const Path& path : paths) {
        std::vector<Point> nodes;
        for (auto [x, y] : path.nodes) nodes.push_back({float(x / grid), float(y / grid)});
        world->winds.push_back({Smooth(nodes, path.loop), float(path.width / grid)});
    }
    return world;
}

void Start(const std::wstring& folder) {
    std::thread([folder] {
        auto world = Load(folder);
        if (world)
            log::Info("atlas: a world of {} by {} regions, {} places, {} trade winds", world->columns, world->rows, world->places.size(),
                      world->winds.size());
        else log::Error("atlas: ServerGrid.json can't be read; the game's map stays");
        std::lock_guard lock(g_mutex);
        g_world = std::move(world);
    }).detach();
}

std::shared_ptr<const World> Get() {
    std::lock_guard lock(g_mutex);
    return g_world;
}

}  // namespace af::world_map
