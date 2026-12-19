# Contributing

How atlas-fixes works under the hood, and how to build and try it. What each part does for the player, with the source files behind it, is in [docs](docs).

## How it works

It's a native `version.dll` proxy that the game loads from its own folder.

- **Loading.** `AtlasGame.exe` imports `VERSION.dll`. Our DLL is named `version.dll` and sits next to the exe, so it loads first, then forwards every real call to `System32\version.dll`. It only activates inside `AtlasGame.exe`.
- **Symbols.** The game ships its full private PDB (`AtlasGame.pdb`). At startup we load it with DbgHelp (about 4 s, off the game thread) and resolve functions, globals and struct field offsets by name. There are no hard-coded addresses.
- **Threads.** The game-thread hook on `UGameEngine::Tick` copies game state into a snapshot (`src/game/state.*`). The render-thread hook on `IDXGISwapChain::Present` draws the UI from that snapshot. Render code never touches game objects.
- **Input.** **F8** switches all UI changes off and on, to compare with the game's own UI. It takes the key from the game, where F8 is feat slot 8. **Insert** toggles the overlay. While it's open, mouse and keyboard input go only to the overlay, and the cursor is a virtual one driven by raw mouse deltas, because the game locks the OS cursor.
- **Actions.** Actions run on the game thread through the calls the game's own screen makes (`src/game/inventory.cpp`): `UPrimalItem::LocalUse`, `ServerEquipPawnItem`, `ServerRemovePawnItem`, `ServerSplitItemStack`, `ServerAddItemToSlot` and `ServerRemoveItemFromSlot`. Clicks over our panel are ours, and the rest (the hub's tabs) go to the game. Keys go to the game unless you're typing in the search box or pressing 1 to 0 over an item.
- **Hiding the game's screens.** The game's inventory page is hidden through its root canvas (`Inventory/CanvasPanel_0` in the HUD tab), only while ours is up. The page widget itself stays, so it keeps keyboard focus and its keys still close it.
- **Textures.** Item and buff icons are the game's own textures. `src/render/game_textures.cpp` follows a `UTexture2D` to its D3D11 shader resource view on the render thread, which owns it. This is the one exception to the rule that render code never touches game objects.
- **Icons and text.** The icons are Lucide (ISC), embedded in the DLL. Text uses Windows' Segoe UI Semibold.

## Build

You need Visual Studio 2019 or later with the C++ workload, plus CMake 3.24 or later.

```
cmake -S . -B build -G "Visual Studio 16 2019" -A x64
cmake --build build --config Release
cmake --build build --config Release --target deploy   # copies version.dll into the game folder
```

Override the game folder with `-DATLAS_GAME_BIN=...` if it isn't `E:/SteamBlitz/steamapps/common/ATLAS/ShooterGame/Binaries/Win64`.

**Release zip:** set the version in `project(... VERSION ...)` in `CMakeLists.txt`, then build the `release_zip` target. It puts `atlas-fixes-<version>.zip` and its SHA-256 into `build/release`. The version is also in the DLL's properties and the first line of the log.

The log is written to `atlas-fixes.log` next to the DLL.

## Exploring the game: `tools/pdb_query.py`

This runs offline, without the game running.

```
python tools/pdb_query.py sym  "UObject::ProcessEvent"     # function and global addresses
python tools/pdb_query.py type APrimalCharacter            # field layout (also enums)
python tools/pdb_query.py types "*Inventory*"              # find type names
```

## Previewing the UI without the game

`hud_preview` draws the HUD and the screens over a screenshot:

```
build\Release\hud_preview.exe screenshot.png out.png [normal|danger]
```

- **Inventory:** `build\Release\hud_preview.exe bg.png out.png inventory [mouse x] [mouse y]` (also `station`, `station-bag`, `station-out`, `station-smithy`, `station-smithy-bag`, `station-shop`, `storage`, `storage-full`, `storage-empty`). For the storage screens, `ATLAS_ICONS` can name a folder of the game's item icons as PNGs.
- **Skills:** `build\Release\hud_preview.exe bg.png out.png "skills:<skill name>"` or `"skills?<search>"`. It shows a small made-up tree unless `ATLAS_SKILLS` names a file with real data (format in `tools/hud_preview/skills_sample.cpp`).
- **Atlas:** `build\Release\hud_preview.exe bg.png out.png atlas` with any of `-logbook`, `-course`, `-marker`, `-crowd`, `-world`, `-far`, `-near`, and `?<search>` at the end. It needs the installed game's map; `ATLAS_GAME` names its `ShooterGame` folder.
- **Options:** `build\Release\hud_preview.exe bg.png out.png options` with any of `-plain`, `-picture`, `-note`, `-waiting`, `-sailing`, then `#<category>` or `?<search>` at the end.
- **Start:** `build\Release\hud_preview.exe bg.png out.png start` with any of `-rules`, `-changed`, `-mods`, `-backups`, `-host`, `-delete`, `-blackwood`, `-new`, `-many`, `-plain`, `-updating`, `-failed`, then `#<category>` or `?<search>` at the end.
