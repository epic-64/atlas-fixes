# Crew

Your sailors are AI companions: talk to them, and they answer and do what you tell them. Only in a world your own game runs.

## Talking to them

Hold **B** and speak, or press **Enter** and write. This needs your own API keys for [Anthropic](https://console.anthropic.com) (what they say and do) and [ElevenLabs](https://elevenlabs.io) (understanding you, and their voices). Both services charge you for use. Put the keys into `%LOCALAPPDATA%\atlas-fixes\keys.txt`; the file is read again by itself:

```
ANTHROPIC_API_KEY=your key
ELEVENLABS_API_KEY=your key
```

What you say is recorded while B is held and sent to ElevenLabs. The text, the names of your crew and what they're doing go to Anthropic, and the answers to ElevenLabs for the voices.

Under Insert > **Crew** you can turn talking off, stop them from speaking up by themselves, and set the language you speak.

## What they do

- **Nobody gets left behind.** Sailors you have follow you are your party until you tell them to stay or give them a post (also after you die or restart the game). One who is more than 40 m behind for a few seconds, or stuck, turns up behind you, out of view; when you go aboard your ship they're put on deck; and when the game makes them stop following, they follow again. *Everyone to Me* on the game's whistle wheel, or said to the crew, brings them all at once (`src/game/party.cpp`). Only in a world your own game runs.
- **Companions don't die.** A sailor of your party who would die is knocked out instead: they lie there for 8 seconds, wake up on your ship with a quarter of their health, rest for 5 minutes, and are with you again once you're back near them or call them. Without a ship they come round where you are. Those at a post (sails, wheel, guns) die as ever (`src/game/knockout.cpp`, `party.cpp`).
- **The crew works off a list.** "Get everything for a grappling hook" or "I need more wood and more metal": sailors work out what's missing (counting your bag and the containers nearby), go out trip after trip, several of them side by side, make the parts that are made by hand, and tell you when it's done or what can't be had there (`Plan` in `src/game/crew.cpp`).
- **Stuck sailors get past it.** A follower who walks into a rock or a thin plant and gets nowhere goes round it if there's a way, else is put a few metres on, past it; if that doesn't help either, they're brought to you (`Unstick` in `src/game/crew.cpp`).
- **Better understood.** The speech service is told the names of your crew, things and stations, quiet microphones are turned up, and the end of what you say isn't cut off.
- **The crew climbs after you.** When you climb a wall with climbing picks, sailors who follow you walk to where you began and climb it too, one behind the other, then step aside at the top and follow you again. Only players can use the picks, so the mod records your climb (path, facing, and the third-person montages your picks play) and has each sailor repeat it, a move behind whoever is ahead (`src/game/climb.cpp`, `climb_track.h`). Not aboard ships, and only in a world your own game runs.
- **"Put the sail into the wind."** The crew turns all manned sails to the angle that catches the most wind, worked out the way the game does it, and keeps them trimmed as the ship turns or the wind shifts, until you turn them yourself or have them set straight. They also say how much wind that catches, and which way to turn the ship for more (`TrimSails` in `src/game/crew.cpp`).
- **Sailors get out of the water.** A sailor swimming up to a jetty leaps out of the water, but the game's leap has no speed sideways, so they went up and down on the spot for ever. Now they're carried on in the direction they want to go, whatever for, while in the air; after three leaps that didn't do it they're put on what's ahead of them, or beside you if they follow you (`Ashore` in `src/game/crew.cpp`).
