// Stand-in for game/hub.cpp in the offline preview: requests are only printed.
#include <cstdio>

#include "game/hub.h"

namespace af::hub {

void ShowTab(int tab) { printf("hub: show tab %d\n", tab); }
void Close() { printf("hub: close\n"); }

}  // namespace af::hub
