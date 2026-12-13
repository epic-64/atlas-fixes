#pragma once

struct ImFont;
struct ImVec2;

namespace af::fonts {

struct Set {
    ImFont* text = nullptr;   // UI text with inline icons; ImGui's default font
    ImFont* label = nullptr;  // secondary numbers and labels (not "small": a Windows macro)
    ImFont* icons = nullptr;  // large HUD icons
    ImFont* prompt = nullptr;     // world prompts: the action ("Drag Body")
    ImFont* promptKey = nullptr;  // world prompts: the key on its cap ("E")
    ImFont* title = nullptr;      // screen titles ("Inventory")
    ImFont* heading = nullptr;    // the subject of a panel (the item in the details column)
    // The full screens (inventory, character, crafting) are read up close, not glanced at
    // like the HUD: they get larger type. Same roles as above.
    ImFont* screenText = nullptr;
    ImFont* screenLabel = nullptr;
    ImFont* screenTitle = nullptr;
    ImFont* screenHeading = nullptr;
    ImFont* screenHuge = nullptr;  // the start screen's world
    // The HUD (status bar, hotbar, buffs): its own size on top of the screen scale.
    ImFont* hudText = nullptr;
    ImFont* hudLabel = nullptr;
    float scale = 1.0f;       // scale the fonts were built for (screen height / 1080)
    float hudScale = 1.0f;    // scale * the HUD size setting
};

// Builds the font atlas. Call after ImGui::CreateContext, before the first NewFrame.
// hudSize: the HUD's own size factor (1 = as designed at 1080p).
void Build(void* dllModule, float scale, float hudSize = 1.0f);
const Set& Get();

// Optical centre of a large icon glyph, relative to its text draw position, in pixels at
// the icon font's own size (scale by drawSize / icons->FontSize).
ImVec2 IconCentre(unsigned int codepoint);

}  // namespace af::fonts
