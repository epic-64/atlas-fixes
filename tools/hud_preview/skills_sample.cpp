#include "skills_sample.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>
#include <vector>

namespace af::preview {
namespace {

// D <index> <name> <icon file> <open 0/1>
// S <id> <name> <discipline> <cost> <learned 0/1> <manual 0/1> <icon file> <needs a,b> <opens 1,2>
//   <items name|icon file;...> <description, \n for a new line>
constexpr const char* kMadeUp =
    "D\t0\tSurvivalism\t\t1\nD\t4\tMelee Weaponry\t\t1\nD\t9\tArtillery\t\t0\n"
    "S\ta\tFirst Steps\t0\t5\t1\t1\t\t\t\tTorch|;Stone Axe|\tThe basics.\n"
    "S\tb\tSwimming Tier 1\t0\t5\t1\t1\t\ta\t\t\tSwim faster.\n"
    "S\tc\tSwimming Tier 2\t0\t8\t0\t1\t\tb\t\t\tSwim faster still.\n"
    "S\td\tSwimming Tier 3\t0\t12\t0\t1\t\tc\t\t\tSwim as fast as anyone can.\n"
    "S\te\tArtillery Unlocks\t0\t10\t0\t1\t\tc\t9\t\tOpens the Artillery tree.\n"
    "S\tf\tOutdoor Cooking\t0\t9\t0\t1\t\ta\t\tCampfire|;Cooking Pot|\tCook over a fire.\n"
    "S\tg\tOne-Handed Weapons\t4\t10\t0\t1\t\t\t\tSword|\tSwords and maces.\n"
    "S\th\tTwo-Handed Weapons\t4\t40\t0\t1\t\tg\t\tPike|\tPikes and greatswords.\n"
    "S\ti\tLarge Cannon Sighting Speed\t9\t10\t0\t1\t\t\t\tLarge Cannon|\tAim large cannons faster.\n";

std::vector<std::string> Split(const std::string& s, char by) {
    std::vector<std::string> out;
    std::stringstream in(s);
    for (std::string part; std::getline(in, part, by);) out.push_back(part);
    return out;
}

std::vector<const void*> g_learn;

void SetAvailable(const state::Skills& skills, std::vector<state::Skill>& list) {
    for (state::Skill& s : list) {
        s.available = !s.learned && s.manual && skills.disciplines[size_t(s.discipline)].open;
        for (int n : s.needs) s.available &= list[size_t(n)].learned;
    }
}

}  // namespace

void Learn(std::vector<const void*> classes) { g_learn = std::move(classes); }

void ApplyLearned(state::Skills& out) {
    if (g_learn.empty()) return;
    auto list = std::make_shared<std::vector<state::Skill>>(*out.list);
    for (const void* cls : g_learn)
        for (state::Skill& s : *list)
            if (s.cls == cls) {
                printf("  %s\n", s.name.c_str());
                s.learned = true;
                out.points -= s.cost;
                for (int d : s.opens) out.disciplines[size_t(d)].open = true;
            }
    g_learn.clear();
    SetAvailable(out, *list);
    out.list = std::move(list);
}

void LoadSkills(state::Skills& out, std::map<const void*, std::string>& icons) {
    std::string text = kMadeUp;
    char path[MAX_PATH];
    if (DWORD n = GetEnvironmentVariableA("ATLAS_SKILLS", path, MAX_PATH); n > 0 && n < MAX_PATH) {
        std::ifstream file(path, std::ios::binary);
        std::stringstream all;
        all << file.rdbuf();
        if (file) text = all.str();
        else printf("can't read %s\n", path);
    }
    uintptr_t nextKey = 0x1000;  // stand-ins for object addresses
    std::map<std::string, const void*> keys;
    auto icon = [&](const std::string& file) -> const void* {
        if (file.empty()) return nullptr;
        auto [it, fresh] = keys.emplace(file, nullptr);
        if (fresh) icons[it->second = reinterpret_cast<const void*>(nextKey += 16)] = file;
        return it->second;
    };

    out.open = out.ours = true;
    out.points = 14;
    out.disciplines.resize(24);
    auto list = std::make_shared<std::vector<state::Skill>>();
    std::map<std::string, int> byId;
    std::vector<std::string> needs;
    for (const std::string& line : Split(text, '\n')) {
        std::vector<std::string> f = Split(line, '\t');
        if (f.empty()) continue;
        f.resize(12);
        if (f[0] == "D") out.disciplines[size_t(std::stoi(f[1]))] = {f[2], icon(f[3]), true, f[4] == "1"};
        if (f[0] != "S") continue;
        state::Skill s;
        s.cls = reinterpret_cast<const void*>(nextKey += 16);
        s.name = f[2];
        s.discipline = std::stoi(f[3]);
        s.cost = std::stoi(f[4]);
        s.learned = f[5] == "1";
        s.manual = f[6] == "1";
        s.icon = icon(f[7]);
        for (const std::string& d : Split(f[9], ',')) s.opens.push_back(std::stoi(d));
        for (const std::string& item : Split(f[10], ';')) {
            std::vector<std::string> p = Split(item, '|');
            p.resize(2);
            s.items.push_back({p[0], icon(p[1])});
        }
        for (size_t i = 0; i < f[11].size(); ++i) {
            bool newline = f[11].compare(i, 2, "\\n") == 0;
            s.description += newline ? '\n' : f[11][i];
            i += newline;
        }
        byId[f[1]] = int(list->size());
        list->push_back(std::move(s));
        needs.push_back(f[8]);
    }
    for (size_t i = 0; i < list->size(); ++i)
        for (const std::string& id : Split(needs[i], ',')) (*list)[i].needs.push_back(byId.at(id));
    SetAvailable(out, *list);
    out.list = std::move(list);
}

}  // namespace af::preview
