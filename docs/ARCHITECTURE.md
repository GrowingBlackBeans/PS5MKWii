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
| `ps5/patches/` | | Our changes to WiiCompiled and the tools, applied to copies at build time. The submodules stay untouched. |

## What the PS5 does differently
These cost the most time to find, and may save someone else some.

- **Guest memory.** An app's `mmap` budget is far too small for the Wii's address space. Reserving a range with
  `sceKernelReserveVirtualRange` and mapping direct memory into it twice works (patch 0003).
- **Empty imports.** The console leaves some functions of `libkernel_sys` and `libScePosixForWebKit` empty, so calling one jumps to address 0.
  `scripts/build_full.sh` refuses imports found only there.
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

## Testing without a console
| Script | What it checks |
|---|---|
| `scripts/webgpu_layer_check.sh` | the WebGPU layer, under Vulkan's validation layer |
| `scripts/sdl_shim_check.sh` | the SDL layer against the real SDL, answer by answer |
| `scripts/sdl_devices_check.sh` | sound and controllers, against a stand-in for the console's libraries |
| `scripts/platform_tests.sh` | WiiCompiled's own platform tests, also built as a PS5 app |
| `scripts/synthetic_recompile.sh`, `scripts/frame_loop_check.sh` | the whole program with a made-up game: no disc needed |
| `scripts/game_rehearsal.sh` | the real game on your computer, with stand-in controllers and sound, on a software renderer or on the PS5's own driver built for the computer (`scripts/setup_radv_host.sh`) |

GitHub runs everything that needs no disc.

On the console, the log's `[slow]` lines name each of the game's screens where frames came late and where their time went (patch 0010), and
`[fault]` lines say where a crash happened: `scripts/crash_place.sh` turns those into function names. `BOOT_TRACE=1` adds a line on disk for
every start-up step.

## Not done yet
- Online play and Retro Rewind.
- European and Japanese discs: WiiCompiled supports them, but nobody has tried them here.
- A one-step builder for people who don't use a terminal.
