#pragma once

// Hides pieces of the game's own HUD (UMG widgets) so ours can replace them.
//
// The HUD is mostly Blueprint-built, so its pieces aren't C++ fields: we walk the live
// widget trees of the HUD's top-level widgets and address each widget by the path of
// designer names from its root, e.g. "PlayerHUD/RightSide/StatusIcons". Hidden paths
// persist in the config as "hide:<path>=1".

#include <string>
#include <vector>

namespace af::vanilla_hud {

struct Node {
    std::string path;   // unique key, also used for hiding
    std::string name;   // last path component
    std::string cls;    // widget class name
    int depth = 0;
    bool visible = false;  // Visibility is Visible / HitTestInvisible / SelfHitTestInvisible
    bool hidden = false;   // we hide it
};

bool Init();    // resolve offsets, load choices from config
bool InstallHooks();  // after hooks::Init()
void Update();  // game thread, every tick

// For the inspector (render thread). The tree is only collected while someone asks for it.
void SetInspecting(bool on);
std::vector<Node> Tree();
void SetHidden(const std::string& path, bool hidden);

}  // namespace af::vanilla_hud
