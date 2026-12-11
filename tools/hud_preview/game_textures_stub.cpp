// Stand-in for render/game_textures.cpp in the offline preview: there are no game
// textures, so icons fall back to the item or buff name's first letter.
#include "render/game_textures.h"

namespace af::game_textures {

bool Init() { return true; }
ImTextureID Get(const void*) { return ImTextureID{}; }
void EndFrame() {}

}  // namespace af::game_textures
