#include "render/skill_chart.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>

namespace af::skill_chart {
namespace {

using skill_tree::List;
using skill_tree::Tree;

constexpr float kPi = 3.14159265f;

// Goes around the ellipse in steps of equal length, so its wide sides don't leave gaps.
class Around {
public:
    Around() : length_(kSteps + 1) {
        for (int i = 1; i <= kSteps; ++i) {
            const Point a = At(Angle(i - 1)), b = At(Angle(i));
            length_[size_t(i)] = length_[size_t(i - 1)] + std::hypot(a.x - b.x, a.y - b.y);
        }
    }
    // `turn`: 0..1 once around, clockwise from the left. `radius`: 0 the middle, 1 the edge.
    Point operator()(float turn, float radius) const {
        const float want = (turn - std::floor(turn)) * length_.back();
        const int i = int(std::lower_bound(length_.begin(), length_.end(), want) - length_.begin());
        const Point p = At(Angle(i));
        return {p.x * radius, p.y * radius};
    }

private:
    static constexpr int kSteps = 2000;
    static float Angle(int i) { return (float(i) / kSteps * 2 - 1) * kPi; }
    static Point At(float t) { return {kRadiusX * std::cos(t), kRadiusY * std::sin(t)}; }
    std::vector<float> length_;
};

// The middle discipline as a hub: the skills everything starts with lead to the centre, and
// the rest goes on a circle around it. What hangs together is next to each other there, so
// its lines follow the circle; a skill that only branches sits between centre and circle.
struct Hub {
    std::vector<int> stem;   // towards the centre, the last one in it
    std::vector<int> ring;   // in order around the circle
    std::vector<int> inner;  // between centre and circle, each after what branches off it
    std::vector<std::pair<int, int>> spurs;  // just inside the circle: (card, the one it hangs on)
    std::vector<std::vector<int>> children;
};

Hub MakeHub(const Tree& tree, const std::vector<bool>& isGate) {
    Hub hub;
    const size_t count = tree.cards.size();
    std::vector<std::vector<int>>& children = hub.children;
    children.resize(count);
    std::vector<int> parent(count, -1), size(count, 1), roots;
    for (const skill_tree::Edge& e : tree.edges) {
        const int column = tree.cards[size_t(e.from)].column;
        int& p = parent[size_t(e.to)];
        if (column < tree.cards[size_t(e.to)].column && (p < 0 || column > tree.cards[size_t(p)].column)) p = e.from;
    }
    for (int i = 0; i < int(count); ++i) {
        if (parent[size_t(i)] >= 0) children[size_t(parent[size_t(i)])].push_back(i);
        else roots.push_back(i);
    }
    std::function<int(int)> measure = [&](int i) {
        for (int k : children[size_t(i)]) size[size_t(i)] += measure(k);
        // The biggest first.
        std::stable_sort(children[size_t(i)].begin(), children[size_t(i)].end(), [&](int a, int b) { return size[size_t(a)] > size[size_t(b)]; });
        return size[size_t(i)];
    };
    for (int r : roots) measure(r);
    if (roots.empty()) return hub;
    std::stable_sort(roots.begin(), roots.end(), [&](int a, int b) { return size[size_t(a)] > size[size_t(b)]; });

    // Along the circle from `i`, away from what it hangs on.
    std::function<void(int, std::vector<int>&)> along = [&](int i, std::vector<int>& out) {
        out.push_back(i);
        const std::vector<int>& kids = children[size_t(i)];
        for (size_t k = 0; k < kids.size(); ++k) {
            if (k > 0 && children[size_t(kids[k])].empty() && !isGate[size_t(kids[k])]) hub.spurs.push_back({kids[k], i});
            else along(kids[k], out);
        }
    };
    std::function<void(int)> place = [&](int i) {
        const std::vector<int>& kids = children[size_t(i)];
        if (!isGate[size_t(i)] && kids.size() > 1) {
            for (int k : kids) place(k);
            hub.inner.push_back(i);
            return;
        }
        // The second branch goes the other way round.
        std::vector<int> back, on;
        if (kids.size() > 1) along(kids[1], back);
        hub.ring.insert(hub.ring.end(), back.rbegin(), back.rend());
        hub.ring.push_back(i);
        for (size_t k = 0; k < kids.size(); ++k)
            if (k != 1) along(kids[k], on);
        hub.ring.insert(hub.ring.end(), on.begin(), on.end());
    };
    int centre = roots[0];
    hub.stem.push_back(centre);
    while (children[size_t(centre)].size() == 1 && !isGate[size_t(centre)]) hub.stem.push_back(centre = children[size_t(centre)][0]);
    for (int k : children[size_t(centre)]) place(k);
    for (size_t r = 1; r < roots.size(); ++r) place(roots[r]);
    return hub;
}

// Puts each discipline's label near its inner end, where it covers the fewest stars and
// lines and no other label, and is nearer to its own stars than to others. Sizes are those
// on screen with the whole chart in view.
void PlaceLabels(Chart& chart, const Around& around, const std::map<int, float>& middle) {
    constexpr float kHalfW = 82, kHalfH = 19, kStar = 18;
    struct Spot {
        Point at;
        float cost;
    };
    std::vector<Point> lines;  // points along them
    for (const Link& l : chart.links) {
        const Point a = chart.stars[size_t(l.from)].at, b = chart.stars[size_t(l.to)].at;
        const int steps = std::max(1, int(std::hypot(b.x - a.x, b.y - a.y) / 20));
        for (int i = 0; i <= steps; ++i) {
            const float t = float(i) / float(steps);
            lines.push_back({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t});
        }
    }
    auto within = [](Point a, Point b, float w, float h) { return std::fabs(a.x - b.x) < w && std::fabs(a.y - b.y) < h; };
    auto away = [](Point label, Point star) {
        return std::hypot(std::max(0.0f, std::fabs(star.x - label.x) - kHalfW), std::max(0.0f, std::fabs(star.y - label.y) - kHalfH));
    };

    std::vector<std::vector<Spot>> spots;  // per label
    for (auto& [discipline, turn] : middle) {
        const Point ideal = around(turn, 0.45f);
        chart.labels.push_back({discipline, ideal});
        std::vector<Spot>& mine = spots.emplace_back();
        for (int r = -9; r <= 14; ++r)
            for (int t = -14; t <= 14; ++t) {
                const Point p = around(turn + float(t) * 0.005f, 0.45f + float(r) * 0.02f);
                float cost = std::hypot(p.x - ideal.x, p.y - ideal.y) * 0.03f;
                float own = std::numeric_limits<float>::max(), other = own;  // the way to the nearest star
                for (const Star& s : chart.stars) {
                    if (within(s.at, p, kHalfW + kStar, kHalfH + kStar)) cost += 12;
                    if (s.middle) continue;
                    float& nearest = s.discipline == discipline ? own : other;
                    nearest = std::min(nearest, away(p, s.at));
                }
                if (other < own) cost += 8;
                for (const Point& l : lines)
                    if (within(l, p, kHalfW, kHalfH)) cost += 0.5f;
                mine.push_back({p, cost});
            }
        std::sort(mine.begin(), mine.end(), [](const Spot& a, const Spot& b) { return a.cost < b.cost; });
    }

    // Each takes its best free spot. Who goes first matters, so try it starting with each
    // of them, in both directions, and keep the best.
    const int count = int(spots.size());
    float least = std::numeric_limits<float>::max();
    for (int go = 0; go < count * 2; ++go) {
        std::vector<int> order;
        for (int i = 0; i < count; ++i) order.push_back((go / 2 + (go % 2 ? count - i : i)) % count);
        std::vector<Point> placed(size_t(count), Point{});
        float total = 0;
        for (int i = 0; i < count; ++i) {
            const std::vector<Spot>& mine = spots[size_t(order[size_t(i)])];
            auto isFree = [&](const Spot& spot) {
                for (int k = 0; k < i; ++k)
                    if (within(placed[size_t(order[size_t(k)])], spot.at, 2 * kHalfW + 8, 2 * kHalfH + 6)) return false;
                return true;
            };
            auto it = std::find_if(mine.begin(), mine.end(), isFree);
            const Spot& spot = it != mine.end() ? *it : mine.front();
            placed[size_t(order[size_t(i)])] = spot.at;
            total += it != mine.end() ? spot.cost : 100;
        }
        if (total >= least) continue;
        least = total;
        for (int i = 0; i < count; ++i) chart.labels[size_t(i)].at = placed[size_t(i)];
    }
}

}  // namespace

Chart Build(const List& list, const std::vector<state::Discipline>& disciplines) {
    Chart chart;
    chart.starOf.assign(list.size(), -1);
    const int count = int(disciplines.size());

    // The skill that opens each discipline, and the one most of those are in: the middle.
    std::vector<int> gate(size_t(count), -1), gates(size_t(count), 0);
    for (int i = 0; i < int(list.size()); ++i)
        for (int d : list[size_t(i)].opens)
            if (d >= 0 && d < count && gate[size_t(d)] < 0 && list[size_t(i)].discipline != d) {
                gate[size_t(d)] = i;
                ++gates[size_t(list[size_t(i)].discipline)];
            }
    if (!count) return chart;
    const int centre = int(std::max_element(gates.begin(), gates.end()) - gates.begin());

    // The trees' cards and lines; only their places differ.
    std::map<int, Tree> trees;
    std::map<int, int> firstStar;
    for (int d = 0; d < count; ++d) {
        if (!disciplines[size_t(d)].shown) continue;
        Tree tree = skill_tree::Build(list, d);
        if (tree.cards.empty()) continue;
        const int first = firstStar[d] = int(chart.stars.size());
        for (const skill_tree::Card& c : tree.cards) {
            for (int i : c.ranks) chart.starOf[size_t(i)] = int(chart.stars.size());
            chart.stars.push_back({c, d, {}, d == centre});
        }
        for (const skill_tree::Edge& e : tree.edges) chart.links.push_back({first + e.from, first + e.to, e.skill, false});
        trees[d] = std::move(tree);
    }
    auto gateStar = [&](int d) { return gate[size_t(d)] < 0 ? -1 : chart.starOf[size_t(gate[size_t(d)])]; };

    Hub hub;
    if (firstStar.count(centre)) {
        std::vector<bool> isGate(trees[centre].cards.size());
        for (int d = 0; d < count; ++d)
            if (const int g = gateStar(d); g >= 0 && chart.stars[size_t(g)].middle && trees.count(d)) isGate[size_t(g - firstStar[centre])] = true;
        hub = MakeHub(trees[centre], isGate);
    }

    // Around the middle in the order of their gates on the circle, so the lines to them
    // don't cross; those without a gate there come last.
    auto position = [&](int d) {
        const int g = gateStar(d);
        if (g < 0 || !chart.stars[size_t(g)].middle) return hub.ring.size();
        return size_t(std::find(hub.ring.begin(), hub.ring.end(), g - firstStar[centre]) - hub.ring.begin());
    };
    std::vector<int> order;
    for (auto& [d, tree] : trees)
        if (d != centre) order.push_back(d);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return position(a) < position(b); });

    const Around around;
    constexpr float kGap = 1.0f;  // between disciplines, in rows
    float total = 0;
    for (int d : order) total += trees[d].rows + kGap;
    std::map<int, float> middle;  // each discipline's direction
    float turn = 0;
    for (int d : order) {
        const Tree& tree = trees[d];
        for (size_t i = 0; i < tree.cards.size(); ++i) {
            const skill_tree::Card& c = tree.cards[i];
            const float radius = 0.56f + 0.44f * float(c.column) / float(std::max(1, tree.columns - 1));
            chart.stars[size_t(firstStar[d]) + i].at = around((turn + kGap / 2 + c.row + 0.5f) / total, radius);
        }
        middle[d] = (turn + (kGap + tree.rows) / 2) / total;
        turn += tree.rows + kGap;
    }

    // The middle: around the circle, the gates facing their disciplines as well as possible
    // with some room between all of them. The stem comes in where there's most room.
    if (firstStar.count(centre)) {
        const int base = firstStar[centre];
        auto star = [&](int card) -> Star& { return chart.stars[size_t(base + card)]; };
        auto on = [](float angle, float radius) { return Point{radius * std::cos(angle), radius * std::sin(angle)}; };
        auto wrap = [](float a) { return std::remainder(a, 2 * kPi); };
        constexpr float kOpening = 1.6f;  // the gap, in places
        const float place = 2 * kPi / (float(hub.ring.size()) - 1 + kOpening);
        std::map<int, float> facing;  // card -> the direction of its discipline
        for (int d : order)
            if (const int g = gateStar(d); g >= 0 && chart.stars[size_t(g)].middle) {
                const Point p = around(middle[d], 1);
                facing[g - base] = std::atan2(p.y, p.x);
            }
        float start = kPi, least = std::numeric_limits<float>::max();
        for (int t = 0; t < 360; ++t) {
            const float from = float(t) * kPi / 180;
            float cost = 0;
            for (size_t i = 0; i < hub.ring.size(); ++i)
                if (auto it = facing.find(hub.ring[i]); it != facing.end()) cost += std::pow(wrap(from + place * float(i) - it->second), 2.0f);
            if (cost < least) least = cost, start = from;
        }
        // Evenly spaced first; then each gives way towards where it should be.
        const size_t places = hub.ring.size();
        std::vector<float> at(places);
        for (size_t i = 0; i < places; ++i) at[i] = start + place * float(i);
        for (int round = 0; round < 400; ++round) {
            for (size_t i = 0; i < places; ++i) {
                const float before = i ? at[i - 1] : at[places - 1] - 2 * kPi, after = i + 1 < places ? at[i + 1] : at[0] + 2 * kPi;
                auto it = facing.find(hub.ring[i]);
                at[i] += 0.1f * (it != facing.end() ? wrap(it->second - at[i]) : (before + after) / 2 - at[i]);
            }
            for (int again = 0; again < 8; ++again)
                for (size_t i = 0; i < places; ++i) {
                    const bool last = i + 1 == places;
                    float& next = at[last ? 0 : i + 1];
                    const float lacking = place * 0.82f - (next + (last ? 2 * kPi : 0) - at[i]);
                    if (lacking <= 0 || places < 2) continue;
                    at[i] -= lacking / 2;
                    next += lacking / 2;
                }
        }
        std::map<int, float> angle;
        for (size_t i = 0; i < places; ++i) {
            angle[hub.ring[i]] = at[i];
            star(hub.ring[i]).at = on(at[i], kRing);
        }
        for (int i : hub.inner) {
            float sum = 0;
            for (int k : hub.children[size_t(i)]) sum += angle[k];
            angle[i] = sum / float(hub.children[size_t(i)].size());
            star(i).at = on(angle[i], kRing * 0.52f);
        }
        for (auto& [i, over] : hub.spurs) star(i).at = on(angle[over], kRing * 0.68f);
        std::vector<float> busy;  // directions something is in, seen from the centre
        for (int i : hub.inner) busy.push_back(angle[i]);
        for (auto& [i, over] : hub.spurs) busy.push_back(angle[over]);
        if (!hub.stem.empty())
            for (int k : hub.children[size_t(hub.stem.back())]) busy.push_back(angle[k]);
        float gap = kPi, most = -1;
        for (int t = 0; t < 360; ++t) {
            const float a = float(t) * kPi / 180;
            float room = kPi;
            for (float b : busy) room = std::min(room, std::fabs(wrap(a - b)));
            if (room > most) most = room, gap = a;
        }
        for (size_t i = 0; i < hub.stem.size(); ++i) star(hub.stem[i]).at = on(gap, 46.0f * float(hub.stem.size() - 1 - i));
        // Lines between two on the circle follow it.
        std::vector<bool> onRing(chart.stars.size());
        for (int i : hub.ring) onRing[size_t(base + i)] = true;
        for (Link& l : chart.links) l.round = onRing[size_t(l.from)] && onRing[size_t(l.to)];
    }

    // From each gate to what its discipline starts with.
    for (int i = 0; i < int(chart.stars.size()); ++i) {
        const Star& star = chart.stars[size_t(i)];
        const int from = gateStar(star.discipline);
        if (from >= 0 && star.card.column == 0) chart.links.push_back({from, i, star.card.ranks[0], true});
    }
    PlaceLabels(chart, around, middle);
    return chart;
}

}  // namespace af::skill_chart
