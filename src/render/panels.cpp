#include "render/panels.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <climits>
#include <cstring>
#include <string>
#include <vector>

#include <imgui.h>

#include "core/config.h"
#include "talk/services.h"
#include "render/fonts.h"
#include "game/canvas_text.h"
#include "game/camps.h"
#include "game/pirates.h"
#include "game/state.h"
#include "game/vanilla_hud.h"
#include "core/secrets.h"
#include "talk/talk.h"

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

bool ContainsNoCase(const std::string& hay, const char* needle) {
    if (!*needle) return true;
    auto it = std::search(hay.begin(), hay.end(), needle, needle + strlen(needle),
                          [](char a, char b) { return std::tolower(uint8_t(a)) == std::tolower(uint8_t(b)); });
    return it != hay.end();
}

void HudTab() {
    bool row = config::GetBool("hud:singleRow", true);
    if (ImGui::Checkbox("Single-row layout (vitals, needs and statuses in one capsule)", &row))
        config::SetBool("hud:singleRow", row);
    int size = int(std::lround(config::HudSize() * 100));
    if (ImGui::SliderInt("HUD size", &size, 70, 200, "%d%%")) config::SetFloat("hud:size", float(size));
    ImGui::Separator();
    ImGui::TextWrapped(
        "The game's own HUD widgets, live. Tick a box to hide that widget (and everything in it). "
        "Grey = not currently visible. Choices are saved.");
    bool logTree = config::GetBool("log:widgetTree", false);
    if (ImGui::Checkbox("Write them to atlas-fixes.log", &logTree)) config::SetBool("log:widgetTree", logTree);
    static char filter[128] = "";
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "filter by name or class...", filter, sizeof(filter));

    std::vector<vanilla_hud::Node> tree = vanilla_hud::Tree();
    if (tree.empty()) {
        ImGui::TextDisabled("no HUD right now (main menu?)");
        return;
    }

    ImGui::BeginChild("tree", ImVec2(0, 460), ImGuiChildFlags_Border);
    const float indent = ImGui::GetStyle().IndentSpacing;
    const float x0 = ImGui::GetCursorPosX();
    int skipBelow = INT_MAX;  // depth of a collapsed node whose subtree we're skipping
    for (size_t i = 0; i < tree.size(); ++i) {
        const vanilla_hud::Node& n = tree[i];
        bool filtering = filter[0] != 0;
        if (filtering) {
            if (!ContainsNoCase(n.path, filter) && !ContainsNoCase(n.cls, filter)) continue;
        } else {
            if (n.depth > skipBelow) continue;
            skipBelow = INT_MAX;
        }

        ImGui::PushID(n.path.c_str());
        ImGui::SetCursorPosX(x0 + (filtering ? 0 : n.depth * indent));
        bool hide = n.hidden;
        if (ImGui::Checkbox("##hide", &hide)) vanilla_hud::SetHidden(n.path, hide);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("hide %s", n.path.c_str());
        ImGui::SameLine();

        bool hasChildren = !filtering && i + 1 < tree.size() && tree[i + 1].depth > n.depth;
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
        if (!hasChildren) flags |= ImGuiTreeNodeFlags_Leaf;
        if (n.depth < 1) flags |= ImGuiTreeNodeFlags_DefaultOpen;
        if (!n.visible) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        const std::string& label = filtering ? n.path : n.name;
        bool open = ImGui::TreeNodeEx("##node", flags, "%s  [%s]", label.c_str(), n.cls.c_str());
        if (!n.visible) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", n.path.c_str());
        if (hasChildren && !open) skipBelow = n.depth;
        ImGui::PopID();
    }
    ImGui::EndChild();
}

