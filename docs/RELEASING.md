# Releasing the app

> **Nothing has been released yet.** The app below has not run on a PS5. It has to, before anyone else is given it.

Two different things come out of a build, and only one may be shared:

| | What it is | Share it? |
|---|---|---|
| PPSA98637, PPSA98640 | The game, or Retro Rewind, built whole from your disc | **Never.** They are the game. |
| `game.elf` | The game's code on its own, from your disc | **Never.** |
| **PPSA98639** | The app without the game | Yes |

## Before a release
1. The app and a `game.elf` built with it have raced on a PS5, and the app says so plainly when `game.elf` is missing.
2. Raise `contentVersion` in `apps/ps5mkwii/sce_sys/param.json`, and commit it. Consoles compare it to see that there is an update.
3. If anything under WiiCompiled's runtime or `ps5/module/` changed, players must build `game.elf` again. Say so first in the notes.

## Make it
```bash
PS5MKWII_GAME_DIR=disc/RMCE01 scripts/dock.sh scripts/release_app.sh
```
It builds the app without its tracing, compares every file of it with the disc, stops if it finds anything, and leaves `build/release/PPSA98639.zip` and its SHA-256.

## Publish it
1. A GitHub release, tagged with the version (`v0.1.0`), with that zip attached. Its text becomes the stores' release notes.
2. [ProsperoStore](https://prosperostore.net/submit/) reads the release and opens a pull request on its catalog. Category: *Console game ports*.
3. [RecompStore](https://recompstore.com/submit) has a form. It asks to confirm that the upload holds no game files and nothing copyrighted.

Both listings must say in their first line that the player needs their own disc and a computer to build `game.elf`.
