#pragma once

// Draws the game's own textures (item and buff icons) with ImGui.
//
// A UTexture2D's GPU side (FTextureResource and its RHI texture) belongs to the render
// thread, and our Present hook runs on that thread, so this is the one place render code
// follows game pointers: UTexture2D -> FTexture2DResource -> D3D11 RHI texture -> its
// shader resource view. Reads are guarded; a texture that isn't resident yet gives null.

#include <imgui.h>

namespace af::game_textures {

bool Init();  // resolve offsets; after pdb::Load()

// A view for `utexture` (a UTexture2D* from the snapshot), valid until the next EndFrame,
// or 0 if it has none (not streamed in, not a 2D texture, ...). Render thread only.
ImTextureID Get(const void* utexture);

// Once per frame after rendering: drops views that haven't been used for a while.
void EndFrame();

}  // namespace af::game_textures
