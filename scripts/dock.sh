#!/usr/bin/env bash
# Run a command in the PS5MKWii build container, building the image first if needed.
#   scripts/dock.sh <command...>        e.g. scripts/dock.sh scripts/build_app.sh hello
# The repo is mounted at /src; the named volume ps5mkwii-cache (SDK, ccache, staged builds) at /cache.
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
image=ps5mkwii-build
hash=$(shasum -a 256 "$repo/docker/Dockerfile" | cut -c1-12)
if ! docker image inspect "$image:$hash" >/dev/null 2>&1; then
    echo "==> building $image:$hash" >&2
    docker build -t "$image:$hash" -t "$image:latest" "$repo/docker"
fi
tty=(); [[ -t 0 && -t 1 ]] && tty=(-it)
exec docker run --rm "${tty[@]}" -v "$repo":/src -v ps5mkwii-cache:/cache -w /src "$image:$hash" bash -lc "$*"
