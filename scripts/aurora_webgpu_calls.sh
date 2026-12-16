#!/usr/bin/env bash
# Option A groundwork: the exact list of WebGPU calls aurora's renderer makes, and a check that each one is mapped.
#   scripts/dock.sh scripts/setup_tint.sh host     (once: fetches Dawn at aurora's commit)
#   scripts/dock.sh scripts/aurora_webgpu_calls.sh
#
# The compiler does the counting, not a text search. Every renderer source WiiCompiled builds into aurora (the
# aurora_core and aurora_gx lists in aurora's cmake files, Wii build, GX on, RmlUi off) is compiled, unmodified,
# against Dawn's webgpu_cpp.h from aurora's Dawn commit. webgpu_cpp.h is a thin inline wrapper over Dawn's C
# functions (wgpuDeviceCreateBuffer, ...), so the C functions an object file leaves undefined are exactly the
# WebGPU calls its code makes; nothing that is only declared, or never reached from code, is counted.
#
# Writes build/webgpu/calls.tsv (call, aurora files that make it). Then checks it against ps5/webgpu/map.tsv, our
# hand-written mapping of each call to Vulkan: a call with no row fails the check, so moving the aurora pin shows
# at once what new WebGPU use the translation layer must cover.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/aurora_webgpu_calls.sh" >&2; exit 2; }
aurora=/src/third_party/wiicompiled/aurora-main
[[ -f $aurora/lib/gx/shader.cpp ]] || { echo "aurora is not checked out: git -C third_party/wiicompiled submodule update --init aurora-main" >&2; exit 2; }
[[ -d /cache/deps/dawn/include ]] || { echo "run scripts/setup_tint.sh host first (it fetches Dawn)" >&2; exit 2; }
source /src/scripts/aurora_deps.sh
fetch_renderer_deps
dawn_headers

# The sources, read from aurora's own cmake lists so a pin move is followed automatically. RmlUi (off in
# WiiCompiled), Apple-only .mm files and headers are left out; the Wii build uses revolution/gx/GXTransform.cpp.
mapfile -t srcs < <(
    { grep -ohE 'lib/[A-Za-z0-9_/]+\.cpp' "$aurora/cmake/aurora_core.cmake" "$aurora/cmake/aurora_gx.cmake"
      echo lib/revolution/gx/GXTransform.cpp; } | grep -v '^lib/rmlui' | sort -u)

out=/cache/build/aurora-webgpu-calls
rm -rf "$out"; mkdir -p "$out"
flags=(-std=c++20 -O0 -g0 -w -c
       -I "$aurora/lib" -I "$aurora/include" "${webgpu_flags[@]}" -I "$deps/abseil" -I "$deps/fmt/include"
       -I "$deps/xxhash" -I "$deps/tracy/public" -I "$deps/sdl3/include" -I "$deps/imgui" -I "$deps/libpng"
       -I "$deps/sqlite" -I "$deps/zstd/lib" -DFMT_HEADER_ONLY=1
       # as aurora_core.cmake and aurora_gx.cmake set them for WiiCompiled's Linux build (Vulkan backend, zstd cache)
       -DAURORA -DTARGET_PC=1 -DAURORA_ENABLE_GX -DWEBGPU_DAWN -DRVL -DAURORA_CACHE_USE_ZSTD
       -DDAWN_ENABLE_BACKEND_VULKAN)
# aurora also builds Dear ImGui's WebGPU backend (cmake/AuroraDearImguiProvider.cmake), its debug overlay's renderer
imgui_backend=imgui:backends/imgui_impl_wgpu.cpp
srcs+=("$imgui_backend")
src_path() { case $1 in imgui:*) echo "$deps/imgui/${1#imgui:}" ;; *) echo "$aurora/$1" ;; esac; }
src_flags() { case $1 in imgui:*) echo -DIMGUI_IMPL_WEBGPU_BACKEND_DAWN '-DIMGUI_USER_CONFIG="aurora/imgui_config.h"' ;; esac; }
failed=()
for s in "${srcs[@]}"; do
    [[ -f $(src_path "$s") ]] || { echo "listed in aurora's cmake but missing: $s" >&2; failed+=("$s"); continue; }
    o=$out/${s//[:\/]/_}.o
    read -ra extra <<< "$(src_flags "$s")"
    if ! clang++ "${flags[@]}" "${extra[@]}" "$(src_path "$s")" -o "$o" 2> "$o.log"; then failed+=("$s"); fi
done
if ((${#failed[@]})); then
    for s in "${failed[@]}"; do echo "--- $s"; head -5 "$out/${s//[:\/]/_}.o.log" 2>/dev/null; done >&2
    echo "${#failed[@]} of ${#srcs[@]} sources did not compile; the list would be incomplete" >&2
    exit 1
fi

# call -> files. C WebGPU functions (wgpu*), plus anything from Dawn's own C++ API (dawn::native, a Dawn-only
# extra beyond WebGPU that option A must also stand in for), demangled.
mkdir -p /src/build/webgpu
for s in "${srcs[@]}"; do
    llvm-nm --undefined-only --just-symbol-name "$out/${s//[:\/]/_}.o" | llvm-cxxfilt-18 |
        { grep -E '^wgpu[A-Z]|^dawn::' || true; } | sed 's/(.*//' | sed "s|\$|	$s|"
done | sort -u | awk -F'\t' '{if ($1 in f) f[$1] = f[$1] "," $2; else f[$1] = $2} END {for (c in f) print c "\t" f[c]}' |
    sort > /src/build/webgpu/calls.tsv
echo "$(wc -l < /src/build/webgpu/calls.tsv) distinct WebGPU calls in ${#srcs[@]} aurora sources -> build/webgpu/calls.tsv"

python3 -I /src/scripts/webgpu_map_check.py /src/build/webgpu/calls.tsv /src/ps5/webgpu/map.tsv
