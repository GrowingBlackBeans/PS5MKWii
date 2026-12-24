#!/usr/bin/env bash
# A dress rehearsal of the synthetic product's frames (spikes/synthetic/frames) on the build machine:
#   scripts/dock.sh scripts/synthetic_recompile.sh   (once: the native product, with the current patches)
#   scripts/dock.sh scripts/setup_tint.sh host       (once)
#   scripts/dock.sh scripts/frame_loop_check.sh
#
# WiiCompiled's whole native product, relinked with what the PS5 build uses in place of SDL3 and Dawn: our SDL shim, our
# WebGPU layer and Tint. It runs on Mesa's software Vulkan with a headless surface, under Khronos's validation layer with
# synchronization validation. Checks: the game's answer, every frame drawn and presented, the colours read back from the
# presented frames, a clean exit, no validation message. The frame rate is the console's to show, not checked here.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/frame_loop_check.sh" >&2; exit 2; }
native=/cache/build/synthetic-native aurora=/cache/stage/synthetic/aurora-main out=/cache/build/frame-loop-check
[[ -x $native/WiiCompiled ]] || { echo "run scripts/synthetic_recompile.sh first" >&2; exit 2; }
[[ -f /cache/build/tint-host/src/tint/libtint_api.a ]] || { echo "run scripts/setup_tint.sh host first" >&2; exit 2; }
mkdir -p "$out"
# Compiled files are reused while newer than the layer, the shim and this check (Tint's headers make one of them slow).
newest=$(find /src/ps5/webgpu /src/ps5/sdl /src/ps5/tint_compile.* /src/tools/frame-loop-check /src/tools/fake-sce /src/spikes/synthetic/frames \
    /src/scripts/frame_loop_check.sh "$native/WiiCompiled" -type f -printf '%T@ %p\n' | sort -n | tail -1 | cut -d' ' -f2-)
stale() { [[ ! -f $2 || $1 -nt $2 ]] || { [[ $1 != */tint_compile.cpp ]] && [[ $newest -nt $2 ]]; }; }
webgpu=(-I "$native/_deps/dawn_prebuilt-src/include" -I /src/ps5/webgpu/src -I /src/ps5/webgpu/include -I "$aurora/include")
tint=(-I /cache/deps/dawn -I /cache/deps/dawn/include -I /src/ps5 -DNDEBUG -DTINT_BUILD_GLSL_VALIDATOR=0 -DTINT_BUILD_GLSL_WRITER=0
    -DTINT_BUILD_HLSL_WRITER=0 -DTINT_BUILD_IR_BINARY=0 -DTINT_BUILD_IS_LINUX=1 -DTINT_BUILD_IS_MAC=0
    -DTINT_BUILD_IS_WIN=0 -DTINT_BUILD_MSL_WRITER=0 -DTINT_BUILD_NULL_WRITER=0 -DTINT_BUILD_SPV_READER=0
    -DTINT_BUILD_SPV_WRITER=1 -DTINT_BUILD_TINTD=0 -DTINT_BUILD_WGSL_READER=1 -DTINT_BUILD_WGSL_WRITER=1)
cxx=(clang++ -std=c++20 -O1 -g -Wall -Wextra -Wno-missing-field-initializers)
for s in /src/ps5/webgpu/src/*.cpp /src/tools/frame-loop-check/present_probe.cpp /src/ps5/tint_compile.cpp; do
    stale "$s" "$out/$(basename "$s").o" || continue
    "${cxx[@]}" "${webgpu[@]}" "${tint[@]}" -c "$s" -o "$out/$(basename "$s").o" &
done
for s in /src/ps5/sdl/*.cpp /src/tools/fake-sce/fake_sce.cpp /src/tools/frame-loop-check/linux_icon.cpp; do
    "${cxx[@]}" -I "$native/_deps/sdl-src/include" -c "$s" -o "$out/$(basename "$s").o" &
done
"${cxx[@]}" -DAURORA -DTARGET_PC=1 "${webgpu[@]}" -c /src/spikes/synthetic/frames/frame_loop.cpp -o "$out/frame_loop.o" &
for job in $(jobs -p); do wait "$job"; done
# aurora's surface: patch 0005's PS5 branch, with our layer's headless surface in place of the display.
sed -e 's/defined(__PROSPERO__)/1/' -e 's/0x50530001/0x50530002/' "$aurora/lib/dawn/BackendBinding.cpp" > "$out/BackendBinding.cpp"
grep -q 0x50530002 "$out/BackendBinding.cpp" || { echo "patch 0005 is not in the staged aurora" >&2; exit 1; }
python3 -I - "$native" "$out" "$aurora" <<'PY'
import glob, shlex, subprocess, sys
native, out, aurora = sys.argv[1:]
commands = subprocess.run(["ninja", "-C", native, "-t", "commands", "WiiCompiled"], check=True, capture_output=True, text=True).stdout.splitlines()
compile_line = next(c for c in commands if c.endswith("lib/dawn/BackendBinding.cpp"))
words = shlex.split(compile_line)
keep, skip = [], False
for w in words[:-1]:
    if skip: skip = False; continue
    if w in ("-MD",): continue
    if w in ("-MT", "-MF", "-o"): skip = True; continue
    keep.append(w)
subprocess.run(keep + ["-I", f"{aurora}/lib/dawn", "-I", f"{aurora}/lib", f"{out}/BackendBinding.cpp", "-o", f"{out}/BackendBinding.o"], check=True, cwd=native)
link = shlex.split(next(c for c in commands if "-o WiiCompiled " in c).split("&&")[1])
link[link.index("-o") + 1] = f"{out}/product"
at = link.index("-o")
objects = sorted(glob.glob(f"{out}/*.o"))
link = [w for w in link if not w.endswith(("libwebgpu_dawn.a", "libSDL3.a"))]
tint = sorted(glob.glob("/cache/build/tint-host/**/*.a", recursive=True))
link = link[:at] + objects + link[at:] + ["-Wl,--start-group"] + tint + ["-Wl,--end-group", "-lvulkan",
    "-Wl,--wrap=aurora_shutdown", "-Wl,--wrap=wgpuSurfacePresent", "-Wl,--wrap=aurora_initialize", "-Wl,--wrap=ps5wgpu_display_mode"]