// Live list of the text the game draws on the HUD canvas, with who drew it.
void TextTab() {
    bool restyle = config::GetBool("text:restyle", false);
    if (ImGui::Checkbox("Draw prompts and nameplates in our own style", &restyle)) config::SetBool("text:restyle", restyle);
    if (!restyle) {
        float scale = config::GetFloat("text:gameScale", 0.85f);
        if (ImGui::SliderFloat("Game text size", &scale, 0.6f, 1.0f, "%.2fx")) config::SetFloat("text:gameScale", scale);
    }
    bool structureInfo = config::GetBool("text:hideStructureInfo", true);
    if (ImGui::Checkbox("Hide structure info (name, slots, health, pickup timer)", &structureInfo))
        config::SetBool("text:hideStructureInfo", structureInfo);
    bool shipInfo = config::GetBool("text:hideShipInfo", true);
    if (ImGui::Checkbox("Hide the ship info box (weight, level, planks, crew)", &shipInfo)) config::SetBool("text:hideShipInfo", shipInfo);
    float repairFrom = config::GetFloat("text:repairFrom", 75);
    if (ImGui::SliderFloat("Repair window from durability", &repairFrom, 0, 100, "%.0f%%")) config::SetFloat("text:repairFrom", repairFrom);
    canvas_text::Frame frame = canvas_text::Latest();
    ImGui::TextDisabled("canvas %.0fx%.0f, %d lines", frame.canvasW, frame.canvasH, int(frame.lines.size()));
    if (ImGui::BeginTable("text", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY,
                          ImVec2(0, 360))) {
        ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, 80);
        ImGui::TableSetupColumn("Text");
        ImGui::TableSetupColumn("Pos", ImGuiTableColumnFlags_WidthFixed, 90);
        ImGui::TableSetupColumn("Caller");
        ImGui::TableHeadersRow();
        for (const canvas_text::Line& l : frame.lines) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(canvas_text::KindName(l.kind));
            ImGui::TableNextColumn();
            ImGui::TextColored(ImVec4(l.r, l.g, l.b, 1), "%s", l.text.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%.0f, %.0f", l.x, l.y);
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", l.caller.c_str());
        }
        ImGui::EndTable();
    }

    // Images, one row per call site (a site often draws many quads, e.g. hotbar slots).
    ImGui::SeparatorText("Images (tick to hide)");
    std::vector<const canvas_text::Image*> sites;
    for (const canvas_text::Image& im : frame.images) {
        bool seen = false;
        for (const canvas_text::Image* s : sites) seen |= s->caller == im.caller;
        if (!seen) sites.push_back(&im);
    }
    if (ImGui::BeginTable("images", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0, 260))) {
        ImGui::TableSetupColumn("Hide", ImGuiTableColumnFlags_WidthFixed, 40);
        ImGui::TableSetupColumn("Caller");
        ImGui::TableSetupColumn("Pos / size", ImGuiTableColumnFlags_WidthFixed, 160);
        ImGui::TableHeadersRow();
        for (const canvas_text::Image* im : sites) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            bool hidden = im->hidden;
            ImGui::PushID(im->caller.c_str());
            if (ImGui::Checkbox("##hide", &hidden)) config::SetBool("hideimage:" + im->caller, hidden);
            ImGui::PopID();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(im->caller.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%.0f,%.0f  %.0fx%.0f", im->x, im->y, im->w, im->h);
        }
        ImGui::EndTable();
    }
}

