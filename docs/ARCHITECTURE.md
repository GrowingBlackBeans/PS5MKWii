# How PS5MKWii works

WiiCompiled turns the PowerPC code on the player's own Mario Kart Wii disc into C++, and compiles it together with a runtime that
stands in for the Wii's operating system, disc, storage, graphics and sound. The PS5 has an x86-64 processor (Zen 2), as a PC does, so that
C++ is used as it is. This project compiles it for the PS5 and replaces the platform underneath.

## From disc to console
1. **Extract** the disc image with nodtool.
2. **Translate** with WiiCompiled's translator (`scripts/game_translate.sh`). It checks `main.dol` and `StaticR.rel` by SHA-256 and refuses
   anything but the three supported discs.
3. **Compile** for `x86_64-sie-ps5` with clang 18 (`scripts/game_ps5.sh`). WiiCompiled's CMake describes the build;
   `scripts/ps5_product_build.py` carries it out with the PS5 compiler.
4. **Link, sign and check** (`scripts/build_full.sh`). The link fails on any import the console could not resolve.
5. **Lay out** the app and the game's files as they go on the console (`scripts/launch_bundle.sh`).

Everything runs in one container built from public sources (`docker/Dockerfile`), on arm64 or x86-64. Every outside project is
pinned: see `port_config.json` and the submodules. Nothing from the game is ever committed (`tools/verify_clean.py`).

## The PS5 layers
| Part | Stands in for | How |
|---|---|---|
| `ps5/webgpu/` | Dawn | Aurora, WiiCompiled's renderer, makes 103 different WebGPU calls. This layer answers them on Vulkan, with mihawk-99's PS5 port of Mesa's RADV. See [the call map](WEBGPU_MAP.md). |
| `ps5/tint_compile` | Dawn's shader compiler | Tint, from Dawn's own sources, turns aurora's WGSL shaders into SPIR-V. The results are kept on the console between starts. |
| `ps5/sdl/` | SDL3 | Windows, events, files, sound (sceAudioOut) and controllers (libScePad). |
| `ps5/platform/` | parts of the C library | Calls the console leaves empty or refuses, such as `lstat`, `link`, `fork` and `realpath`. |
| `ps5/product/` | | The app's data folder, `/data/ps5mkwii/`. |
| `ps5/module/` | | Optional: the app without the game's code, which it loads from `game.elf` as it starts. |
| `ps5/patches/` | | Our changes to WiiCompiled and the tools, applied to copies at build time. The submodules stay untouched. |

## What the PS5 does differently
These cost the most time to find, and may save someone else some.

- **Guest memory.** An app's `mmap` budget is far too small for the Wii's address space. Reserving a range with
  `sceKernelReserveVirtualRange` and mapping direct memory into it twice works (patch 0003).
- **Empty imports.** The console leaves some functions of `libkernel_sys` and `libScePosixForWebKit` empty, so calling one jumps to address 0.
  `scripts/build_full.sh` refuses imports found only there.
- **Sockets.** `fcntl(O_NONBLOCK)` and `ioctl(FIONBIO)` are refused on them; Sony's own option, `SO_NBIO` (0x1200), works. `getaddrinfo` is in a module apps do not
  load, so names go through `libSceNet`'s resolver (patch 0012, `ps5/platform/net_compat.c`).
- **`dup2` and hard links** are refused. Logs and saves take another route (patches 0004 and 0006).
- **Descriptor pools.** RADV may hand out 32 bytes more of a pool than it allocates. A pool that fills its memory pages exactly is then
  written past its end. `scripts/descriptor_pool_check.sh` shows it on a computer.
- **File reads.** The toolchain's C++ library reads files 4 KB at a time, and each trip costs about 80 microseconds. Reading 4.9 MB took about
  0.1 s, with the game waiting (patch 0011).
- **Film clips.** The Wii's video decoder is heavy work for one thread: it held the selection menus at 26 fps on the console. WiiCompiled
  0.9.14 decodes on a thread of its own.
- **Resolution.** The game's picture is drawn at the Wii's size times `resolution_multiplier`, then scaled to the 4K screen. The console holds 60 fps
  in races at four times. WiiCompiled can also load [texture packs](TEXTURES.md).
- **Compiler profile.** WiiCompiled ships one made with a newer clang than ours can read, and quietly builds without it.
  `scripts/game_profile.sh` records our own.

## The app without the game
The app built by the README holds the player's game, so it can never be shared. `PRODUCT=app scripts/game_ps5.sh` builds the same program in two files:

- **the app** (PPSA98639, 40 MB): WiiCompiled's runtime and this project's PS5 layers. `scripts/check_no_game.py` compares it with the disc and finds
  nothing;
- **`game.elf`** (120 MB): the translated game, for `/data/ps5mkwii/game.elf`. The player builds it from their own disc.

The two touch at few points. The runtime takes 8 things from the game (`ps5/module/game_module.h`), and the game asks for 135 of the app's functions and
variables by name (`ps5/module/imports.txt`). Eleven variables that WiiCompiled's headers define in both must be one: `ps5/module/shared.txt`. The app loads the game before
its own C++ constructors run, into direct memory made executable, as mihawk-99's PS5_RetroArch loads its cores. The game carries a checksum and
a fingerprint of the runtime it was built for; anything else ends in a message on the screen. On a computer, a race split this way
is the same race and takes the same processor time.

| Script | What it checks |
|---|---|
| `scripts/webgpu_layer_check.sh` | the WebGPU layer, under Vulkan's validation layer |
| `scripts/sdl_shim_check.sh` | the SDL layer against the real SDL, answer by answer |
| `scripts/sdl_devices_check.sh` | sound and controllers, against a stand-in for the console's libraries |
| `scripts/net_compat_check.sh` | the console's name lookups, against a stand-in for its resolver |
| `scripts/game_module_check.sh` | what the app says to a missing, damaged or foreign `game.elf` |
| `scripts/platform_tests.sh` | WiiCompiled's own platform tests, also built as a PS5 app |
| `scripts/synthetic_recompile.sh`, `scripts/frame_loop_check.sh` | the whole program with a made-up game: no disc needed |
| `scripts/game_rehearsal.sh` | the real game on your computer, with stand-in controllers and sound, on a software renderer or on the PS5's own driver built for the computer (`scripts/setup_radv_host.sh`) |

GitHub runs everything that needs no disc.

On the console, the log's `[slow]` lines name each of the game's screens where frames came late and where their time went (patch 0010), and
`[fault]` lines say where a crash happened: `scripts/crash_place.sh` turns those into function names. `BOOT_TRACE=1` adds a line on disk for
every start-up step.

## Not done yet
- Retro Rewind and online play on a console: [built and rehearsed only](ONLINE.md).
- The app without the game, on a console.
- European and Japanese discs: WiiCompiled supports them, but nobody has tried them here.
- A one-step builder for people who don't use a terminal.
