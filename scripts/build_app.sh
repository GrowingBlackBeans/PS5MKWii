#!/usr/bin/env bash
# Build one of our apps (apps/<name>) into a PS5 app folder, inside the build container.
#   scripts/dock.sh scripts/build_app.sh hello
#
# The pinned boilerplate (third_party/ps5-native-app-boilerplate) is never edited: it is copied to a staging
# tree in the cache volume, our app's src/, assets/ and param.json are overlaid there, and the boilerplate's own
# build compiles, links (lld fails on any unresolved import), fake-signs and assembles the folder.
# Output: build/out/<name>/<TITLE_ID>/ and its .zip, then checked by scripts/check_app.py.
set -euo pipefail
name=${1:?usage: build_app.sh <app name under apps/>}
[[ $name =~ ^[a-z0-9-]+$ && -d /src/apps/$name ]] || { echo "no such app: apps/$name" >&2; exit 2; }
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/build_app.sh $name" >&2; exit 2; }

stage=/cache/stage/boilerplate
mkdir -p "$stage"
# --delete keeps the stage an exact copy, except the boilerplate's own caches (.deps, build) which we keep.
rsync -a --delete --exclude /.deps --exclude /build --exclude /dist --exclude /.git \
    /src/third_party/ps5-native-app-boilerplate/ "$stage/"
rm -rf "$stage/app" "$stage/dist"
mkdir -p "$stage/app"
cp -a "/src/apps/$name/src" "$stage/app/src"
cp "/src/apps/$name/sce_sys/param.json" "$stage/app/param.json"
if [[ -d /src/apps/$name/assets ]]; then cp -a "/src/apps/$name/assets" "$stage/app/assets"; else mkdir "$stage/app/assets"; fi

make -C "$stage" app APP_SOURCE_DIR=app/src APP_PARAM=app/param.json APP_SCE_SYS=sce_sys APP_ASSETS=app/assets \
    BUILD_JOBS="$(nproc)"

title_id=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["titleId"])' "$stage/app/param.json")
out=/src/build/out/$name
rm -rf "$out"; mkdir -p "$out"
cp -a "$stage/dist/$title_id" "$stage/dist/$title_id.zip" "$out/"
cp "$stage/build/llvm-pie.elf" "$out/$title_id-llvm-pie.elf"   # unstripped, for reading crash addresses
python3 -I /src/scripts/check_app.py "$out/$title_id"
