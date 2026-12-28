<p align="center"><img src="apps/mkwii/sce_sys/icon0.png" width="180" alt="PS5MKWii: a teal go-kart on a sunset road"></p>

<h1 align="center">PS5MKWii</h1>

<p align="center">Mario Kart Wii running natively on a homebrew-enabled PS5, built from your own disc.</p>

PS5MKWii brings [WiiCompiled](https://github.com/patchzyy/wiicompiled) to the PS5. It isn't an emulator: WiiCompiled turns the
game on your disc into C++ code, and this project compiles that code for the PS5 and supplies the graphics, sound, controllers
and files underneath it.

> **There is no game here, and nothing to download and play.** You need your own Mario Kart Wii disc, and you build the app on
> your own computer. Please don't ask for, or share, built copies: they contain the game.

## What works

Tested on a base PS5 with firmware 13.60, using the US disc (RMCE01).

| | Status |
|---|---|
| Single-player races | ✅ about 60 fps, drawn at four times the Wii's resolution for a 4K screen |
| 2-player split-screen | ✅ played on the console, at the Wii's own resolution; 🟡 not yet tried at four times |
| 3 and 4 players | 🟡 works in the desktop test; not yet tried on a PS5 |
| Sound | ✅ |
| DualSense | ✅ buttons and sticks; 🟡 rumble and motion not yet confirmed |
| Menus | ✅ about 60 fps, with short pauses as a screen loads |
| Texture packs made for Dolphin | ✅ one full pack tried: see [how to add one](docs/TEXTURES.md) |
| European (RMCP01) and Japanese (RMCJ01) discs | 🟡 supported by WiiCompiled; not yet tried here |
| Retro Rewind and online play | 🟡 builds, and races offline in the desktop test; not yet tried on a PS5: see [how](docs/ONLINE.md) |

## What you need

- **A jailbroken PS5** with an FTP server, about 3 GB free, and a way to run apps from `/data/homebrew/`, such as ShadowMountPlus.
- **Your own Mario Kart Wii disc**, dumped by you: see [how to dump it](docs/DUMPING.md).
- **A Mac or Linux computer with [Docker](https://www.docker.com/)**, about 8 GB of memory for Docker and at least 20 GB of free disk space.
  Everything is compiled inside a container, so there is nothing else to set up. So far it has been built on an Apple silicon Mac only.
- **[nodtool](https://github.com/encounter/nod)**, to unpack the disc image.

## Build it

**1. Get the code**, with the projects it builds on:

```bash
git clone --recurse-submodules https://github.com/GrowingBlackBeans/PS5MKWii.git
```
```bash
cd PS5MKWii
```

**2. Unpack your disc** into `disc/`, which git ignores. This example uses the US version:

```bash
nodtool extract /path/to/RMCE01.iso disc/RMCE01
```

**3. Build the tools**, once. The first command takes the longest:

```bash
scripts/dock.sh scripts/setup_vulkan.sh
```
```bash
scripts/dock.sh scripts/setup_tint.sh host
```
```bash
scripts/dock.sh scripts/setup_tint.sh ps5
```

**4. Turn your disc into code, and compile it.** The second command builds the game for your computer first, which catches problems early:

```bash
PS5MKWII_GAME_DIR=disc/RMCE01 scripts/dock.sh scripts/game_translate.sh
```
```bash
scripts/dock.sh scripts/game_native.sh
```
```bash
scripts/dock.sh scripts/game_ps5.sh
```

**5. Lay out the files** as they go on the console:

```bash
scripts/launch_bundle.sh disc/RMCE01 build/out/apps-mkwii build/launch
```

`build/launch/` now holds your game: keep it to yourself.

### Recommended: smoother menus

The game pauses briefly the first time it meets a new kind of graphics, and the compiler does better when it knows which parts of the game
are busy. These commands let the game play itself on your computer for about six minutes, learn both, and rebuild with them:

```bash
scripts/dock.sh scripts/setup_radv_host.sh
```
```bash
scripts/dock.sh scripts/synthetic_recompile.sh
```
```bash
scripts/dock.sh scripts/frame_loop_check.sh
```
```bash
PS5MKWII_GAME_DIR=disc/RMCE01 scripts/dock.sh scripts/game_profile.sh
```
```bash
scripts/dock.sh scripts/game_ps5.sh
```

Then repeat step 5.

## Install and play

1. Over FTP, copy the contents of `build/launch/ps5mkwii/` to `/data/ps5mkwii/` (the game's files, about 2.5 GB, needed only once).
2. Copy `build/launch/homebrew/PPSA98637/` to `/data/homebrew/PPSA98637/`: `eboot.bin` first, `sce_sys/param.json` last.
3. Start **PS5MKWii** from the home screen. The first start takes longest, while it prepares the graphics.

To update later, replace only the `PPSA98637` folder. Your save and settings are in `/data/ps5mkwii/WiiCompiled/`.

### Picture and textures

`resolution_multiplier` in `/data/ps5mkwii/WiiCompiled/Config.toml` sets how large the game's picture is drawn. It is `4.0`; lower it to `3.0` or `2.0`
if races slow down. **Installed before this became the default?** Your file still says `1.0`, or `1`: change it to `4.0` for a much sharper picture.

The game can also use high-resolution texture packs made for the Dolphin emulator: see [how to add one](docs/TEXTURES.md).

### Controls

The game sees each pad as a GameCube controller.

| DualSense | GameCube | In a race |
|---|---|---|
| Left stick | Control stick | Steer |
| ✕ | A | Accelerate, confirm |
| ○ | B | Brake, back |
| R2 | R | Hop and drift |
| L2 | L | Use an item |
| □ | X | Look behind |
| D-pad | D-pad | Tricks and wheelies |
| Options | Start | Pause |

### Playing with others

Every player needs their own PS5 user. Switch on the second controller, choose **a different user or a guest**, then pick *Multiplayer* in
the game's main menu and press ✕ on each controller when asked.

**Only have a PS4 controller to spare?** The PS5 doesn't let PS5 apps use one by itself, but the homebrew tool
[OmniPad CE](https://github.com/jpemendonca/OmniPad-CE) presents it as a DualSense. That is how 2-player was tested here.

## If something goes wrong

| What you see | What to check |
|---|---|
| It closes after a black screen | The game's files or `Config.toml` aren't in `/data/ps5mkwii/` |
| A second controller does nothing | It must be signed in as a different user |
| The old icon is still there | The PS5 keeps icons for a while; it changes by itself |
| It crashes | The newest folder in `/data/ps5mkwii/WiiCompiled/Logs/` says where |

When you report a problem, attach `console.log` and `stdio.log` from that folder, with your firmware version and your disc's region.
**Leave out any file starting with `mem1.bin`: that is the game's memory.** The logs are written without user names or account details.

## How it works

```mermaid
flowchart LR
    disc[Your disc] --> translator[WiiCompiled's translator]
    translator --> code[The game as C++]
    code --> app[PS5 app]
    subgraph ps5[What this project adds]
        gfx[WebGPU layer on Vulkan]
        pads[Sound and controllers]
        files[Memory and files]
    end
    ps5 --> app
```

- **Graphics:** the game draws through [aurora](https://github.com/encounter/aurora), which speaks WebGPU. `ps5/webgpu/` answers those calls
  on Vulkan, using mihawk-99's PS5 version of Mesa's RADV driver.
- **Sound and controllers:** `ps5/sdl/` stands in for SDL3 on the PS5's own libraries.
- **Everything else:** `ps5/platform/` covers what the console lacks, and `ps5/patches/` holds our few changes to WiiCompiled.
- **An app without the game:** `ps5/module/` can keep the game's code in a file of its own, `game.elf`. That is how a ready-made app could be
  shared one day, with each player building only `game.elf` from their own disc. Not yet tried on a PS5.

Most of it can be tested without a console. `scripts/game_rehearsal.sh` runs the real game on your computer with stand-in PS5
controllers and sound, and the checks in `scripts/*_check.sh` cover each layer.
More in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Contributing

Bug reports, test results from other firmware versions and discs, and pull requests are welcome. **Never include anything from the game**: no disc
images, extracted files, translated code, saves or memory dumps. `python3 -I tools/verify_clean.py` checks for them, and so does every build on GitHub.

## Credits

- [WiiCompiled](https://github.com/patchzyy/wiicompiled) by patchzyy and contributors, which makes all of this possible
- [aurora](https://github.com/encounter/aurora) and [nod](https://github.com/encounter/nod) by encounter and contributors
- [Vulkan on PS5](https://github.com/mihawk-99/PS5_Vulkan) by mihawk-99, built on [Mesa](https://mesa3d.org/)'s RADV
- The [PS5 payload SDK](https://github.com/ps5-payload-dev/sdk) by ps5-payload-dev, whose SDL port the sound and controller code learned from
- [ps5-native-app-boilerplate](https://github.com/drakmor/ps5-native-app-boilerplate), the app packaging, by BlackBearReloaded and drakmor
- Packaging patterns learned from Cloudiny's PS5 ports
- [Roboto](https://fonts.google.com/specimen/Roboto) by Google (Apache 2.0) for on-screen messages

The icon and launch pictures are original, drawn by [a script in this repo](apps/mkwii/art/make_art.py).

## Licence and legal

GPL-3.0, the same as WiiCompiled: see [LICENSE](LICENSE).

This is an unofficial fan project, not affiliated with or endorsed by Nintendo or Sony. Mario Kart and Wii are trademarks of Nintendo;
PlayStation, PS5 and DualSense are trademarks of Sony Interactive Entertainment. This repository contains no game files, no translated game
code, no keys and no firmware.
