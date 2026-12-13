#pragma once

// The world map's pictures: the game's own JPEGs, read on a thread of their own at the size
// they're shown at, and dropped when they haven't been needed for a while. Render thread.

#include <memory>
#include <string>

#include <imgui.h>

#include "game/state.h"

struct ID3D11Device;

namespace af::map_tiles {

void Init(ID3D11Device* device);

// A region's picture, or the whole world's, for showing `pixels` wide. Until the right size
// has been read it's another one that's there already, or 0.
ImTextureID Region(const std::wstring& folder, int x, int y, float pixels);
ImTextureID WholeWorld(const std::wstring& folder, float pixels);

// Dark where the player hasn't been, clear where they have; 0 without a fog.
ImTextureID Fog(const std::shared_ptr<const state::Fog>& fog);

bool Loading();   // some asked for aren't there yet
void EndFrame();  // once per frame, after rendering

}  // namespace af::map_tiles
