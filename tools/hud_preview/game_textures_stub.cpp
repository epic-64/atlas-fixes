// Stand-in for render/game_textures.cpp in the offline preview: there are no game
// textures, so icons fall back to the item or buff name's first letter, unless main.cpp
// loaded a picture for them.
#include "game_textures_stub.h"

#include <map>

#include "render/game_textures.h"

namespace af {
namespace {
std::map<const void*, ImTextureID> g_pictures;
}

void preview::SetPicture(const void* texture, ImTextureID picture) { g_pictures[texture] = picture; }

namespace game_textures {

bool Init() { return true; }
ImTextureID Get(const void* texture) {
    auto it = g_pictures.find(texture);
    return it == g_pictures.end() ? ImTextureID{} : it->second;
}
void EndFrame() {}

}  // namespace game_textures
}  // namespace af
