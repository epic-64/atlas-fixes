#include "game/canvas_text.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cwctype>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "core/config.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/pdb.h"
#include "game/creature_tag.h"
#include "game/options.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::canvas_text {
namespace {

struct {
    int32_t position = -1, color = -1;           // FCanvasItem
    int32_t text = -1, centreX = -1, centreY = -1, scale = -1;  // FCanvasTextItem
    int32_t shadowColor = -1, outlined = -1, fontRenderInfo = -1, drawnSize = -1;
    int32_t tileSize = -1;  // FCanvasTileItem::Size
    int32_t displayString = -1;                  // FText
    int32_t hudCanvas = -1;                      // AHUD::Canvas
    int32_t sizeX = -1, sizeY = -1, drawColor = -1;  // UCanvas
} off;

using TextDrawFn = void(__fastcall*)(void* item, void* canvas);
TextDrawFn origTextDraw = nullptr;

// float UCanvas::DrawText(UFont*, const FText&, float X, float Y, float XScale, float YScale,
//     const FFontRenderInfo&, bool bCenterX, bool bCenterY, bool bUseRealWrap, float, float,
//     FVector2D*, int32*)
// Everything the HUD prints (DrawTextCentered, the FString overload) ends up here, and it
// prints through WrappedPrint, which never touches FCanvasTextItem. Parameter roles are
// from the disassembly; callers ignore the return value.
using CanvasDrawTextFn = float(__fastcall*)(void* canvas, void* font, void* text, float x, float y, float xs,
                                            float ys, void* info, bool cx, bool cy, bool realWrap, float f1,
                                            float f2, void* size, int* out);
CanvasDrawTextFn origCanvasDrawText = nullptr;

// void FCanvasTileItem::Draw(FCanvas*): every textured quad on the HUD canvas
// (K2_DrawTexture, buff icons, the combat swords, ...).
TextDrawFn origTileDraw = nullptr;
std::unordered_map<uintptr_t, bool> g_siteHidden;  // per frame cache of "hideimage:<site>"
std::unordered_set<uintptr_t> g_loggedImageSites;
bool g_inCanvasDrawText = false;

// Game thread only.
float g_canvasW = 0, g_canvasH = 0;  // size of the last UCanvas text was drawn on
bool g_restyle = false;   // "text:restyle": draw prompts/nameplates/hints ourselves
float g_gameScale = 0.85f;  // "text:gameScale": otherwise the game draws them, this much smaller

// Nameplate lines drawn this frame, to drop the extra lines under a name (level, timers...).
struct NameplateLine {
    uintptr_t fn;
    float x, y;
};
std::vector<NameplateLine> g_nameplates;
Frame g_building;

std::mutex g_mutex;
Frame g_latest;

struct Caller {
    uintptr_t fn = 0;
    std::string name;  // function name only
    bool actorDrawHud = false;
    bool mainHud = false;  // AShooterHUD::DrawUIHUD
    bool infoHint = false;  // AShooterHUD::ShowInfoItems ("Equip Fists or Torch and Use to harvest ...")
    bool itemLog = false;   // AShooterHUD::DrawItemHUDNOtifications ("ADDED: 1x Stone"); our HUD has its own
    bool notices = false;   // AShooterHUD::DrawHUDNotifications ("Learned Skill: ..."); our HUD has its own
    bool structure = false;  // APrimalStructure*::DrawHUD: name, slots, health, quick pickup timer, ...
};
std::unordered_map<uintptr_t, Caller> g_callers;  // by return address
std::unordered_set<uintptr_t> g_loggedSites;

// Diagnostics, logged a few times early on.
struct {
    uint64_t frames = 0, drawsInside = 0, drawsOutside = 0, readFails = 0, noCaller = 0;
    int stackDumps = 0, reports = 0;
    uint64_t nextReportMs = 0;
} g_stats;

void MaybeReport() {
    uint64_t now = GetTickCount64();
    if (g_stats.reports < 6 && now >= g_stats.nextReportMs) {
        if (g_stats.nextReportMs) {
            ++g_stats.reports;
            log::Info("canvas text stats: {} frames, {} text draws, {} unreadable, {} without caller", g_stats.frames,
                      g_stats.drawsInside, g_stats.readFails, g_stats.noCaller);
        }
        g_stats.nextReportMs = now + 10000;
    }
}

void DumpStack(void* const* frames, USHORT count, const std::string& text) {
    auto exe = uintptr_t(GetModuleHandleW(nullptr));
    log::Info("canvas text: no caller for \"{}\" ({} frames)", text.substr(0, 60), int(count));
    for (USHORT i = 0; i < count; ++i) {
        uintptr_t a = uintptr_t(frames[i]);
        log::Info("  #{} rva 0x{:x} {}", int(i), a - exe, pdb::FunctionAt(a).name);
    }
}

float ToSrgb(float c) {
    c = c < 0 ? 0 : c > 1 ? 1 : c;
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f;
}

std::string Utf8(const wchar_t* w, int n) {
    if (n <= 0) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w, n, nullptr, 0, nullptr, nullptr);
    std::string s(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, n, s.data(), len, nullptr, nullptr);
    return s;
}

