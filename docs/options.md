# Options screen

Our own options screen, over the game's options menu, from the title screen and in game (`src/render/options_screen.cpp`, the game side in `src/game/options.cpp`). F8 shows the game's own menu; switch ours off for good in its "atlas-fixes" category or under Insert > Inventory.

- Everything in the game's menu, in ten categories with an explanation each, and one search over all of it and the keys. `src/game/option_list.cpp` lists them: the menu's field, our name for it, its range and the game's default. Options the game words as "hide" or "disable" are shown the other way round (`Store::Inverted`).
- What differs from the default has a gold arrow that puts it back; "Put N back" does a whole category.
- Changes go into the game's own widgets, and 0.4 s after the last one the menu's "Apply" button is pressed, which applies and saves them. After a new resolution or window mode it asks whether to keep it, and goes back by itself after 15 s.
- **Keys:** click one, then press the new key, mouse button or wheel. The game takes the key from whatever had it in the same situation (sailing, submarine, everything else); the screen says from what. "Put all keys back" is the game's own reset: it deletes `Input.ini`.
- **Gamepad:** shows what the buttons do; the game can't change them.
- **atlas-fixes:** the mod's own settings, the same as under Insert.

Left out, because the game's menu shows them but ignores them: effects quality, water quality, high quality materials and sub surface scattering. The VR buttons are too.
