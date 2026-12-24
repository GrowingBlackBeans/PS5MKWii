#!/usr/bin/env bash
# Check that our WebGPU layer's descriptor pools can be filled without a write past their memory (the crash of console
# runs 2026-12-24/01 and 02), on the PS5's own driver built for this machine:
#   scripts/dock.sh scripts/setup_radv_host.sh && scripts/dock.sh scripts/descriptor_pool_check.sh
# Uses scripts/webgpu_layer_check.sh's objects, with bindgroup.cpp compiled afresh.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/descriptor_pool_check.sh" >&2; exit 2; }
source /src/scripts/aurora_deps.sh
dawn_headers
layer=/cache/build/webgpu-layer-check out=/cache/build/descriptor-pool-check
icd=$(ls /cache/build/radv-host/src/amd/vulkan/radeon_devenv_icd.*.json 2>/dev/null) || { echo "run scripts/setup_radv_host.sh first" >&2; exit 2; }
[[ -f $layer/host-vk.cpp.o ]] || { echo "run scripts/webgpu_layer_check.sh first" >&2; exit 2; }
mkdir -p "$out"
flags=(-std=c++20 -O1 -g -Wall -Wextra -Wno-missing-field-initializers "${webgpu_flags[@]}" -I /src/ps5/webgpu/src -I /src/ps5/webgpu/include)
clang++ "${flags[@]}" -c /src/ps5/webgpu/src/bindgroup.cpp -o "$out/bindgroup.o"
clang++ "${flags[@]}" -c /src/tools/descriptor-pool-check/main.cpp -o "$out/main.o"
objs=(); for o in "$layer"/host-*.cpp.o; do [[ $o == */host-bindgroup.cpp.o || $o == */host-nb-* ]] || objs+=("$o"); done
mapfile -t tint < <(find /cache/build/tint-host -name '*.a' | sort)
clang++ "$out/main.o" "$out/bindgroup.o" "${objs[@]}" -Wl,--start-group "${tint[@]}" -Wl,--end-group -lvulkan -lpthread -o "$out/check"
export VK_DRIVER_FILES=$icd NIR_DEBUG=novalidate MESA_SHADER_CACHE_DISABLE=1
failed=0 runs=8
for seed in $(seq "$runs"); do
    r=0; "$out/check" "$seed" > "$out/run.log" 2>&1 || r=$?
    ((r == 0)) || { failed=$((failed + 1)); echo "FAIL seed $seed: status $r $(grep -v '^ac_compute' "$out/run.log" | tail -1)"; }
done
echo "descriptor pools: $((runs - failed)) of $runs random mixes filled their pools without a fault"
((failed == 0))
