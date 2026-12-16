#include "render/talk_view.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>

#include <imgui.h>

#include "core/config.h"
#include "render/fonts.h"
#include "render/icons.h"
#include "render/ui_kit.h"

namespace af::talk_view {
namespace {

constexpr WPARAM kTalkKey = 'B', kWriteKey = VK_RETURN;
constexpr float kShown = 9;       // seconds a line stays
constexpr float kFade = 0.8f;     // seconds it takes to go
constexpr size_t kMostLines = 3;  // at once

std::atomic<bool> g_held{false}, g_typing{false};
std::atomic<bool> g_opened{false};  // the line to type into has just appeared
char g_text[400] = "";              // render thread

// Text in the middle of the screen on a dark band, from `bottom` up. Returns the band's top.
float Band(ImDrawList* dl, ImFont* font, const std::string& lead, ui::Rgb leadColor, const std::string& text, float bottom, float alpha) {
    const float scale = fonts::Get().scale, size = font->FontSize, pad = 9 * scale;
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float most = std::min(screen.x * 0.6f, 980 * scale);
    const float leadW = lead.empty() ? 0 : font->CalcTextSizeA(size, FLT_MAX, 0, lead.c_str()).x + 12 * scale;
    const ImVec2 area = font->CalcTextSizeA(size, most - leadW, most - leadW, text.c_str());
    const float w = leadW + area.x, x = std::floor((screen.x - w) / 2), y = std::floor(bottom - pad - area.y);
    dl->AddRectFilled({x - pad * 1.7f, y - pad * 0.7f}, {x + w + pad * 1.7f, bottom - pad * 0.3f}, ui::Col(ui::kPanel, 0.72f * alpha), 8 * scale);
    if (!lead.empty()) dl->AddText(font, size, {x, y}, ui::Col(leadColor, alpha), lead.c_str());
    dl->AddText(font, size, {x + leadW, y}, ui::Col(ui::kWhite, 0.96f * alpha), text.c_str(), nullptr, most - leadW);
    return y - pad * 0.7f;
}

void DrawListening(ImDrawList* dl, float level, float bottom) {
    const fonts::Set& f = fonts::Get();
    const float s = f.scale, h = 44 * s, y = bottom - h;
    const char* text = "I'm listening, let go to send";
    const float textW = f.screenText->CalcTextSizeA(f.screenText->FontSize, FLT_MAX, 0, text).x, w = textW + 130 * s;
    const float x = std::floor((ImGui::GetIO().DisplaySize.x - w) / 2);
    dl->AddRectFilled({x, y}, {x + w, bottom}, ui::Col(ui::kPanel, 0.8f), h / 2);
    ui::Icon(dl, icons::kMic, {x + 26 * s, y + h / 2}, 22 * s, ui::Col(ui::kGood, 1));
    static float shown = 0;
    shown = ui::Approach(shown, level, 18, ImGui::GetIO().DeltaTime);
    for (int i = 0; i < 5; ++i) {  // the loudness: the bars in the middle move most
        const float tall = (4 + 22 * std::clamp(shown * (1 - 0.22f * std::fabs(float(i) - 2)), 0.0f, 1.0f)) * s;
        const float bx = x + (48 + float(i) * 7) * s;
        dl->AddRectFilled({bx, y + (h - tall) / 2}, {bx + 4 * s, y + (h + tall) / 2}, ui::Col(ui::kGood, 0.9f), 2 * s);
    }
    dl->AddText(f.screenText, f.screenText->FontSize, {x + 96 * s, ui::CentredTextY(f.screenText, y + h / 2)}, ui::Col(ui::kWhite, 0.95f), text);
}

void DrawTyping(float bottom) {
    const fonts::Set& f = fonts::Get();
    const float s = f.scale, w = std::min(ImGui::GetIO().DisplaySize.x * 0.5f, 760 * s);
    ImGui::PushFont(f.screenText);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {14 * s, 10 * s});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {10 * s, 8 * s});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::Col(ui::kPanel, 0.88f));
    ImGui::SetNextWindowPos({(ImGui::GetIO().DisplaySize.x - w) / 2, bottom}, ImGuiCond_Always, {0, 1});
    ImGui::SetNextWindowSize({w, 0});
    ImGui::Begin("##talk", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    if (g_opened.exchange(false)) ImGui::SetWindowFocus(), ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputTextWithHint("##say", "Say something to your crew (Enter sends, Esc closes)", g_text, sizeof(g_text),
                                 ImGuiInputTextFlags_EnterReturnsTrue)) {
        if (g_text[0]) talk::Say(g_text);
        g_text[0] = 0;
        g_typing = false;
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
}

}  // namespace

