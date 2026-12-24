#!/usr/bin/env bash
# Build the player's translated game as a PS5 app (apps/mkwii): step 4 of scripts/synthetic_recompile.sh, with the real game.
#   scripts/dock.sh scripts/game_ps5.sh      (after game_translate.sh and game_native.sh, which stage the sources)
# BOOT_TRACE=1 inside the quotes adds the breadcrumb trail: scripts/dock.sh 'BOOT_TRACE=1 scripts/game_ps5.sh'
# Output: build/out/apps-mkwii/, git-ignored. It holds translated game code: for the player's own console only, never shared.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/game_ps5.sh" >&2; exit 2; }
ws=/cache/stage/game cfg=/cache/build/game-ps5-cfg log=/cache/build/game-ps5.log
[[ -f $ws/generated/build_shards/shards.cmake && -f $ws/aurora-main/CMakeLists.txt ]] ||
    { echo "run scripts/game_translate.sh and scripts/game_native.sh first" >&2; exit 2; }
/src/scripts/configure_product_ps5.sh "$ws" "$cfg"
status=0
LINK_EXTRA="${LINK_EXTRA:-} --error-limit=0" /src/scripts/build_full.sh apps/mkwii > "$log" 2>&1 || status=$?
grep -E '^product for the PS5|^  [a-zA-Z_0-9-]+: [0-9]+ of|^RADV:|^BOOT_TRACE' "$log" || true
if ((status)); then
    if grep -q 'undefined symbol' "$log"; then
        mkdir -p /src/build/game
        python3 -I /src/scripts/undefined_report.py "$log" /src/build/game/undefined.json || true
    fi
    tail -30 "$log" >&2
    exit "$status"
fi
tail -2 "$log"
