# atlas-fixes

A native UI overhaul for ATLAS, single-player only. It's built as a `version.dll` proxy that the game loads from its own folder.

## Install

Download the zip from [Releases](https://github.com/epic-64/atlas-fixes/releases) once there is one, and copy its `version.dll` into the game's `ShooterGame/Binaries/Win64` folder, next to `AtlasGame.exe`. Start the game without BattlEye, which may block the mod, and don't use it on online servers. The rest is in [the zip's INSTALL.txt](tools/release/INSTALL.txt.in).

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

**Release zip:** set the version in `project(... VERSION ...)` in `CMakeLists.txt`, then build the `release_zip` target. It puts `atlas-fixes-<version>.zip` and its SHA-256 into `build/release`. The version is also in the DLL's properties and the first line of the log.

**Uninstall:** delete `version.dll` from the game folder.

The log is written to `atlas-fixes.log` next to the DLL.

## Exploring the game: `tools/pdb_query.py`

This runs offline, without the game running.

```
python tools/pdb_query.py sym  "UObject::ProcessEvent"     # function and global addresses
python tools/pdb_query.py type APrimalCharacter            # field layout (also enums)
python tools/pdb_query.py types "*Inventory*"              # find type names
```

## Save backups

Each time the game starts, before it opens a save, `src/core/save_backup.cpp` copies the single player saves (every `*SavedAtlasLocal` folder, and `LocalProfiles` with the uncovered map) to `ShooterGame/Saved/atlas-fixes-backups/<date and time>`. It keeps the 10 newest; `saves:keepBackups` in `atlas-fixes.ini` changes that, and 0 turns it off. If nothing changed since the newest one, it makes no new one. A copy is compared with the saves before it gets its name, and old ones go only after that. Lock a backup on the start screen (or rename its folder) and it's never deleted by itself.

**Backups** on the start screen lists those of the chosen world, backs up at any time (that one is locked), and restores, locks and deletes them. Restoring first backs up what's there now, copies the backup next to the saves and checks it, then swaps the world's folder by renaming; if the last step fails or the game dies in between, the old folder is put back. It replaces that world only, and leaves `LocalProfiles` (the uncovered map) alone. It all runs on the game thread in the menu, so no world can load meanwhile.

By hand: quit the game, then replace the world's folder in `ShooterGame/Saved` with the one inside the backup. The game's own backups are no help there: it keeps one per file (`*_AntiCorruptionBackup.bak`, `.profilebak`, `.tribebak`), made when it loads.

## HUD

`src/render/hud.cpp` draws the replacement HUD. It has two layouts, chosen in the overlay's **HUD** tab.

**Single row** (the default) puts everything about you in one capsule at the bottom centre:
- **Middle:** health as a row of 10 hearts (each worth 10% of max) and the stamina bar beside it, centred on the screen together (or whichever of the two is showing). Partial hearts fill from the left, and the white damage trail drains across them.
- **Left:** need rings, only when actionable, and flagged vitamins.
- **Right:** status icons.

Empty sections fold away; the capsule grows outward from the middle, and with the middle empty it centres itself.

Anything with nothing to report fades out: full health and full stamina fold away after a few steady seconds, like needs and statuses that aren't active. With nothing left to show, the whole capsule fades away.

**Classic** stacks the vitals at the bottom centre and gives vitamins their own card. In both layouts the hotbar is top left, buffs bottom left and the item log next to the crosshair. In the classic layout:

- **Bottom centre: vitals.** Health and stamina bars with a damage trail. Stamina hides when full. Status chips sit above the bars. Negative states are icon-only: cold, hot, freezing, overheating, injured (a broken bone: no running) and combat. A need doing damage has no chip, because its ring carries the warning. Wet, indoors and level-ups keep their labels.
- **Need rings** under the bars, shown only when there is something to do. Food and water appear below 50%, weight at 75% of capacity, oxygen when not full and torpor when above zero. A ring that's doing damage gets a red halo and a "!" badge.
- **Vitamins** get their own card right of the vitals, with one bar each for A to D. A vitamin the game flags as low or too high lights up, and the worst ones pulse.
- **A red edge vignette** at low health.
- **Top left: the hotbar.** It shows the item icons, number keys, stack counts and durability. The item in hand is outlined.
- **Bottom left: buffs and debuffs**, level with the bottom of the vitals. Each has its icon, a time-left bar, its timer on top and a stack count. A tile pulses in its last 10 s.
- **Crafting and repairs:** while something is being made, the HUD shows what, its progress and how many are left (in the single row: its icon and a bar at the right end; a hammer marks repairs). This replaces the game's icon at the bottom right.
- **Next to the crosshair: the item log**, showing pickups and removals ("+12 Wood"), so gathering reads at a glance.

**Text in the world** (prompts, names, hints) keeps the game's own font and colours, drawn at 85% of its size (Text tab, "Game text size"). Only the unneeded parts are removed. A nameplate shows just the name: no level ("Wild Male Pig", not "Wild Male Pig - Lvl 9") and none of the lines under it, but prompts stay. The harvest hint ("Equip Fists or Torch ...") moves from the top of the screen to just below the crosshair. Our own style for this text is still there as an option in the Text tab.

**Less clutter in the world.** Looking at a structure shows only its prompts ("[E] Access Inventory"). Its name, slot count, health, quick pickup timer and bare key hints like "[LeftAlt]" are hidden, because the structure's own UI shows them (Text tab, "Hide structure info"). "Company ID" text is always hidden: it's no use in single player. The box that pops up when you look at a ship (weight, level, XP, planks, crew) is hidden too (Text tab, "Hide the ship info box"). The window with what a repair takes only appears on what's down to 75% durability or less (Text tab, "Repair window from durability"); on the wheel, pointing at Repair always shows it. A carcass shows only its prompts ("Drag Body"), not its name or decay timer.

Item and buff icons are the game's own textures. `src/render/game_textures.cpp` follows a `UTexture2D` to its D3D11 shader resource view on the render thread, which owns it. This is the one exception to the rule that render code never touches game objects.

Pieces of the vanilla HUD are hidden per widget (`src/game/vanilla_hud.cpp`) and chosen in the overlay's **HUD** tab. Choices persist in `atlas-fixes.ini`.

To iterate on the design without the game, render it over a screenshot:

```
build\Release\hud_preview.exe screenshot.png out.png [normal|danger]
```

The icons are Lucide (ISC), embedded in the DLL. Text uses Windows' Segoe UI Semibold.

## Inventory screen (preview)

`src/render/inventory_screen.cpp` is our own inventory screen; it doesn't follow the game's layout. It's off by default: switch it on in the overlay's **Inventory** tab. It shows while the game's inventory (a page of the hub) is open on your own items, and the whole game page is hidden meanwhile (the hub's tabs stay). At a crafting station it becomes the station screen, at a storage box the storage screen, and on one of your ships the ship's page (all below); with a creature open, the game's screen shows as usual. F8 brings back the game's screen, as it does for the HUD.

