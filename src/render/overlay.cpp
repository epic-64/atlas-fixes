#include "render/overlay.h"

#include <d3d11.h>
#include <dxgi.h>
#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <mutex>
#include <vector>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "game/creature_tag.h"
#include "game/state.h"
#include "game/vanilla_hud.h"
#include "render/fonts.h"
#include "render/atlas_screen.h"
#include "render/creature_tag_view.h"
#include "render/game_textures.h"
#include "render/hud.h"
#include "render/hub_bar.h"
#include "render/inventory_screen.h"
#include "render/map_tiles.h"
#include "render/options_screen.h"
#include "render/panels.h"
#include "render/skills_screen.h"
#include "render/start_screen.h"
#include "render/talk_view.h"
#include "render/world_text.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace af::overlay {
namespace {

constexpr UINT kToggleKey = VK_INSERT;
constexpr UINT kMasterSwitchKey = VK_F8;  // UI improvements on/off, for comparing with vanilla

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

PresentFn origPresent = nullptr;
ResizeBuffersFn origResizeBuffers = nullptr;
WNDPROC origWndProc = nullptr;

// Render-thread state.
IDXGISwapChain* g_swapChain = nullptr;  // the game's main swap chain (first one seen)
ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
HWND g_hwnd = nullptr;
bool g_imguiReady = false;
void* g_dllModule = nullptr;
float g_fontScale = 0, g_fontHudSize = 0;  // what the font atlas was built for

// HUD scale from the back-buffer height: 1.0 at 1080p.
float ScaleFor(UINT height) { return std::clamp(height / 1080.0f, 0.75f, 3.0f); }

void RebuildFontsIfNeeded() {
    DXGI_SWAP_CHAIN_DESC desc;
    if (FAILED(g_swapChain->GetDesc(&desc))) return;
    float scale = ScaleFor(desc.BufferDesc.Height);
    float hudSize = config::HudSize();
    if (std::fabs(scale - g_fontScale) < 0.01f && std::fabs(hudSize - g_fontHudSize) < 0.01f) return;
    fonts::Build(g_dllModule, scale, hudSize);
    g_fontHudSize = hudSize;
    ImGui_ImplDX11_InvalidateDeviceObjects();  // font texture is recreated on the next NewFrame
    g_fontScale = scale;
}

// Shared between the window thread (game thread) and the render thread.
std::atomic<bool> g_visible{false};
struct Msg {
    UINT msg;
    WPARAM wp;
    LPARAM lp;
};
std::mutex g_inputMutex;
std::vector<Msg> g_pending;  // window messages for ImGui, replayed on the render thread
float g_cursorX = -1, g_cursorY = -1;  // virtual cursor, client coordinates

// ---------------------------------------------------------------------------------------
// Input. The game hides and locks the OS cursor, so while the overlay is open we steer a
// virtual cursor from raw mouse deltas and keep all mouse/keyboard input from the game.

bool IsMouseMsg(UINT m) { return m >= WM_MOUSEFIRST && m <= WM_MOUSELAST; }
bool IsKeyMsg(UINT m) { return m >= WM_KEYFIRST && m <= WM_KEYLAST; }

void ClampCursor() {
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    if (g_cursorX < 0 || g_cursorY < 0) {  // first open: start centred
        g_cursorX = rc.right / 2.0f;
        g_cursorY = rc.bottom / 2.0f;
    }
    g_cursorX = std::clamp(g_cursorX, 0.0f, float(rc.right - 1));
    g_cursorY = std::clamp(g_cursorY, 0.0f, float(rc.bottom - 1));
}

void HandleRawInput(LPARAM lp) {
    RAWINPUT raw;
    UINT size = sizeof(raw);
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &raw, &size,
                        sizeof(RAWINPUTHEADER)) == UINT(-1))
        return;
    if (raw.header.dwType != RIM_TYPEMOUSE) return;
    const RAWMOUSE& m = raw.data.mouse;
    std::lock_guard lock(g_inputMutex);
    if (m.usFlags & MOUSE_MOVE_ABSOLUTE) return;  // tablets/remote desktop: ignore for now
    g_cursorX += float(m.lLastX);
    g_cursorY += float(m.lLastY);
    ClampCursor();
}

