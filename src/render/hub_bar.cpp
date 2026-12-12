#include "render/hub_bar.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdio>

#include <imgui.h>

#include "game/hub.h"
#include "render/fonts.h"
#include "render/icons.h"
#include "render/ui_kit.h"

namespace af::hub_bar {
namespace {

using namespace af::ui;

struct Tab {
    const char* label;
    const char* glyph;
};
// By EHubSubMenu.
constexpr Tab kTabs[] = {
    {"Inventory", icons::kBackpack}, {"Skills", icons::kSparkles},  {"Company", icons::kUsers},
    {"Tame Groups", icons::kPawPrint}, {"Discoveries", icons::kCompass}, {"Tutorials", icons::kBookOpen},
    {"Atlas", icons::kMap},
};

std::atomic<bool> g_active{false};
std::atomic<float> g_x0{0}, g_y0{0}, g_x1{0}, g_y1{0};  // the bar, close button included
float g_alpha = 0;
int g_pending = -1;  // tab clicked, shown active until the game catches up
float g_pendingAge = 0;

}  // namespace

void Draw(const state::Snapshot& s) {
    const state::Hub& hub = s.hub;
    bool open = hub.open && hub.ours;
    g_active = open;
    float dt = ImGui::GetIO().DeltaTime;
    g_alpha = open ? Approach(g_alpha, 1.0f, 14.0f, dt) : 0.0f;
    if (!open) {
        g_pending = -1;
        return;
    }
    const fonts::Set& fs = fonts::Get();
    ImFont* font = fs.screenText ? fs.screenText : fs.text;
    ImFont* small = fs.screenLabel ? fs.screenLabel : fs.label;
    const float S = fs.scale, A = g_alpha;
    const ImVec2 screen = ImGui::GetIO().DisplaySize;

    // The tab the game shows, or the one just clicked while the game switches.
    if (g_pending >= 0 && (g_pending == hub.active || (g_pendingAge += dt) > 0.5f)) g_pending = -1;
    int active = g_pending >= 0 ? g_pending : hub.active;

    // Layout: pills in a row, centred at the top; the close button on its own, top right.
    const float padX = 16 * S, iconW = 20 * S, iconGap = 9 * S, gap = 6 * S, barPad = 6 * S;
    const float pillH = std::round(font->FontSize + 18 * S), barH = pillH + 2 * barPad;
    float widths[std::size(kTabs)];
    float total = 0;
    for (size_t i = 0; i < std::size(kTabs); ++i) {
        widths[i] = std::round(padX + iconW + iconGap + font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, kTabs[i].label).x + padX);
        total += widths[i] + (i ? gap : 0);
    }
    const float barW = total + 2 * barPad;
    const ImVec2 b0(std::round((screen.x - barW) / 2), std::round(36 * S)), b1(b0.x + barW, b0.y + barH);
    const float closeR = barH / 2;
    const ImVec2 closeC(std::round(screen.x - 40 * S - closeR), b0.y + barH / 2);

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(screen.x, b1.y + 8 * S));
    ImGui::SetNextWindowBgAlpha(0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse |
                                   ImGuiWindowFlags_NoFocusOnAppearing;
    if (ImGui::Begin("##af_hub_bar", nullptr, flags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(b0, b1, Col(kPanel, 0.92f * A), barH / 2);
        dl->AddRect(b0, b1, Col(kWhite, 0.08f * A), barH / 2, 0, 1.0f * S);

        float x = b0.x + barPad;
        for (size_t i = 0; i < std::size(kTabs); ++i) {
            ImVec2 a(x, b0.y + barPad), b(x + widths[i], b0.y + barPad + pillH);
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(int(i));
            bool clicked = ImGui::InvisibleButton("tab", ImVec2(b.x - a.x, b.y - a.y));
            bool hovered = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
            ImGui::PopID();
            bool on = int(i) == active;
            if (clicked && !on) {
                hub::ShowTab(int(i));
                g_pending = int(i);
                g_pendingAge = 0;
            }
            if (on) {
                dl->AddRectFilled(a, b, Col(Mix(kPanel, kXp, 0.38f), A), pillH / 2);
                dl->AddRect(a, b, Col(kXp, 0.85f * A), pillH / 2, 0, 1.0f * S);
            } else if (hovered) {
                dl->AddRectFilled(a, b, Col(kWhite, (held ? 0.14f : 0.08f) * A), pillH / 2);
            }
            float cy = (a.y + b.y) / 2;
            Rgb ink = on ? kWhite : Mix(kWhite, kPanel, hovered ? 0.05f : 0.25f);
            Icon(dl, kTabs[i].glyph, ImVec2(a.x + padX + iconW / 2, cy), 19 * S, Col(on ? kXp : ink, A));
            float tx = a.x + padX + iconW + iconGap;
            dl->AddText(font, font->FontSize, ImVec2(tx, CentredTextY(font, cy)), Col(ink, A), kTabs[i].label);

            // Unspent skill points: a gold count on the Skills tab.
            if (i == size_t(state::HubTab::Skills) && hub.skillPoints > 0) {
                char n[16];
                snprintf(n, sizeof(n), "%d", hub.skillPoints);
                ImVec2 ts = small->CalcTextSizeA(small->FontSize * 0.85f, FLT_MAX, 0, n);
                float r = std::max(ts.x, ts.y * 0.8f) / 2 + 3 * S;
                ImVec2 c(b.x - r + 2 * S, a.y + r - 4 * S);
                dl->AddCircleFilled(c, r, Col(kGold, A), 20);
                dl->AddText(small, small->FontSize * 0.85f, ImVec2(std::round(c.x - ts.x / 2), CentredTextY(small, small->FontSize * 0.85f, c.y)),
                            Col(kPanel, A), n);
            }
            x += widths[i] + gap;
        }

        // Close.
        ImGui::SetCursorScreenPos(ImVec2(closeC.x - closeR, closeC.y - closeR));
        bool close = ImGui::InvisibleButton("close", ImVec2(2 * closeR, 2 * closeR));
        bool hovered = ImGui::IsItemHovered();
        dl->AddCircleFilled(closeC, closeR, Col(hovered ? Mix(kPanel, kDanger, 0.45f) : kPanel, 0.92f * A), 32);
        dl->AddCircle(closeC, closeR, Col(hovered ? kDanger : kWhite, (hovered ? 0.8f : 0.1f) * A), 32, 1.0f * S);
        Icon(dl, icons::kX, closeC, 20 * S, Col(kWhite, (hovered ? 1.0f : 0.8f) * A));
        if (close) hub::Close();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);

    g_x0 = b0.x;
    g_y0 = b0.y;
    g_x1 = closeC.x + closeR;
    g_y1 = b1.y;
}

bool Active() { return g_active; }

bool WantsMouse(float x, float y) {
    if (!g_active) return false;
    return x >= g_x0 && x < g_x1 && y >= g_y0 && y < g_y1;
}

}  // namespace af::hub_bar
