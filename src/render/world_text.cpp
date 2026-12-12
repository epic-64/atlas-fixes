#include "render/world_text.h"

#include <windows.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "game/canvas_text.h"
#include "render/fonts.h"
#include "render/ui_kit.h"

namespace af::world_text {
namespace {

using canvas_text::Kind;
using canvas_text::Line;

struct Rgb {
    float r, g, b;
};
constexpr Rgb kWhite{1, 1, 1};
constexpr Rgb kLevel{0.45f, 0.86f, 0.76f};
constexpr Rgb kMuted{0.70f, 0.73f, 0.78f};

ImU32 Col(Rgb c, float a) { return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, std::clamp(a, 0.0f, 1.0f))); }
Rgb Mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
bool Whitish(Rgb c) { return c.r > 0.85f && c.g > 0.85f && c.b > 0.85f; }

std::string_view Trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

enum class RowType { Prompt, Title, Plain };

struct Row {
    RowType type;
    std::string a, b, c;  // prompt: key, action | title: name, level, status | plain: text
    Rgb color;
    float w = 0, h = 0;
};

// "[E] : Drag Body" -> key "E", action "Drag Body".
bool ParsePrompt(std::string_view s, std::string& key, std::string& action) {
    s = Trim(s);
    if (s.empty() || s.front() != '[') return false;
    size_t close = s.find(']');
    if (close == std::string_view::npos || close > 24) return false;
    key = std::string(Trim(s.substr(1, close - 1)));
    std::string_view rest = Trim(s.substr(close + 1));
    if (!rest.empty() && rest.front() == ':') rest = Trim(rest.substr(1));
    action = std::string(rest);
    return true;
}

// "Seagull - Lvl 20 (Dead)" -> name "Seagull", level "Lvl 20", status "Dead".
void ParseTitle(std::string_view s, Row& row) {
    s = Trim(s);
    size_t lvl = s.find(" - Lvl ");
    if (lvl == std::string_view::npos) {
        row.a = std::string(s);
        return;
    }
    row.a = std::string(Trim(s.substr(0, lvl)));
    std::string_view rest = Trim(s.substr(lvl + 3));
    size_t paren = rest.find('(');
    if (paren != std::string_view::npos) {
        std::string_view status = rest.substr(paren + 1);
        if (size_t close = status.find(')'); close != std::string_view::npos) status = status.substr(0, close);
        row.c = std::string(Trim(status));
        rest = Trim(rest.substr(0, paren));
    }
    row.b = std::string(rest);
}

struct Block {
    std::vector<const Line*> lines;
    Kind kind;
};

// Floating text needs a soft shadow to read on bright sand and sky.
void Shadowed(ImDrawList* dl, ImFont* font, ImVec2 p, ImU32 color, float alpha, const char* text) {
    ImU32 shadow = Col({0, 0, 0}, 0.45f * alpha);
    dl->AddText(font, font->FontSize, ImVec2(p.x + 1, p.y + 1), shadow, text);
    dl->AddText(font, font->FontSize, ImVec2(p.x, p.y + 1.5f), shadow, text);
    dl->AddText(font, font->FontSize, p, color, text);
}

ImVec2 TextSize(ImFont* f, const std::string& s) { return f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, s.c_str()); }