bool Typing() { return g_typing; }

bool TakeKey(UINT msg, WPARAM wp, LPARAM lp, bool ready, bool& forImGui) {
    forImGui = false;
    if (msg == WM_KILLFOCUS || !ready) {  // the key's release may never come: don't keep listening
        if (g_held.exchange(false)) talk::StopListening(false);
        g_typing = false;
        return false;
    }
    const bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN, up = msg == WM_KEYUP || msg == WM_SYSKEYUP;
    if (g_typing) {
        if (down && wp == VK_ESCAPE) return g_typing = false, true;
        forImGui = msg >= WM_KEYFIRST && msg <= WM_KEYLAST;
        return forImGui && !up;  // the game hears keys being let go, or the character would walk on
    }
    if (!config::GetBool("talk:enabled", true)) return false;  // B and Enter are the game's again
    const bool again = (lp & (1 << 30)) != 0;
    if (down && wp == kTalkKey) {
        if (!again && !g_held.exchange(true)) talk::StartListening();
        return true;
    }
    if (up && wp == kTalkKey && g_held.exchange(false)) return talk::StopListening(true), true;
    if (down && wp == kWriteKey && !again && !(GetKeyState(VK_MENU) & 0x8000)) {  // Alt+Enter is the window's
        g_opened = true;
        g_typing = true;
        return true;
    }
    return false;
}

void Preview(const char* typed) {
    snprintf(g_text, sizeof(g_text), "%s", typed);
    g_opened = g_typing = true;
}

void Draw(const talk::View& view) {
    const fonts::Set& f = fonts::Get();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const double now = talk::Now();
    float bottom = ImGui::GetIO().DisplaySize.y * 0.80f;  // above the hotbar and the status bar

    if (g_typing) {
        DrawTyping(bottom);
        bottom -= 70 * f.scale;
    } else if (view.phase == talk::Phase::Listening) {
        DrawListening(dl, view.level, bottom);
        bottom -= 54 * f.scale;
    } else if (view.phase == talk::Phase::Understanding || view.phase == talk::Phase::Thinking) {
        const std::string dots(size_t(now * 3) % 3 + 1, '.');
        bottom = Band(dl, f.screenText, "", ui::kWhite, dots, bottom, 0.8f) - 6 * f.scale;
    }
    if (!view.problem.empty() && now - view.problemAt < kShown)
        bottom = Band(dl, f.screenLabel, "", ui::kWarn, view.problem, bottom, 1) - 6 * f.scale;

    size_t shown = 0;
    for (auto line = view.lines.rbegin(); line != view.lines.rend() && shown < kMostLines; ++line, ++shown) {
        // Long ones stay longer: about as long as it takes to read them.
        const double left = kShown + double(line->text.size()) * 0.04 - (now - line->at);
        if (left <= 0) break;
        const float alpha = std::min(1.0f, float(left) / kFade);
        const bool mine = line->speaker.empty();
        bottom = Band(dl, f.screenText, mine ? "You" : line->speaker, mine ? ui::kWeight : ui::kGold, line->text, bottom, alpha) - 6 * f.scale;
    }
}

}  // namespace af::talk_view
