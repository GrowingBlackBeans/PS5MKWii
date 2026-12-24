#!/usr/bin/env bash
# Build the PS5's own graphics driver (RADV with the PS5 winsys, at scripts/setup_vulkan.sh's pin) for the build machine,
# with Mesa's assertions on. It records everything and runs nothing on a GPU: mihawk-99's "host model".
#   scripts/dock.sh scripts/setup_radv_host.sh      (after setup_vulkan.sh; about a minute)
# Then VK_DRIVER_FILES=/cache/build/radv-host/src/amd/vulkan/radeon_devenv_icd.<arch>.json runs any Vulkan program on it
# (NIR_DEBUG=novalidate keeps shader compiles quick). tools/radv-host/host-model.patch, for this build only, lets it
# build on arm64, leaves untouchable memory after each buffer in the shaders' address window (on the PS5 a write past
# one crashes; the model placed them side by side), and FAKE_GPU_MS=<n> makes each submission take that long.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/setup_radv_host.sh" >&2; exit 2; }
work=/cache/deps/PS5_Vulkan/.deps/work src=/cache/build/radv-host-src out=/cache/build/radv-host
[[ -f $work/radv-src/.revision && -x $work/radv-clc-bin/mesa_clc ]] || { echo "run scripts/setup_vulkan.sh first" >&2; exit 2; }
rsync -a --delete --checksum "$work/radv-src/" "$src.new/"
(cd "$src.new" && GIT_CEILING_DIRECTORIES=/cache/build git apply -p1 /src/tools/radv-host/host-model.patch)
rsync -a --delete --checksum "$src.new/" "$src/"
export PATH=$work/radv-clc-bin:$PATH
[[ -f $out/build.ninja ]] || meson setup "$out" "$src" -Dvulkan-drivers=amd -Dgallium-drivers= -Dplatforms= -Dradv-winsys=ps5 \
    -Dllvm=disabled -Damd-use-llvm=false -Dvideo-codecs= -Dbuildtype=debugoptimized -Db_ndebug=false -Dglx=disabled \
    -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dvalgrind=disabled \
    -Dlibunwind=disabled -Dzstd=disabled -Dzlib=enabled --force-fallback-for=zlib -Dexpat=disabled -Dxmlconfig=disabled \
    -Dshader-cache=enabled -Dbuild-tests=false -Dvulkan-layers= -Dtools= -Dmesa-clc=system > "$out.setup.log" 2>&1 ||
    { tail -20 "$out.setup.log" >&2; exit 1; }
ninja -C "$out" -j "$(($(nproc) - 1))" > "$out.log" 2>&1 || { grep -E 'error|FAILED' "$out.log" | cut -c1-200 | head -20 >&2; exit 1; }
ls "$out"/src/amd/vulkan/radeon_devenv_icd.*.json
