#pragma once

namespace af::overlay {

// Hooks IDXGISwapChain::Present/ResizeBuffers. ImGui is set up lazily on the first Present.
// dllModule: our own module, for embedded resources (icon font).
bool Install(void* dllModule);

}  // namespace af::overlay
