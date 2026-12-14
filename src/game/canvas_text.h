#pragma once

// Text the game draws straight onto the HUD canvas (not UMG): interaction prompts
// ("[E] : Drag Body"), creature/structure nameplates, "Wetness: 21%" and so on.
//
// The HUD prints through UCanvas::DrawText (a few spots draw FCanvasTextItems directly);
// we hook both, record each line with the game function that issued it (a stack walk resolved
// through the PDB), and for the kinds we restyle we skip the original draw. The render
// thread then draws the recorded lines in our own style (render/world_text.cpp).

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace af::canvas_text {

enum class Kind : uint8_t {
    Passthrough,  // left to the game
    Prompt,       // "[E] : Action" lines
    Nameplate,    // drawn by an actor's DrawHUD (name, level, status lines)
    Hint,         // centred HUD messages ("Requires Skill ... to feed for Taming!")
    Suppressed,   // dropped: our HUD shows the same thing (e.g. wetness)
};

struct Line {
    std::string text;       // UTF-8, may contain '\n'
    float x = 0, y = 0;     // canvas pixels; for lines we restyle, the centre of the game's box
    float canvasW = 0, canvasH = 0;  // the canvas they're relative to
    bool centreX = false, centreY = false;
    bool screenCentre = false;  // ours to place in the middle of the screen, wherever the game put it
    float scale = 1;
    float r = 1, g = 1, b = 1, a = 1;  // sRGB
    Kind kind = Kind::Passthrough;
    uintptr_t callerFn = 0;            // start of the issuing game function
    std::string caller;                // e.g. "APrimalCharacter::DrawHUD+0x2ff"
    bool drawnByGame = false;          // left to the game (its own look), only resized or moved
};

// A textured quad drawn on the HUD canvas, for the inspector (and hiding by call site).
struct Image {
    std::string caller;  // "AShooterHUD::DrawUIHUD+0x5123"; config key "hideimage:<caller>"
    float x = 0, y = 0, w = 0, h = 0;
    bool hidden = false;
};

struct Frame {
    std::vector<Line> lines;  // in draw order
    std::vector<Image> images;
    float canvasW = 0, canvasH = 0;
    uint64_t timeMs = 0;      // GetTickCount64 when the HUD frame finished
};

// Resolves and installs the hooks. Call after hooks::Init(), with the PDB loaded.
bool Init();

// A prompt of our own ("[E] : Climb Rigging"), in the middle below the crosshair, for this frame.
// Game thread, before EndFrame.
void AddPrompt(std::string text);
// The same with the key set for one of the game's actions ("Use"), or `otherwise` if there's none.
void AddKeyPrompt(const char* action, const char* otherwise, std::string_view what);

// Publishes the lines captured since the last call. Game thread, once per engine tick
// (the viewport, HUD included, is drawn inside UGameEngine::Tick).
void EndFrame();

// Latest completed HUD frame (copy; safe from any thread).
Frame Latest();

const char* KindName(Kind k);

}  // namespace af::canvas_text
