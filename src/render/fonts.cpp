#include "render/fonts.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include <imgui.h>

#include "core/log.h"
#include "resource.h"

namespace af::fonts {
namespace {

Set g_set;

// Only the Lucide glyphs we use (see icons.h); pairs of [first, last], zero-terminated.
const ImWchar kIconRanges[] = {
    0xE0B4, 0xE0B5,  // droplet, droplets
    0xE041, 0xE041,  // archive
    0xE05F, 0xE05F,  // book-open
    0xE06C, 0xE06C,  // check
    0xE087, 0xE087,  // clock
    0xE09B, 0xE09B,  // compass
    0xE0D2, 0xE0D2,  // flame
    0xE0EC, 0xE0EC,  // hammer
    0xE0F2, 0xE0F2,  // heart
    0xE0F5, 0xE0F5,  // house
    0xE10B, 0xE10B,  // lock
    0xE110, 0xE110,  // map
    0xE11C, 0xE11C,  // minus
    0xE11E, 0xE11E,  // moon
    0xE13D, 0xE13D,  // plus
    0xE151, 0xE151,  // search
    0xE158, 0xE158,  // shield
    0xE165, 0xE165,  // snowflake
    0xE176, 0xE176,  // star
    0xE186, 0xE188,  // thermometer, thermometer-snowflake, thermometer-sun
    0xE1A4, 0xE1A4,  // users
    0xE1B0, 0xE1B0,  // wind
    0xE1B2, 0xE1B2,  // x
    0xE1B4, 0xE1B4,  // zap
    0xE25A, 0xE25B,  // carrot, drumstick
    0xE2B4, 0xE2B4,  // swords
    0xE2C8, 0xE2C8,  // backpack
    0xE350, 0xE350,  // cherry
    0xE358, 0xE358,  // bone
    0xE3A5, 0xE3A6,  // beef, fish
    0xE3B9, 0xE3B9,  // footprints
    0xE412, 0xE412,  // sparkles
    0xE4F5, 0xE4F5,  // paw-print
    0xE530, 0xE530,  // weight
    0xE580, 0xE580,  // anvil
    0xE0D1, 0xE0D1,  // flag
    0xE0E8, 0xE0E8,  // globe
    0xE111, 0xE111,  // map-pin
    0xE18E, 0xE18E,  // trash-2
    0xE1DB, 0xE1DB,  // locate-fixed
    0xE23A, 0xE23A,  // landmark
    0xE242, 0xE242,  // gem
    0xE2C3, 0xE2C3,  // bed-single
    0xE3BA, 0xE3BA,  // ship
    0xE597, 0xE597,  // notebook-tabs
    0xE613, 0xE613,  // map-pin-plus
    0xE13C, 0xE13C,  // play
    0xE048, 0xE048,  // arrow-left
    0xE29A, 0xE29A,  // sliders-horizontal
    0xE29C, 0xE29C,  // puzzle
    0xE06F, 0xE06F,  // chevron-right
    0xE2A1, 0xE2A1,  // undo-2
    0xE145, 0xE145,  // refresh-cw
    0xE0EB, 0xE0EB,  // grip-vertical
    0xE2F5, 0xE2F5,  // trees
    0xE1F9, 0xE1F9,  // pencil
    0xE36E, 0xE36E,  // heart-pulse
    0xE2B2, 0xE2B2,  // sun-moon
    0xE5C6, 0xE5C6,  // pickaxe
    0xE25D, 0xE25D,  // egg
    0xE191, 0xE191,  // trending-up
    0xE0BA, 0xE0BA,  // eye
    0xE11D, 0xE11D,  // monitor
    0xE1AB, 0xE1AB,  // volume-2
    0xE28E, 0xE28E,  // mouse
    0xE284, 0xE284,  // keyboard
    0xE0DF, 0xE0DF,  // gamepad-2
    0xE1A5, 0xE1A5,  // video
    0xE117, 0xE118,  // message-square, mic
    0xE06D, 0xE06D,  // chevron-down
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

// ImGui sizes a font by its line height (ascender to descender), not by its em size, which
// is what "font size" means everywhere else (Windows, CSS). For Segoe UI the line height is
// 1.33 em, so an ImGui "17 px" font is a 12.8 px font. This reads the ratio from the font
// file (hhea ascender and descender over the head table's units per em).
float LineHeightPerEm(const std::string& path) {
    float ratio = 1.0f;  // ImGui's built-in font: close enough
    FILE* file = nullptr;
    if (path.empty() || fopen_s(&file, path.c_str(), "rb") != 0 || !file) return ratio;
    std::vector<uint8_t> d(4096);  // the table directory and both tables sit near the start
    d.resize(fread(d.data(), 1, d.size(), file));
    auto u16 = [&](size_t o) { return o + 2 <= d.size() ? uint32_t(d[o] << 8 | d[o + 1]) : 0u; };
    auto u32 = [&](size_t o) { return o + 4 <= d.size() ? (u16(o) << 16) | u16(o + 2) : 0u; };
    uint32_t head = 0, hhea = 0;
    for (uint32_t i = 0, n = u16(4); i < n; ++i) {
        size_t rec = 12 + 16 * size_t(i);
        uint32_t tag = u32(rec), offset = u32(rec + 8);
        if (tag == 0x68656164) head = offset;  // 'head'
        if (tag == 0x68686561) hhea = offset;  // 'hhea'
    }
    if (head && hhea) {  // the tables may lie past what we read: read them where they are
        uint8_t h[20] = {}, a[8] = {};
        bool ok = fseek(file, long(head), SEEK_SET) == 0 && fread(h, 1, sizeof(h), file) == sizeof(h) &&
                  fseek(file, long(hhea), SEEK_SET) == 0 && fread(a, 1, sizeof(a), file) == sizeof(a);
        int upem = h[18] << 8 | h[19];
        int ascender = int16_t(a[4] << 8 | a[5]), descender = int16_t(a[6] << 8 | a[7]);
        if (ok && upem > 0 && ascender - descender > 0) ratio = float(ascender - descender) / float(upem);
    }
    fclose(file);
    return ratio;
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

// Moves a font's glyphs so its capitals sit in the middle of the line. Segoe has more room
// above the capitals than below, so anything that centres the line box (as every ImGui
// widget does: buttons, search boxes, dropdowns) would put the text too low. Whole pixels,
// to keep it sharp.
void CentreCapitals(ImFont* font) {
    const ImFontGlyph* h = font->FindGlyphNoFallback('H');
    if (!h) return;
    float shift = std::round((font->FontSize - h->Y0 - h->Y1) / 2);
    for (ImFontGlyph& gl : font->Glyphs) {
        gl.Y0 += shift;
        gl.Y1 += shift;
    }
}

}  // namespace

void Build(void* dllModule, float scale, float hudSize) {
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    atlas->Clear();
    g_set = {};
    g_set.scale = scale;
    g_set.hudScale = scale * hudSize;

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
    // The HUD: glanced at, so a touch smaller than the screens, but its labels no longer
    // tiny: at the default 130% about 16.5 and 14 px real (em) size at 1080p.
    g_set.hudText = AddText(atlas, semibold, 17.0f * g_set.hudScale);
    if (haveIcons) AddIcons(atlas, lucide, lucideSize, 16.0f * g_set.hudScale, true);
    g_set.hudLabel = AddText(atlas, semibold, 14.5f * g_set.hudScale);
    // The screens' sizes are real font sizes (em, as in Windows or CSS), converted.
    const float em = LineHeightPerEm(semibold) * scale;
    g_set.screenText = AddText(atlas, semibold, 18.0f * em);
    if (haveIcons) AddIcons(atlas, lucide, lucideSize, 17.0f * em, true);
    g_set.screenLabel = AddText(atlas, semibold, 16.0f * em);
    g_set.screenTitle = AddText(atlas, semibold, 28.0f * em);
    g_set.screenHeading = AddText(atlas, semibold, 22.0f * em);
    g_set.screenHuge = AddText(atlas, semibold, 52.0f * em);
    log::Info("screen fonts: line height {:.2f} em", em / scale);
    if (haveIcons) {
        // Drawn at up to 28 px (HUD rings: 28 at HUD scale).
        AddIcons(atlas, lucide, lucideSize, 28.0f * std::max(scale, g_set.hudScale), false);
        g_set.icons = atlas->Fonts.back();
    } else {
        g_set.icons = g_set.text;
    }
    atlas->Build();
    for (ImFont* font : atlas->Fonts)
        if (!haveIcons || font != g_set.icons) CentreCapitals(font);
    if (haveIcons) ComputeIconCentres(atlas);
    log::Info("fonts built at scale {:.2f}, HUD {:.2f}", scale, g_set.hudScale);
}

const Set& Get() { return g_set; }

ImVec2 IconCentre(unsigned int codepoint) {
    auto it = g_centres.find(codepoint);
    if (it != g_centres.end()) return it->second;
    const ImFontGlyph* gl = g_set.icons ? g_set.icons->FindGlyph(static_cast<ImWchar>(codepoint)) : nullptr;
    return gl ? ImVec2((gl->X0 + gl->X1) * 0.5f, (gl->Y0 + gl->Y1) * 0.5f) : ImVec2(0, 0);
}

}  // namespace af::fonts
