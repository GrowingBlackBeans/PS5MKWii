#!/usr/bin/env bash
# Check the PS5's name lookups (ps5/platform/net_compat.c) on the build machine, with a stand-in for the console's resolver:
#   scripts/dock.sh scripts/net_compat_check.sh
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/net_compat_check.sh" >&2; exit 2; }
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
clang -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    /src/ps5/platform/net_compat.c /src/tools/net-compat-check/main.c -o "$out/check"
"$out/check"