// Make sure we receive WM_INPUT for the mouse even if the game didn't register for it.
void EnsureRawMouse() {
    UINT count = 0;
    GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE));
    std::vector<RAWINPUTDEVICE> devices(count);
    if (count && GetRegisteredRawInputDevices(devices.data(), &count, sizeof(RAWINPUTDEVICE)) != UINT(-1)) {
        for (auto& d : devices)
            if (d.usUsagePage == 0x01 && d.usUsage == 0x02) return;  // game already has it
    }
    RAWINPUTDEVICE rid{0x01, 0x02, 0, g_hwnd};
    if (!RegisterRawInputDevices(&rid, 1, sizeof(rid))) log::Error("RegisterRawInputDevices: {}", GetLastError());
}

LRESULT CALLBACK WndProcDetour(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == kToggleKey) {
        if (!(lp & (1 << 30))) g_visible = !g_visible;  // ignore auto-repeat
        return 0;
    }
    if (msg == WM_KEYUP && wp == kToggleKey) return 0;
    // Kept from the game: in ATLAS F8 is also feat slot 8.
    if (msg == WM_KEYDOWN && wp == kMasterSwitchKey) {
        if (!(lp & (1 << 30))) config::SetUiEnabled(!config::UiEnabled());
        return 0;
    }
    if (msg == WM_KEYUP && wp == kMasterSwitchKey) return 0;

    // Talking to the crew, while the player is in the world: in menus the cursor shows.
    if (msg == WM_KILLFOCUS || IsKeyMsg(msg)) {
        CURSORINFO cursor{sizeof(cursor)};
        const bool menu = g_visible || start_screen::Active() || options_screen::Active() || inventory_screen::Active() ||
                          skills_screen::Active() || atlas_screen::Active() || hub_bar::Active() ||
                          (GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING));
        bool forImGui = false;
        const bool ours = talk_view::TakeKey(msg, wp, lp, !menu && talk::CurrentScene().ready, forImGui);
        if (forImGui) {
            std::lock_guard lock(g_inputMutex);
            g_pending.push_back({msg, wp, lp});
        }
        if (ours) return 0;
    }

    // Our options screen takes the next key or mouse button itself while it's asking for one.
    if (!g_visible && options_screen::Active() && options_screen::TakeKey(msg, wp, lp)) return 0;

    // Our start and options screens cover the whole of the game's menu: everything is ours, and
    // the menu below doesn't hear the mouse move either.
    if (!g_visible && (start_screen::Active() || options_screen::Active())) {
        if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }
        if (msg == WM_MOUSEMOVE) return 0;
        if (IsMouseMsg(msg) || (IsKeyMsg(msg) && (options_screen::Active() ? options_screen::WantsKey(UINT(wp)) : start_screen::WantsKey(UINT(wp))))) {
            std::lock_guard lock(g_inputMutex);
            g_pending.push_back({msg, wp, lp});
            return 0;
        }
    }

    // Our inventory screen: the game shows its own cursor, so positions are real. Events
    // over our panel are ours; the rest (hub tabs, crafting) stays the game's. Keys go to
    // ImGui too, so it sees every release, but the game only loses the ones we use.
    // Our hub tab bar likewise, for its own area.
    if (!g_visible && (inventory_screen::Active() || skills_screen::Active() || atlas_screen::Active() || hub_bar::Active())) {
        if (IsMouseMsg(msg) && msg != WM_MOUSEMOVE) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            float x = float(pt.x), y = float(pt.y);
            if (inventory_screen::WantsMouse(x, y) || skills_screen::WantsMouse(x, y) || atlas_screen::WantsMouse(x, y) || hub_bar::WantsMouse(x, y)) {
                std::lock_guard lock(g_inputMutex);
                g_pending.push_back({msg, wp, lp});
                return 0;
            }
        } else if (IsKeyMsg(msg) && (inventory_screen::Active() || skills_screen::Active() || atlas_screen::Active())) {
            {
                std::lock_guard lock(g_inputMutex);
                g_pending.push_back({msg, wp, lp});
            }
            if (inventory_screen::WantsKey(UINT(wp)) || skills_screen::WantsKey(UINT(wp)) || atlas_screen::WantsKey(UINT(wp))) return 0;
        }
    }

    if (g_visible) {
        if (msg == WM_INPUT) {
            HandleRawInput(lp);
            return DefWindowProcW(hwnd, msg, wp, lp);  // required cleanup for WM_INPUT
        }
        bool mouse = IsMouseMsg(msg), key = IsKeyMsg(msg);
        if (mouse || key) {
            // Mouse positions come from our virtual cursor, not the (locked) OS cursor.
            if (msg != WM_MOUSEMOVE) {
                std::lock_guard lock(g_inputMutex);
                g_pending.push_back({msg, wp, lp});
            }
            return 0;
        }
    }
    return CallWindowProcW(origWndProc, hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------------------------------
// Rendering

void CreateRenderTarget() {
    ID3D11Texture2D* backBuffer = nullptr;
    if (SUCCEEDED(g_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer)))) {
        g_device->CreateRenderTargetView(backBuffer, nullptr, &g_rtv);
        backBuffer->Release();
    }
}

