#!/usr/bin/env bash
# Fetch Dawn at the commit aurora's pinned Dawn release was built from, and build Tint (WGSL -> SPIR-V) alone,
# without the rest of Dawn. Inside the container:
#   scripts/dock.sh scripts/setup_tint.sh host      the `tint` command-line compiler, for this machine
#   scripts/dock.sh scripts/setup_tint.sh ps5       Tint's libraries for the PS5 (cross build, full route compiler)
#
# Pin: encounter/dawn release v20260807.225922 (WiiCompiled e91045b's Launcher/Prepare-Dependencies.ps1) says
# "Built from latest main at 1155e0ed531126f33a1279afa029349651ca1c93"; that commit is in google/dawn too.
# Dawn's own script fetches its pinned third-party sources (abseil, SPIRV-Headers, SPIRV-Tools, ...).
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/setup_tint.sh <host|ps5>" >&2; exit 2; }
target=${1:?usage: setup_tint.sh <host|ps5>}
rev=1155e0ed531126f33a1279afa029349651ca1c93
src=/cache/deps/dawn
mkdir -p /cache/build

if [[ ! -d $src/.git ]]; then git clone -q --filter=blob:none https://github.com/google/dawn.git "$src"; fi
git -C "$src" cat-file -e "$rev^{commit}" 2>/dev/null || git -C "$src" fetch -q origin "$rev"
git -C "$src" -c advice.detachedHead=false checkout -q "$rev"
if [[ ! -f $src/.deps-fetched-$rev ]]; then
    (cd "$src" && python3 tools/fetch_dawn_dependencies.py)
    touch "$src/.deps-fetched-$rev"
fi
echo "==> dawn at $(git -C "$src" rev-parse --short=12 HEAD)"

common=(-G Ninja -DCMAKE_BUILD_TYPE=Release
    -DDAWN_BUILD_SAMPLES=OFF -DDAWN_BUILD_TESTS=OFF -DDAWN_BUILD_BENCHMARKS=OFF -DDAWN_BUILD_PROTOBUF=OFF
    -DDAWN_ENABLE_D3D11=OFF -DDAWN_ENABLE_D3D12=OFF -DDAWN_ENABLE_METAL=OFF -DDAWN_ENABLE_NULL=OFF
    -DDAWN_ENABLE_DESKTOP_GL=OFF -DDAWN_ENABLE_OPENGLES=OFF -DDAWN_ENABLE_VULKAN=OFF
    -DDAWN_USE_GLFW=OFF -DDAWN_USE_X11=OFF -DDAWN_USE_WAYLAND=OFF -DDAWN_FETCH_DEPENDENCIES=OFF
    -DTINT_BUILD_WGSL_READER=ON -DTINT_BUILD_SPV_WRITER=ON -DTINT_BUILD_SPV_READER=OFF
    -DTINT_BUILD_GLSL_WRITER=OFF -DTINT_BUILD_GLSL_VALIDATOR=OFF -DTINT_BUILD_HLSL_WRITER=OFF
    -DTINT_BUILD_MSL_WRITER=OFF -DTINT_BUILD_WGSL_WRITER=ON -DTINT_BUILD_TESTS=OFF -DTINT_BUILD_BENCHMARKS=OFF
    -DTINT_BUILD_FUZZERS=OFF -DTINT_BUILD_IR_BINARY=OFF -DTINT_BUILD_SYNTAX_TREE_WRITER=OFF)

case $target in
    host)
        build=/cache/build/tint-host
        cmake -S "$src" -B "$build" "${common[@]}" -DTINT_BUILD_CMD_TOOLS=ON \
            -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ > "$build.configure.log" 2>&1 ||
            { tail -30 "$build.configure.log" >&2; exit 1; }
        time ninja -C "$build" tint > "$build.log" 2>&1 || { grep -E "error|FAILED" "$build.log" | head -30 >&2; exit 1; }
        "$build/tint" --version 2>/dev/null || ls -la "$build/tint"
        ;;
    ps5)
        # Tint's libraries for the console, with the SDK fork's CMake toolchain (x86_64-sie-ps5, sysroot, libc++).
        # Libraries only: link tests are made static so CMake never links a payload-style executable.
        sdk=/cache/deps/PS5_Vulkan/.deps/native/ps5-payload-sdk
        [[ -f $sdk/toolchain/prospero.cmake ]] || { echo "run scripts/setup_vulkan.sh first" >&2; exit 2; }
        build=/cache/build/tint-ps5
        # Our patches to Dawn (ps5/patches/dawn/), applied to the checkout once; each only adds a PS5 branch, so
        # the host build is unaffected.
        for patch in /src/ps5/patches/dawn/*.patch; do
            if git -C "$src" apply --reverse --check "$patch" 2>/dev/null; then continue; fi
            git -C "$src" apply "$patch" && echo "==> applied $(basename "$patch")"
        done
        cmake -S "$src" -B "$build" "${common[@]}" -DTINT_BUILD_CMD_TOOLS=OFF \
            -DCMAKE_TOOLCHAIN_FILE="$sdk/toolchain/prospero.cmake" -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
            -DCMAKE_VERBOSE_MAKEFILE=OFF -DCMAKE_CXX_FLAGS="-march=znver2" -DCMAKE_C_FLAGS="-march=znver2" \
            > "$build.configure.log" 2>&1 || { tail -40 "$build.configure.log" >&2; exit 1; }
        time ninja -C "$build" tint_api tint_api_helpers > "$build.log" 2>&1 || { grep -E "error|FAILED" "$build.log" | head -30 >&2; exit 1; }
        find "$build" -name "*.a" | wc -l | xargs echo "static libraries:"
        du -sh "$build" | cut -f1 | xargs echo "build size:"
        ;;
    *) echo "usage: setup_tint.sh <host|ps5>" >&2; exit 2 ;;
esac
