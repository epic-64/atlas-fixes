# HUD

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

**Less clutter in the world.** Looking at a structure shows only its prompts ("[E] Access Inventory"). Its name, slot count, health, quick pickup timer and bare key hints like "[LeftAlt]" are hidden, because the structure's own UI shows them (Text tab, "Hide structure info"). "Company ID" text is always hidden: it's no use in single player. The box that pops up when you look at a ship (weight, level, XP, planks, crew) is hidden too (Text tab, "Hide the ship info box"). The window with what a repair takes only appears on what's down to 75% durability or less (Text tab, "Repair window from durability"); on the wheel, pointing at Repair always shows it. While you place a building piece, its name and the keys for its types and snap points stay. A carcass shows only its prompts ("Drag Body"), not its name or decay timer.

Pieces of the vanilla HUD are hidden per widget (`src/game/vanilla_hud.cpp`) and chosen in the overlay's **HUD** tab. Choices persist in `atlas-fixes.ini`.
