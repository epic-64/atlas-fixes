#include "render/panels.h"

#include <imgui.h>

#include "game/state.h"
#include "game/vanilla_hud.h"

namespace af::panels {
namespace {

void StatusTab(const state::Snapshot& s) {
    ImGui::Text("game ticks seen: %llu", static_cast<unsigned long long>(s.tick));
    ImGui::Text("live UObjects:   %d", s.objectCount);
    ImGui::Text("controller:      %s", s.controllerClass.empty() ? "-" : s.controllerClass.c_str());
    ImGui::Text("pawn:            %s", s.player.pawnClass.empty() ? "-" : s.player.pawnClass.c_str());
    ImGui::Text("game HUD shown:  %s", s.showHud ? "yes" : "no");
    ImGui::Separator();

    if (!s.player.valid) {
        ImGui::TextDisabled("no character (main menu, or not a PrimalCharacter)");
        return;
    }
    if (ImGui::BeginTable("status", 3, ImGuiTableFlags_SizingStretchProp)) {
        for (size_t i = 0; i < state::kStatusNames.size(); ++i) {
            float cur = s.player.current[i], max = s.player.max[i];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(state::kStatusNames[i]);
            ImGui::TableNextColumn();
            ImGui::Text("%.1f / %.1f", cur, max);
            ImGui::TableNextColumn();
            ImGui::ProgressBar(max > 0 ? cur / max : 0.0f, ImVec2(-1, 0), "");
        }
        ImGui::EndTable();
    }
}

void HudTab() {
    ImGui::TextWrapped("Hide pieces of the game's own HUD. Ticked = hidden. Greyed out = not on screen right now.");
    ImGui::Spacing();
    for (vanilla_hud::Element& e : vanilla_hud::Elements()) {
        bool hide = e.hide;
        ImGui::BeginDisabled(!e.present);
        if (ImGui::Checkbox(e.label, &hide)) {
            e.hide = hide;
            vanilla_hud::SaveChoice(e);
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", e.field);
    }
}

}  // namespace

void Draw(const state::Snapshot& s) {
    ImGui::SetNextWindowPos(ImVec2(40, 40), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(440, 0), ImGuiCond_FirstUseEver);
    ImGui::Begin("atlas-fixes");
    ImGui::TextDisabled("Insert toggles this overlay");
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("HUD")) {
            HudTab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Status")) {
            StatusTab(s);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

}  // namespace af::panels