One centred panel:
- **Header:** Items / Character / Crafting tabs, item count and a weight bar, amber near capacity and red when over. Closing the inventory goes back to ours.
- **Left, worn:** head, body, hands, legs, feet and shield, each with the item's name. Drop an item from the grid on its slot to wear it.
- **Middle, items:** a grid with filters (weapons, armour, use, resources, structures), search and sorting (newest, name, type, weight). Each slot shows the icon, stack count, hotbar key, durability bar, spoil bar and quality edge.
- **Right, details:** the item under the cursor, or the selected one: large icon, type, weight, durability, spoil time and description, with buttons for what you can do with it (use, wear, split, hotbar, repair, drop).
- **Repair** (damaged items, in the details and the right-click menu): the details list what a full repair takes against what you have. The entry is greyed out with the reason when it can't be done: not enough resources, worn (the game only repairs carried items), or only at a crafting station. Repairs go through `AShooterPlayerController::ServerRepairItem` and wait in the craft queue.
- **Bottom, hotbar:** the ten slots. Drop an item on one to put it there.

**Tab bar:** the game's row of tabs at the top of its menu screens (Inventory, Skills, Company, Tame Groups, Discoveries, Tutorials, Atlas) is replaced by ours, on every tab: icons, the active tab highlighted, unspent skill points on Skills (`AShooterPlayerState::FreeEngramPoints`), and a close button. Clicks go to the hub's own handler, `UUI_Hub::ClickedButton`, with the game's (hidden) button. The hub counts as open while its `FullScreenWidget` is alive and `bIsClosing` is clear. The game's bar is found without hard-coded paths: from each of its buttons, the highest ancestor that doesn't also hold the page area (`SubMenuSwitcher`) is collapsed. Switch: `hub:enabled` (default on; also in the settings panel's Inventory tab, and off with F8).

