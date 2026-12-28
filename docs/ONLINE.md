# Retro Rewind and online play

[Retro Rewind](https://wiki.tockdom.com/wiki/Retro_Rewind), by ZPL and its team, adds every retro track to Mario Kart Wii, 200cc, and online races on
its own servers, Retro-WFC. WiiCompiled supports it as a second program: the mod's code is translated together with the game's. So it is a
second app here, **PS5MKWii: Retro Rewind** (PPSA98640), beside the base game. Online play is in this app only, because Nintendo's servers closed in 2014.

> **Status: built and rehearsed on a computer, offline. Not yet tried on a PS5, and nobody has raced online with it yet.**

This project includes nothing of Retro Rewind. You download it from its makers and build the app yourself, as with the game.

## What you need
Everything in the [README](../README.md), with the base game built up to step 4, and about 6 GB more on your computer and 2.5 GB more on the PS5.

**1. Retro Rewind.** Download it from its makers and unpack it. If you use [Wheel Wizard](https://github.com/TeamWheelWizard/WheelWizard), it already did both. You
need the folder that holds `RetroRewind6`.

**2. The online file.** Retro-WFC's own small signed file for your disc, also translated into the app. Put it in a folder named `wfc/binary` beside
`RetroRewind6`. For the US disc:
```bash
curl -f --create-dirs -o /path/to/retro/wfc/binary/payload.RMCED00.bin "https://rwfc.net/api/wfc/payload?g=RMCED00"
```
For the European disc write `RMCPD00` in both places, and for the Japanese one `RMCJD00`.

## Build it
```bash
PS5MKWII_GAME_DIR=disc/RMCE01 PS5MKWII_RETRO_DIR=/path/to/retro scripts/dock.sh 'PRODUCT=retro scripts/game_translate.sh'
```
```bash
scripts/dock.sh 'PRODUCT=retro scripts/game_native.sh'
```
```bash
scripts/dock.sh 'PRODUCT=retro scripts/game_ps5.sh'
```
```bash
scripts/launch_bundle.sh disc/RMCE01 build/out/apps-retro-rewind build/launch-retro /path/to/retro
```

## Install it
1. Copy the contents of `build/launch-retro/ps5mkwii/` to `/data/ps5mkwii/`. If the base game is there already, leave `game/` out: both apps use the same one.
2. Copy `build/launch-retro/homebrew/PPSA98640/` to `/data/homebrew/PPSA98640/`.

Its save and settings are its own, in `/data/ps5mkwii/retro/`. To stay offline, set `enabled = false` under `[network]` in
`/data/ps5mkwii/retro/WiiCompiled/Config.toml`.

**When Retro Rewind updates,** its online play may ask for the new version. Download it, build again and copy the app and `RetroRewind6` again.

## Before you race online
- **Retro-WFC is not ours.** Its team runs it and sets its rules. Problems with this app belong [here](https://github.com/GrowingBlackBeans/PS5MKWii/issues), not with them.
- **Other players' consoles talk to yours directly,** as on the Wii, so they can see your internet address.
- **The logs name nobody.** The game's own messages can hold players' ids and friend codes, so this app does not write them down at all.
