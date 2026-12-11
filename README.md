# atlas-fixes

A native UI overhaul for ATLAS, single-player only. It's built as a `version.dll` proxy that the game loads from its own folder.

## How it works

- **Loading.** `AtlasGame.exe` imports `VERSION.dll`. Our DLL is named `version.dll` and sits next to the exe, so it loads first, then forwards every real call to `System32\version.dll`. It only activates inside `AtlasGame.exe`.
- **Symbols.** The game ships its full private PDB (`AtlasGame.pdb`). At startup we load it with DbgHelp (about 4 s, off the game thread) and resolve functions, globals and struct field offsets by name. There are no hard-coded addresses.
- **Threads.** The game-thread hook on `UGameEngine::Tick` copies game state into a snapshot (`src/game/state.*`). The render-thread hook on `IDXGISwapChain::Present` draws the UI from that snapshot. Render code never touches game objects.
- **Input.** **F8** switches all UI changes off and on, to compare with the game's own UI. It takes the key from the game, where F8 is feat slot 8. **Insert** toggles the overlay. While it's open, mouse and keyboard input go only to the overlay, and the cursor is a virtual one driven by raw mouse deltas, because the game locks the OS cursor.

## Build

You need Visual Studio 2019 or later with the C++ workload, plus CMake 3.24 or later.

```
cmake -S . -B build -G "Visual Studio 16 2019" -A x64
cmake --build build --config Release
cmake --build build --config Release --target deploy   # copies version.dll into the game folder
```

Override the game folder with `-DATLAS_GAME_BIN=...` if it isn't `E:/SteamBlitz/steamapps/common/ATLAS/ShooterGame/Binaries/Win64`.

**Uninstall:** delete `version.dll` from the game folder.

The log is written to `atlas-fixes.log` next to the DLL.

## Exploring the game: `tools/pdb_query.py`

This runs offline, without the game running.

```
python tools/pdb_query.py sym  "UObject::ProcessEvent"     # function and global addresses
python tools/pdb_query.py type APrimalCharacter            # field layout (also enums)
python tools/pdb_query.py types "*Inventory*"              # find type names
```

## HUD

`src/render/hud.cpp` draws the replacement HUD. It has two layouts, chosen in the overlay's **HUD** tab.

**Single row** (the default) puts everything about you in one capsule at the bottom centre:
- **Middle:** health as a row of 10 hearts (each worth 10% of max), pinned to the screen centre, with the stamina bar beside it. Partial hearts fill from the left, and the white damage trail drains across them.
- **Left:** need rings, only when actionable, and flagged vitamins.
- **Right:** status icons.

Empty sections fold away, so the capsule grows outward from the hearts.

Anything with nothing to report fades out: full health and full stamina fold away after a few steady seconds, like needs and statuses that aren't active. With nothing left to show, the whole capsule fades away.

**Classic** stacks the vitals at the bottom centre and gives vitamins their own card. In both layouts the hotbar is top left, buffs bottom left and the item log next to the crosshair. In the classic layout:

- **Bottom centre: vitals.** Health and stamina bars with a damage trail. Stamina hides when full. Status chips sit above the bars. Negative states are icon-only: cold, hot, freezing, overheating and combat. A need doing damage has no chip, because its ring carries the warning. Wet, indoors and level-ups keep their labels.
- **Need rings** under the bars, shown only when there is something to do. Food and water appear below 50%, weight at 75% of capacity, oxygen when not full and torpor when above zero. A ring that's doing damage gets a red halo and a "!" badge.
- **Vitamins** get their own card right of the vitals, with one bar each for A to D. A vitamin the game flags as low or too high lights up, and the worst ones pulse.
- **A red edge vignette** at low health.
- **Top left: the hotbar.** It shows the item icons, number keys, stack counts and durability. The item in hand is outlined.
- **Bottom left: buffs and debuffs**, level with the bottom of the vitals. Each has its icon, a time-left bar, its timer on top and a stack count. A tile pulses in its last 10 s.
- **Next to the crosshair: the item log**, showing pickups and removals ("+12 Wood"), so gathering reads at a glance.

Item and buff icons are the game's own textures. `src/render/game_textures.cpp` follows a `UTexture2D` to its D3D11 shader resource view on the render thread, which owns it. This is the one exception to the rule that render code never touches game objects.

Pieces of the vanilla HUD are hidden per widget (`src/game/vanilla_hud.cpp`) and chosen in the overlay's **HUD** tab. Choices persist in `atlas-fixes.ini`.

To iterate on the design without the game, render it over a screenshot:

```
build\Release\hud_preview.exe screenshot.png out.png [normal|danger]
```

The icons are Lucide (ISC), embedded in the DLL. Text uses Windows' Segoe UI Semibold.

## Roadmap

1. **Pipeline (current milestone).** The DLL loads, the PDB resolves, the game-thread snapshot and the DX11 ImGui overlay work, and it shows live player stats.
2. **RmlUi** (HTML/CSS-style UI) with a D3D11 render backend and hot reload. ImGui stays on as the developer inspector.
3. Replace vanilla screens one at a time: hide each UMG widget, draw ours, and route actions through game functions on the game thread.
