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
mkdir -p "$out"
sources=(/src/ps5/webgpu/src/vk.cpp /src/ps5/webgpu/src/instance.cpp /src/ps5/webgpu/src/device.cpp
         /src/ps5/webgpu/src/buffer.cpp /src/ps5/webgpu/src/surface.cpp /src/ps5/webgpu/src/texture.cpp)
flags=(-std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-missing-field-initializers "${webgpu_flags[@]}" -I /src/ps5/webgpu/src)
clang++ "${flags[@]}" /src/tools/webgpu-layer-check/main.cpp "${sources[@]}" -lvulkan -lpthread -o "$out/check"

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
clang++ "${flags[@]}" -DPS5WGPU_TEST_NO_BARRIERS /src/tools/webgpu-layer-check/main.cpp "${sources[@]}" -lvulkan -lpthread \
    -o "$out/check-no-barriers"
"$out/check-no-barriers" > "$out/no-barriers.log" 2>&1 || true
hazards=$(grep -c 'SYNC-HAZARD' "$out/no-barriers.log" || true)
[[ $hazards -gt 0 ]] || { echo "synchronization validation missed a build with no barriers: it proves nothing" >&2; exit 1; }
echo "validation layer loaded, synchronization validation on: no messages (a build with no barriers draws $hazards hazard reports)"

# For the PS5: the full-route compiler, RADV's Vulkan headers.
pv=/cache/deps/PS5_Vulkan
for src in "${sources[@]}"; do
    PS5_PAYLOAD_SDK=$pv/.deps/native/ps5-payload-sdk sh "$pv/tooling/prospero-clang18" -std=c++20 -O2 -Wall -Wextra \
        -Werror -Wno-missing-field-initializers -fexceptions -frtti "${webgpu_flags[@]}" -I /src/ps5/webgpu/src \
        -I "$pv/.deps/native/radv-release/include" -c "$src" -o "$out/ps5-$(basename "$src").o"
done
echo "WebGPU layer: compiles for the PS5 (${#sources[@]} files)"

# Progress against aurora's calls (build/webgpu/calls.tsv, from scripts/aurora_webgpu_calls.sh): which the layer defines.
if [[ -f /src/build/webgpu/calls.tsv ]]; then
    cut -f1 /src/build/webgpu/calls.tsv | sort -u > "$out/calls.txt"
    llvm-nm-18 --defined-only --extern-only --just-symbol-name "$out"/ps5-*.o | sort -u > "$out/defined.txt"
    done_count=$(comm -12 "$out/calls.txt" "$out/defined.txt" | wc -l)
    echo "aurora's WebGPU calls the layer defines: $done_count of $(wc -l < "$out/calls.txt")"
    comm -12 "$out/calls.txt" "$out/defined.txt" > /src/build/webgpu/implemented.txt
fi
