#include "render/map_tiles.h"

#include <d3d11.h>
#include <wincodec.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <iterator>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "core/log.h"

namespace af::map_tiles {
namespace {

using Microsoft::WRL::ComPtr;

constexpr int kSizes[] = {512, 1024, 2048};
constexpr double kKeep = 6.0;  // seconds an unused picture stays

struct Key {
    int x, y, size;  // x -1: the whole world
    auto operator<=>(const Key&) const = default;
};
struct Pixels {
    UINT w = 0, h = 0;
    std::vector<uint8_t> data;  // RGBA
};
struct Job {
    Key key;
    std::wstring file;
};
struct Tile {
    ComPtr<ID3D11ShaderResourceView> view;
    double used = 0;
    bool failed = false;
};

ComPtr<ID3D11Device> g_device;
std::map<Key, Tile> g_tiles;  // render thread; an entry without a view is being read

// The fog's texture, and what it was made from.
std::shared_ptr<const state::Fog> g_fog;
ComPtr<ID3D11ShaderResourceView> g_fogView;

std::mutex g_mutex;
std::condition_variable g_wake;
std::deque<Job> g_jobs;                         // guarded by g_mutex
std::vector<std::pair<Key, Pixels>> g_results;  // guarded by g_mutex
bool g_running = false;

bool Decode(IWICImagingFactory* wic, const std::wstring& file, int size, Pixels& out) {
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    UINT w = 0, h = 0;
    if (FAILED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&w, &h)) || !w || !h)
        return false;
    out.w = std::min<UINT>(w, UINT(size));
    out.h = std::max<UINT>(1, UINT(uint64_t(h) * out.w / w));
    IWICBitmapSource* source = frame.Get();
    if (out.w != w) {
        if (FAILED(wic->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(frame.Get(), out.w, out.h, WICBitmapInterpolationModeFant))) return false;
        source = scaler.Get();
    }
    if (FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    out.data.resize(size_t(out.w) * out.h * 4);
    return SUCCEEDED(converter->CopyPixels(nullptr, out.w * 4, UINT(out.data.size()), out.data.data()));
}

void Work() {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(com) || FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
        log::Error("map pictures: no image decoder");
    for (bool told = false;;) {
        Job job;
        {
            std::unique_lock lock(g_mutex);
            g_wake.wait(lock, [] { return !g_jobs.empty(); });
            job = std::move(g_jobs.back());  // the latest first: that's what is being looked at
            g_jobs.pop_back();
        }
        Pixels pixels;
        if (!wic || !Decode(wic.Get(), job.file, job.key.size, pixels)) {
            pixels = {};
            if (!told) log::Error("map pictures: can't read the one for {}, {} (-1: the whole world)", job.key.x, job.key.y);
            told = true;
        }
        std::lock_guard lock(g_mutex);
        g_results.emplace_back(job.key, std::move(pixels));
    }
}

ComPtr<ID3D11ShaderResourceView> MakeView(const Pixels& p) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = p.w;
    desc.Height = p.h;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data{p.data.data(), p.w * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    if (g_device && SUCCEEDED(g_device->CreateTexture2D(&desc, &data, &texture)))
        g_device->CreateShaderResourceView(texture.Get(), nullptr, &view);
    return view;
}

// Finished pictures become textures here, on the render thread, a few per frame.
void TakeResults() {
    size_t bytes = 0;
    while (bytes < (4u << 20)) {
        std::pair<Key, Pixels> result;
        {
            std::lock_guard lock(g_mutex);
            if (g_results.empty()) return;
            result = std::move(g_results.front());
            g_results.erase(g_results.begin());
        }
        bytes += result.second.data.size();
        auto it = g_tiles.find(result.first);
        if (it == g_tiles.end()) continue;
        if (!result.second.data.empty()) it->second.view = MakeView(result.second);
        it->second.failed = !it->second.view;
    }
}

ImTextureID Get(int x, int y, const std::wstring& file, float pixels) {
    const double now = ImGui::GetTime();
    int want = kSizes[std::size(kSizes) - 1];
    for (int size : kSizes)
        if (float(size) * 1.1f >= pixels) {
            want = size;
            break;
        }
    auto [it, added] = g_tiles.try_emplace({x, y, want});
    it->second.used = now;
    if (added) {
        std::lock_guard lock(g_mutex);
        if (!g_running) std::thread(Work).detach();
        g_running = true;
        g_jobs.push_back({it->first, file});
        g_wake.notify_one();
    }
    if (it->second.view) return reinterpret_cast<ImTextureID>(it->second.view.Get());
    for (auto size = std::rbegin(kSizes); size != std::rend(kSizes); ++size)
        if (auto other = g_tiles.find({x, y, *size}); other != g_tiles.end() && other->second.view) {
            other->second.used = now;
            return reinterpret_cast<ImTextureID>(other->second.view.Get());
        }
    return ImTextureID{};
}

}  // namespace

void Init(ID3D11Device* device) { g_device = device; }

ImTextureID Region(const std::wstring& folder, int x, int y, float pixels) {
    return Get(x, y, folder + L"CellImg_" + std::to_wstring(x) + L"-" + std::to_wstring(y) + L".jpg", pixels);
}

ImTextureID WholeWorld(const std::wstring& folder, float pixels) { return Get(-1, 0, folder + L"MapImg.jpg", pixels); }

ImTextureID Fog(const std::shared_ptr<const state::Fog>& fog) {
    if (fog != g_fog) {
        g_fog = fog;
        g_fogView.Reset();
        if (fog && fog->w > 0 && fog->h > 0 && fog->seen.size() == size_t(fog->w) * size_t(fog->h)) {
            Pixels p{UINT(fog->w), UINT(fog->h), std::vector<uint8_t>(fog->seen.size() * 4)};
            for (size_t i = 0; i < fog->seen.size(); ++i) {
                p.data[i * 4] = 11;
                p.data[i * 4 + 1] = 22;
                p.data[i * 4 + 2] = 38;
                p.data[i * 4 + 3] = uint8_t(255 - fog->seen[i]);
            }
            g_fogView = MakeView(p);
        }
    }
    return reinterpret_cast<ImTextureID>(g_fogView.Get());
}

bool Loading() {
    return std::any_of(g_tiles.begin(), g_tiles.end(), [](const auto& t) { return !t.second.view && !t.second.failed; });
}

void EndFrame() {
    TakeResults();
    const double now = ImGui::GetTime();
    for (auto it = g_tiles.begin(); it != g_tiles.end();) {
        const Tile& t = it->second;
        it = now - t.used > kKeep && (t.view || t.failed) ? g_tiles.erase(it) : std::next(it);
    }
}

}  // namespace af::map_tiles