**Crafting tab** (recipes are the engrams you've learned; read only while the tab is showing, and only what changed: what each recipe is when you learn one, what you can make when the inventory's contents change, plus a full refresh every 5 s):
- **Recipes:** a grid with filters (All, Can make, Weapons, Armour, Use, Structures, Other), search, and sorting (makeable first, name, type). A green number is how many your resources make (the game's `GetMaximumAdditionalCrafting`); an anvil marks recipes made at a crafting station (`CanCraftInInventory`); a gold badge counts queued ones. Double-click crafts one; right-click offers 1, 5 or all.
- **Details:** what it makes, the craft time, each ingredient with what you have against what it needs (red when short; inventory items of the type or, unless the recipe wants that exact type, of its subtypes), and Craft / Craft 5 / Craft all.
- **Queue:** what's being crafted, with progress and time left on the first, and **Cancel all**.
- Crafting goes through `AShooterPlayerController::ServerCraftItem`, once per item; cancelling through `ServerInventoryClearCraftQueue_Implementation`.

**Character tab** (a gold dot on it while you have points to spend):
- **Left:** your level in a ring of XP progress, XP to the next level, points to spend, and your condition: vitamins A to D (flagged when low or high) and temperature.
- **Right:** the stats the game's own character panel offers a level-up for (it has a stat widget for them; the status component's `CanLevelUpValue` flag alone allows more), each with its value, points spent, what the next point adds, and a **+** button while you have points. The gain is computed the way `UPrimalCharacterStatusComponent::ServerApplyLevelUp` does it: the per-level amount (a fraction of the base for percent stats) times the game's `PerLevelStatsMultiplier_Player`. A point goes in through `AShooterPlayerController::ServerRequestLevelUp_Implementation` (its RPC thunk is inlined in this build).

Mouse: double-click does the item's main action (wear, take off, use, place). Right-click opens the rest. Drag something worn onto the grid to take it off. Keys 1 to 0 over an item put it on that hotbar slot, or take it off if it's already there.

**Crafting stations** (campfire, smithy...: any `APrimalStructureItemContainer` that burns fuel or has recipes of its own; player shops and stations with a separate fuel slot keep the game's screen):
- **Recipes** (left tab): the station's recipes you've learned (`AShooterPlayerState::HasEngram`, as the game's list decides it), what it makes by itself (`bAutoCraftBlueprint`), and blueprints put inside. The number is how many you can make with what's inside and what you carry. Double-click one to start: what the station makes by itself gets all the ingredients you carry, anything else is one more in the queue.
- **The recipe:** what it needs, how much is inside and on you, and buttons for 1, 5, 10 or all that act right away. Making first moves what's missing from your inventory into the station, then queues it there. For what the station makes by itself, it only puts the ingredients in.
- **Inventory** (left tab): what you carry that's fuel, an ingredient or a product here (`state::StationRole`), and blueprints where they'd be recipes. Click a stack or drag it to the right to put it in, right-click for half or one.
- **Header:** its name and how many of its slots are used. What you carry and weigh is at the bottom of the Inventory tab.
- **The station** (right): fire and fuel time, light/put out (`ServerMultiUse` with entry 0x258; with no fuel inside, Light puts some in first), add fuel (wood first, thatch last), what's inside as fuel, ingredients, products and other (click or drag to take), Take products, Take all (everything inside, products first, except the recipes a station comes with), and its queue. A campfire makes everything by itself, each recipe at the same time, so there it's a list of what's in progress.

**Storage** (a box, or any other `APrimalStructureItemContainer` that neither burns fuel nor makes anything):
- **You** on the left, **the box** on the right, each a grid. Filters, search and sorting work on both. Double-click a stack or drag it across to move it; right-click for half or one.
- **The middle** shows the item picked or pointed at, how many are on each side, and buttons for the stack, one, half, another amount, or every stack of it.
- **Put away** moves every carried kind the box already holds some of (marked gold), and shows what that does to your weight. **Put all in** and **Take all** follow the filter and search; Take all stands out when there's nothing to put away. What's on your hotbar always stays with you.
- Items the box won't take now are dimmed: that's the game's own answer (`UPrimalInventoryComponent::RemoteInventoryAllowAddItems`), asked again when either side changes.
- **Shops** (the Shipyardsman, the Crew Recruiter; `bUseViewerInventoryForCraftingResources`): only the recipes, paid straight from your inventory. Their recipes, like a shipyard's, are blueprints the inventory comes with (`bForceInventoryBlueprints`), which is what tells them from a chest with blueprints in it.
- Moves use the station's transfer calls, at most 24 stacks a tick.

**Ship** (`src/game/ship.cpp`; the inventory of an `APrimalRaft`):
- **Header:** its name, whether it's anchored, its quality, and its level and XP. When the game offers the next level for gold, a button buys it (`ServerPurchaseShipNextLevel`).
- **Cargo, crew, planks and sails:** how many of how many, and what's free, too much or damaged. Cargo and crew are the numbers the game's page shows.
- **Repair all** starts repairing every damaged part there are materials for: planks, sails (frame and canvas) and everything built on the ship. Each part goes through the game's own Repair entry (`TryMultiUse` with 0xCA, or 0x2313 for a sail's canvas) and costs the same; the mod only asks for the materials first, because the game's handler doesn't. Before calling it checks by name that the entry is the part's `TryMultiUse`, and it stops at the first part that isn't being repaired afterwards: a wrong vtable entry once ran `PlayDying` on the planks and sank the ship. As in the game, the materials come from your inventory, and from the ship's resource box too while you hold a repair hammer, and a part that was just hit has to wait. Pointing at it lists what it takes. It works on parts out of reach, so only where the game itself runs the world, not on someone else's server.
- **Open cargo:** a ship has no storage of its own, only the chests on it. With one, the button opens it; with more, it lists them. The game decides which are close enough (`RemoteInventoryAllowViewing`).
- **Upgrades:** the ones the game's page offers, with its names, values and icons, what the next point adds (as `ServerApplyLevelUp` computes it for a ship), and a **+** while there are points to spend.

Actions run on the game thread through the calls the game's own screen makes (`src/game/inventory.cpp`): `UPrimalItem::LocalUse`, `ServerEquipPawnItem`, `ServerRemovePawnItem`, `ServerSplitItemStack`, `ServerAddItemToSlot` and `ServerRemoveItemFromSlot`. Clicks over our panel are ours, and the rest (the hub's tabs) go to the game. Keys go to the game unless you're typing in the search box or pressing 1 to 0 over an item.

