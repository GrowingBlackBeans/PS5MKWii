#!/usr/bin/env bash
# Run a command in the PS5MKWii build container, building the image first if needed.
#   scripts/dock.sh <command...>        e.g. scripts/dock.sh scripts/build_app.sh hello
# The repo is mounted at /src; the named volume ps5mkwii-cache (SDK, ccache, staged builds) at /cache.
# PS5MKWII_GAME_DIR=<the player's extracted disc> adds that folder at /game, read-only (scripts/game_translate.sh).
# PS5MKWII_RETRO_DIR=<the unpacked Retro Rewind, with RetroRewind6/ and wfc/> adds that folder at /retro, read-only (docs/ONLINE.md).
# PS5MKWII_TEXTURES_DIR=<a Dolphin texture pack> adds that folder at /textures, read-only (scripts/game_rehearsal.sh).
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
image=ps5mkwii-build
hash=$(shasum -a 256 "$repo/docker/Dockerfile" | cut -c1-12)
if ! docker image inspect "$image:$hash" >/dev/null 2>&1; then
    echo "==> building $image:$hash" >&2
    docker build -t "$image:$hash" -t "$image:latest" "$repo/docker"
fi
tty=(); [[ -t 0 && -t 1 ]] && tty=(-it)
game=()
if [[ -n ${PS5MKWII_GAME_DIR:-} ]]; then
    [[ -f $PS5MKWII_GAME_DIR/sys/main.dol ]] || { echo "no sys/main.dol in PS5MKWII_GAME_DIR" >&2; exit 2; }
    game=(-v "$(cd -- "$PS5MKWII_GAME_DIR" && pwd)":/game:ro)
fi
if [[ -n ${PS5MKWII_TEXTURES_DIR:-} ]]; then
    [[ -d $PS5MKWII_TEXTURES_DIR ]] || { echo "PS5MKWII_TEXTURES_DIR is not a folder" >&2; exit 2; }
    game+=(-v "$(cd -- "$PS5MKWII_TEXTURES_DIR" && pwd)":/textures:ro)
fi
if [[ -n ${PS5MKWII_RETRO_DIR:-} ]]; then
    [[ -f $PS5MKWII_RETRO_DIR/RetroRewind6/Binaries/Code.pul ]] || { echo "no RetroRewind6/Binaries/Code.pul in PS5MKWII_RETRO_DIR" >&2; exit 2; }
    game+=(-v "$(cd -- "$PS5MKWII_RETRO_DIR" && pwd)":/retro:ro)
fi
exec docker run --rm "${tty[@]}" ${game[@]+"${game[@]}"} -v "$repo":/src -v ps5mkwii-cache:/cache -w /src "$image:$hash" bash -lc "$*"
