# Inventory, crafting, storage and ship screens

`src/render/inventory_screen.cpp` is our own inventory screen; it doesn't follow the game's layout. It's off by default: switch it on in the overlay's **Inventory** tab. It shows while the game's inventory (a page of the hub) is open on your own items, and the whole game page is hidden meanwhile (the hub's tabs stay). At a crafting station it becomes the station screen, at a storage box the storage screen, and on one of your ships the ship's page (all below); with a creature open, the game's screen shows as usual. F8 brings back the game's screen, as it does for the HUD.

## Items

One centred panel:
- **Header:** Items / Character / Crafting tabs, item count and a weight bar, amber near capacity and red when over. Closing the inventory goes back to ours.
- **Left, worn:** head, body, hands, legs, feet and shield, each with the item's name. Drop an item from the grid on its slot to wear it.
- **Middle, items:** a grid with filters (weapons, armour, use, resources, structures), search and sorting (newest, name, type, weight). Each slot shows the icon, stack count, hotbar key, durability bar, spoil bar and quality edge.
- **Right, details:** the item under the cursor, or the selected one: large icon, type, weight, durability, spoil time and description, with buttons for what you can do with it (use, wear, split, hotbar, repair, drop).
- **Repair** (damaged items, in the details and the right-click menu): the details list what a full repair takes against what you have. The entry is greyed out with the reason when it can't be done: not enough resources, worn (the game only repairs carried items), or only at a crafting station. Repairs go through `AShooterPlayerController::ServerRepairItem` and wait in the craft queue.
- **Bottom, hotbar:** the ten slots. Drop an item on one to put it there.

## Tab bar

**Tab bar:** the game's row of tabs at the top of its menu screens (Inventory, Skills, Company, Tame Groups, Discoveries, Tutorials, Atlas) is replaced by ours, on every tab: icons, the active tab highlighted, unspent skill points on Skills (`AShooterPlayerState::FreeEngramPoints`), and a close button. Clicks go to the hub's own handler, `UUI_Hub::ClickedButton`, with the game's (hidden) button. The hub counts as open while its `FullScreenWidget` is alive and `bIsClosing` is clear. The game's bar is found without hard-coded paths: from each of its buttons, the highest ancestor that doesn't also hold the page area (`SubMenuSwitcher`) is collapsed. Switch: `hub:enabled` (default on; also in the settings panel's Inventory tab, and off with F8).

## Crafting tab

**Crafting tab** (recipes are the engrams you've learned; read only while the tab is showing, and only what changed: what each recipe is when you learn one, what you can make when the inventory's contents change, plus a full refresh every 5 s):
- **Recipes:** a grid with filters (All, Can make, Weapons, Armour, Use, Structures, Other), search, and sorting (makeable first, name, type). A green number is how many your resources make (the game's `GetMaximumAdditionalCrafting`); an anvil marks recipes made at a crafting station (`CanCraftInInventory`); a gold badge counts queued ones. Double-click crafts one; right-click offers 1, 5 or all.
- **Details:** what it makes, the craft time, each ingredient with what you have against what it needs (red when short; inventory items of the type or, unless the recipe wants that exact type, of its subtypes), and Craft / Craft 5 / Craft all.
- **Queue:** what's being crafted, with progress and time left on the first, and **Cancel all**.
- Crafting goes through `AShooterPlayerController::ServerCraftItem`, once per item; cancelling through `ServerInventoryClearCraftQueue_Implementation`.

## Character tab

**Character tab** (a gold dot on it while you have points to spend):
- **Left:** your level in a ring of XP progress, XP to the next level, points to spend, and your condition: vitamins A to D (flagged when low or high) and temperature.
- **Right:** the stats the game's own character panel offers a level-up for (it has a stat widget for them; the status component's `CanLevelUpValue` flag alone allows more), each with its value, points spent, what the next point adds, and a **+** button while you have points. The gain is computed the way `UPrimalCharacterStatusComponent::ServerApplyLevelUp` does it: the per-level amount (a fraction of the base for percent stats) times the game's `PerLevelStatsMultiplier_Player`. A point goes in through `AShooterPlayerController::ServerRequestLevelUp_Implementation` (its RPC thunk is inlined in this build).

## Mouse and keys

