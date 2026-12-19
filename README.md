# atlas-fixes

A single-player overhaul for ATLAS with a modern UI, balancing and gameplay fixes, and AI companions.

## Get started

1. Download the zip from [Releases](https://github.com/epic-64/atlas-fixes/releases) (none yet; until then, [build it yourself](CONTRIBUTING.md#build)).
2. Copy `version.dll` into the game's `ShooterGame/Binaries/Win64` folder, next to `AtlasGame.exe`.
3. Start the game without BattlEye, which may block the mod. Don't use it on online servers.

In the game, **Insert** opens the mod's settings and **F8** switches all UI changes off and on. To talk to your crew, [add your API keys](docs/crew.md#talking-to-them). The new inventory screen is off at first: turn it on under Insert > Inventory.

To uninstall, delete `version.dll` from that folder.

## More

- **Playing:** [Gameplay](docs/gameplay.md), [Crew](docs/crew.md)
- **Screens:** [HUD](docs/hud.md), [Inventory, crafting, storage and ship](docs/inventory.md), [Skills](docs/skills.md), [Atlas](docs/atlas.md), [Options](docs/options.md), [Start screen](docs/start-screen.md)
- **Safety:** [Save backups](docs/save-backups.md), [Crashes](docs/crashes.md)
- **Development:** [Contributing](CONTRIBUTING.md)

## License

[MIT](LICENSE). The libraries it uses have their own licences, included in the release zip.
