#!/usr/bin/env bash
# Configure WiiCompiled's product with the PS5 compiler and headers (ps5/cmake/ps5-as-linux.cmake: the PS5 presented to
# upstream's CMake as Linux) for scripts/ps5_product_build.py. Run inside the container:
#   scripts/configure_product_ps5.sh <workspace with runtime/, generated/ and aurora-main/> <build dir>
set -euo pipefail
ws=${1:?workspace} cfg=${2:?build dir}
sdk=/cache/deps/PS5_Vulkan/.deps/native/ps5-payload-sdk
[[ -f $sdk/toolchain/prospero.cmake ]] || { echo "run scripts/setup_vulkan.sh first" >&2; exit 2; }
# How the game spends its time (scripts/game_profile.sh), for the compiler; without it, upstream's profile, if ours can read it.
profile=/cache/build/game-profile/translated.profdata
[[ $ws == /cache/stage/game && -f $profile ]] || profile=
rm -rf "$cfg"; mkdir -p "$cfg/.cmake/api/v1/query"
touch "$cfg/.cmake/api/v1/query/codemodel-v2"
cmake -S "$ws/runtime" -B "$cfg" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=/src/ps5/cmake/ps5-as-linux.cmake -DPS5_SDK_TOOLCHAIN="$sdk/toolchain/prospero.cmake" \
    -DMKW_BUILD_PRODUCTS=ON -DMKW_BUILD_PLATFORM_TESTS=OFF -DMKW_AURORA_DIR="$ws/aurora-main" -DSDL_UNIX_CONSOLE_BUILD=ON \
    -DMKW_TRANSLATED_PGO_PROFILE="$profile" > "$cfg.configure.log" 2>&1 || { tail -30 "$cfg.configure.log" >&2; exit 1; }
grep 'Translated-code PGO' "$cfg.configure.log" || true
