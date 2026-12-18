#include "game/footpath.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <queue>
#include <unordered_map>

#include "core/log.h"
#include "core/pdb.h"
#include "game/camps.h"

namespace af::footpath {
namespace {

// bool UVictoryCore::BPFastTrace(UWorld*, FVector from, FVector to, AActor* ignore): whether
// something is hit. The vectors go by pointer.
using TraceFn = bool(__fastcall*)(void* world, const Point* from, const Point* to, void* ignore);
TraceFn fnTrace = nullptr;

constexpr float kCell = 100;          // cm
constexpr float kStep = 90;           // cm up or down from one cell to the next, at most
constexpr float kLow = 50, kHigh = 130;  // cm above the ground: knee and chest
constexpr int kMostCells = 900;       // looked at from, per search
constexpr int kMostSkipped = 8;       // cells a straight leg may cut across

bool Hit(void* world, const Point& a, const Point& b, void* ignore) {  // a failed trace counts as a hit
    __try {
        return fnTrace(world, &a, &b, ignore);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

bool Ground(void* world, float x, float y, float z, Point& out) {
    const float from[3] = {x, y, z};
    float g[3];
    if (!camps::GroundAt(world, from, g)) return false;
    out = {g[0], g[1], g[2]};
    return true;
}

// The ground at (x, y) near the height of the feet someone comes from. Looked for from waist height
// down: from higher up, a roof, an overhang or a tree's crown would be found instead.
bool GroundNear(void* world, float x, float y, float feet, Point& out, float above = 130) {
    const float from[3] = {x, y, feet};
    float g[3];
    if (!camps::GroundBetween(world, from, above, 300, g, 20)) return false;
    out = {g[0], g[1], g[2]};
    return true;
}

// Where someone stands: the ground under them, unless the search for it found them instead.
Point Feet(void* world, const Point& body) {
    Point g;
    if (Ground(world, body.x, body.y, body.z, g) && g.z < body.z - 40 && g.z > body.z - 300) return g;
    return {body.x, body.y, body.z - 90};
}

float Flat(const Point& a, const Point& b) { return std::hypot(a.x - b.x, a.y - b.y); }

int64_t Key(int x, int y) { return (int64_t(x) << 32) ^ uint32_t(y); }

struct Cell {
    Point at;
    bool ground = false;  // looked at, and there's ground to stand on
    bool closed = false;
    float g = 1e30f;
    int64_t parent = 0;
    bool hasParent = false;
    int x = 0, y = 0;
};

}  // namespace

bool Init() {
    fnTrace = reinterpret_cast<TraceFn>(pdb::Address("UVictoryCore::BPFastTrace", 4));
    if (!fnTrace) log::Error("footpath: UVictoryCore::BPFastTrace not found; the crew walks straight");
    return fnTrace != nullptr;
}

bool Clear(void* world, const Point& a, const Point& b, void* ignore) {
    if (!fnTrace) return true;
    for (const float h : {kLow, kHigh})
        if (Hit(world, {a.x, a.y, a.z + h}, {b.x, b.y, b.z + h}, ignore)) return false;
    return true;
}

bool Stand(void* world, const Point& from, float x, float y, void* ignore, Point& ground) {
    const Point feet = Feet(world, from);
    return GroundNear(world, x, y, feet.z, ground) && std::fabs(ground.z - feet.z) <= kStep && Clear(world, feet, ground, ignore);
}

std::vector<Point> Past(void* world, const Point& from, const Point& to, void* ignore) {
    std::vector<Point> out;
    if (!fnTrace || !world) return out;
    const Point feet = Feet(world, from);
    const float left = Flat(from, to), ahead = std::atan2(to.y - from.y, to.x - from.x);
    for (float d = 200; d <= 800; d += 100)
        for (const float turn : {0.0f, 0.35f, -0.35f, 0.7f, -0.7f, 1.05f, -1.05f}) {
            Point g;
            if (!GroundNear(world, from.x + std::cos(ahead + turn) * d, from.y + std::sin(ahead + turn) * d, feet.z, g, 200)) continue;
            if (std::fabs(g.z - feet.z) > 200 || Flat(g, to) > left - 80) continue;
            bool room = true;
            for (const auto [x, y] : {std::pair{50.0f, 0.0f}, {-50.0f, 0.0f}, {0.0f, 50.0f}, {0.0f, -50.0f}})
                room = room && Clear(world, g, {g.x + x, g.y + y, g.z}, ignore);
            if (room) out.push_back(g);
        }
    return out;
}

std::vector<Point> Find(void* world, const Point& from, const Point& to, void* ignore) {
    if (!fnTrace || !world) return {};
    const Point start = Feet(world, from), goal = Feet(world, to);
    if (Flat(start, goal) < kCell) return {goal};
    if (Flat(start, goal) < 25 * kCell && std::fabs(start.z - goal.z) < kStep && Clear(world, start, goal, ignore)) return {goal};

    std::unordered_map<int64_t, Cell> cells;
    using Open = std::pair<float, int64_t>;
    std::priority_queue<Open, std::vector<Open>, std::greater<>> open;
    Cell& first = cells[Key(0, 0)];
    first.at = start, first.ground = true, first.g = 0;
    open.push({Flat(start, goal), Key(0, 0)});
    int64_t best = Key(0, 0), done = 0;
    float bestLeft = Flat(start, goal);
    bool reached = false;
    int looked = 0;

    while (!open.empty() && looked < kMostCells) {
        const int64_t key = open.top().second;
        open.pop();
        Cell& c = cells[key];
        if (c.closed) continue;
        c.closed = true;
        ++looked;
        const float left = Flat(c.at, goal);
        if (left < bestLeft) bestLeft = left, best = key;
        if (left < kCell * 0.75f && std::fabs(c.at.z - goal.z) < kStep) {
            reached = true, done = key;
            break;
        }
        for (int dx = -1; dx <= 1; ++dx)
            for (int dy = -1; dy <= 1; ++dy) {
                if (!dx && !dy) continue;
                const int nx = c.x + dx, ny = c.y + dy;
                const int64_t nk = Key(nx, ny);
                auto it = cells.find(nk);
                if (it == cells.end()) {
                    Cell n;
                    n.x = nx, n.y = ny;
                    n.ground = GroundNear(world, start.x + nx * kCell, start.y + ny * kCell, c.at.z, n.at);
                    it = cells.emplace(nk, n).first;
                }
                Cell& n = it->second;
                const Cell& cur = c;  // the map's elements stay where they are as it grows
                if (n.closed || !n.ground) continue;
                const float run = (dx && dy) ? 1.4142f : 1.0f;
                const float rise = std::fabs(n.at.z - cur.at.z);
                if (rise > kStep * run) continue;
                const float g = cur.g + run * kCell + rise;  // climbing costs a little extra
                if (g >= n.g || !Clear(world, cur.at, n.at, ignore)) continue;
                n.g = g, n.parent = key, n.hasParent = true;
                open.push({g + Flat(n.at, goal), nk});
            }
    }

    // Back from the end to the start, then straight legs across as many cells as are clear.
    std::vector<Point> way;
    for (int64_t k = reached ? done : best;;) {
        const Cell& c = cells[k];
        way.push_back(c.at);
        if (!c.hasParent) break;
        k = c.parent;
    }
    std::reverse(way.begin(), way.end());  // from the start
    if (reached) way.back() = goal;
    if (way.size() < 2) return {};
    std::vector<Point> legs;
    size_t at = 0;
    while (at + 1 < way.size()) {
        size_t next = at + 1;
        for (size_t j = std::min(way.size() - 1, at + kMostSkipped); j > at + 1; --j)
            if (std::fabs(way[j].z - way[at].z) < kStep * (j - at) && Clear(world, way[at], way[j], ignore)) {
                next = j;
                break;
            }
        legs.push_back(way[next]);
        at = next;
    }
    log::Info("footpath: {} legs over {:.0f} m, {} cells looked at, {}", legs.size(), Flat(start, legs.back()) / 100, looked,
              reached ? "reached" : std::format("{:.0f} m short", bestLeft / 100));
    return legs;
}

}  // namespace af::footpath
