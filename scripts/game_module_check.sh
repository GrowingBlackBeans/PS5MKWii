#!/usr/bin/env bash
# What the app says when game.elf is missing, damaged or of another build: a message each time, never a crash. On the build machine,
# with the program and game.elf of a split rehearsal (REHEARSAL_SPLIT=1 scripts/game_rehearsal.sh, once):
#   scripts/dock.sh scripts/game_module_check.sh
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/game_module_check.sh" >&2; exit 2; }
from=/cache/build/game-rehearsal-split
[[ -x $from/product && -f $from/game.elf ]] || { echo "run a split rehearsal first (REHEARSAL_SPLIT=1)" >&2; exit 2; }
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
failed=0
check() { # <what> <words the message must have> <file>
    local status=0
    PS5MKWII_GAME_FILE=$3 timeout 20 "$from/product" > "$t/out" 2>&1 || status=$?
    if ((status == 1)) && grep -q "$2" "$t/out"; then echo "ok   $1: $(head -1 "$t/out" | cut -c1-150)"
    else echo "FAIL $1: status $status, $(head -2 "$t/out")"; failed=1; fi
}
patch() { cp "$from/game.elf" "$t/$1"; printf "$3" | dd of="$t/$1" bs=1 seek="$2" conv=notrunc status=none; }
check "no file" "there is no" "$t/none"
mkdir "$t/folder"; check "a folder" "PS5MKWii:" "$t/folder"
: > "$t/empty"; check "an empty file" "not a game" "$t/empty"
head -c 100000 /dev/urandom > "$t/random"; check "something else" "not a game" "$t/random"
head -c 40 "$from/game.elf" > "$t/header"; check "40 bytes of it" "not a game" "$t/header"
for part in 100000 20000000 100000000; do head -c $part "$from/game.elf" > "$t/part"; check "the first $part bytes" "copied whole" "$t/part"; done
patch machine 18 '\x03\x00'; check "for another processor" "not a game" "$t/machine"
size=$(stat -c %s "$from/game.elf")
for i in 1 2 3 4 5 6; do patch damaged $((100 + (RANDOM * 32768 + RANDOM) % (size - 200))) "\\x$(printf %02x $((RANDOM % 256)))\\x5a\\xa5"; check "damage in a random place, $i" "copied whole" "$t/damaged"; done
# Whole, but not for this app: another build's name in it, sealed again
at=$(LC_ALL=C grep -abo -m1 -E '[0-9a-f]{64}' "$from/game.elf" | head -1 | cut -d: -f1)
head -c $((size - 12)) "$from/game.elf" > "$t/other"; printf 'x' | dd of="$t/other" bs=1 seek="$at" conv=notrunc status=none
python3 -I /src/scripts/module_seal.py "$t/other"; check "from another build of the app" "another version" "$t/other"
exit $failed
