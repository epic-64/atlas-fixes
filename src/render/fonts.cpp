#include "render/fonts.h"

#include <windows.h>

#include <filesystem>
#include <string>
#include <unordered_map>

#include <imgui.h>

#include "core/log.h"
#include "resource.h"

namespace af::fonts {
namespace {

Set g_set;

// Only the Lucide glyphs we use (see icons.h); pairs of [first, last], zero-terminated.
const ImWchar kIconRanges[] = {
    0xE0B4, 0xE0B5,  // droplet, droplets
    0xE087, 0xE087,  // clock
    0xE0D2, 0xE0D2,  // flame
    0xE0EC, 0xE0EC,  // hammer
    0xE0F2, 0xE0F2,  // heart
    0xE0F5, 0xE0F5,  // house
    0xE11E, 0xE11E,  // moon
    0xE13D, 0xE13D,  // plus
    0xE158, 0xE158,  // shield
    0xE165, 0xE165,  // snowflake
    0xE176, 0xE176,  // star
    0xE186, 0xE188,  // thermometer, thermometer-snowflake, thermometer-sun
    0xE1B0, 0xE1B0,  // wind
    0xE1B4, 0xE1B4,  // zap
    0xE25B, 0xE25B,  // drumstick
    0xE2B4, 0xE2B4,  // swords
    0xE358, 0xE358,  // bone
    0xE3B9, 0xE3B9,  // footprints
    0xE412, 0xE412,  // sparkles
    0xE530, 0xE530,  // weight
    0xE580, 0xE580,  // anvil
    0,
};

std::string WindowsFont(const char* file) {
    char dir[MAX_PATH];
    UINT n = GetWindowsDirectoryA(dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    std::string path = std::string(dir, n) + "\\Fonts\\" + file;
    return std::filesystem::exists(path) ? path : std::string();
}

// The Lucide TTF is embedded in our DLL as an RCDATA resource.
bool LucideData(void* dllModule, void*& data, int& size) {
    auto mod = static_cast<HMODULE>(dllModule);
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(IDR_LUCIDE_TTF), RT_RCDATA);
    HGLOBAL h = res ? LoadResource(mod, res) : nullptr;
    data = h ? LockResource(h) : nullptr;
    size = res ? int(SizeofResource(mod, res)) : 0;
    return data && size > 0;
}

ImFont* AddText(ImFontAtlas* atlas, const std::string& path, float px) {
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.PixelSnapH = true;
    if (!path.empty()) {
        if (ImFont* f = atlas->AddFontFromFileTTF(path.c_str(), px, &cfg)) return f;
    }
    cfg.SizePixels = px;
    return atlas->AddFontDefault(&cfg);
}

void AddIcons(ImFontAtlas* atlas, void* data, int size, float px, bool merge) {
    ImFontConfig cfg;
    cfg.MergeMode = merge;
    cfg.FontDataOwnedByAtlas = false;  // resource memory, not ours to free
    cfg.PixelSnapH = true;
    cfg.GlyphMinAdvanceX = px;         // monospace icons line up in rows
    cfg.GlyphOffset.y = px * 0.12f;    // Lucide sits high relative to Segoe's baseline
    atlas->AddFontFromMemoryTTF(data, size, px, &cfg, kIconRanges);
}

// Optical centre of each large icon: the coverage-weighted centroid of its rasterized
// pixels, in the same units as ImFontGlyph::X0/Y0 (pixels at the font's own size, relative
// to the text position). Bounding-box centring looks off for lopsided shapes (a droplet's
// heavy bottom, wind's curls); the centroid is where the eye puts the middle.
std::unordered_map<unsigned int, ImVec2> g_centres;

void ComputeIconCentres(ImFontAtlas* atlas) {
    g_centres.clear();
    unsigned char* tex = nullptr;
    int tw = 0, th = 0;
    atlas->GetTexDataAsAlpha8(&tex, &tw, &th);
    if (!tex || !g_set.icons) return;
    for (const ImFontGlyph& gl : g_set.icons->Glyphs) {
        int x0 = int(gl.U0 * tw + 0.5f), x1 = int(gl.U1 * tw + 0.5f);
        int y0 = int(gl.V0 * th + 0.5f), y1 = int(gl.V1 * th + 0.5f);
        double sum = 0, sx = 0, sy = 0;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) {
                double a = tex[size_t(y) * tw + x];
                sum += a;
                sx += a * (x + 0.5);
                sy += a * (y + 0.5);
            }
        if (sum <= 0 || x1 <= x0 || y1 <= y0) continue;
        // Texture pixels -> glyph quad coordinates.
        float fx = float((sx / sum - x0) / (x1 - x0));
        float fy = float((sy / sum - y0) / (y1 - y0));
        g_centres[gl.Codepoint] = ImVec2(gl.X0 + fx * (gl.X1 - gl.X0), gl.Y0 + fy * (gl.Y1 - gl.Y0));
    }
}

}  // namespace

void Build(void* dllModule, float scale) {
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    atlas->Clear();
    g_set = {};
    g_set.scale = scale;

    std::string semibold = WindowsFont("seguisb.ttf");
    if (semibold.empty()) semibold = WindowsFont("segoeui.ttf");
    if (semibold.empty()) log::Error("Segoe UI not found; using ImGui's built-in font");

    void* lucide = nullptr;
    int lucideSize = 0;
    bool haveIcons = LucideData(dllModule, lucide, lucideSize);
    if (!haveIcons) log::Error("embedded icon font missing");

    g_set.text = AddText(atlas, semibold, 17.0f * scale);
    if (haveIcons) AddIcons(atlas, lucide, lucideSize, 16.0f * scale, true);
    g_set.label = AddText(atlas, semibold, 13.0f * scale);
    g_set.prompt = AddText(atlas, semibold, 20.0f * scale);
    g_set.promptKey = AddText(atlas, semibold, 15.0f * scale);
    g_set.title = AddText(atlas, semibold, 26.0f * scale);
    g_set.heading = AddText(atlas, semibold, 21.0f * scale);
    g_set.screenText = AddText(atlas, semibold, 20.0f * scale);
    if (haveIcons) AddIcons(atlas, lucide, lucideSize, 19.0f * scale, true);
    g_set.screenLabel = AddText(atlas, semibold, 17.0f * scale);
    g_set.screenTitle = AddText(atlas, semibold, 30.0f * scale);
    g_set.screenHeading = AddText(atlas, semibold, 24.0f * scale);
    if (haveIcons) {
        AddIcons(atlas, lucide, lucideSize, 28.0f * scale, false);  // drawn at <= 28 px
        g_set.icons = atlas->Fonts.back();
    } else {
        g_set.icons = g_set.text;
    }
    atlas->Build();
    if (haveIcons) ComputeIconCentres(atlas);
    log::Info("fonts built at scale {:.2f}", scale);
}

const Set& Get() { return g_set; }

ImVec2 IconCentre(unsigned int codepoint) {
    auto it = g_centres.find(codepoint);
    if (it != g_centres.end()) return it->second;
    const ImFontGlyph* gl = g_set.icons ? g_set.icons->FindGlyph(static_cast<ImWchar>(codepoint)) : nullptr;
    return gl ? ImVec2((gl->X0 + gl->X1) * 0.5f, (gl->Y0 + gl->Y1) * 0.5f) : ImVec2(0, 0);
}

}  // namespace af::fonts
