#!/usr/bin/env bash
# Check the PS5 SDL shim (ps5/sdl) against real SDL, on the build machine:
#   scripts/dock.sh scripts/sdl_shim_check.sh
#
# 1 builds real SDL 3.4.10 (WiiCompiled's pin, fetched and hash-checked by scripts/aurora_deps.sh) as a static
#   library with no desktop (SDL_UNIX_CONSOLE_BUILD);
# 2 builds tools/sdl-shim-check twice, against real SDL and against the shim (compiled for the build machine);
# 3 runs both in fresh scratch folders and compares their output line by line. Any difference fails, except the
#   ones listed in ps5/sdl/expected-differences.txt, each with its reason.
# 4 compiles the shim for the PS5 too, with the full-route compiler, so it is known to build there.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/sdl_shim_check.sh" >&2; exit 2; }
source /src/scripts/aurora_deps.sh
fetch_renderer_deps
sdl_src=$deps/sdl3
out=/cache/build/sdl-shim-check
mkdir -p "$out"

real=/cache/build/sdl-real
if [[ ! -f $real/libSDL3.a ]]; then
    cmake -S "$sdl_src" -B "$real" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang \
        -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_UNIX_CONSOLE_BUILD=ON -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF \
        -DSDL_INSTALL=OFF > "$real.configure.log" 2>&1 || { tail -20 "$real.configure.log" >&2; exit 1; }
    ninja -C "$real" SDL3-static > "$real.build.log" 2>&1 || { tail -20 "$real.build.log" >&2; exit 1; }
fi

shim_sources=(/src/ps5/sdl/sdl_core.cpp /src/ps5/sdl/sdl_io.cpp /src/ps5/sdl/sdl_events.cpp
              /src/ps5/sdl/sdl_video.cpp /src/ps5/sdl/sdl_input.cpp
              /src/ps5/sdl/sdl_gamepad.cpp /src/ps5/sdl/sdl_audio.cpp)
flags=(-std=c++20 -O1 -Wall -Wextra -Werror -I "$sdl_src/include")
clang++ "${flags[@]}" /src/tools/sdl-shim-check/main.cpp "$real/libSDL3.a" -lpthread -ldl -lm -o "$out/check-real"
clang++ "${flags[@]}" /src/tools/sdl-shim-check/main.cpp "${shim_sources[@]}" /src/tools/fake-sce/fake_sce.cpp -lpthread -o "$out/check-shim"

run() { # binary -> output, in a fresh scratch folder, with no SDL settings from the environment
    local d; d=$(mktemp -d)
    env -i HOME="$d" PATH=/usr/bin:/bin PS5MKWII_TEST_PREENV=pre "$1" "$d" > "$2" 2> "$2.log" || { echo "$1 failed:" >&2; cat "$2" "$2.log" >&2; exit 1; } # the shim logs its pads and sound
    rm -rf "$d"
}
run "$out/check-real" "$out/real.txt"
run "$out/check-shim" "$out/shim.txt"

# Each line is "<check> <value>". A difference passes only if its check is listed as expected.
python3 -I - "$out/real.txt" "$out/shim.txt" /src/ps5/sdl/expected-differences.txt <<'EOF'
import sys
real, shim = [open(p).read().splitlines() for p in sys.argv[1:3]]
expected_path = sys.argv[3]
expected = {}
for line in open(expected_path):
    if line.strip() and not line.startswith("#"):
        check, _, why = line.rstrip("\n").partition("\t")
        expected[check.strip()] = why.strip()
if len(real) != len(shim):
    sys.exit(f"different number of checks: real SDL {len(real)}, shim {len(shim)}")
same = differ_expected = 0
failed = []
for r, s in zip(real, shim):
    check = r[:44].strip()
    if r == s:
        same += 1
    elif check in expected:
        differ_expected += 1
        print(f"expected difference: {check}: real {r[45:]!r}, shim {s[45:]!r} ({expected[check]})")
    else:
        failed.append(f"{check}: real {r[45:]!r}, shim {s[45:]!r}")
for f in failed:
    print("DIFFERS:", f)
print(f"SDL shim against real SDL 3.4.10: {same} of {len(real)} checks identical, {differ_expected} expected differences, "
      f"{len(failed)} unexpected")
sys.exit(1 if failed else 0)
EOF

# 4 the shim builds for the PS5 with the full-route compiler
pv=/cache/deps/PS5_Vulkan
for src in "${shim_sources[@]}"; do
    PS5_PAYLOAD_SDK=$pv/.deps/native/ps5-payload-sdk sh "$pv/tooling/prospero-clang18" "${flags[@]}" -fexceptions -frtti \
        -c "$src" -o "$out/ps5-$(basename "$src").o"
done
echo "SDL shim: compiles for the PS5 (${#shim_sources[@]} files)"