r = subprocess.run(link, cwd=native, capture_output=True, text=True)
if r.returncode:
    sys.exit("link failed:\n" + r.stderr[-6000:])
PY
data=$(mktemp -d)
export VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
export VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
export MESA_SHADER_CACHE_DIR=$data/pipeline-cache
# Twice with the same data folder: a short launch that makes the shaders, then a longer one, which must find them saved.
# Both are shorter than on the console (540 frames, not 1440). Run this check by itself: software 4K needs every core.
(cd "$native" && MKW_FRAME_SECTION=20 XDG_DATA_HOME=$data timeout 120 "$out/product") > "$out/cold.log" 2>&1 ||
    { echo "the first launch failed" >&2; tail -20 "$out/cold.log" >&2; exit 1; }
grep -E '^\[shaders\]' "$out/cold.log" | sed 's/^/first launch:  /'
status=0
(cd "$native" && MKW_FRAME_SECTION=90 XDG_DATA_HOME=$data timeout 120 "$out/product") > "$out/run.log" 2>&1 || status=$?
grep -E '^\[(frames|shaders)\]|PIXELS|=> 0x' "$out/run.log" || true
if ((status)); then # name the functions of a crash's call stack
    sed -nE 's/^.*product\((.*)?\+?0x[0-9a-f]+\) ?\[0x[0-9a-f]+\]$/&/p; s/^.*product\(\+(0x[0-9a-f]+)\).*$/\1/p' "$out/run.log" |
        grep -oE '^0x[0-9a-f]+$|\(\+0x[0-9a-f]+\)' | tr -d '()+' | awk '!seen[$0]++' |
        llvm-symbolizer-18 --obj="$out/product" --functions --demangle | grep -v '^$' || true
fi
python3 -I - "$out/run.log" "$status" "$out/cold.log" <<'PY'
import re, sys
log, status = open(sys.argv[1], errors="replace").read(), int(sys.argv[2])
cold = open(sys.argv[3], errors="replace").read()
bad = []
made = re.search(r"\[shaders\] COLD translated (\d+), loaded 0 ", cold)
kept = re.search(r"\[shaders\] WARM translated (\d+), loaded (\d+) ", log)
# At startup aurora prunes saved entries this launch has not used yet, among them a few it needs at the first frame.
pruned = re.search(r"Pruned (\d+) stale Dawn cache entries", log)
if not made or int(made[1]) == 0: bad.append("the first launch did not make its shaders")
elif not kept or int(kept[1]) + int(kept[2]) != int(made[1]) or int(kept[1]) != int(pruned[1] if pruned else 0): bad.append("the second launch did not load the shaders the first one made")
if re.search(r"Validation (Error|Warning)|VUID-|SYNC-HAZARD", cold): bad.append("the validation layer reported problems in the first launch")
if status: bad.append(f"the product exited with {status}")
if "=> 0x2a (42)" not in log: bad.append("the game's answer (42) is missing")
if re.search(r"Validation (Error|Warning)|VUID-|SYNC-HAZARD", log): bad.append("the validation layer reported problems")
end = re.search(r"\[frames\] (?:PASS|FAIL) drawn (\d+), refused (\d+), presented (\d+)", log)
if not end or end[1] != "540": bad.append("not every frame was drawn")
pixels = [m.groups() for m in re.finditer(r"PIXELS (\d+) (\w{6}) (\w{6}) (\w{6})", log)]
if any(c != a or c != b for _, c, a, b in pixels): bad.append("the colour does not fill the screen")
seen = []
for _, c, _, _ in pixels:
    if not seen or seen[-1] != c: seen.append(c)
solid = [c for c in seen if c in ("ff0000", "00ff00", "0000ff")]
if any(size != "3840x2160" for size in re.findall(r"PIXELS .*\((\w+)\)", log)): bad.append("not at the console's 3840x2160")
if solid[:3] != ["ff0000", "00ff00", "0000ff"]: bad.append(f"expected red, green, blue; read {seen[:6]}")
if len(seen) < 10: bad.append("the fade does not move")
print("frame loop check: " + ("FAILED: " + "; ".join(bad) if bad else f"all checks passed ({len(pixels)} frames read back)"))
sys.exit(1 if bad else 0)
PY
