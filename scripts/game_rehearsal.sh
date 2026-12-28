#!/usr/bin/env bash
# Start the player's real game on the build machine, on what the PS5 build uses in place of SDL3 and Dawn: our SDL shim,
# our WebGPU layer and Tint, on Mesa's software Vulkan with no display. Far slower than real time: it shows whether the
# game starts and draws, not how fast.
#   scripts/dock.sh scripts/game_native.sh and scripts/dock.sh scripts/frame_loop_check.sh   (once: its objects are reused)
#   PS5MKWII_GAME_DIR=<extracted disc> scripts/dock.sh scripts/game_rehearsal.sh [seconds] [game options, e.g. --race-cpu]
# Its pad and sound port are a stand-in's (tools/fake-sce): REHEARSAL_PAD="14:cross,14.3:,20:cross" presses buttons by the
# second (set it inside dock.sh's quotes), and the sound goes to sound.pcm (48 kHz stereo, 16-bit).
# REHEARSAL_PADS=<file> instead drives up to four players' pads while it runs (FAKE_SCE_PADS in tools/fake-sce/fake_sce.cpp).
# On the PS5's own driver, with its checks on but nothing drawn (scripts/setup_radv_host.sh): put these before it, inside the quotes:
#   VK_DRIVER_FILES=/cache/build/radv-host/src/amd/vulkan/radeon_devenv_icd.aarch64.json NIR_DEBUG=novalidate MKW_CAPTURE_4K=1
# With a texture pack at /textures (PS5MKWII_TEXTURES_DIR, scripts/dock.sh) the game uses it: a [texture] line for each one that reaches
# the graphics layer. REHEARSAL_TEXTURES=0 leaves it out. Never add texture_dumps: it saves every film frame, over a gigabyte a minute.
# The game's picture is drawn at the Wii's own size, because software rendering is slow; REHEARSAL_SCALE=4.0 is the console's setting.
# REHEARSAL_SAVE=<the NAND folder of an earlier run> starts with its save: without one the game first asks to make it, and --race waits.
# Each picture's line in the log also says which of the game's screens is up and how many players are here.
# The log, the sound and the pictures stay in the cache volume (/cache/build/game-rehearsal): they are the game's, never the repo's.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/game_rehearsal.sh" >&2; exit 2; }
[[ -f /game/sys/main.dol ]] || { echo "set PS5MKWII_GAME_DIR to the extracted disc" >&2; exit 2; }
seconds=${1:-60}; shift || true
native=${REHEARSAL_NATIVE:-/cache/build/game-native} out=${REHEARSAL_OUT:-/cache/build/game-rehearsal}
aurora=/cache/stage/game/aurora-main layer=/cache/build/frame-loop-check
[[ -x $native/WiiCompiled ]] || { echo "run scripts/game_native.sh first" >&2; exit 2; }
[[ -f $layer/BackendBinding.o ]] || { echo "run scripts/frame_loop_check.sh first" >&2; exit 2; }
stale=$(find /src/tools/fake-sce /src/ps5/webgpu /src/ps5/sdl /src/ps5/tint_compile.cpp -type f -newer "$layer/surface.cpp.o" | head -3)
[[ -z $stale ]] || echo "note: files are dated later than frame_loop_check's objects; rerun it if they changed: $stale" >&2
mkdir -p "$out"
if [[ ! -x $out/product || $native/WiiCompiled -nt $out/product || $layer/BackendBinding.o -nt $out/product || /src/tools/game-rehearsal/capture.cpp -nt $out/capture.o ]]; then
    clang++ -std=c++20 -O1 -g -Wall -Wextra -Wno-missing-field-initializers -I "$native/_deps/dawn_prebuilt-src/include" \
        -I /src/ps5/webgpu/src -I /src/ps5/webgpu/include -I "$aurora/include" \
        -I "$aurora/../runtime/include" -I "$aurora/../runtime/src" -c /src/tools/game-rehearsal/capture.cpp -o "$out/capture.o"
    python3 -I - "$native" "$layer" "$out" <<'PY'
