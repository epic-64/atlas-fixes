// Stand-in for game/canvas_text.cpp in the offline preview: a fixed set of captured lines
// shaped like the game's (a creature nameplate with its prompt, plus a HUD prompt).
#include <windows.h>

#include "game/canvas_text.h"

namespace af::canvas_text {

const char* KindName(Kind) { return "stub"; }

Frame Latest() {
    Frame f;
    f.canvasW = 1920;
    f.canvasH = 1080;
    f.timeMs = GetTickCount64();
    auto add = [&](const char* text, float x, float y, Kind kind, uintptr_t fn, float r = 1, float g = 1, float b = 1) {
        Line l;
        l.text = text;
        l.x = x;
        l.y = y;
        l.centreX = true;
        l.kind = kind;
        l.callerFn = fn;
        l.r = r, l.g = g, l.b = b;
        f.lines.push_back(l);
    };
    add("Seagull - Lvl 20 (Dead)", 960, 470, Kind::Nameplate, 1);
    add("Decomposes In: 07:42", 960, 492, Kind::Nameplate, 1);
    add("[E] : Drag Body", 960, 514, Kind::Nameplate, 1);
    add("Parrot - Lvl 7", 1450, 380, Kind::Nameplate, 1, 0.55f, 0.85f, 1.0f);
    add("[F] : Access Inventory\n[Hold E] : Options", 960, 640, Kind::Prompt, 2);
    return f;
}

}  // namespace af::canvas_text
