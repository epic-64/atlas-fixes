// Stand-in for game/inventory.cpp in the offline preview: actions are only printed.
#include <cstdio>

#include "game/inventory.h"

namespace af::inventory {

void ShowGameScreen(bool show) { printf("game screen %d\n", int(show)); }

void SetCraftingVisible(bool) {}

void Request(const Action& a) { printf("action %d on item %u/%u slot %d\n", int(a.op), a.item.id1, a.item.id2, a.slot); }

}  // namespace af::inventory
