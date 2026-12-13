#include "render/skill_tree.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <iterator>
#include <map>

namespace af::skill_tree {
namespace {

using state::Skill;

// "Advanced Cannon Aiming Tier 2" -> "Cannon Aiming".
std::string BaseName(const std::string& name) {
    constexpr const char* kRankWords[] = {"Basic", "Intermediate", "Improved", "Advanced", "Expert", "Higher"};
    std::vector<std::string> words;
    for (size_t i = 0; i < name.size();) {
        size_t end = std::min(name.find(' ', i), name.size());
        if (end > i) words.push_back(name.substr(i, end - i));
        i = end + 1;
    }
    std::string out;
    for (size_t i = 0; i < words.size(); ++i) {
        const std::string& w = words[i];
        if (std::any_of(std::begin(kRankWords), std::end(kRankWords), [&](const char* r) { return w == r; })) continue;
        if (w == "Tier" && i + 1 < words.size() && words[i + 1].size() == 1 && std::isdigit(static_cast<unsigned char>(words[i + 1][0]))) {
            ++i;
            continue;
        }
        out += (out.empty() ? "" : " ") + w;
    }
    return out.empty() ? name : out;
}

}  // namespace

std::vector<int> Depths(int count, const std::function<void(int, const std::function<void(int)>&)>& eachParent) {
    std::vector<int> depth(size_t(count), -1);
    std::function<int(int)> of = [&](int i) {
        if (depth[size_t(i)] >= 0) return depth[size_t(i)];
        depth[size_t(i)] = 0;  // while it is being worked out
        int best = 0;
        eachParent(i, [&](int p) { best = std::max(best, of(p) + 1); });
        return depth[size_t(i)] = best;
    };
    for (int i = 0; i < count; ++i) of(i);
    return depth;
}

Tree Build(const List& list, int discipline) {
    Tree t;
    const int n = int(list.size());
    auto here = [&](int i) { return list[size_t(i)].discipline == discipline; };
    const std::vector<int> depth = Depths(n, [&](int i, const std::function<void(int)>& visit) {
        for (int p : list[size_t(i)].needs)
            if (here(i) && here(p)) visit(p);
    });
    std::vector<int> order;
    for (int i = 0; i < n; ++i)
        if (here(i)) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return depth[size_t(a)] < depth[size_t(b)]; });

    // A skill that needs its own lower rank goes on that one's card.
    std::vector<int> cardOf(size_t(n), -1);
    for (int i : order) {
        std::string base = BaseName(list[size_t(i)].name);
        int card = -1;
        for (int p : list[size_t(i)].needs)
            if (int c = cardOf[size_t(p)]; c >= 0 && t.cards[size_t(c)].name == base) card = c;
        if (card < 0) {
            card = int(t.cards.size());
            t.cards.push_back({{}, base});
        }
        t.cards[size_t(card)].ranks.push_back(i);
        cardOf[size_t(i)] = card;
    }
    const int cards = int(t.cards.size());
    for (int c = 0; c < cards; ++c)
        for (int i : t.cards[size_t(c)].ranks)
            for (int p : list[size_t(i)].needs) {
                int from = cardOf[size_t(p)];
                if (from < 0 || from == c) continue;
                if (std::none_of(t.edges.begin(), t.edges.end(), [&](const Edge& e) { return e.from == from && e.to == c; }))
                    t.edges.push_back({from, c, i});
            }
    // The short name only where it's clear: a rank 1 and the higher ones can be on two cards,
    // with other skills in between.
    std::map<std::string, int> seen;
    for (Card& c : t.cards)
        if (++seen[c.name] > 1 || c.ranks.size() == 1) c.name = list[size_t(c.ranks[0])].name;

    const std::vector<int> column = Depths(cards, [&](int c, const std::function<void(int)>& visit) {
        for (const Edge& e : t.edges)
            if (e.to == c) visit(e.from);
    });

    // Each card hangs under its deepest parent (always in an earlier column, so this is a
    // real tree whatever the data looks like). If no card has a connection, they go in a grid.
    std::vector<std::vector<int>> children(static_cast<size_t>(cards));
    std::vector<int> roots, loose;
    for (int c = 0; c < cards; ++c) {
        t.cards[size_t(c)].column = column[size_t(c)];
        int parent = -1;
        bool linked = false;
        for (const Edge& e : t.edges) {
            linked |= e.from == c || e.to == c;
            if (e.to != c || column[size_t(e.from)] >= column[size_t(c)]) continue;
            if (parent < 0 || column[size_t(e.from)] > column[size_t(parent)]) parent = e.from;
        }
        if (parent >= 0) children[size_t(parent)].push_back(c);
        else (linked ? roots : loose).push_back(c);
    }

    // Rows: a parent sits midway between its children; a subtree moves down only as far as
    // the cards already in its columns need.
    std::map<int, float> last;  // lowest row used per column
    auto next = [&](int col) {
        auto it = last.find(col);
        return it == last.end() ? 0.0f : it->second + 1;
    };
    std::function<void(int, float)> shift = [&](int c, float by) {
        t.cards[size_t(c)].row += by;
        for (int k : children[size_t(c)]) shift(k, by);
    };
    std::function<void(int)> use = [&](int c) {
        const Card& card = t.cards[size_t(c)];
        auto [it, fresh] = last.emplace(card.column, card.row);
        if (!fresh) it->second = std::max(it->second, card.row);
        for (int k : children[size_t(c)]) use(k);
    };
    std::function<void(int)> place = [&](int c) {
        Card& card = t.cards[size_t(c)];
        const std::vector<int>& kids = children[size_t(c)];
        for (int k : kids) place(k);
        const float least = next(card.column);
        card.row = kids.empty() ? least : (t.cards[size_t(kids.front())].row + t.cards[size_t(kids.back())].row) / 2;
        if (card.row < least - 1e-4f) shift(c, least - card.row);
        use(c);
    };
    for (int r : roots) place(r);
    if (!roots.empty()) {  // a few loose ones fit in below the first column
        for (int c : loose) place(c);
        loose.clear();
    }
    for (const Card& c : t.cards) t.columns = std::max(t.columns, c.column + 1);
    for (auto& [col, row] : last) t.rows = std::max(t.rows, row + 1);

    constexpr int kAcross = 7;
    for (size_t i = 0; i < loose.size(); ++i) {
        Card& c = t.cards[size_t(loose[i])];
        c.column = int(i) % kAcross;
        c.row = float(int(i) / kAcross);
        t.columns = std::max(t.columns, c.column + 1);
        t.rows = std::max(t.rows, c.row + 1);
    }
    return t;
}

std::vector<int> PathTo(const List& list, const std::vector<state::Discipline>& disciplines, int skill) {
    std::vector<int> path;
    std::vector<bool> seen(list.size());
    std::function<void(int)> go = [&](int i) {
        const Skill& s = list[size_t(i)];
        if (seen[size_t(i)] || s.learned) return;
        seen[size_t(i)] = true;
        if (size_t(s.discipline) < disciplines.size() && !disciplines[size_t(s.discipline)].open)
            for (int k = 0; k < int(list.size()); ++k) {
                const std::vector<int>& opens = list[size_t(k)].opens;
                if (std::find(opens.begin(), opens.end(), s.discipline) == opens.end()) continue;
                go(k);
                break;
            }
        for (int p : s.needs) go(p);
        path.push_back(i);
    };
    go(skill);
    return path;
}

}  // namespace af::skill_tree