The game's page is hidden through its root canvas (`Inventory/CanvasPanel_0` in the HUD tab), only while ours is up. The page widget itself stays, so it keeps keyboard focus and its keys still close it.

Preview it offline: `build\Release\hud_preview.exe bg.png out.png inventory [mouse x] [mouse y]` (also `station`, `station-bag`, `station-out`, `station-smithy`, `station-smithy-bag`, `station-shop`, `storage`, `storage-full`, `storage-empty`). For the storage screens, `ATLAS_ICONS` can name a folder of the game's item icons as PNGs.

## Skills screen

Our own skills screen, in place of the game's page while it's open: every skill on one star chart (`src/render/skills_screen.cpp`, its layout in `src/render/skill_chart.cpp` and `skill_tree.cpp`, reading and learning in `src/game/skills.cpp`). Switch it off under Insert > Inventory > "Our skills screen".

- **Chart:** Survivalism is a circle in the middle, where each skill that opens a discipline faces that discipline's branch; branches grow outwards from what's needed first. The wheel zooms, dragging moves, hovering names a skill, and clicking a discipline's label zooms to it.
- **Stars:** all ranks of a skill (Basic, Improved, Advanced, Tier 2...), the ring split into one part per rank. Teal is learned, gold can be learned now; skills still out of reach are only dots. Their icons and all names appear as you zoom in.
- **Search:** lights up what it finds, by skill name or by an item it unlocks.
- **Selected skill:** a panel with what it does, what it unlocks, and buttons for its other ranks. **Learn** learns it together with everything it still needs, including the skill that opens its discipline ("Learn 3 skills"); the way there lights up gold in the chart.
- **How it learns:** through `AShooterPlayerState::ServerRequestApplyEngramPoints`, the request the game's own page sends, one skill at a time in order. The game checks points and requirements again itself. What can be learned comes from `UPrimalEngramEntry::MeetsEngramRequirements`, costs from `GetRequiredEngramPoints`.

Preview it offline: `build\Release\hud_preview.exe bg.png out.png "skills:<skill name>"` or `"skills?<search>"`. It shows a small made-up tree unless `ATLAS_SKILLS` names a file with real data (format in `tools/hud_preview/skills_sample.cpp`).

