#!/usr/bin/env bash
# Name the functions in a crash's [fault] lines (console.log, patch 0009-ps5-fault-place), with the ELF of the same build:
#   scripts/dock.sh scripts/crash_place.sh <console.log> <PPSA#####-llvm-pie.elf>       (paths under the repo)
set -euo pipefail
log=${1:?console.log} elf=${2:?the ELF of the build that crashed}
handler=$(llvm-nm-18 "$elf" | awk '/ [tT] .*PosixMemoryFaultHandler/ && !n++ { print $1 }')
[[ -n $handler ]] || { echo "no fault handler in $elf" >&2; exit 2; }
grep -oE '\[fault\] (at|from) handler[+-]0x[0-9a-f]+' "$log" | while read -r _ what place; do
    at=$((16#$handler ${place:7:1} ${place:8}))
    [[ $what == at ]] || at=$((at - 1)) # a return address: the call is just before it
    printf '%-4s 0x%x  %s\n' "$what" "$at" "$(llvm-symbolizer-18 --obj="$elf" -C -f -p "$(printf 0x%x "$at")" | head -1 | sed 's#/cache/[^ ]*/##')"
done
