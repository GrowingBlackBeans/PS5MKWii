#!/usr/bin/env bash
# Link the game's own code, compiled for the PS5, as game.elf: the file the app that can be shared loads (ps5/module/game_module.cpp).
# Inside the container: scripts/module_link.sh <out/game.elf> <objects and archives of the game...>
# It holds translated game code: for the player's own console only, never shared.
set -euo pipefail
out=${1:?output file}; shift
objects=() archives=()
for f in "$@"; do if [[ $f == *.a ]]; then archives+=("$f"); else objects+=("$f"); fi; done
names=/src/ps5/module
{ echo '{ ps5mkwii_game_info;'; grep -v '^#' "$names/shared.txt" | sed 's/$/;/'; echo '};'; } > "$out.shared"
ld.lld-18 -shared -Bsymbolic --eh-frame-hdr -z max-page-size=0x4000 -z separate-loadable-segments -z text --build-id=none \
    --unresolved-symbols=ignore-all --dynamic-list="$out.shared" -soname game.elf -o "$out" "${objects[@]}" --whole-archive "${archives[@]}" --no-whole-archive
rm "$out.shared"
# The app must offer everything the game asks for: what it offers is fixed when it is released (ps5/module/imports.txt).
missing=$(comm -23 <(llvm-nm-18 -D -u --format=just-symbols "$out" | sort -u) <(grep -v '^#' "$names/imports.txt" | sort -u))
if [[ -n $missing ]]; then
    echo "the game uses what the app does not offer; add to ps5/module/imports.txt, for the next release of the app:" >&2
    printf '  %s\n' $missing >&2
    exit 1
fi
if llvm-readelf-18 -lW "$out" | grep -q ' TLS '; then echo "game.elf has thread-local storage, which the app does not load" >&2; exit 1; fi
python3 -I /src/scripts/module_seal.py "$out"
echo "game.elf: $(($(stat -c %s "$out") / 1000000)) MB, $(llvm-nm-18 -D -u "$out" | wc -l) imports"
