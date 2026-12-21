#!/usr/bin/env bash
# Check PS5MKWii's WebGPU layer (ps5/webgpu, option A) on the build machine, then compile it for the PS5:
#   scripts/dock.sh scripts/setup_tint.sh host     (once: fetches Dawn, for its generated webgpu.h)
#   scripts/dock.sh scripts/webgpu_layer_check.sh
#
# 1 builds the layer with Dawn's own generated webgpu.h (aurora's Dawn commit) and tools/webgpu-layer-check, which drives
#   it through Dawn's C++ API the way aurora does;
# 2 runs it on Mesa's software Vulkan (lavapipe) with Khronos's validation layer and synchronization validation on, and
#   fails on any failed check or any validation message;
# 3 proves the validation layer was really loaded (the loader's own report);
# 4 compiles the layer for the PS5 with the full-route compiler and RADV's Vulkan headers.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/webgpu_layer_check.sh" >&2; exit 2; }
source /src/scripts/aurora_deps.sh
[[ -d /cache/deps/dawn/include ]] || { echo "run scripts/setup_tint.sh host first (it fetches Dawn)" >&2; exit 2; }
dawn_headers
out=/cache/build/webgpu-layer-check
# Saved SPIR-V is named after Tint's version: the name must move with the pin.
tint_commit=$(python3 -I -c 'import json; print(json.load(open("/src/port_config.json"))["renderer"]["tint"]["dawn_commit"])')
grep -q "dawn-$tint_commit-" /src/ps5/tint_compile.hpp || { echo "ps5/tint_compile.hpp: output_version is not Tint's pinned commit" >&2; exit 1; }
mkdir -p "$out"
sources=(/src/ps5/webgpu/src/vk.cpp /src/ps5/webgpu/src/instance.cpp /src/ps5/webgpu/src/device.cpp
         /src/ps5/webgpu/src/buffer.cpp /src/ps5/webgpu/src/surface.cpp /src/ps5/webgpu/src/texture.cpp
         /src/ps5/webgpu/src/shader.cpp /src/ps5/webgpu/src/bindgroup.cpp /src/ps5/webgpu/src/pipeline.cpp /src/ps5/webgpu/src/pass.cpp /src/ps5/webgpu/src/dawn_native.cpp
         /src/ps5/tint_compile.cpp)
# Tint, for shader modules: its headers with the definitions Tint's own build uses (as scripts/build_full.sh), and the
# host build's libraries (scripts/setup_tint.sh host); the PS5 compile below uses the same headers.
[[ -f /cache/build/tint-host/src/tint/libtint_api.a ]] || { echo "run scripts/setup_tint.sh host first" >&2; exit 2; }
tint_flags=(-I /cache/deps/dawn -I /src/ps5 -DNDEBUG -DTINT_BUILD_GLSL_VALIDATOR=0 -DTINT_BUILD_GLSL_WRITER=0
    -DTINT_BUILD_HLSL_WRITER=0 -DTINT_BUILD_IR_BINARY=0 -DTINT_BUILD_IS_LINUX=1 -DTINT_BUILD_IS_MAC=0
    -DTINT_BUILD_IS_WIN=0 -DTINT_BUILD_MSL_WRITER=0 -DTINT_BUILD_NULL_WRITER=0 -DTINT_BUILD_SPV_READER=0
    -DTINT_BUILD_SPV_WRITER=1 -DTINT_BUILD_TINTD=0 -DTINT_BUILD_WGSL_READER=1 -DTINT_BUILD_WGSL_WRITER=1)
mapfile -t tint_libs < <(find /cache/build/tint-host -name '*.a' | sort)
flags=(-std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-missing-field-initializers "${webgpu_flags[@]}" -I /src/ps5/webgpu/src
       -I /src/ps5/webgpu/include
       "${tint_flags[@]}")
link=(-Wl,--start-group "${tint_libs[@]}" -Wl,--end-group -lvulkan -lpthread)
# Objects once, for both binaries below (Tint's headers make each compile slow).
# Four at a time; the first failure stops the check.
four_at_a_time() { while (($(jobs -rp | wc -l) >= 4)); do wait -n || exit 1; done; }
all_done() { while (($(jobs -p | wc -l))); do wait -n || exit 1; done; }
objs=()
for src in "${sources[@]}"; do
    o=$out/host-$(basename "$src").o; objs+=("$o")
    rm -f "$o"; four_at_a_time
    clang++ "${flags[@]}" -c "$src" -o "$o" &
