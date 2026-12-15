#!/usr/bin/env bash
# Build one of our apps into a PS5 app folder, inside the build container.
#   scripts/dock.sh scripts/build_app.sh hello          (apps/hello)
#   scripts/dock.sh scripts/build_app.sh spikes/mem     (any folder with src/ and sce_sys/param.json)
#
# The pinned boilerplate (third_party/ps5-native-app-boilerplate) is never edited: it is copied to a staging
# tree in the cache volume, our app's src/, assets/ and param.json are overlaid there, and the boilerplate's own
# build compiles, links (lld fails on any unresolved import), fake-signs and assembles the folder.
# Output: build/out/<name>/<TITLE_ID>/ and its .zip, then checked by scripts/check_app.py.
set -euo pipefail
arg=${1:?usage: build_app.sh <name under apps/ | path to an app folder>}
if [[ $arg == */* ]]; then dir=$arg; else dir=apps/$arg; fi
[[ $dir =~ ^[a-z0-9-]+(/[a-z0-9-]+)*$ && -d /src/$dir/src && -f /src/$dir/sce_sys/param.json ]] ||
    { echo "no app at $dir (needs src/ and sce_sys/param.json)" >&2; exit 2; }
name=${arg//\//-}
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/build_app.sh $arg" >&2; exit 2; }

stage=/cache/stage/boilerplate
mkdir -p "$stage"
# --delete keeps the stage an exact copy, except the boilerplate's own caches (.deps, build) which we keep.
rsync -a --delete --exclude /.deps --exclude /build --exclude /dist --exclude /.git \
    /src/third_party/ps5-native-app-boilerplate/ "$stage/"
rm -rf "$stage/app" "$stage/dist"
mkdir -p "$stage/app"
cp -a "/src/$dir/src" "$stage/app/src"
# Apps that include "common/..." get the shared sources (apps/common) beside their own.
if grep -rqs '#include "common/' "/src/$dir/src"; then cp -a /src/apps/common "$stage/app/src/common"; fi
# Upstream files an app compiles as-is (paths relative to third_party/wiicompiled, one per line) are copied, never
# edited, into app/upstream/, which is put on the include path; the app's own sources #include what they compile.
includes=()
if [[ -f /src/$dir/upstream_sources.txt ]]; then
    mkdir -p "$stage/app/upstream"
    while read -r f; do
        [[ -z $f || $f == \#* ]] && continue
        cp "/src/third_party/wiicompiled/$f" "$stage/app/upstream/"
    done < "/src/$dir/upstream_sources.txt"
    includes=(APP_INCLUDE_PATHS=app/upstream)
fi
cp "/src/$dir/sce_sys/param.json" "$stage/app/param.json"
if [[ -d /src/$dir/assets ]]; then cp -a "/src/$dir/assets" "$stage/app/assets"; else mkdir "$stage/app/assets"; fi

make -C "$stage" app "${includes[@]}" APP_SOURCE_DIR=app/src APP_PARAM=app/param.json APP_SCE_SYS=sce_sys APP_ASSETS=app/assets \
    BUILD_JOBS="$(nproc)"

title_id=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["titleId"])' "$stage/app/param.json")
out=/src/build/out/$name
rm -rf "$out"; mkdir -p "$out"
cp -a "$stage/dist/$title_id" "$stage/dist/$title_id.zip" "$out/"
cp "$stage/build/llvm-pie.elf" "$out/$title_id-llvm-pie.elf"   # unstripped, for reading crash addresses
python3 -I /src/scripts/check_app.py "$out/$title_id"