void CrewTab() {
    bool on = config::GetBool("talk:enabled", true);
    if (ImGui::Checkbox("Talk to the crew", &on)) config::SetBool("talk:enabled", on);
    bool unasked = config::GetBool("talk:unasked", true);
    if (ImGui::Checkbox("They speak up by themselves now and then", &unasked)) config::SetBool("talk:unasked", unasked);
    ImGui::SameLine();
    ImGui::TextDisabled("(about pay, hunger, wounds, cold, what you lack; at most every 3 minutes)");
    {
        const talk::Language& now = talk::SpokenLanguage();
        ImGui::SetNextItemWidth(220);
        if (ImGui::BeginCombo("The language you speak", now.name)) {
            for (int i = 0; i < int(std::size(talk::kLanguages)); ++i)
                if (ImGui::Selectable(talk::kLanguages[i].name, &talk::kLanguages[i] == &now)) config::SetFloat("talk:language", float(i));
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(set it, and an accent isn't taken for another language; they answer in it too)");
    }
    ImGui::TextWrapped("Hold B and speak, or press Enter and write. They answer, and do what you tell them: follow, stay, "
                       "keep the peace, defend, attack, open or close the sails. Only in your own world.");
    ImGui::Spacing();
    ImGui::TextWrapped("What you say is recorded while B is held and sent to ElevenLabs to be understood. The text, the names of "
                       "your crew and what they're doing go to Anthropic (Claude), the answers to ElevenLabs for the voices. "
                       "Both charge your accounts.");
    ImGui::Separator();
    const std::string missing = talk::Missing();
    if (!missing.empty()) {
        ImGui::TextWrapped("%s Put it into this file, it's read again by itself:", missing.c_str());
        ImGui::TextWrapped("%s", secrets::FileName().c_str());
        return;
    }
    const talk::View v = talk::Look();
    ImGui::Text("Since the game started: Claude $%.3f, ElevenLabs %lld characters and %.0f s of listening", v.dollars, v.spoken, v.listened);
    const talk::Scene scene = talk::CurrentScene();
    if (!on || !scene.ready) return ImGui::TextDisabled("Nobody to talk to right now.");
    ImGui::TextDisabled("You're %s", scene.where.c_str());
    for (const talk::Sailor& s : scene.crew)
        ImGui::Text("%s%s, level %d, %.0f m: %s, %s", s.id == scene.facing ? "> " : "", s.name.c_str(), s.level, s.distance,
                    s.doing.c_str(), s.stance.c_str());
    if (scene.crew.empty()) ImGui::TextDisabled("None of your crew is within 40 m.");
    if (!scene.target.empty()) ImGui::TextDisabled("In sight: %s", scene.target.c_str());
}

}  // namespace

void Draw(const state::Snapshot& s) {
    ImGui::SetNextWindowPos(ImVec2(40, 40), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(560, 0), ImGuiCond_FirstUseEver);
    ImGui::Begin("atlas-fixes");
    ImGui::TextDisabled("Insert toggles this overlay");
    bool ui = config::UiEnabled();
    if (ImGui::Checkbox("UI improvements (master switch)", &ui)) config::SetUiEnabled(ui);
    ImGui::SameLine();
    ImGui::TextDisabled(ui ? "on  (F8 toggles)" : "off: the game's own UI, untouched  (F8 toggles)");
    ImGui::Separator();
    bool inspecting = false;
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("HUD")) {
            inspecting = true;
            HudTab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Text")) {
            TextTab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Inventory")) {
            bool on = config::GetBool("inventory:enabled", true);
            if (ImGui::Checkbox("Our inventory screen", &on)) config::SetBool("inventory:enabled", on);
            ImGui::TextDisabled("Replaces the game's inventory page with ours: Items (worn gear, grid,\n"
                                "hotbar), Character (stats and level-ups) and Crafting.\n"
                                "Creatures keep the game's screen.");
            ImGui::Spacing();
            bool bar = config::GetBool("hub:enabled", true);
            if (ImGui::Checkbox("Our tab bar (Inventory, Skills, Company...)", &bar)) config::SetBool("hub:enabled", bar);
            ImGui::TextDisabled("Replaces the game's row of tabs at the top of its menu screens.");
            ImGui::Spacing();
            bool skills = config::GetBool("skills:enabled", true);
            if (ImGui::Checkbox("Our skills screen", &skills)) config::SetBool("skills:enabled", skills);
            ImGui::TextDisabled("Replaces the game's skill trees.");
            ImGui::Spacing();
            bool atlas = config::GetBool("atlas:enabled", true);
            if (ImGui::Checkbox("Our atlas", &atlas)) config::SetBool("atlas:enabled", atlas);
            ImGui::TextDisabled("Replaces the game's world map with a sea chart and a logbook.");
            ImGui::Spacing();
            bool start = config::GetBool("start:enabled", true);
            if (ImGui::Checkbox("Our start screen", &start)) config::SetBool("start:enabled", start);
            ImGui::TextDisabled("Replaces the game's single player menu.");
            ImGui::Spacing();
            bool options = config::GetBool("options:enabled", true);
            if (ImGui::Checkbox("Our options screen", &options)) config::SetBool("options:enabled", options);
            ImGui::TextDisabled("Replaces the game's options menu. Most of what's in here is there too.");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Gameplay")) {
            bool fixed = config::GetBool("gameplay:fixedWildLevels", true);
            if (ImGui::Checkbox("Wild creatures at typical strength", &fixed))
                config::SetBool("gameplay:fixedWildLevels", fixed);
            ImGui::TextDisabled("No random levels: each species spawns at the average of what the game\n"
                                "would roll, the same everywhere. Applies to newly spawned creatures.");
            ImGui::Spacing();
            bool freeCam = config::GetBool("gameplay:freeCamera", true);
            if (ImGui::Checkbox("Free camera outside combat mode", &freeCam)) config::SetBool("gameplay:freeCamera", freeCam);
            ImGui::TextDisabled("Third person, out of combat mode: the character faces where it walks (never\n"
                                "backwards) and the camera orbits freely. Attacking turns it to the camera.");
            ImGui::Spacing();
            float shipSway = config::GetFloat("gameplay:shipSway", 50);
            if (ImGui::SliderFloat("Camera sways with the ship", &shipSway, 0, 100, "%.0f%%")) config::SetFloat("gameplay:shipSway", shipSway);
            ImGui::TextDisabled("How much of a ship's rocking the camera takes on while you're aboard.\n"
                                "0 keeps it level with the horizon, as in the plain game.");
            ImGui::Spacing();
            bool rigging = config::GetBool("gameplay:climbRigging", true);
            if (ImGui::Checkbox("Climb the rigging", &rigging)) config::SetBool("gameplay:climbRigging", rigging);
            ImGui::TextDisabled("Use at the nets of a small mast climbs them, up to the crow's nest.");
            ImGui::Spacing();
            bool spots = config::GetBool("gameplay:shipSpots", true);
            if (ImGui::Checkbox("Ship menus only at bow and stern", &spots)) config::SetBool("gameplay:shipSpots", spots);
            ImGui::TextDisabled("No prompts on planks, decks and walls of your ship. Look out over the stern for\n"
                                "the anchor, over the bow for the ship's details. With a repair hammer in hand,\n"
                                "every part has its menu.");
            ImGui::Spacing();
            bool harvest = config::GetBool("gameplay:harvestWithWeapon", true);
            if (ImGui::Checkbox("Harvest with a weapon in hand", &harvest))
                config::SetBool("gameplay:harvestWithWeapon", harvest);
            ImGui::TextDisabled("Pick berries, fibre and the like without putting your weapon away.");
            ImGui::Spacing();
            bool tinySloop = config::GetBool("gameplay:tinyShipyardSloop", true);
            if (ImGui::Checkbox("Ramshackle sloop at the Tiny Shipyard", &tinySloop))
                config::SetBool("gameplay:tinyShipyardSloop", tinySloop);
            ImGui::TextDisabled("Build it there for the materials the Shipyardsman asks for.");
            ImGui::Spacing();
            bool ships = config::GetBool("gameplay:tinyShipyardShips", true);
            if (ImGui::Checkbox("Sloop, schooner, brigantine, galleon at the Tiny Shipyard, fully built", &ships))
                config::SetBool("gameplay:tinyShipyardShips", ships);
            ImGui::TextDisabled("With planks, decks, sails and wheel already on, from any shipyard.");
            ImGui::Spacing();
            bool helm = config::GetBool("gameplay:sloopHelm", true);
            if (ImGui::Checkbox("Steadier ramshackle sloop at the helm", &helm)) config::SetBool("gameplay:sloopHelm", helm);
            ImGui::TextDisabled("Turns slower from a standstill, and stops turning soon after the rudder is back.");
            ImGui::Spacing();
            bool smithy = config::GetBool("gameplay:cheapSmithy", true);
            if (ImGui::Checkbox("Cheaper smithy", &smithy)) config::SetBool("gameplay:cheapSmithy", smithy);
            if (smithy) {
                float percent = config::GetFloat("gameplay:smithyCost", 30);
                ImGui::SetNextItemWidth(200);
                if (ImGui::SliderFloat("of the usual cost##smithy", &percent, 10, 100, "%.0f%%")) config::SetFloat("gameplay:smithyCost", percent);
            }
            ImGui::TextDisabled("A smithy for a fraction of the materials it usually takes.");
            ImGui::Spacing();
            bool together = config::GetBool("crew:stayTogether", true);
            if (ImGui::Checkbox("Nobody gets left behind", &together)) config::SetBool("crew:stayTogether", together);
            ImGui::TextDisabled("Sailors who follow you are brought along when they fall behind or get stuck.");
            ImGui::Spacing();
            bool knockedOut = config::GetBool("crew:knockedOut", true);
            if (ImGui::Checkbox("Companions don't die", &knockedOut)) config::SetBool("crew:knockedOut", knockedOut);
            ImGui::TextDisabled("Sailors who follow you are knocked out instead, and wake up on your ship to rest.");
            ImGui::Spacing();
            bool climbAfter = config::GetBool("crew:climbAfterYou", true);
            if (ImGui::Checkbox("The crew climbs after you", &climbAfter)) config::SetBool("crew:climbAfterYou", climbAfter);
            ImGui::TextDisabled("Sailors who follow you climb the walls you climb with picks, your way.");
            ImGui::Spacing();
            float foodTimes = config::GetFloat("gameplay:foodTimes", 6);
            ImGui::SetNextItemWidth(200);
            if (ImGui::SliderFloat("times the food and vitamins", &foodTimes, 1, 10, "%.1fx")) config::SetFloat("gameplay:foodTimes", foodTimes);
            ImGui::TextDisabled("From everything you eat. The extra vitamins stop where they're in balance.");
            ImGui::Spacing();
            bool cheapBuilding = config::GetBool("gameplay:cheapBuilding", true);
            if (ImGui::Checkbox("Cheaper building", &cheapBuilding)) config::SetBool("gameplay:cheapBuilding", cheapBuilding);
            if (cheapBuilding) {
                float percent = config::GetFloat("gameplay:buildingCost", 30);
                ImGui::SetNextItemWidth(200);
                if (ImGui::SliderFloat("of the usual cost##building", &percent, 10, 100, "%.0f%%")) config::SetFloat("gameplay:buildingCost", percent);
            }
            ImGui::TextDisabled("Walls, ceilings, floors, roofs, pillars, doors, gates, stairs and the like,\nfor a fraction of the usual materials.");
            ImGui::Spacing();
            bool cheapShips = config::GetBool("gameplay:cheapShips", true);
            if (ImGui::Checkbox("Cheaper ships", &cheapShips)) config::SetBool("gameplay:cheapShips", cheapShips);
            if (cheapShips) {
                float percent = config::GetFloat("gameplay:shipCost", 30);
                ImGui::SetNextItemWidth(200);
                if (ImGui::SliderFloat("of the usual cost##ships", &percent, 10, 100, "%.0f%%")) config::SetFloat("gameplay:shipCost", percent);
            }
            ImGui::TextDisabled("Sloop, schooner, brigantine and galleon for a fraction of the usual materials\n(not the ramshackle sloop).");
            ImGui::Spacing();
            float knockYou = config::GetFloat("combat:knockbackYou", 15), knockOthers = config::GetFloat("combat:knockbackOthers", 30);
            ImGui::SetNextItemWidth(200);
            if (ImGui::SliderFloat("knockback when you're hit", &knockYou, 0, 100, "%.0f%%")) config::SetFloat("combat:knockbackYou", knockYou);
            ImGui::SetNextItemWidth(200);
            if (ImGui::SliderFloat("knockback of beasts, foes and crew", &knockOthers, 0, 100, "%.0f%%")) config::SetFloat("combat:knockbackOthers", knockOthers);
            ImGui::TextDisabled("Of the game's push. Below 100%, a hit doesn't throw anyone off their feet.");
            ImGui::Spacing();
            bool repairAnywhere = config::GetBool("gameplay:repairAnywhere", true);
            if (ImGui::Checkbox("Repair anywhere", &repairAnywhere)) config::SetBool("gameplay:repairAnywhere", repairAnywhere);
            bool hotkeys = config::GetBool("gameplay:hotkeys", true);
            if (ImGui::Checkbox("Hotbar keys work at once", &hotkeys)) config::SetBool("gameplay:hotkeys", hotkeys);
            bool noSlotWait = config::GetBool("gameplay:noSlotWait", true);
            if (ImGui::Checkbox("No wait on the hotbar", &noSlotWait)) config::SetBool("gameplay:noSlotWait", noSlotWait);
            ImGui::TextDisabled("Tools, weapons and armour you carry, without a crafting station.");
            ImGui::Spacing();
            bool gentle = config::GetBool("gameplay:gentleSurvival", true);
            if (ImGui::Checkbox("Hunger, thirst, vitamins, heat and cold don't hurt", &gentle)) config::SetBool("gameplay:gentleSurvival", gentle);
            ImGui::TextDisabled("Hunger lowers your stamina's top, vitamins out of balance your health's top.\n"
                                "Heatstroke lowers your stamina's top, freezing makes you take more damage; they still make you\n"
                                "thirsty and hungry. Thirst lowers your health's top.");
            ImGui::Spacing();
            bool pirateShips = config::GetBool("gameplay:pirateShips", true);
            if (ImGui::Checkbox("Pirate ships instead of the Ships of the Damned", &pirateShips))
                config::SetBool("gameplay:pirateShips", pirateShips);
            ImGui::TextDisabled("Few small ones in the starter waters, bigger ones where it's dangerous. From the next region you sail into, or the next load.");
            ImGui::Spacing();
            if (ImGui::Button("Test: pirate sloop")) pirates::SpawnTestShip();
            const std::string pirateStatus = pirates::TestStatus();
            ImGui::TextDisabled("%s", pirateStatus.empty() ? "Puts one pirate sloop into open water, 400 m ahead of you."
                                                           : pirateStatus.c_str());
            ImGui::Spacing();
            if (ImGui::Button("Test: crew recruiter")) camps::PlaceTestRecruiter();
            ImGui::SameLine();
            if (ImGui::Button("Test: sailors for hire")) camps::PlaceTestSailors();
            const std::string campStatus = camps::TestStatus();
            ImGui::TextDisabled("%s", campStatus.empty() ? "Puts a Crew Recruiter, or three sailors to hire with coins, in front of you."
                                                         : campStatus.c_str());
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Crew")) {
            CrewTab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Status")) {
            StatusTab(s);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
    vanilla_hud::SetInspecting(inspecting);  // the game thread only collects the tree while shown
}

}  // namespace af::panels