// An FText's DisplayString is a TSharedRef<FString>, whose first member is the FString*.
bool ReadFText(const void* ftext, std::string& out) {
    void* str = nullptr;
    if (!SafeRead(ftext, off.displayString, str)) return false;
    ue::FString fs{};
    if (!SafeCopy(&fs, str, sizeof(fs)) || !fs.chars.data || fs.chars.num <= 1) return false;
    int n = std::min(fs.chars.num - 1, 1024);  // num counts the terminator
    wchar_t buf[1024];
    if (!SafeCopy(buf, fs.chars.data, n * sizeof(wchar_t))) return false;
    out = Utf8(buf, n);
    return true;
}

bool StartsWithFold(std::string_view s, std::string_view prefix) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i)
        if (std::towlower(s[i]) != std::towlower(prefix[i])) return false;
    return true;
}

// "[E] : Drag Body", "[Hold E] Options" on any line of the text.
bool LooksLikePrompt(std::string_view s) {
    size_t lineStart = 0;
    while (lineStart <= s.size()) {
        size_t i = lineStart;
        while (i < s.size() && s[i] == ' ') ++i;
        if (i < s.size() && s[i] == '[') {
            size_t close = s.find(']', i);
            size_t eol = s.find('\n', i);
            if (close != std::string_view::npos && close - i <= 24 && (eol == std::string_view::npos || close < eol))
                return true;
        }
        size_t nl = s.find('\n', lineStart);
        if (nl == std::string_view::npos) break;
        lineStart = nl + 1;
    }
    return false;
}

// "[LeftAlt]": a key on its own, with no action next to it.
bool BareKey(std::string_view s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\n')) s.remove_suffix(1);
    while (!s.empty() && (s.front() == ' ' || s.front() == '\n')) s.remove_prefix(1);
    return s.size() >= 3 && s.front() == '[' && s.find(']') == s.size() - 1;
}

bool ContainsFold(std::string_view s, std::string_view needle) {
    for (size_t i = 0; i + needle.size() <= s.size(); ++i)
        if (StartsWithFold(s.substr(i), needle)) return true;
    return false;
}

// --- Trimming nameplates the game draws -----------------------------------------------
// "Wild Male Pig - Lvl 9" -> "Wild Male Pig". The game draws the FText's display string;
// for the length of the draw call we point that FString at our trimmed copy, then put the
// original back. FText::Rebuild runs first so the draw call's own Rebuild has nothing to do
// (and can't swap the string object while ours is in it).
using RebuildFn = void(__fastcall*)(void* ftext);
RebuildFn fnRebuild = nullptr;

struct RawFString {
    wchar_t* data;
    int32_t num, max;
};

