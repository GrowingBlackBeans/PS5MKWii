#!/usr/bin/env bash
# Fetch mihawk-99's PS5 Vulkan stack at pinned commits and build RADV (release: no Mesa assertions) for the PS5.
#   scripts/dock.sh scripts/setup_vulkan.sh            (long the first time; later runs reuse everything)
#
# Lives in the cache volume (/cache/deps), side by side as PS5_Vulkan's scripts expect:
#   /cache/deps/PS5_Vulkan        build and link recipes (tools/build-radv.sh, tools/radv-link.sh), native tooling
#   /cache/deps/PS5_PayloadSDK    the payload SDK fork + libps5platform (memfd, shm, exec memory, ucontext)
#   /cache/deps/PS5_Mesa          Mesa 26.2 with the PS5 winsys and the VideoOut WSI
# Output: /cache/deps/PS5_Vulkan/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a (+ PROVENANCE.txt)
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/setup_vulkan.sh" >&2; exit 2; }

# Pins (also in port_config.json). PS5_Vulkan's own scripts pin the Mesa and SDK revisions below.
vulkan_rev=7f492b4
mesa_rev=1ba9874f478657ccf6da72ce55f0260164cc0bd0
sdk_rev=b83202be73e930050e00de0f1b4d9ec46c0391bf

deps=/cache/deps
mkdir -p "$deps"
fetch() { # name url rev [--filter]
    local dir=$deps/$1
    if [[ ! -d $dir/.git ]]; then git clone -q ${4:-} "$2" "$dir"; fi
    git -C "$dir" cat-file -e "$3^{commit}" 2>/dev/null || git -C "$dir" fetch -q origin "$3"
    git -C "$dir" -c advice.detachedHead=false checkout -q "$3"
    echo "==> $1 at $(git -C "$dir" rev-parse --short=12 HEAD)"
}
fetch PS5_Vulkan https://github.com/mihawk-99/PS5_Vulkan.git "$vulkan_rev"
fetch PS5_PayloadSDK https://github.com/mihawk-99/PS5_PayloadSDK.git "$sdk_rev"
# Mesa's history is large: fetch blobs on demand (git archive of one revision is all the build reads).
fetch PS5_Mesa https://github.com/mihawk-99/PS5_Mesa.git "$mesa_rev" --filter=blob:none

grep -q "mesa_revision=\${PS5_MESA_REVISION:-$mesa_rev}" "$deps/PS5_Vulkan/tools/build-radv.sh" ||
    { echo "PS5_Vulkan $vulkan_rev pins another Mesa revision than $mesa_rev: update the pins" >&2; exit 1; }

cd "$deps/PS5_Vulkan"
bash tools/setup-native-dependencies.sh >/dev/null
time bash tools/build-radv.sh release
cat .deps/native/radv-release/PROVENANCE.txt