## Atlas screen

Our own world map, in place of the game's page on the hub's Atlas tab (`src/render/atlas_screen.cpp`, the game side in `src/game/atlas.cpp`). Switch it off under Insert > Inventory > "Our atlas".

- **Sea chart:** the wheel zooms from the whole world down to one island, dragging moves, and the small map at the top right jumps. The pictures are the game's own (`ServerGrid/*.jpg`), read on a thread of their own at the size needed (`src/render/map_tiles.cpp`); regions, discovery zones and trade winds come from `ServerGrid.json` (`src/game/world_map.cpp`). Where you haven't been is dimmed.
- **On it:** you, your ships and beds, your markers, treasure from the maps you carry, places to discover (a name once you've found something there, "Not discovered" before) and trade winds. Buttons on the left switch each on or off.
- **Course:** click anything for where it is, how far and the heading, and **Set course** to draw the way there. It follows a ship that moves, and lasts until cleared or the game is closed.
- **Markers:** right-click the map for a new one; click one to remove it. They're the game's own markers (`UPrimalLocalProfile::AddMapMarker`).
- **Logbook** (a button at the bottom): everything you have, nearest first, with distance and direction. Click one to go there.
- **Search:** your things, places you've discovered, and regions ("C8").
- If your region isn't on the world map, or `ServerGrid.json` can't be read, the game's page stays. The same goes for respawning and fast travel.

Preview it offline: `build\Release\hud_preview.exe bg.png out.png atlas` with any of `-logbook`, `-course`, `-marker`, `-crowd`, `-world`, `-far`, `-near`, and `?<search>` at the end. It needs the installed game's map; `ATLAS_GAME` names its `ShooterGame` folder.

## Options screen

Our own options screen, over the game's options menu, from the title screen and in game (`src/render/options_screen.cpp`, the game side in `src/game/options.cpp`). F8 shows the game's own menu; switch ours off for good in its "atlas-fixes" category or under Insert > Inventory.

- Everything in the game's menu, in ten categories with an explanation each, and one search over all of it and the keys. `src/game/option_list.cpp` lists them: the menu's field, our name for it, its range and the game's default. Options the game words as "hide" or "disable" are shown the other way round (`Store::Inverted`).
- What differs from the default has a gold arrow that puts it back; "Put N back" does a whole category.
- Changes go into the game's own widgets, and 0.4 s after the last one the menu's "Apply" button is pressed, which applies and saves them. After a new resolution or window mode it asks whether to keep it, and goes back by itself after 15 s.
- **Keys:** click one, then press the new key, mouse button or wheel. The game takes the key from whatever had it in the same situation (sailing, submarine, everything else); the screen says from what. "Put all keys back" is the game's own reset: it deletes `Input.ini`.
- **Gamepad:** shows what the buttons do; the game can't change them.
- **atlas-fixes:** the mod's own settings, the same as under Insert.

Left out, because the game's menu shows them but ignores them: effects quality, water quality, high quality materials and sub surface scattering. The VR buttons are too.

Preview it offline: `build\Release\hud_preview.exe bg.png out.png options` with any of `-plain`, `-picture`, `-note`, `-waiting`, `-sailing`, then `#<category>` or `?<search>` at the end.

## Start screen

Our own single player menu, over the game's (`src/render/start_screen.cpp`, the game side in `src/game/host.cpp`). F8 shows the game's own menu; switch ours off for good under Insert > Inventory > "Our start screen".

- **The page:** the worlds, when and in which region the chosen one was last saved, and **Continue**, on the sea chart of that region. Only the region is known before loading, not where in it.
- **Rules:** everything the game's menu can set, sorted, with plain names and explanations (`src/game/rules.cpp`, a table to edit by hand). A mark on each slider shows the default, a click on the number lets you type one beyond the slider, and what differs from the default is gold, counted and can be put back.
- **Mods:** switch them on and off, and drag the ones that are on into order of priority.
- **Backups:** see [Save backups](#save-backups).
- **Host for friends:** name, password and number of players.
- **Delete save** asks first.

Everything goes through the game's own menu, which stays open underneath: its fields are filled in and its buttons pressed, so it saves the settings as always.

Preview it offline: `build\Release\hud_preview.exe bg.png out.png start` with any of `-rules`, `-changed`, `-mods`, `-backups`, `-host`, `-delete`, `-blackwood`, `-new`, `-many`, `-plain`, `-updating`, `-failed`, then `#<category>` or `?<search>` at the end.

## Roadmap

1. **Pipeline (current milestone).** The DLL loads, the PDB resolves, the game-thread snapshot and the DX11 ImGui overlay work, and it shows live player stats.
2. **RmlUi** (HTML/CSS-style UI) with a D3D11 render backend and hot reload. ImGui stays on as the developer inspector.
3. Replace vanilla screens one at a time: hide each UMG widget, draw ours, and route actions through game functions on the game thread.

## Crashes

- **Exit to main menu.** The game could stop with `Assertion failed: IsInRHIThread()`: while it saves the world it switches off its check for which thread is which, and the loading screen drew a frame meanwhile. Nothing of the interface is drawn during a save now, and the render thread waits should a frame get through (`src/game/save_guard.cpp`).
- **Crash record.** Fatal errors, crashes and forced exits go to `atlas-fixes.log` with their call stacks (`src/core/crash_log.cpp`). The log starts over with the game, so copy it before playing on.

## Gameplay

These are set in the overlay's **Gameplay** tab, and all of them are on by default.

- **Wild creatures at typical strength.** There are no random levels: each species spawns at the average of what the game would roll, the same everywhere.
- **Free camera outside combat mode.** In third person, out of combat mode (with or without a weapon), the character turns to face where it walks instead of where the camera looks, so the camera orbits freely around it, also while walking. Movement stays relative to the camera: S walks toward the camera, facing it, never backwards. Swinging a weapon or fists turns the character quickly to the camera, so hits land on the crosshair. In combat mode (the game's own `IsInCombat`), first person, riding, seated or on a ladder, the game behaves as usual (`src/game/free_camera.cpp`).
- **The camera sways with the ship.** Aboard a ship, on foot or at the wheel, the camera takes on part of its pitch and roll; the plain game keeps it level. The line of sight takes 50% (a slider, 0 turns it off) and the horizon tilts by four fifths of that, so 40%. It's added to the finished camera, so the hands, the weapon and the aim go with it. Less of it when zoomed in, none for a camera far behind the ship, and none at a cannon, which is laid by where you look (`src/game/ship_sway.cpp`).
- **Climb the rigging.** The nets of a small mast, such as the ramshackle sloop's, can be climbed from the deck to the crow's nest and back down. Look at the net from the rail and press Use; forward and back climb, left and right move across, jump lets go. From the crow's nest, look down over the side and press Use.
- **Nobody gets left behind.** Sailors you have follow you are your party until you tell them to stay or give them a post (also after you die or restart the game). One who is more than 40 m behind for a few seconds, or stuck, turns up behind you, out of view; when you go aboard your ship they're put on deck; and when the game makes them stop following, they follow again. *Everyone to Me* on the game's whistle wheel, or said to the crew, brings them all at once (`src/game/party.cpp`). Only in a world your own game runs.
- **Companions don't die.** A sailor of your party who would die is knocked out instead: they lie there for 8 seconds, wake up on your ship with a quarter of their health, rest for 5 minutes, and are with you again once you're back near them or call them. Without a ship they come round where you are. Those at a post (sails, wheel, guns) die as ever (`src/game/knockout.cpp`, `party.cpp`).
- **The crew works off a list.** "Get everything for a grappling hook" or "I need more wood and more metal": sailors work out what's missing (counting your bag and the containers nearby), go out trip after trip, several of them side by side, make the parts that are made by hand, and tell you when it's done or what can't be had there (`Plan` in `src/game/crew.cpp`).
- **Stuck sailors get past it.** A follower who walks into a rock or a thin plant and gets nowhere goes round it if there's a way, else is put a few metres on, past it; if that doesn't help either, they're brought to you (`Unstick` in `src/game/crew.cpp`).
- **Armour says what it does.** Armour, cold and heat protection, fortitude and other bonuses are listed under "When worn", for items and recipes.
- **Overeating shows.** "Overeaten" and "Drank too much" appear on the HUD and the character screen, and the bigger meals no longer fill you past full.
- **Better understood.** The speech service is told the names of your crew, things and stations, quiet microphones are turned up, and the end of what you say isn't cut off.
- **The crew climbs after you.** When you climb a wall with climbing picks, sailors who follow you walk to where you began and climb it too, one behind the other, then step aside at the top and follow you again. Only players can use the picks, so the mod records your climb (path, facing, and the third-person montages your picks play) and has each sailor repeat it, a move behind whoever is ahead (`src/game/climb.cpp`, `climb_track.h`). Not aboard ships, and only in a world your own game runs.
- **Ship menus only at bow and stern.** In the plain game every plank, deck and wall of a ship has a prompt, for the ship's menu. On your own ship they're quiet now, and there are two places instead: look out over the stern, where the anchor hangs, to drop or raise it, and over the bow for the ship's page. What has a use of its own (wheel, sails, chests, cannons, doors, ladders, gunports...) keeps it. With a repair hammer in hand every part has its menu again, to repair or demolish it or rename the ship, and so does anything placed in the last half minute, to take it back. Ships that aren't yours or are in a dock stay as they were. The places are the ends of the hull's mesh, so they fit every size of ship (`src/game/ship_spots.cpp`).
- **The Tiny Shipyard builds the ramshackle sloop**, beside the raft and the dinghy, for the materials the Shipyardsman in a Freeport asks for. The recipe joins the shipyard's own the first time you open it, also in shipyards placed earlier (`src/game/shipyards.cpp`). Only in a world your own game runs.
- **Filling meals.** Everything you eat gives six times the food and vitamins (a slider, 1 is the game's own): a cooked steak fills 48 instead of 8. The extra vitamins stop at the balance point, so a big meal doesn't give too much of one. While `UPrimalItem::Use` runs, the mod raises what it passes to `UPrimalCharacterStatusComponent::AddStatusValueModifier`, amount and speed alike, so it takes no longer (`src/game/meals.cpp`). Only for you, not for beasts and crew.
- **Cheaper building.** Walls, ceilings, floors, roofs, pillars, doors, gates, stairs, fence supports, static ladders and cliff platforms take 30% of the game's materials (a switch and a slider), in thatch, wood and stone and also in building mods. They're picked by the item's class name (`IsBuildingPiece` in `src/game/costs.cpp`).
- **Harvest with a weapon in hand.** "Use" on berries, fibre, thatch and the like works whatever you hold. The game requires the held weapon to allow it (fists do, swords and tools don't), so while it checks, the mod grants that to the held weapon, then takes it back (`src/game/weapon_harvest.cpp`).
- **Repair anywhere.** Damaged tools, weapons and armour you carry can be repaired on the spot, also those the game wants a smithy or another station for. Materials and time stay the same, and armour still has to come off first. The game asks `UPrimalItem::CanRepair` whether the item's inventory will do; for your own inventory the mod has it skip that question (`src/game/field_repair.cpp`). Only in a world your own game runs.
- **"Put the sail into the wind."** The crew turns all manned sails to the angle that catches the most wind, worked out the way the game does it, and keeps them trimmed as the ship turns or the wind shifts, until you turn them yourself or have them set straight. They also say how much wind that catches, and which way to turn the ship for more (`TrimSails` in `src/game/crew.cpp`).
- **Sailors get out of the water.** A sailor swimming up to a jetty leaps out of the water, but the game's leap has no speed sideways, so they went up and down on the spot for ever. Now they're carried on in the direction they want to go, whatever for, while in the air; after three leaps that didn't do it they're put on what's ahead of them, or beside you if they follow you (`Ashore` in `src/game/crew.cpp`).
- **The whole condition on the character screen.** Food, water, torpor and oxygen with the vitamins, how wet you are and whether you're sheltered, what all you wear adds up to, and under Effects what each buff does: the game's description and its numbers.
- **Hotbar keys work at once.** Weapons, tools and building pieces are used as you press the key. The game waits until you let go, and ignores the press if you held it for more than 0.3 seconds. In your own world something just put on the hotbar can be used right away. Elsewhere, or with "No wait on the hotbar" off, it has to wait as in the game: the slot shows the seconds, and a weapon or tool whose key you pressed meanwhile is taken in hand when the time is up. Where you can give orders aboard your ship, holding a number still picks a group (`src/game/hotkeys.cpp`).
- **Gentler knockback.** A hit shoves instead of throwing. In the plain game any push with a little upwards in it takes the target off the ground, where nothing slows them, so they fly. Now whoever stands stays on their feet, and only part of the push is left: 15% for you, 30% for beasts, foes and crew (two sliders; 100% is the game's own). It works on `PendingImpulseToApply` after `APrimalCharacter::ApplyDamageMomentum`, and the log notes the game's push (`src/game/knockback.cpp`).
