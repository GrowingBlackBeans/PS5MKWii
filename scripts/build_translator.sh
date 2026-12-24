#!/usr/bin/env bash
# Build WiiCompiled's translator into /cache/build/translator, as upstream builds it but from a patched copy
# (ps5/patches/translator): dotnet writes obj/ folders beside each project, and the submodule must stay untouched.
# Run inside the container; called by synthetic_recompile.sh and game_translate.sh.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container" >&2; exit 2; }
tsrc=/cache/stage/wiicompiled-translator
log=/cache/build/translator.build.log
rsync -a --delete --exclude .git --exclude aurora-main --exclude 'obj/' --exclude 'bin/' /src/third_party/wiicompiled/ "$tsrc/"
for p in /src/ps5/patches/translator/*.patch; do (cd "$tsrc" && git apply -p1 "$p"); done
dotnet build "$tsrc/translator/src/Translator.Cli/Translator.Cli.csproj" -c Release --disable-build-servers \
    -o /cache/build/translator > "$log" 2>&1 || { tail -20 "$log" >&2; exit 1; }
