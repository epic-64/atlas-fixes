#pragma once

// Palette and drawing primitives shared by our HUD and screens, so they read as one design.

#include <cstddef>
#include <string>

#include <imgui.h>

namespace af::ui {

inline constexpr float kPi = 3.14159265f;

struct Rgb {
    float r, g, b;
};
inline constexpr Rgb kHealth{0.90f, 0.29f, 0.31f};
inline constexpr Rgb kStamina{0.95f, 0.72f, 0.24f};
inline constexpr Rgb kFood{0.93f, 0.56f, 0.30f};
inline constexpr Rgb kWater{0.33f, 0.66f, 0.96f};
inline constexpr Rgb kWeight{0.82f, 0.84f, 0.88f};
inline constexpr Rgb kOxygen{0.45f, 0.85f, 0.90f};
inline constexpr Rgb kTorpor{0.66f, 0.50f, 0.95f};
inline constexpr Rgb kDanger{0.96f, 0.30f, 0.30f};
inline constexpr Rgb kWarn{0.98f, 0.70f, 0.22f};
inline constexpr Rgb kWhite{1, 1, 1};
// Vitamins A-D by the food group that feeds them, in the game's own colours (its tutorial:
// "pale green is your vegetable intake, purple is your meat intake, orange is fruit, and
// blue is fish/dairy").
inline constexpr Rgb kVitamin[4] = {{0.60f, 0.86f, 0.50f}, {0.76f, 0.56f, 0.96f}, {0.98f, 0.66f, 0.30f}, {0.40f, 0.70f, 0.98f}};
inline constexpr const char* kVitaminFood[4] = {"Vegetables", "Meat", "Fruit", "Fish & dairy"};
inline constexpr Rgb kCold{0.55f, 0.80f, 1.00f};
inline constexpr Rgb kHot{1.00f, 0.60f, 0.25f};
inline constexpr Rgb kXp{0.45f, 0.86f, 0.76f};
inline constexpr Rgb kGold{1.00f, 0.82f, 0.35f};
inline constexpr Rgb kCombat{0.96f, 0.45f, 0.40f};
inline constexpr Rgb kGood{0.50f, 0.86f, 0.46f};
inline constexpr Rgb kPanel{0.04f, 0.05f, 0.07f};

ImU32 Col(Rgb c, float a);
Rgb Mix(Rgb a, Rgb b, float t);
Rgb FromArgb(unsigned int argb);  // 0xAARRGGBB, alpha ignored

// Eases `cur` toward `target` at `rate` per second, frame-rate independent.
float Approach(float cur, float target, float rate, float dt);
// 0..1 pulse used for warnings; faster when more urgent.
float Pulse(float speed);

// A Lucide icon (render/icons.h) centred optically on `center`.
void Icon(ImDrawList* dl, const char* glyph, ImVec2 center, float size, ImU32 color);
// Text with a soft drop shadow, for labels drawn over icons.
void ShadowText(ImDrawList* dl, ImFont* font, ImVec2 pos, ImU32 color, float alpha, const char* text);
// The y to draw text at so that its capitals are centred on `cy`. A font's line box has more
// room above the capitals than below them, so centring the box puts the text too low.
float CentredTextY(ImFont* font, float size, float cy);
inline float CentredTextY(ImFont* font, float cy) { return CentredTextY(font, font->FontSize, cy); }
// A game texture filling the box, or the name's first letter if the texture isn't available.
void GameIcon(ImDrawList* dl, const void* utexture, const std::string& name, ImVec2 a, ImVec2 b, ImU32 tint,
              float alpha);
// Green when whole, through amber to red when broken.
Rgb DurabilityColor(float d);
// "42s", "7m", "3h".
void FormatRemaining(char* out, size_t n, float seconds);

}  // namespace af::ui