import glob, os, shlex, subprocess, sys
native, layer, out = sys.argv[1:]
commands = subprocess.run(["ninja", "-C", native, "-t", "commands", "WiiCompiled"], check=True, capture_output=True, text=True).stdout.splitlines()
link = shlex.split(next(c for c in commands if "-o WiiCompiled " in c).split("&&")[1])
at = link.index("-o")
link[at + 1] = f"{out}/product"
objects = [o for o in sorted(glob.glob(f"{layer}/*.o")) if os.path.basename(o) not in ("frame_loop.o", "present_probe.cpp.o")]
link = link[:at] + objects + [f"{out}/capture.o"] + link[at:]
link = [w for w in link if not w.endswith(("libwebgpu_dawn.a", "libSDL3.a"))]
link += ["-Wl,--start-group", *sorted(glob.glob("/cache/build/tint-host/**/*.a", recursive=True)), "-Wl,--end-group", "-lvulkan",
         "-Wl,--wrap=wgpuSurfacePresent", "-Wl,--wrap=aurora_initialize", "-Wl,--wrap=ps5wgpu_display_mode",
         "-Wl,--wrap=wgpuDeviceCreateTexture"]
r = subprocess.run(link, cwd=native, capture_output=True, text=True)
if r.returncode:
    sys.exit("link failed:\n" + r.stderr[-6000:])
PY
fi
# What upstream ships beside the program, which looks for it there. The PS5 package needs the same files.
cp -r "$native"/{dsp_coef.bin,cacert.pem,initial_pipeline_cache.db,wii_bootstrap} "$out/"
cp "$native/_deps/imgui-src/misc/fonts/Roboto-Medium.ttf" "$out/"
[[ ! -f /cache/build/game-profile/pipelines.db ]] || cp "${REHEARSAL_PIPELINES:-/cache/build/game-profile/pipelines.db}" "$out/initial_pipeline_cache.db"
rm -rf "$out/frames" "$out/data"; mkdir -p "$out/frames" "$out/data/WiiCompiled"
# The console's own settings, with the disc where it is here and a picture this computer can draw
sed -e 's#^dvd_root = .*#dvd_root = "/game"#' -e "s/^resolution_multiplier = .*/resolution_multiplier = ${REHEARSAL_SCALE:-1.0}/" /src/apps/mkwii/Config.toml > "$out/data/WiiCompiled/Config.toml"
[[ -z ${REHEARSAL_SAVE:-} ]] || cp -a "$REHEARSAL_SAVE" "$out/data/WiiCompiled/NAND"
if [[ -d /textures && ${REHEARSAL_TEXTURES:-1} != 0 ]]; then
    sed -i 's/^\[video\]$/&\ntexture_replacements = true/' "$out/data/WiiCompiled/Config.toml"
    mkdir "$out/data/WiiCompiled/texture_replacements"
    ln -s /textures "$out/data/WiiCompiled/texture_replacements/pack"
fi
status=0
pictures=$out/frames; [[ ${REHEARSAL_PICTURES:-1} != 0 ]] || pictures= # 0: only the log's lines
(cd "$native" && MKW_CAPTURE_DIR=$pictures MKW_CAPTURE_EVERY=${REHEARSAL_EVERY:-60} XDG_DATA_HOME=$out/data \
    FAKE_SCE_PADS=${REHEARSAL_PADS:-} FAKE_SCE_PAD=${REHEARSAL_PAD:-} FAKE_SCE_AUDIO=$out/sound.pcm \
    timeout -s KILL "$seconds" "$out/product" "$@") > "$out/run.log" 2>&1 || status=$?
if ((status == 137)); then echo "still running when stopped after $seconds s"; else echo "the game ended by itself with status $status"; fi
echo "$(grep -c '^\[rehearsal\]' "$out/run.log" || true) pictures; last: $(grep '^\[rehearsal\]' "$out/run.log" | tail -1)"
((status == 137))
