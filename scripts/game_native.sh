#!/usr/bin/env bash
# Build the player's translated game into WiiCompiled's whole product for the build machine (step 3 of
# scripts/synthetic_recompile.sh, with the real game): proves that everything compiles and links before the PS5 build.
#   PS5MKWII_GAME_DIR=<extracted disc> scripts/dock.sh scripts/game_translate.sh   (first)
#   scripts/dock.sh scripts/game_native.sh   (PRODUCT=retro inside the quotes: Retro Rewind, scripts/product.sh)
# Rerunning continues where it stopped. Everything stays in the cache volume: the product holds translated game code.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/game_native.sh" >&2; exit 2; }
# shellcheck source=scripts/product.sh
source /src/scripts/product.sh
upstream=/src/third_party/wiicompiled
# SPLIT=1: a second build whose objects can also be linked as a program without the game and game.elf (ps5/module), as on the PS5:
# position-independent, and with thread-local variables by name (emulated), which the loader can bind.
split_flags=(); [[ ${SPLIT:-0} == 0 ]] || { native=$native-split; split_flags=(-DCMAKE_C_FLAGS="-fPIC -femulated-tls" -DCMAKE_POSITION_INDEPENDENT_CODE=ON
    -DCMAKE_EXE_LINKER_FLAGS="$native/emutls.o"); mkdir -p "$native"
    clang++ -std=c++20 -O2 -fPIC -c /src/tools/game-rehearsal/emutls.cpp -o "$native/emutls.o"; }
[[ -f $ws/generated/build_shards/shards.cmake ]] || { echo "run scripts/game_translate.sh first" >&2; exit 2; }
[[ -f $upstream/aurora-main/CMakeLists.txt ]] || { echo "aurora is missing: git submodule update --init --recursive" >&2; exit 2; }

# Aurora with our patches (game_translate.sh applied them to the runtime). Staged aside, then synced by content, so a
# rerun does not make unchanged files look new.
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
rsync -a --exclude .git "$upstream/aurora-main" "$tmp/"
for p in /src/ps5/patches/wiicompiled/*.patch; do (cd "$tmp" && git apply -p1 --include='aurora-main/*' "$p"); done
rsync -a --checksum --delete "$tmp/aurora-main/" "$ws/aurora-main/"

profile=/cache/build/game-profile/translated.profdata # scripts/game_profile.sh
[[ -f $profile ]] || profile=
# MKW_DIRECT_DISC_READS: read the disc's files as the PS5 build does (patch 0011).
cmake -S "$ws/runtime" -B "$native" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang \
    -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
    -DMKW_BUILD_PRODUCTS=ON -DMKW_BUILD_PLATFORM_TESTS=OFF -DMKW_AURORA_DIR="$ws/aurora-main" \
    -DSDL_UNIX_CONSOLE_BUILD=ON -DCMAKE_CXX_FLAGS="-DMKW_DIRECT_DISC_READS$([[ ${SPLIT:-0} == 0 ]] || echo ' -fPIC -femulated-tls')" ${split_flags[@]+"${split_flags[@]}"} -DMKW_TRANSLATED_PGO_PROFILE="$profile" > "$native.configure.log" 2>&1 || { tail -30 "$native.configure.log" >&2; exit 1; }
t0=$SECONDS
ninja -C "$native" "$target" > "$native.build.log" 2>&1 ||
    { grep -E 'error|FAILED|Killed' "$native.build.log" | head -30 >&2; tail -5 "$native.build.log" >&2; exit 1; }
[[ -x $native/$target ]] || { echo "no linked product" >&2; exit 1; }
echo "build machine: $target linked in $((SECONDS - t0)) s, $(grep -c 'warning:' "$native.build.log" || true) warnings"
llvm-size-18 "$native/$target"
