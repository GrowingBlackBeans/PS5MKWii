#!/usr/bin/env bash
# Which runtime a game.elf belongs to: a hash of the runtime's sources and headers as built (with our patches) and of the module's
# own interface. The app refuses a game with another one. Inside the container: scripts/module_build_id.sh <workspace>
set -euo pipefail
ws=${1:?workspace}
{ (cd "$ws/runtime" && find include src -type f -print0 | sort -z | xargs -0 sha256sum)
  (cd /src/ps5/module && sha256sum game_module.h game_info.cpp shared.txt); } | sha256sum | cut -d' ' -f1
