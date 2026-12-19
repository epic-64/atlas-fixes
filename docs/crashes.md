# Crashes

- **Exit to main menu.** The game could stop with `Assertion failed: IsInRHIThread()`: while it saves the world it switches off its check for which thread is which, and the loading screen drew a frame meanwhile. Nothing of the interface is drawn during a save now, and the render thread waits should a frame get through (`src/game/save_guard.cpp`).
- **Crash record.** Fatal errors, crashes and forced exits go to `atlas-fixes.log` with their call stacks (`src/core/crash_log.cpp`). The log starts over with the game, so copy it before playing on.