Mouse: double-click does the item's main action (wear, take off, use, place). Right-click opens the rest. Drag something worn onto the grid to take it off. Keys 1 to 0 over an item put it on that hotbar slot, or take it off if it's already there.

## Crafting stations

**Crafting stations** (campfire, smithy...: any `APrimalStructureItemContainer` that burns fuel or has recipes of its own; player shops and stations with a separate fuel slot keep the game's screen):
- **Recipes** (left tab): the station's recipes you've learned (`AShooterPlayerState::HasEngram`, as the game's list decides it), what it makes by itself (`bAutoCraftBlueprint`), and blueprints put inside. The number is how many you can make with what's inside and what you carry. Double-click one to start: what the station makes by itself gets all the ingredients you carry, anything else is one more in the queue.
- **The recipe:** what it needs, how much is inside and on you, and buttons for 1, 5, 10 or all that act right away. Making first moves what's missing from your inventory into the station, then queues it there. For what the station makes by itself, it only puts the ingredients in.
- **Inventory** (left tab): what you carry that's fuel, an ingredient or a product here (`state::StationRole`), and blueprints where they'd be recipes. Click a stack or drag it to the right to put it in, right-click for half or one.
- **Header:** its name and how many of its slots are used. What you carry and weigh is at the bottom of the Inventory tab.
- **The station** (right): fire and fuel time, light/put out (`ServerMultiUse` with entry 0x258; with no fuel inside, Light puts some in first), add fuel (wood first, thatch last), what's inside as fuel, ingredients, products and other (click or drag to take), Take products, Take all (everything inside, products first, except the recipes a station comes with), and its queue. A campfire makes everything by itself, each recipe at the same time, so there it's a list of what's in progress.

## Storage

**Storage** (a box, or any other `APrimalStructureItemContainer` that neither burns fuel nor makes anything):
- **You** on the left, **the box** on the right, each a grid. Filters, search and sorting work on both. Double-click a stack or drag it across to move it; right-click for half or one.
- **The middle** shows the item picked or pointed at, how many are on each side, and buttons for the stack, one, half, another amount, or every stack of it.
- **Put away** moves every carried kind the box already holds some of (marked gold), and shows what that does to your weight. **Put all in** and **Take all** follow the filter and search; Take all stands out when there's nothing to put away. What's on your hotbar always stays with you.
- Items the box won't take now are dimmed: that's the game's own answer (`UPrimalInventoryComponent::RemoteInventoryAllowAddItems`), asked again when either side changes.
- **Shops** (the Shipyardsman, the Crew Recruiter; `bUseViewerInventoryForCraftingResources`): only the recipes, paid straight from your inventory. Their recipes, like a shipyard's, are blueprints the inventory comes with (`bForceInventoryBlueprints`), which is what tells them from a chest with blueprints in it.
- Moves use the station's transfer calls, at most 24 stacks a tick.

## Ship

**Ship** (`src/game/ship.cpp`; the inventory of an `APrimalRaft`):
- **Header:** its name, whether it's anchored, its quality, and its level and XP. When the game offers the next level for gold, a button buys it (`ServerPurchaseShipNextLevel`).
- **Cargo, crew, planks and sails:** how many of how many, and what's free, too much or damaged. Cargo and crew are the numbers the game's page shows.
- **Repair all** starts repairing every damaged part there are materials for: planks, sails (frame and canvas) and everything built on the ship. Each part goes through the game's own Repair entry (`TryMultiUse` with 0xCA, or 0x2313 for a sail's canvas) and costs the same; the mod only asks for the materials first, because the game's handler doesn't. Before calling it checks by name that the entry is the part's `TryMultiUse`, and it stops at the first part that isn't being repaired afterwards: a wrong vtable entry once ran `PlayDying` on the planks and sank the ship. As in the game, the materials come from your inventory, and from the ship's resource box too while you hold a repair hammer, and a part that was just hit has to wait. Pointing at it lists what it takes. It works on parts out of reach, so only where the game itself runs the world, not on someone else's server.
- **Open cargo:** a ship has no storage of its own, only the chests on it. With one, the button opens it; with more, it lists them. The game decides which are close enough (`RemoteInventoryAllowViewing`).
- **Upgrades:** the ones the game's page offers, with its names, values and icons, what the next point adds (as `ServerApplyLevelUp` computes it for a ship), and a **+** while there are points to spend.