bool InitImGui(IDXGISwapChain* swapChain) {
    DXGI_SWAP_CHAIN_DESC desc;
    if (FAILED(swapChain->GetDesc(&desc)) || !desc.OutputWindow) return false;
    if (FAILED(swapChain->GetDevice(IID_PPV_ARGS(&g_device)))) return false;
    g_device->GetImmediateContext(&g_context);
    g_swapChain = swapChain;
    g_hwnd = desc.OutputWindow;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 8;
    style.FrameRounding = 4;
    style.GrabRounding = 4;
    style.TabRounding = 4;
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);
    map_tiles::Init(g_device);
    CreateRenderTarget();

    EnsureRawMouse();
    origWndProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WndProcDetour)));
    log::Info("overlay ready: {}x{}, window {}", desc.BufferDesc.Width, desc.BufferDesc.Height,
              static_cast<void*>(g_hwnd));
    return true;
}

void RenderFrame() {
    if (!g_rtv) CreateRenderTarget();
    if (!g_rtv) return;
    RebuildFontsIfNeeded();

    ImGuiIO& io = ImGui::GetIO();
    std::vector<Msg> pending;
    float cx, cy;
    {
        std::lock_guard lock(g_inputMutex);
        pending.swap(g_pending);
        cx = g_cursorX;
        cy = g_cursorY;
    }
    for (const Msg& m : pending) ImGui_ImplWin32_WndProcHandler(g_hwnd, m.msg, m.wp, m.lp);

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    bool visible = g_visible;
    io.MouseDrawCursor = visible;
    if (visible) {
        if (cx < 0) {  // never moved yet: centre
            std::lock_guard lock(g_inputMutex);
            ClampCursor();
            cx = g_cursorX;
            cy = g_cursorY;
        }
        io.AddMousePosEvent(cx, cy);  // after the backend's own update, so ours wins
    } else if (start_screen::Active() || options_screen::Active() || inventory_screen::Active() || skills_screen::Active() || atlas_screen::Active() || hub_bar::Active()) {
        POINT pt;  // the game's own cursor is free while its inventory screen is up
        if (GetCursorPos(&pt) && ScreenToClient(g_hwnd, &pt)) io.AddMousePosEvent(float(pt.x), float(pt.y));
    } else {
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    }
    ImGui::NewFrame();
    state::Snapshot snapshot = state::Get();
    if (config::UiEnabled()) {
        hud::SetLayout(config::GetBool("hud:singleRow", true) ? hud::Layout::SingleRow : hud::Layout::Classic);
        world_text::Draw();
        if (const creature_tag::Tag tag = creature_tag::Latest(); tag.valid && GetTickCount64() - tag.timeMs < 250)
            creature_tag_view::Draw(tag);  // the game stopped asking: not looking at one any more
        hud::Draw(snapshot);
    }
    inventory_screen::Draw(snapshot);  // only while the game's inventory is open and ours is on
    skills_screen::Draw(snapshot);     // only while the game's skill page is open and ours is on
    atlas_screen::Draw(snapshot);      // only while the game's map page is open and ours is on
    start_screen::Draw(snapshot);      // only while the game's single player menu is open and ours is on
    hub_bar::Draw(snapshot);           // only while the game's hub is open and ours is on
    options_screen::Draw(snapshot);    // only while the game's options menu is open and ours is on
    talk_view::Draw(talk::Look());
    if (visible) panels::Draw(snapshot);
    else vanilla_hud::SetInspecting(false);
    ImGui::Render();

    // The DX11 backend restores pipeline state itself, but not the render targets.
    ID3D11RenderTargetView* prevRtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D11DepthStencilView* prevDsv = nullptr;
    g_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, prevRtv, &prevDsv);
    g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    g_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, prevRtv, prevDsv);
    for (auto* r : prevRtv)
        if (r) r->Release();
    if (prevDsv) prevDsv->Release();
    game_textures::EndFrame();
    map_tiles::EndFrame();
}

