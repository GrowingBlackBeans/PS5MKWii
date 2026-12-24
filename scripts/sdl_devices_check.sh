#!/usr/bin/env bash
# Check the SDL shim's sound and pads (ps5/sdl/sdl_audio.cpp, sdl_gamepad.cpp) on the build machine, against a stand-in for
# the console's libraries (tools/fake-sce):
#   scripts/dock.sh scripts/sdl_devices_check.sh
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/sdl_devices_check.sh" >&2; exit 2; }
source /src/scripts/aurora_deps.sh
fetch_renderer_deps
out=/cache/build/sdl-devices-check
mkdir -p "$out"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -I "$deps/sdl3/include" /src/tools/sdl-devices-check/main.cpp \
    /src/tools/fake-sce/fake_sce.cpp /src/ps5/sdl/*.cpp -lpthread -o "$out/check"
"$out/check"
