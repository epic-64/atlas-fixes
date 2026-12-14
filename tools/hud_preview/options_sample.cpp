// The options screen's sample, and a stand-in for game/options.cpp: requests are printed, and
// carried out on the sample.
#include "options_sample.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <vector>

#include "game/option_list.h"
#include "game/options.h"
#include "render/options_screen.h"

namespace af {
namespace {
std::vector<std::function<void(state::Options&)>> g_asked;
}

namespace options {

void Set(int option, float value) {
    printf("options: %s = %.3f\n", All()[size_t(option)].name, value);
    g_asked.push_back([=](state::Options& s) {
        s.values[size_t(option)] = value;
        const std::string field = All()[size_t(option)].field;
        if (field == "ResolutionsComboBox" || field == "WindowModeComboBox") s.pictureAsk = 15;
    });
}
void Press(int option) { printf("options: press %s\n", All()[size_t(option)].name); }
void KeepPicture(bool keep) {
    printf("options: keep the picture %d\n", keep);
    g_asked.push_back([](state::Options& s) { s.pictureAsk = 0; });
}
void SetKey(int use, int key) { printf("options: key %d for %s\n", key, KeyUses()[size_t(use)].name); }
void ResetKeys() { printf("options: reset the keys\n"); }
void Close() { printf("options: close\n"); }

}  // namespace options

namespace preview {

void LoadOptions(const std::string& scenario, state::Snapshot& snapshot) {
    auto has = [&](const char* word) { return scenario.find(word) != std::string::npos; };
    const auto& all = options::All();
    state::Options& s = snapshot.options;
    s.open = s.ours = true;
    const std::map<std::string, float> mine = {
        {"GraphicsQualityComboBox", 4.0f}, {"ResolutionsComboBox", 12.0f},       {"WindowModeComboBox", 0.0f},          {"ViewDistanceComboBox", 1.0f},
        {"AntiAliasingComboBox", 1.0f},    {"PostProcessingComboBox", 1.0f},     {"TrueSkyQualitySlider", 25.0f},       {"IBLQualityComboBox", 1.0f},
        {"LODScalarSlider", 25.0f},        {"GroundClutterDensitySlider", 25.0f}, {"CameraShakeScaleSlider", 0.0f},     {"AudioVolumeSlider", 0.0f},
        {"UIScalingSlider", 93.0f},        {"LookLeftRightSensitivitySlider", 1.4f}};
    const float none = std::nanf("");
    std::vector<std::vector<std::string>> choices(all.size());
    for (size_t i = 0; i < all.size(); ++i) {
        const options::Option& o = all[i];
        const std::string field = o.field;
        const auto it = mine.find(field);
        const bool missing = o.store == options::Store::Setting || field == "EnableHDRCheckBox";
        s.values.push_back(missing ? none : o.kind == options::Kind::Action ? 0.0f : it != mine.end() && !has("plain") ? it->second : std::isnan(o.standard) ? 2.0f : o.standard);
        if (o.choices) {
            std::string name;
            for (const char* c = o.choices;; ++c) {
                if (*c && *c != '|') {
                    name += *c;
                    continue;
                }
                choices[i].push_back(name);
                name.clear();
                if (!*c) break;
            }
        }
        if (field == "ClientNetSpeedComboBox") choices[i] = {"Low (14 KB/s)", "Medium (20 KB/s)", "High (40 KB/s)", "Epic (60 KB/s)"};
        if (field == "ResolutionsComboBox")
            choices[i] = {"Custom",   "800x600",  "1024x768",  "1152x864",  "1280x720", "1280x768", "1280x800",  "1280x960",
                          "1280x1024", "1360x768", "1440x900", "1680x1050", "1920x1080", "2560x1440", "3840x2160"};
    }
    s.choices = std::make_shared<const std::vector<std::vector<std::string>>>(std::move(choices));

    const std::map<std::string, std::string> keys = {
        {"MoveForward", "W"}, {"MoveBackward", "S"}, {"StrafeLeft", "A"}, {"StrafeRight", "D"}, {"Run", "LeftShift"}, {"RunToggle", "RightShift"},
        {"Jump", "SpaceBar"}, {"Crouch", "C"}, {"Prone", "X"}, {"Fire", "LeftMouseButton"}, {"Targeting", "RightMouseButton"}, {"Reload", "R"},
        {"Use", "E"}, {"AccessInventory", "F"}, {"ShowMyInventory", "I"}, {"ToggleMap", "M"}, {"ZoomIn", "MouseScrollUp"}, {"ZoomOut", "MouseScrollDown"},
        {"UseItem1", "One"}, {"UseItem2", "Two"}, {"UseItem3", "Three"}, {"LookUp", "Up"}, {"LookDown", "Down"}, {"TurnLeft", "Left"}, {"TurnRight", "Right"},
        {"CaptainOrder3", "RightMouseButton"}, {"CaptainOrder4", "LeftMouseButton"}, {"OrbitCam", "NumPadZero"}};
    std::vector<std::string> names;
    for (const options::KeyUse& use : options::KeyUses()) {
        const auto it = keys.find(use.widget);
        names.push_back(it == keys.end() ? "None" : it->second);
    }
    s.keys = std::make_shared<const std::vector<std::string>>(std::move(names));

    auto text = [](const char* t) { return options::PlainGamepadText(t); };
    std::vector<state::GamepadPage> pads(5);
    pads[0] = {"General",
               {{"A", "Jump"}, {"B", "Crouch"}, {"X", "Your Inventory, Combat Mode Off"}, {"Y", "Gather Free-standing Resources"}, {"Left stick", "Move/Walk"},
                {"Right stick", "Move Camera"}, {"D-pad", "Hotbar Slots 1-4"}, {"Left trigger", "Look Close At Compass (with compass out)"},
                {"Right trigger", "Zoom Map In (with map open)"}, {"View button", "Press: Map & Compass, Hold: Extended HUD Info"}, {"Menu button", "Options Menu"}},
               ""};
    pads[1] = {"Combat", {{"Left trigger", "Iron Sights (or Secondary Attack/Fire)"}, {"Right trigger", "Attack/Fire"}, {"X", "Reload"}}, ""};
    pads[2].name = "Objects & NPCs";
    pads[3].name = "Crafting (with blueprint selected)";
    pads[4] = {"Sailing (when at the helm)",
               {{"Left trigger", "Captain's Order: Attack Target"}, {"Left stick", "Up/Down: Raise/Lower Sails\nLeft/Right: Steer Ship"},
                {"Right trigger", "Captain's Order: Attack Location"}, {"A", "Toggle Gunports"}, {"X", "Access Your Inventory"}, {"Y", "Stop Using Steering Wheel"}},
               text("Turn Sails: <img src=\"ImageStyle.Default\" path=\"/Game/PrimalEarth/UI/GamePadElements/bumper_left.bumper_left\"/> +  "
                    "<img src=\"ImageStyle.Default\" path=\"/Game/PrimalEarth/UI/GamePadElements/stick_left.stick_left\"/>\n"
                    "Interact Wheel: Hold <img src=\"ImageStyle.Default\" path=\"/Game/PrimalEarth/UI/GamePadElements/button_y.button_y\"/>")};
    if (has("sailing")) std::swap(pads[0], pads[4]);
    s.gamepad = std::make_shared<const std::vector<state::GamepadPage>>(std::move(pads));

    if (has("picture")) s.pictureAsk = 12;
    if (has("note")) s.keyNote = "E was the key for \"Use\", which has none now.";
    if (has("waiting")) options_screen::WaitForKey(5);
    if (const size_t at = scenario.find('#'); at != std::string::npos) options_screen::ShowCategory(std::atoi(scenario.c_str() + at + 1));
    if (const size_t at = scenario.find('?'); at != std::string::npos) options_screen::Search(scenario.c_str() + at + 1);
}

void ApplyOptions(state::Options& s) {
    const auto asked = std::move(g_asked);
    g_asked.clear();
    for (const auto& ask : asked) ask(s);
}

}  // namespace preview
}  // namespace af