void DrawBlock(ImDrawList* dl, const Block& block, float sx, float sy, float S) {
    const fonts::Set& f = fonts::Get();
    const Line& first = *block.lines.front();
    float alpha = 1;
    for (const Line* l : block.lines) alpha = std::min(alpha, l->a);
    if (alpha < 0.02f) return;

    // Build rows.
    std::vector<Row> rows;
    for (const Line* l : block.lines) {
        std::string_view text = l->text;
        Rgb color{l->r, l->g, l->b};
        size_t start = 0;
        while (start <= text.size()) {
            size_t nl = text.find('\n', start);
            std::string_view piece = Trim(text.substr(start, nl == std::string_view::npos ? std::string_view::npos : nl - start));
            if (!piece.empty()) {
                Row row{RowType::Plain, {}, {}, {}, color};
                if (ParsePrompt(piece, row.a, row.b)) row.type = RowType::Prompt;
                else if (block.kind == Kind::Nameplate && rows.empty()) {
                    // Name only: level and status ("Dead") are noise for a glance.
                    row.type = RowType::Title;
                    ParseTitle(piece, row);
                    row.b.clear();
                    row.c.clear();
                } else if (block.kind == Kind::Nameplate) {
                    piece = {};  // extra nameplate lines ("Decomposes In", ...) are dropped
                } else row.a = std::string(piece);
                if (!piece.empty()) rows.push_back(std::move(row));
            }
            if (nl == std::string_view::npos) break;
            start = nl + 1;
        }
    }
    if (rows.empty()) return;

    // Measure.
    const bool hint = block.kind == Kind::Hint;
    ImFont* plainFont = hint ? f.text : f.label;
    const float pad = 10 * S, rowGap = 4 * S, keyH = 21 * S, keyPad = 6 * S, chipGap = 7 * S;
    // Prompts are what you act on: a size up from the rest, key cap included.
    const float pkeyH = 25 * S, pkeyPad = 7 * S, pgap = 9 * S;
    float cardW = 0, cardH = 0;
    for (Row& r : rows) {
        switch (r.type) {
            case RowType::Prompt: {
                float kw = std::max(pkeyH, TextSize(f.promptKey, r.a).x + 2 * pkeyPad);
                r.w = kw + pgap + TextSize(f.prompt, r.b).x;
                r.h = pkeyH;
                break;
            }
            case RowType::Title: {
                r.w = TextSize(f.text, r.a).x;
                if (!r.b.empty()) r.w += chipGap + TextSize(f.label, r.b).x + 2 * keyPad;
                if (!r.c.empty()) r.w += chipGap + TextSize(f.label, r.c).x;
                r.h = std::max(f.text->FontSize, keyH);
                break;
            }
            case RowType::Plain:
                r.w = TextSize(plainFont, r.a).x;
                r.h = plainFont->FontSize;
                break;
        }
        cardW = std::max(cardW, r.w);
        cardH += r.h + (cardH > 0 ? rowGap : 0);
    }
    cardW += 2 * pad;
    cardH += 2 * pad * 0.75f;

    float x0 = first.centreX ? sx - cardW / 2 : sx;
    // Anchor on the first line (the name), so prompts below it don't push it up.
    float y0 = first.centreY ? sy - rows.front().h / 2 - pad * 0.75f : sy - pad * 0.75f;
    x0 = std::round(x0);
    y0 = std::round(y0);

    // Accent: the title's colour, when the game gave it one (tamed/tribe colours).

    float y = y0 + pad * 0.75f;
    for (const Row& r : rows) {
        float x = first.centreX ? std::round(x0 + (cardW - r.w) / 2) : x0 + pad;
        switch (r.type) {
            case RowType::Prompt: {
                float kw = std::max(pkeyH, TextSize(f.promptKey, r.a).x + 2 * pkeyPad);
                dl->AddRectFilled(ImVec2(x, y), ImVec2(x + kw, y + pkeyH), Col({0.93f, 0.94f, 0.96f}, 0.95f * alpha), 5 * S);
                dl->AddRectFilled(ImVec2(x, y + pkeyH - 2.5f * S), ImVec2(x + kw, y + pkeyH),
                                  Col({0.60f, 0.62f, 0.68f}, 0.95f * alpha), 5 * S, ImDrawFlags_RoundCornersBottom);
                ImVec2 ks = TextSize(f.promptKey, r.a);
                dl->AddText(f.promptKey, f.promptKey->FontSize,
                            ImVec2(std::round(x + (kw - ks.x) / 2), ui::CentredTextY(f.promptKey, y + (pkeyH - 2.5f * S) / 2)),
                            Col({0.08f, 0.09f, 0.11f}, alpha), r.a.c_str());
                Rgb ac = Whitish(r.color) ? kWhite : Mix(r.color, kWhite, 0.35f);
                Shadowed(dl, f.prompt, ImVec2(x + kw + pgap, ui::CentredTextY(f.prompt, y + pkeyH / 2)), Col(ac, 0.95f * alpha),
                         alpha, r.b.c_str());
                break;
            }
            case RowType::Title: {
                ImVec2 ns = TextSize(f.text, r.a);
                float cy = y + r.h / 2;
                Rgb nc = Whitish(r.color) ? kWhite : Mix(r.color, kWhite, 0.25f);
                Shadowed(dl, f.text, ImVec2(x, ui::CentredTextY(f.text, cy)), Col(nc, alpha), alpha, r.a.c_str());
                x += ns.x;
                if (!r.b.empty()) {
                    x += chipGap;
                    ImVec2 ls = TextSize(f.label, r.b);
                    float ch = ls.y + 4 * S;
                    dl->AddRectFilled(ImVec2(x, cy - ch / 2), ImVec2(x + ls.x + 2 * keyPad, cy + ch / 2), Col(kLevel, 0.18f * alpha), ch / 2);
                    dl->AddText(f.label, f.label->FontSize, ImVec2(x + keyPad, ui::CentredTextY(f.label, cy)), Col(kLevel, alpha), r.b.c_str());
                    x += ls.x + 2 * keyPad;
                }
                if (!r.c.empty()) {
                    x += chipGap;
                    ImVec2 ss = TextSize(f.label, r.c);
                    dl->AddText(f.label, f.label->FontSize, ImVec2(x, std::round(cy - ss.y / 2)), Col(kMuted, alpha), r.c.c_str());
                }
                break;
            }
            case RowType::Plain: {
                // Hints: one calm white line, whatever colour the game shouted it in.
                Rgb c = hint ? kWhite : Whitish(r.color) ? kMuted : Mix(r.color, kWhite, 0.3f);
                Shadowed(dl, plainFont, ImVec2(x, y), Col(c, (hint ? 0.85f : 0.95f) * alpha), alpha, r.a.c_str());
                break;
            }
        }
        y += r.h + rowGap;
    }
}

}  // namespace

