#!/usr/bin/env bash
# Translate the player's own Mario Kart Wii into C++ with WiiCompiled's translator: the real-game counterpart of
# scripts/synthetic_recompile.sh, following the steps of upstream's Launcher/local-build.sh.
#   PS5MKWII_GAME_DIR=<extracted disc> scripts/dock.sh scripts/game_translate.sh
#   PS5MKWII_GAME_DIR=<extracted disc> PS5MKWII_RETRO_DIR=<Retro Rewind> scripts/dock.sh 'PRODUCT=retro scripts/game_translate.sh'
#
# <extracted disc> is what `nodtool extract <image> <out>` writes (sys/main.dol, files/rel/StaticR.rel). The region is
# the one whose recomp.yml pins these exact files; anything else is refused.
# The output is translated game code: it stays in the cache volume (/cache/stage) and never goes in the repo.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/game_translate.sh" >&2; exit 2; }
[[ -f /game/sys/main.dol && -f /game/files/rel/StaticR.rel ]] || { echo "set PS5MKWII_GAME_DIR to the extracted disc" >&2; exit 2; }
upstream=/src/third_party/wiicompiled
[[ -d $upstream/runtime ]] || { echo "third_party/wiicompiled is empty: git submodule update --init" >&2; exit 2; }
# shellcheck source=scripts/product.sh
source /src/scripts/product.sh
if [[ $PRODUCT == retro ]]; then
    [[ -f /retro/RetroRewind6/Binaries/Code.pul ]] || { echo "set PS5MKWII_RETRO_DIR to the unpacked Retro Rewind" >&2; exit 2; }
fi
rm -rf "$ws"; mkdir -p "$ws/Assets" "$ws/logs"

# The workspace: the runtime with our PS5 patches (the translator reads runtime/src for native registrations), and the
# region projects. Aurora is staged by the build, not here: patches are applied to the runtime part only.
rsync -a "$upstream/runtime" "$upstream/projects" "$ws/"
for p in /src/ps5/patches/wiicompiled/*.patch; do
    (cd "$ws" && git apply -p1 --exclude='aurora-main/*' "$p")
done
cp /game/sys/main.dol /game/files/rel/StaticR.rel "$ws/Assets/"

# The project for this disc: pinned to these exact files (upstream's own helpers)
source "$upstream/Launcher/build-cache.sh"
project=$(mkw_resolve_project "$ws" "$ws/Assets") || { echo "not a supported, unmodified game" >&2; exit 1; }
region=$(mkw_project_pin "$project" region)
[[ -n $region ]] || { echo "no region in $project" >&2; exit 1; }
entry=$(grep -A1 '^  entry_points:' "$project" | sed -nE 's/^ *- *(0x[0-9A-Fa-f]+).*/\1/p')
[[ -n $entry ]] || { echo "no entry point in $project" >&2; exit 1; }
echo "project: ${project#"$ws/"}, region $region, entry $entry"

if [[ $PRODUCT == retro ]]; then
    # The signed online file for this disc (docs/ONLINE.md says where it comes from). The translator checks its signature.
    source_payload=/retro/wfc/$(mkw_retro_wfc_payload_file "$project")
    [[ -f $source_payload ]] || { echo "no online file at ${source_payload/#\/retro/PS5MKWII_RETRO_DIR}: see docs/ONLINE.md" >&2; exit 2; }
    # Both translations look for the mod's code where the project says it is
    mkdir -p "$ws/PulsarPacks/completed/RetroRewind/RetroRewind6/Binaries"
    cp /retro/RetroRewind6/Binaries/Code.pul "$ws/PulsarPacks/completed/RetroRewind/RetroRewind6/Binaries/"
fi

# The translator
/src/scripts/build_translator.sh

gen=$ws/generated
mkdir -p "$gen" "$ws/build/base"
step() { # name, translator arguments...
    local name=$1 t0=$SECONDS; shift
    (cd "$ws" && dotnet /cache/build/translator/Translator.Cli.dll "$@") > "$ws/logs/$name.log" 2>&1 \
        || { echo "$name failed:" >&2; tail -30 "$ws/logs/$name.log" >&2; exit 1; }
    echo "$name: $((SECONDS - t0)) s"
}
shards_now=(--emit-build-shards "$gen/build_shards" --native-source-dir "$ws/runtime/src")
[[ $PRODUCT == game ]] || shards_now=()
step translate translate-recursive "$entry" --project "$project" --outdir "$gen/functions" \
    --output-metadata "$gen/base_translation_output.json" --production-source-bundle "$gen/base_translation_sources.bin" \
    --no-function-files --prune-stale --threads "$(nproc)" \
    ${shards_now[@]+"${shards_now[@]}"}
step manifest emit-base-manifest --project "$project" --out "$ws/build/base" --functions-dir "$gen/functions" \
    --translation-output-metadata "$gen/base_translation_output.json" --region "$region"
if [[ $PRODUCT == retro ]]; then
    mod=$ws/build/mods/retro_rewind_full_cpp
    manifest=$(ls "$ws"/build/base/*manifest*.json | head -1)
    step translate-mod translate-mod --project "$project" --profile retro-rewind --base-manifest "$manifest" \
        --base-translation-output-metadata "$gen/base_translation_output.json" --code-pul /retro/RetroRewind6/Binaries/Code.pul \
        --mod-root /retro/RetroRewind6 --mod-name "Retro Rewind" --region "$region" --out "$mod" --emit-cpp \
        --threads "$(nproc)" --retro-wfc-payload "$source_payload"
fi
step data-init generate-data-init --project "$project"
if [[ $PRODUCT == retro ]]; then # its shards need the mod's own code too, so they come last
    step shards emit-build-shards --project "$project" --base-metadata "$gen/base_translation_output.json" \
        --base-functions-dir "$gen/functions" --native-source-dir "$ws/runtime/src" --out "$gen/build_shards" \
        --resolved-profile "$mod/resolved_dispatch_profile.json" --retro-cpp-dir "$mod/cpp"
fi

python3 -I - "$gen" <<'EOF'
import json, os, sys
gen = sys.argv[1]
m = json.load(open(os.path.join(gen, 'base_translation_output.json')))
print(f"functions translated: {len(m['functions'])}")
src = [os.path.join(d, f) for d, _, fs in os.walk(gen) for f in fs if f.endswith(('.cpp', '.h', '.hpp', '.inc'))]
cpp = sorted((os.path.getsize(p), os.path.relpath(p, gen)) for p in src if p.endswith('.cpp'))
if not m['functions'] or not cpp:
    sys.exit('nothing was translated')
lines = sum(open(p, 'rb').read().count(b'\n') for p in src)
print(f"C++: {len(cpp)} .cpp files, {len(src)} in all, {sum(map(os.path.getsize, src)) / 1e6:.1f} MB, {lines:,} lines")
print('largest: ' + ', '.join(f'{n} {s / 1e6:.1f} MB' for s, n in cpp[-3:]))
EOF
