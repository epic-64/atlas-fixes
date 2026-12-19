# Start screen

Our own single player menu, over the game's (`src/render/start_screen.cpp`, the game side in `src/game/host.cpp`). F8 shows the game's own menu; switch ours off for good under Insert > Inventory > "Our start screen".

- **The page:** the worlds, when and in which region the chosen one was last saved, and **Continue**, on the sea chart of that region. Only the region is known before loading, not where in it.
- **Rules:** everything the game's menu can set, sorted, with plain names and explanations (`src/game/rules.cpp`, a table to edit by hand). A mark on each slider shows the default, a click on the number lets you type one beyond the slider, and what differs from the default is gold, counted and can be put back.
- **Mods:** switch them on and off, and drag the ones that are on into order of priority.
- **Backups:** see [Save backups](save-backups.md).
- **Host for friends:** name, password and number of players.
- **Delete save** asks first.

Everything goes through the game's own menu, which stays open underneath: its fields are filled in and its buttons pressed, so it saves the settings as always.
