#include "render/game_textures.h"

#include <d3d11.h>
#include <windows.h>
#include <wrl/client.h>

#include <unordered_map>

#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"

namespace af::game_textures {
namespace {

using Microsoft::WRL::ComPtr;

struct {
    int32_t resource = -1;  // UTexture::Resource (FTextureResource*)
    int32_t rhi = -1;       // FTexture::TextureRHI (FRHITexture*)
    int32_t srv = -1;       // TD3D11Texture2D<FD3D11BaseTexture2D>::ShaderResourceView
} off;

struct Entry {
    ID3D11ShaderResourceView* source = nullptr;  // the game's view (not owned)
    ComPtr<ID3D11ShaderResourceView> view;       // what we draw with
    double lastUsed = 0;
};
std::unordered_map<const void*, Entry> g_cache;

// The view pointer is read out of game memory: confirm it's a live SRV (and take a
// reference) before calling anything else on it.
ID3D11ShaderResourceView* Validate(void* p) {
    ID3D11ShaderResourceView* srv = nullptr;
    __try {
        if (FAILED(static_cast<IUnknown*>(p)->QueryInterface(IID_PPV_ARGS(&srv)))) srv = nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        srv = nullptr;
    }
    return srv;
}

DXGI_FORMAT LinearFormat(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8X8_UNORM;
        case DXGI_FORMAT_BC1_UNORM_SRGB: return DXGI_FORMAT_BC1_UNORM;
        case DXGI_FORMAT_BC2_UNORM_SRGB: return DXGI_FORMAT_BC2_UNORM;
        case DXGI_FORMAT_BC3_UNORM_SRGB: return DXGI_FORMAT_BC3_UNORM;
        case DXGI_FORMAT_BC7_UNORM_SRGB: return DXGI_FORMAT_BC7_UNORM;
        default: return f;
    }
}

// The game samples sRGB textures through sRGB views and converts back to gamma space in
// its UI shaders. ImGui draws straight into the back buffer without that conversion, so
// an sRGB view would come out too dark: view the same texels as plain UNORM instead.
ComPtr<ID3D11ShaderResourceView> MakeView(ID3D11ShaderResourceView* source) {
    D3D11_SHADER_RESOURCE_VIEW_DESC desc;
    source->GetDesc(&desc);
    DXGI_FORMAT linear = LinearFormat(desc.Format);
    ComPtr<ID3D11ShaderResourceView> view = source;
    if (linear == desc.Format) return view;
    ComPtr<ID3D11Resource> resource;
    ComPtr<ID3D11Device> device;
    source->GetResource(&resource);
    source->GetDevice(&device);
    desc.Format = linear;
    ComPtr<ID3D11ShaderResourceView> converted;
    if (resource && device && SUCCEEDED(device->CreateShaderResourceView(resource.Get(), &desc, &converted)))
        return converted;
    return view;  // texture isn't typeless: draw it a little dark rather than not at all
}

}  // namespace

bool Init() {
    off.resource = pdb::Offset("UTexture", "Resource");
    off.rhi = pdb::Offset("FTexture", "TextureRHI");
    off.srv = pdb::Offset("TD3D11Texture2D<FD3D11BaseTexture2D>", "ShaderResourceView");
    bool ok = off.resource >= 0 && off.rhi >= 0 && off.srv >= 0;
    if (!ok) log::Error("game_textures: offsets unresolved; icons fall back to text");
    return ok;
}

ImTextureID Get(const void* utexture) {
    if (!utexture || off.srv < 0) return ImTextureID{};
    void *resource = nullptr, *rhi = nullptr, *raw = nullptr;
    if (!SafeRead(utexture, off.resource, resource) || !SafeRead(resource, off.rhi, rhi) ||
        !SafeRead(rhi, off.srv, raw))
        return ImTextureID{};

    Entry& e = g_cache[utexture];
    e.lastUsed = ImGui::GetTime();
    if (e.source != raw || !e.view) {  // first use, or the texture was re-created (streaming)
        e.view.Reset();
        e.source = static_cast<ID3D11ShaderResourceView*>(raw);
        ComPtr<ID3D11ShaderResourceView> source;
        source.Attach(Validate(raw));
        if (source) e.view = MakeView(source.Get());
    }
    return reinterpret_cast<ImTextureID>(e.view.Get());
}

void EndFrame() {
    double now = ImGui::GetTime();
    for (auto it = g_cache.begin(); it != g_cache.end();) {
        if (now - it->second.lastUsed > 10.0) it = g_cache.erase(it);
        else ++it;
    }
}

}  // namespace af::game_textures
