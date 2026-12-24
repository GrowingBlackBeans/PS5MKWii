#!/usr/bin/env bash
# Lay out everything the real game needs on the console, as it goes there: run on the Mac, not in the container.
#   scripts/launch_bundle.sh <extracted disc> <folder with the built app, build/out/apps-mkwii> <output folder>
# Makes <output>/homebrew/<ID>/ (the app) and <output>/ps5mkwii/ (the game's files and Config.toml), both for /data on the
# console. On an APFS disk the copies are clones and take no space. It holds the player's game: local only, never shared.
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
disc=${1:?extracted disc} built=${2:?built app} out=${3:?output folder}
[[ -f $disc/sys/main.dol && -f $disc/sys/fst.bin && -d $disc/files ]] || { echo "not an extracted disc: $disc" >&2; exit 2; }
apps=("$built"/PPSA*/eboot.bin)
[[ ${#apps[@]} == 1 && -f ${apps[0]} ]] || { echo "no single built app in $built" >&2; exit 2; }
app=$(dirname "${apps[0]}")
git -C "$(dirname "$out")" check-ignore -q "$out" || { echo "$out is not git-ignored: game files must not go there" >&2; exit 2; }
[[ ! -e $out || -f $out/.launch-bundle ]] || { echo "$out exists and was not made by this script" >&2; exit 2; }
rm -rf "$out"; mkdir -p "$out/homebrew" "$out/ps5mkwii/WiiCompiled" "$out/ps5mkwii/game"; touch "$out/.launch-bundle"
copy() { cp -Rc "$1" "$2" 2>/dev/null || cp -R "$1" "$2"; }
copy "$app" "$out/homebrew/"
copy "$disc/files" "$out/ps5mkwii/game/"
copy "$disc/sys" "$out/ps5mkwii/game/"
find "$out/ps5mkwii/game" -type d -name .svn -empty -delete # the disc's own leftovers: empty folders FTP programs trip over
cp "$repo/apps/mkwii/Config.toml" "$out/ps5mkwii/WiiCompiled/Config.toml"
echo "app: $(basename "$app"), eboot $(shasum -a 256 "$app/eboot.bin" | cut -c1-8)"
echo "game: $(find "$out/ps5mkwii/game" -type f | wc -l | tr -d ' ') files, $(du -sh "$out/ps5mkwii/game" | cut -f1)"