// The trimmed name, or empty if there's nothing to trim.
std::wstring TrimmedName(const std::string& utf8) {
    size_t cut = utf8.find(" - Lvl ");
    if (cut == std::string::npos || cut == 0) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(cut), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(cut), w.data(), n);
    return w;
}

bool Rebuild(void* ftext) {  // no C++ objects here: __try needs that
    __try {
        fnRebuild(ftext);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

class SwapText {
public:
    SwapText(void* ftext, const std::wstring& replacement) {
        if (!fnRebuild || replacement.empty() || !Rebuild(ftext)) return;
        if (!SafeRead(ftext, off.displayString, str_) || !str_ || !SafeRead(str_, 0, saved_)) {
            str_ = nullptr;
            return;
        }
        buf_ = replacement;
        RawFString ours{buf_.data(), int32_t(buf_.size() + 1), int32_t(buf_.size() + 1)};
        if (!SafeCopy(str_, &ours, sizeof(ours))) str_ = nullptr;
    }
    ~SwapText() {
        RawFString now{};
        if (str_ && SafeRead(str_, 0, now) && now.data == buf_.data()) SafeCopy(str_, &saved_, sizeof(saved_));
    }
    SwapText(const SwapText&) = delete;
    SwapText& operator=(const SwapText&) = delete;

private:
    void* str_ = nullptr;
    RawFString saved_{};
    std::wstring buf_;
};

bool TrimLevels() { return config::GetBool("text:hideLevels", true); }
// Our HUD draws the game's messages (render/hud.cpp), so the game doesn't.
bool OwnNotices() { return config::GetBool("hud:ownNotices", true); }

// First return address on the stack that isn't canvas plumbing: the game code that asked
// for this text. Cached per return address (SymFromAddr is slow).
const Caller* FindCaller(void* const* frames, USHORT count, uintptr_t& site) {
    for (USHORT i = 0; i < count; ++i) {
        uintptr_t ret = uintptr_t(frames[i]);
        auto it = g_callers.find(ret);
        if (it == g_callers.end()) {
            pdb::Function f = pdb::FunctionAt(ret);
            Caller c{f.start, f.name, false};
            std::string_view n = c.name;
            bool plumbing = n.empty() || n.starts_with("FCanvas") || n.starts_with("UCanvas") ||
                            n.starts_with("af::");
            if (plumbing) c.fn = 0;  // marker: skip
            // An actor drawing its own overlay: APrimalCharacter::DrawHUD and friends.
            // (AShooterHUD::DrawHUD is the HUD itself, not an actor.)
            // (APrimalDinoCharacter::DrawDinoFloatingHUD for creatures.)
            // Build mode's own text ("Types [T]: 1 / 8", "Snaps [Q]: 1 / 4", the piece's name) isn't
            // an overlay on an actor or info about a structure, though it's named like one.
            const bool placer = n.starts_with("APrimalStructurePlacer::");
            c.actorDrawHud = !placer && (n.ends_with("::DrawHUD") || n.find("FloatingHUD") != std::string_view::npos) &&
                             !n.starts_with("AShooterHUD") && !n.starts_with("AHUD");
            c.mainHud = n == "AShooterHUD::DrawUIHUD";
            c.infoHint = n == "AShooterHUD::ShowInfoItems";
            c.itemLog = n == "AShooterHUD::DrawItemHUDNOtifications";
            c.notices = n == "AShooterHUD::DrawHUDNotifications";
            c.structure = !placer && n.starts_with("APrimalStructure") && n.ends_with("::DrawHUD");
            it = g_callers.emplace(ret, std::move(c)).first;
        }
        if (it->second.fn) {
            site = ret;
            return &it->second;
        }
    }
    return nullptr;
}

// The game's wetness readout is two texts centred on its status icon: "Wetness:" and, under
// it, the number ("45%"). Where "Wetness:" was lately, to catch the number.
struct {
    float x = 0, y = 0;
    uint64_t frame = 0;
    bool seen = false;
} g_wetness;

bool IsWetnessValue(const Line& l) {
    if (!g_wetness.seen || g_stats.frames > g_wetness.frame + 2) return false;
    if (std::fabs(l.x - g_wetness.x) > 60 || std::fabs(l.y - g_wetness.y) > 60) return false;  // about an icon's size
    if (l.text.size() > 12 || l.text.find('%') == std::string::npos) return false;
    for (char ch : l.text)  // a percentage: "45%", "45.0 %"
        if (!std::isdigit(static_cast<unsigned char>(ch)) && ch != '.' && ch != ',' && ch != '%' && ch != ' ') return false;
    static bool logged = false;  // call sites are logged once, and this one shares the label's
    if (!logged) log::Info("canvas text: wetness number \"{}\" @({:.0f},{:.0f}), label @({:.0f},{:.0f})", l.text, l.x, l.y,
                           g_wetness.x, g_wetness.y);
    logged = true;
    return true;
}

// "Discovery Area: The Sharp-peaked Key", top right, drawn every frame: only for a few seconds
// after it changes, when you've just arrived somewhere.
bool StaleAreaName(const Line& l, const Caller* c) {
    if (!c || !c->mainHud || !StartsWithFold(l.text, "Discovery Area") || !config::GetBool("text:areaNameBriefly", true)) return false;
    static std::string last;
    static ULONGLONG since = 0;
    const ULONGLONG now = GetTickCount64();
    if (l.text != last) last = l.text, since = now;
    return now - since > 6000;
}

// Works out who drew a line and what it is.
void Classify(Line& l) {
    void* frames[12];
    USHORT n = RtlCaptureStackBackTrace(1, 12, frames, nullptr);  // our own frames resolve to no name and are skipped
    uintptr_t site = 0;
    const Caller* c = FindCaller(frames, n, site);
    if (!c) {
        ++g_stats.noCaller;
        if (g_stats.stackDumps < 3) {
            ++g_stats.stackDumps;
            DumpStack(frames, n, l.text);
        }
    } else {
        l.callerFn = c->fn;
        char buf[24];
        snprintf(buf, sizeof(buf), "+0x%llx", static_cast<unsigned long long>(site - c->fn));
        l.caller = c->name + buf;
    }

    // Structure info (name, slots, health, quick pickup timer, key hints) is all in the
    // structure's own UI; only real prompts ("[E] Access Inventory") stay. Company IDs are
    // noise in single player.
    bool structureInfo = c && c->structure && config::GetBool("text:hideStructureInfo", true) &&
                         (!LooksLikePrompt(l.text) || BareKey(l.text));
    // A carcass's name ("Pig - Lvl 9 (Dead)": you can see what it is) and decay timer.
    bool corpseName = c && c->name == "APrimalCharacter::DrawHUD" &&
                      (ContainsFold(l.text, "(Dead)") || StartsWithFold(l.text, "Decomposes")) &&
                      config::GetBool("text:hideCorpseName", true);
    // "Crew costs 1 Gold Coin every 24 Hours" under a crew member with our tag: the tag warns when unpaid.
    bool wages = c && c->name == "AHumanDinoCharacter::DrawHUD" && creature_tag::Showing();
    bool wetness = StartsWithFold(l.text, "Wetness");
    if (wetness) g_wetness = {l.x, l.y, g_stats.frames, true};
    if (wetness || IsWetnessValue(l) || (c && c->itemLog) || (c && c->notices && OwnNotices()) || structureInfo || corpseName ||
        ContainsFold(l.text, "Company ID") || wages || StaleAreaName(l, c))
        l.kind = Kind::Suppressed;
    else if (c && c->actorDrawHud) {
        l.kind = Kind::Nameplate;
        // A line right under another from the same actor overlay is detail ("Decomposes In",
        // stats...): the name is enough at a glance. Prompts stay.
        if (!LooksLikePrompt(l.text)) {
            bool extra = false;
            for (NameplateLine& np : g_nameplates)
                if (np.fn == c->fn && std::fabs(np.x - l.x) < 4 && l.y > np.y + 1 && l.y - np.y < 80) {
                    np.y = l.y;  // chain: the next line is measured from this one
                    extra = true;
                    break;
                }
            if (extra) l.kind = Kind::Suppressed;
            else if (g_nameplates.size() < 256) g_nameplates.push_back({c->fn, l.x, l.y});
        }
    }
    else if (LooksLikePrompt(l.text)) l.kind = Kind::Prompt;
    else if (c && c->mainHud && l.centreX && l.centreY) l.kind = Kind::Hint;  // "Requires Skill ..."
    else if (c && c->infoHint && l.centreX) {  // the game puts it across the top; we centre it
        l.kind = Kind::Hint;
        l.screenCentre = true;
    }

    // Log each call site once with a sample, so new kinds of text can be classified.
    if (site && g_loggedSites.size() < 400 && g_loggedSites.insert(site).second)
        log::Info("canvas text [{}] {} @({:.0f},{:.0f}){}{}: \"{}\"", KindName(l.kind), l.caller, l.x, l.y,
                  l.centreX ? " cx" : "", l.centreY ? " cy" : "", l.text.substr(0, 80));
}

void Record(Line&& l) {
    if (g_building.lines.size() < 512) g_building.lines.push_back(std::move(l));
}

bool Ours(const Line& l) { return g_restyle && config::UiEnabled() && l.kind != Kind::Passthrough; }

// Text we don't draw ourselves but still curate: dropped, or drawn by the game a bit smaller
// (and the info hint moved below the crosshair).
bool Curated(const Line& l) {
    return !g_restyle && config::UiEnabled() &&
           (l.kind == Kind::Prompt || l.kind == Kind::Nameplate || l.kind == Kind::Hint || l.kind == Kind::Suppressed);
}

// While the game lays out a line we take over, the inner FCanvasTextItem draws land here.
const Line* g_pending = nullptr;
int g_measureLogs = 0;

// Draws the item invisibly (no colour, shadow or outline) so the game still lays it out and
// measures it, then returns its box centre in canvas pixels.
bool DrawInvisible(void* item, void* canvas, float& cx, float& cy) {
    auto* p = static_cast<uint8_t*>(item);
    float zero = 0;
    bool no = false;
    SafeCopy(p + off.color + 12, &zero, sizeof(zero));        // Color.A
    SafeCopy(p + off.shadowColor + 12, &zero, sizeof(zero));  // ShadowColor.A
    SafeCopy(p + off.outlined, &no, sizeof(no));
    // FFontRenderInfo bit 1 is bEnableShadow; when set with a zero offset, Draw() resets the
    // shadow to opaque black (`and r15b,1` after `shr r15d,1` in FCanvasTextItem::Draw).
    uint8_t info = 0;
    if (SafeRead(item, off.fontRenderInfo, info)) {
        info &= ~uint8_t(2);
        SafeCopy(p + off.fontRenderInfo, &info, sizeof(info));
    }
    origTextDraw(item, canvas);

    float pos[2] = {}, size[2] = {};
    bool centreX = false, centreY = false;
    if (!SafeRead(item, off.position, pos) || !SafeRead(item, off.drawnSize, size)) return false;
    SafeRead(item, off.centreX, centreX);
    SafeRead(item, off.centreY, centreY);
    cx = centreX ? pos[0] : pos[0] + size[0] / 2;
    cy = centreY ? pos[1] : pos[1] + size[1] / 2;
    if (g_measureLogs < 6) {
        ++g_measureLogs;
        log::Info("canvas text measured: pos ({:.0f},{:.0f}) size ({:.0f}x{:.0f}) centre ({:.0f},{:.0f})", pos[0], pos[1],
                  size[0], size[1], cx, cy);
    }
    return true;
}

float __fastcall CanvasDrawTextDetour(void* canvas, void* font, void* text, float x, float y, float xs, float ys,
                                      void* info, bool cx, bool cy, bool realWrap, float f1, float f2, void* size,
                                      int* out) {
    auto orig = [&] {
        g_inCanvasDrawText = true;
        float r = origCanvasDrawText(canvas, font, text, x, y, xs, ys, info, cx, cy, realWrap, f1, f2, size, out);
        g_inCanvasDrawText = false;
        return r;
    };
    MaybeReport();
    ++g_stats.drawsInside;

    Line l;
    if (!ReadFText(text, l.text)) {
        ++g_stats.readFails;
        return orig();
    }
    int32_t csize[2] = {};
    if (SafeRead(canvas, off.sizeX, csize[0]) && SafeRead(canvas, off.sizeY, csize[1]) && csize[0] > 0 && csize[1] > 0) {
        g_canvasW = float(csize[0]);
        g_canvasH = float(csize[1]);
    }
    l.canvasW = g_canvasW;
    l.canvasH = g_canvasH;
    l.x = x;
    l.y = y;
    l.centreX = cx;
    l.centreY = cy;
    l.scale = ys;
    uint8_t bgra[4] = {255, 255, 255, 255};  // FColor
    SafeRead(canvas, off.drawColor, bgra);
    l.r = bgra[2] / 255.0f;
    l.g = bgra[1] / 255.0f;
    l.b = bgra[0] / 255.0f;
    l.a = bgra[3] / 255.0f;
    Classify(l);

    if (Curated(l)) {
        if (l.kind == Kind::Suppressed) {
            Record(std::move(l));
            return 0;
        }
        xs *= g_gameScale;
        ys *= g_gameScale;
        if (l.screenCentre) {  // the game puts it across the top; below the crosshair instead
            x = g_canvasW / 2;
            y = g_canvasH * 0.62f;
        }
        l.drawnByGame = true;
        std::wstring name = l.kind == Kind::Nameplate && TrimLevels() ? TrimmedName(l.text) : std::wstring();
        if (!name.empty()) {
            l.text = Utf8(name.data(), int(name.size()));
            SwapText swap(text, name);
            Record(std::move(l));
            return orig();
        }
        Record(std::move(l));
        return orig();
    }
    if (!Ours(l)) {
        Line copy = l;
        Record(std::move(copy));
        return orig();
    }
    if (l.kind == Kind::Suppressed) {
        Record(std::move(l));
        return 0;
    }
    // The game positions wrapped/centred text itself (WrappedPrint, using the canvas origin
    // and clip box), one FCanvasTextItem per line. Let it, invisibly, and take the boxes.
    g_pending = &l;
    float r = orig();
    g_pending = nullptr;
    return r;
}

void __fastcall TextDrawDetour(void* item, void* canvas) {
    if (g_pending) {
        Line l = *g_pending;
        ReadFText(static_cast<uint8_t*>(item) + off.text, l.text);  // this line of it
        if (DrawInvisible(item, canvas, l.x, l.y)) {
            l.centreX = l.centreY = true;
            Record(std::move(l));
        }
        return;
    }
    if (g_inCanvasDrawText) return origTextDraw(item, canvas);  // a passthrough line

    // Text drawn as an FCanvasTextItem directly (K2_DrawText and a few HUD spots).
    Line l;
    if (!ReadFText(static_cast<uint8_t*>(item) + off.text, l.text)) return origTextDraw(item, canvas);
    float pos[2] = {}, color[4] = {1, 1, 1, 1}, scale[2] = {1, 1};
    SafeRead(item, off.position, pos);
    SafeRead(item, off.color, color);
    SafeRead(item, off.scale, scale);
    SafeRead(item, off.centreX, l.centreX);
    SafeRead(item, off.centreY, l.centreY);
    l.canvasW = g_canvasW;
    l.canvasH = g_canvasH;
    l.x = pos[0];
    l.y = pos[1];
    l.scale = scale[1];
    l.r = ToSrgb(color[0]);
    l.g = ToSrgb(color[1]);
    l.b = ToSrgb(color[2]);
    l.a = color[3];
    Classify(l);
    if (Curated(l)) {
        if (l.kind != Kind::Suppressed) {
            float smaller[2] = {scale[0] * g_gameScale, scale[1] * g_gameScale};
            SafeCopy(static_cast<uint8_t*>(item) + off.scale, smaller, sizeof(smaller));
            l.drawnByGame = true;
            std::wstring name = l.kind == Kind::Nameplate && TrimLevels() ? TrimmedName(l.text) : std::wstring();
            if (!name.empty()) {
                l.text = Utf8(name.data(), int(name.size()));
                SwapText swap(static_cast<uint8_t*>(item) + off.text, name);
                origTextDraw(item, canvas);
            } else {
                origTextDraw(item, canvas);
            }
        }
        Record(std::move(l));
        return;
    }
    if (!Ours(l)) {
        Record(std::move(l));
        return origTextDraw(item, canvas);
    }
    if (l.kind != Kind::Suppressed && DrawInvisible(item, canvas, l.x, l.y)) l.centreX = l.centreY = true;
    Record(std::move(l));
}

void __fastcall TileDrawDetour(void* item, void* canvas) {
    void* frames[12];
    USHORT n = RtlCaptureStackBackTrace(1, 12, frames, nullptr);
    uintptr_t site = 0;
    const Caller* c = FindCaller(frames, n, site);
    if (!c) return origTileDraw(item, canvas);

    Image im;
    char buf[24];
    snprintf(buf, sizeof(buf), "+0x%llx", static_cast<unsigned long long>(site - c->fn));
    im.caller = c->name + buf;
    float pos[2] = {}, size[2] = {};
    SafeRead(item, off.position, pos);
    SafeRead(item, off.tileSize, size);
    im.x = pos[0];
    im.y = pos[1];
    im.w = size[0];
    im.h = size[1];

    auto it = g_siteHidden.find(site);
    if (it == g_siteHidden.end()) {
        // Hidden unless the user says otherwise: the status icons in the bottom-right corner
        // (our HUD shows those states) and the item log's icons (our HUD has its own log).
        std::string_view fn = c->name;
        // Also structures' own icons (the crosshair next to "[LeftAlt]").
        bool byDefault = fn == "UPrimalCharacterStatusComponent::DrawLocalPlayerHUD" ||
                         fn == "AShooterHUD::DrawItemHUDNOtifications" ||
                         (c->notices && OwnNotices()) ||
                         (c->structure && config::GetBool("text:hideStructureInfo", true));
        it = g_siteHidden.emplace(site, config::GetBool("hideimage:" + im.caller, byDefault)).first;
    }
    im.hidden = it->second;

    if (g_loggedImageSites.size() < 300 && g_loggedImageSites.insert(site).second)
        log::Info("canvas image {} @({:.0f},{:.0f}) {:.0f}x{:.0f}", im.caller, im.x, im.y, im.w, im.h);
    if (g_building.images.size() < 512) g_building.images.push_back(im);
    if (!im.hidden || !config::UiEnabled()) origTileDraw(item, canvas);
}

}  // namespace

void AddPrompt(std::string text) {
    Line l;
    l.text = std::move(text);
    l.canvasW = g_canvasW;
    l.canvasH = g_canvasH;
    l.centreX = l.centreY = l.screenCentre = true;
    l.kind = Kind::Prompt;
    l.caller = "atlas-fixes";
    Record(std::move(l));
}

void AddKeyPrompt(const char* action, const char* otherwise, std::string_view what) {
    struct Key {
        std::string name;
        ULONGLONG read = 0;
    };
    static std::unordered_map<std::string, Key> keys;
    Key& key = keys[action];
    const ULONGLONG now = GetTickCount64();
    if (!key.read || now - key.read > 5000) {
        key = {options::KeyOf(action), now};
        if (key.name.empty()) key.name = otherwise;
    }
    AddPrompt("[" + key.name + "] : " + std::string(what));
}

void EndFrame() {
    ++g_stats.frames;
    MaybeReport();
    g_building.canvasW = g_canvasW;
    g_building.canvasH = g_canvasH;
    g_building.timeMs = GetTickCount64();
    {
        std::lock_guard lock(g_mutex);
        std::swap(g_latest, g_building);
    }
    g_building.lines.clear();
    g_building.images.clear();
    g_siteHidden.clear();
    g_nameplates.clear();
    g_restyle = config::GetBool("text:restyle", false);
    g_gameScale = std::clamp(config::GetFloat("text:gameScale", 0.85f), 0.5f, 1.5f);
}

const char* KindName(Kind k) {
    switch (k) {
        case Kind::Prompt: return "prompt";
        case Kind::Nameplate: return "nameplate";
        case Kind::Suppressed: return "suppressed";
        case Kind::Hint: return "hint";
        default: return "game";
    }
}

bool Init() {
    off.position = pdb::Offset("FCanvasItem", "Position");
    off.color = pdb::Offset("FCanvasItem", "Color");
    off.text = pdb::Offset("FCanvasTextItem", "Text");
    off.centreX = pdb::Offset("FCanvasTextItem", "bCentreX");
    off.centreY = pdb::Offset("FCanvasTextItem", "bCentreY");
    off.scale = pdb::Offset("FCanvasTextItem", "Scale");
    off.shadowColor = pdb::Offset("FCanvasTextItem", "ShadowColor");
    off.outlined = pdb::Offset("FCanvasTextItem", "bOutlined");
    off.fontRenderInfo = pdb::Offset("FCanvasTextItem", "FontRenderInfo");
    off.drawnSize = pdb::Offset("FCanvasTextItem", "DrawnSize");
    off.tileSize = pdb::Offset("FCanvasTileItem", "Size");
    off.displayString = pdb::Offset("FText", "DisplayString");
    fnRebuild = reinterpret_cast<RebuildFn>(pdb::Address("FText::Rebuild", 0));
    if (!fnRebuild) log::Error("canvas text: FText::Rebuild not found; levels stay on nameplates");
    off.hudCanvas = pdb::Offset("AHUD", "Canvas");
    off.sizeX = pdb::Offset("UCanvas", "SizeX");
    off.sizeY = pdb::Offset("UCanvas", "SizeY");
    off.drawColor = pdb::Offset("UCanvas", "DrawColor");
    for (int32_t o : {off.tileSize, off.shadowColor, off.outlined, off.fontRenderInfo, off.drawnSize, off.position, off.color, off.text, off.centreX, off.centreY, off.scale, off.displayString,
                      off.hudCanvas, off.sizeX, off.sizeY, off.drawColor}) {
        if (o < 0) {
            log::Error("canvas text: missing field offsets");
            return false;
        }
    }
    uintptr_t textDraw = pdb::Address("FCanvasTextItem::Draw", 1);
    uintptr_t canvasDrawText = pdb::Address("UCanvas::DrawText", 14);
    uintptr_t tileDraw = pdb::Address("FCanvasTileItem::Draw", 1);
    if (!textDraw || !canvasDrawText || !tileDraw) {
        log::Error("canvas text: functions not found");
        return false;
    }
    return hooks::Install("UCanvas::DrawText", canvasDrawText, &CanvasDrawTextDetour, &origCanvasDrawText) &&
           hooks::Install("FCanvasTextItem::Draw", textDraw, &TextDrawDetour, &origTextDraw) &&
           hooks::Install("FCanvasTileItem::Draw", tileDraw, &TileDrawDetour, &origTileDraw);
}

Frame Latest() {
    std::lock_guard lock(g_mutex);
    return g_latest;
}

}  // namespace af::canvas_text