void Draw() {
    if (!fonts::Get().text) return;
    canvas_text::Frame frame = canvas_text::Latest();
    if (GetTickCount64() - frame.timeMs > 250) return;  // the game stopped drawing its HUD

    ImGuiIO& io = ImGui::GetIO();
    float S = fonts::Get().scale;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();

    // Group consecutive lines from the same game function that stack under each other
    // (one nameplate = name, level, "Decomposes in", prompt...).
    std::vector<Block> blocks;
    const Line* prev = nullptr;
    for (const Line& l : frame.lines) {
        if (l.drawnByGame || (l.kind != Kind::Prompt && l.kind != Kind::Nameplate && l.kind != Kind::Hint)) {
            prev = nullptr;
            continue;
        }
        bool join = prev && !blocks.empty() && prev->callerFn == l.callerFn && prev->centreX == l.centreX &&
                    std::fabs(prev->x - l.x) < 4 && l.y >= prev->y - 1 && l.y - prev->y < 80;
        if (join) {
            blocks.back().lines.push_back(&l);
            if (l.kind == Kind::Nameplate) blocks.back().kind = Kind::Nameplate;
        } else {
            blocks.push_back({{&l}, l.kind});
        }
        prev = &l;
    }
    for (const Block& b : blocks) {
        const Line& first = *b.lines.front();
        if (first.canvasW <= 0 || first.canvasH <= 0) continue;
        float lx = io.DisplaySize.x / first.canvasW, ly = io.DisplaySize.y / first.canvasH;
        if (first.screenCentre) DrawBlock(dl, b, io.DisplaySize.x / 2, io.DisplaySize.y * 0.62f, S);  // below the crosshair
        else DrawBlock(dl, b, first.x * lx, first.y * ly, S);
    }
}

}  // namespace af::world_text