HRESULT STDMETHODCALLTYPE PresentDetour(IDXGISwapChain* swapChain, UINT sync, UINT flags) {
    if (!g_imguiReady && !g_swapChain) g_imguiReady = InitImGui(swapChain);
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    if (g_imguiReady && swapChain == g_swapChain && !(flags & DXGI_PRESENT_TEST)) RenderFrame();
    const auto drawn = Clock::now();
    const HRESULT result = origPresent(swapChain, sync, flags);
    const double ours = std::chrono::duration<double, std::milli>(drawn - start).count();
    const double present = std::chrono::duration<double, std::milli>(Clock::now() - drawn).count();
    if (ours > 500) log::Info("slow frame: our drawing took {:.0f} ms", ours);
    if (present > 500) log::Info("slow frame: presenting took {:.0f} ms", present);
    return result;
}

HRESULT STDMETHODCALLTYPE ResizeBuffersDetour(IDXGISwapChain* swapChain, UINT count, UINT w, UINT h,
                                              DXGI_FORMAT fmt, UINT flags) {
    if (swapChain == g_swapChain && g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;  // recreated on the next Present
    }
    return origResizeBuffers(swapChain, count, w, h, fmt, flags);
}

// Reads the swap-chain vtable from a throwaway device on a hidden window.
bool GetSwapChainVtable(void**& vtable) {
    WNDCLASSEXW wc{sizeof(wc), CS_CLASSDC, DefWindowProcW, 0, 0, GetModuleHandleW(nullptr),
                   nullptr, nullptr, nullptr, nullptr, L"atlas-fixes-dummy", nullptr};
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64,
                                nullptr, nullptr, wc.hInstance, nullptr);
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    IDXGISwapChain* sc = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                               D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
    if (SUCCEEDED(hr)) {
        static void* copy[18];  // IDXGISwapChain has 18 methods
        memcpy(copy, *reinterpret_cast<void***>(sc), sizeof(copy));
        vtable = copy;
        sc->Release();
        dev->Release();
        ctx->Release();
    } else {
        log::Error("dummy D3D11 device failed: 0x{:08X}", unsigned(hr));
    }
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return SUCCEEDED(hr);
}

}  // namespace

bool Install(void* dllModule) {
    g_dllModule = dllModule;
    void** vtable = nullptr;
    if (!GetSwapChainVtable(vtable)) return false;
    // IDXGISwapChain vtable: 8 = Present, 13 = ResizeBuffers
    bool ok = hooks::Install("IDXGISwapChain::Present", vtable[8], reinterpret_cast<void*>(&PresentDetour),
                             reinterpret_cast<void**>(&origPresent));
    ok &= hooks::Install("IDXGISwapChain::ResizeBuffers", vtable[13],
                         reinterpret_cast<void*>(&ResizeBuffersDetour),
                         reinterpret_cast<void**>(&origResizeBuffers));
    return ok;
}

}  // namespace af::overlay
