#!/usr/bin/env bash
# Make the zip of the app that can be shared (apps/ps5mkwii, no game in it) for a GitHub release and the PS5 homebrew stores.
#   PS5MKWII_GAME_DIR=<extracted disc> scripts/dock.sh scripts/release_app.sh      (after game_translate.sh and game_native.sh)
# The disc is needed twice: to build game.elf beside the app, which proves that a game still fits it, and to check that nothing of the
# disc is in the app. Any piece found stops it. It publishes nothing: docs/RELEASING.md has the rest.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/release_app.sh" >&2; exit 2; }
[[ -f /game/sys/main.dol ]] || { echo "set PS5MKWII_GAME_DIR to the extracted disc" >&2; exit 2; }
built=/src/build/out/apps-ps5mkwii out=/src/build/release
PRODUCT=app BOOT_TRACE=0 /src/scripts/game_ps5.sh
app=$(echo "$built"/PPSA*/eboot.bin); app=$(dirname "$app"); id=$(basename "$app")
python3 -I /src/scripts/check_no_game.py "$app" /game "$built/$id-llvm-pie.elf"
[[ -z $(find "$app" -name 'game.elf' -o -name 'mem1*' -o -name '*.log') ]] || { echo "the app folder holds a file it must not" >&2; exit 1; }
rm -rf "$out"; mkdir -p "$out"
cp "$built/$id.zip" "$out/"
python3 -I - "$out/$id.zip" "$app" <<'PY'
import hashlib, json, pathlib, sys, zipfile
z, app = zipfile.ZipFile(sys.argv[1]), pathlib.Path(sys.argv[2])
want = {f"{app.name}/{p.relative_to(app)}": p.read_bytes() for p in app.rglob("*") if p.is_file()}
have = {n: z.read(n) for n in z.namelist() if not n.endswith("/")}
if want != have:
    sys.exit("the zip is not the folder that was checked")
print("version", json.loads(want[f"{app.name}/sce_sys/param.json"])["contentVersion"], "sha256", hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest())
PY
ls -l "$out"
