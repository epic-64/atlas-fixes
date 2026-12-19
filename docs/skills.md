# Skills screen

Our own skills screen, in place of the game's page while it's open: every skill on one star chart (`src/render/skills_screen.cpp`, its layout in `src/render/skill_chart.cpp` and `skill_tree.cpp`, reading and learning in `src/game/skills.cpp`). Switch it off under Insert > Inventory > "Our skills screen".

- **Chart:** Survivalism is a circle in the middle, where each skill that opens a discipline faces that discipline's branch; branches grow outwards from what's needed first. The wheel zooms, dragging moves, hovering names a skill, and clicking a discipline's label zooms to it.
- **Stars:** all ranks of a skill (Basic, Improved, Advanced, Tier 2...), the ring split into one part per rank. Teal is learned, gold can be learned now; skills still out of reach are only dots. Their icons and all names appear as you zoom in.
- **Search:** lights up what it finds, by skill name or by an item it unlocks.
- **Selected skill:** a panel with what it does, what it unlocks, and buttons for its other ranks. **Learn** learns it together with everything it still needs, including the skill that opens its discipline ("Learn 3 skills"); the way there lights up gold in the chart.
- **How it learns:** through `AShooterPlayerState::ServerRequestApplyEngramPoints`, the request the game's own page sends, one skill at a time in order. The game checks points and requirements again itself. What can be learned comes from `UPrimalEngramEntry::MeetsEngramRequirements`, costs from `GetRequiredEngramPoints`.
