# Save backups

Each time the game starts, before it opens a save, `src/core/save_backup.cpp` copies the single player saves (every `*SavedAtlasLocal` folder, and `LocalProfiles` with the uncovered map) to `ShooterGame/Saved/atlas-fixes-backups/<date and time>`. It keeps the 10 newest; `saves:keepBackups` in `atlas-fixes.ini` changes that, and 0 turns it off. If nothing changed since the newest one, it makes no new one. A copy is compared with the saves before it gets its name, and old ones go only after that. Lock a backup on the start screen (or rename its folder) and it's never deleted by itself.

**Backups** on the start screen lists those of the chosen world, backs up at any time (that one is locked), and restores, locks and deletes them. Restoring first backs up what's there now, copies the backup next to the saves and checks it, then swaps the world's folder by renaming; if the last step fails or the game dies in between, the old folder is put back. It replaces that world only, and leaves `LocalProfiles` (the uncovered map) alone. It all runs on the game thread in the menu, so no world can load meanwhile.

By hand: quit the game, then replace the world's folder in `ShooterGame/Saved` with the one inside the backup. The game's own backups are no help there: it keeps one per file (`*_AntiCorruptionBackup.bak`, `.profilebak`, `.tribebak`), made when it loads.