done
all_done
for o in "${objs[@]}"; do [[ -f $o ]] || exit 1; done
clang++ "${flags[@]}" /src/tools/webgpu-layer-check/main.cpp "${objs[@]}" "${link[@]}" -o "$out/check"
# aurora's own GX shaders (scripts/aurora_shaders.sh: generated from GX setups written in the tool, not from a game).
export PS5WGPU_WGSL_DIR=/src/build/shaders/gx
ls "$PS5WGPU_WGSL_DIR"/*.wgsl > /dev/null 2>&1 || { echo "run scripts/aurora_shaders.sh first (aurora's GX shaders)" >&2; exit 2; }

export VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
export VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
"$out/check" > "$out/run.log" 2>&1 || true
cat "$out/run.log"
if grep -qE 'Validation (Error|Warning)|VUID-|SYNC-HAZARD' "$out/run.log"; then
    echo "the validation layer reported problems (above)" >&2
    exit 1
fi
grep -q 'all checks passed' "$out/run.log" || exit 1

# The validation layer must really have been there for "quiet" to mean anything.
VK_LOADER_DEBUG=layer "$out/check" > "$out/loader.log" 2>&1 || true
grep -qE 'Insert instance layer "VK_LAYER_KHRONOS_validation"' "$out/loader.log" \
    || { echo "the validation layer was not loaded: the run proves less than it claims" >&2; exit 1; }
# And it must catch the kind of mistake this layer could make: a build with every barrier removed must be reported.
nb_objs=()
for src in "${sources[@]}"; do
    o=$out/host-nb-$(basename "$src").o
    if [[ $src == */vk.cpp ]]; then clang++ "${flags[@]}" -DPS5WGPU_TEST_NO_BARRIERS -c "$src" -o "$o"; else o=$out/host-$(basename "$src").o; fi
    nb_objs+=("$o")
done
clang++ "${flags[@]}" /src/tools/webgpu-layer-check/main.cpp "${nb_objs[@]}" "${link[@]}" -o "$out/check-no-barriers"
"$out/check-no-barriers" > "$out/no-barriers.log" 2>&1 || true
hazards=$(grep -c 'SYNC-HAZARD' "$out/no-barriers.log" || true)
[[ $hazards -gt 0 ]] || { echo "synchronization validation missed a build with no barriers: it proves nothing" >&2; exit 1; }
# The validation layer stops repeating a message after a few, so the count does not grow with the checks: the compute
# passes are proven by name instead.
grep -q 'vkCmdDispatch' "$out/no-barriers.log" \
    || { echo "synchronization validation reported no hazard at a dispatch without barriers" >&2; exit 1; }
echo "validation layer loaded, synchronization validation on: no messages (a build with no barriers draws $hazards hazard reports)"

# For the PS5: the full-route compiler, RADV's Vulkan headers.
pv=/cache/deps/PS5_Vulkan
for src in "${sources[@]}"; do
    rm -f "$out/ps5-$(basename "$src").o"; four_at_a_time
    PS5_PAYLOAD_SDK=$pv/.deps/native/ps5-payload-sdk sh "$pv/tooling/prospero-clang18" -std=c++20 -O2 -Wall -Wextra \
        -Werror -Wno-missing-field-initializers -fexceptions -frtti "${webgpu_flags[@]}" -I /src/ps5/webgpu/src -I /src/ps5/webgpu/include "${tint_flags[@]}" \
        -I "$pv/.deps/native/radv-release/include" -c "$src" -o "$out/ps5-$(basename "$src").o" &
done
all_done
for src in "${sources[@]}"; do [[ -f $out/ps5-$(basename "$src").o ]] || exit 1; done
echo "WebGPU layer: compiles for the PS5 (${#sources[@]} files)"

# Progress against aurora's calls (build/webgpu/calls.tsv, from scripts/aurora_webgpu_calls.sh): which the layer defines.
if [[ -f /src/build/webgpu/calls.tsv ]]; then
    cut -f1 /src/build/webgpu/calls.tsv | sort -u > "$out/calls.txt"
    # Demangled, so the one C++ call (Dawn's DawnInstanceDescriptor constructor) matches by name too.
    llvm-nm-18 --defined-only --extern-only --just-symbol-name --demangle "$out"/ps5-*.o | sed 's/()$//' | sort -u \
        > "$out/defined.txt"
    done_count=$(comm -12 "$out/calls.txt" "$out/defined.txt" | wc -l)
    echo "aurora's WebGPU calls the layer defines: $done_count of $(wc -l < "$out/calls.txt")"
    comm -12 "$out/calls.txt" "$out/defined.txt" > /src/build/webgpu/implemented.txt
fi
