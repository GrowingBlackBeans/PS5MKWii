#!/usr/bin/env bash
# Spike 2 part B, on the build machine: real aurora GX shaders -> WGSL -> Tint -> SPIR-V -> spirv-val.
#   scripts/dock.sh scripts/setup_tint.sh host     (once)
#   scripts/dock.sh scripts/aurora_shaders.sh
#
# 1 builds tools/aurora-shader-dump against WiiCompiled's pinned aurora (third_party/wiicompiled/aurora-main,
#   compiled unmodified) and the dependency versions WiiCompiled pins (abseil, fmt, xxHash, Tracy headers), with
#   Dawn's generated webgpu_cpp.h from the same Dawn commit as Tint;
# 2 runs it: build/shaders/gx/*.wgsl (generated from GX configurations written in the tool, not from any game);
# 3 compiles each with the host Tint to SPIR-V and validates it for Vulkan 1.1;
# 4 copies the SPIR-V beside Spike 2 (spikes/vulkan/aurora/, generated, git-ignored) for its pipeline test.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/aurora_shaders.sh" >&2; exit 2; }
aurora=/src/third_party/wiicompiled/aurora-main
[[ -f $aurora/lib/gx/shader.cpp ]] || { echo "aurora is not checked out: git -C third_party/wiicompiled submodule update --init aurora-main" >&2; exit 2; }
tint_build=/cache/build/tint-host
[[ -x $tint_build/tint ]] || { echo "run scripts/setup_tint.sh host first" >&2; exit 2; }
source /src/scripts/aurora_deps.sh
fetch_shader_deps
dawn_headers

# abseil's compiled parts that flat_hash_set/map need, built once
absl_lib=$deps/absl-host.a
if [[ ! -f $absl_lib ]]; then
    objs=(); mkdir -p "$deps/absl-obj"
    for f in container/internal/raw_hash_set.cc hash/internal/hash.cc hash/internal/city.cc \
             hash/internal/low_level_hash.cc base/internal/raw_logging.cc base/internal/throw_delegate.cc; do
        o=$deps/absl-obj/${f//\//_}.o
        clang++ -std=c++20 -O1 -I "$deps/abseil" -c "$deps/abseil/absl/$f" -o "$o"; objs+=("$o")
    done
    llvm-ar rcs "$absl_lib" "${objs[@]}"
fi

out=/cache/build/aurora-shader-dump
mkdir -p "$out"
# aurora's own shader generator and what it needs, unmodified; --gc-sections drops the GPU-object code the dump
# never reaches, so its WebGPU calls need no Dawn library.
srcs=(/src/tools/aurora-shader-dump/main.cpp /src/tools/aurora-shader-dump/host_shims.cpp
      "$aurora/lib/gx/shader.cpp" "$aurora/lib/gx/shader_info.cpp" "$aurora/lib/gx/attr_fmt.cpp"
      "$aurora/lib/logging.cpp" "$deps/xxhash/xxhash.c")
flags=(-std=c++20 -O1 -g0 -ffunction-sections -fdata-sections -w
       -I "$aurora/lib" -I "$aurora/include" "${webgpu_flags[@]}" -I "$deps/abseil" -I "$deps/fmt/include"
       -I "$deps/xxhash" -I "$deps/tracy/public" -DFMT_HEADER_ONLY=1
       -DAURORA -DTARGET_PC=1 -DAURORA_ENABLE_GX -DWEBGPU_DAWN -DRVL)   # as aurora_core.cmake sets them (Wii build)
objs=()
for s in "${srcs[@]}"; do
    o=$out/$(basename "$s").o
    case $s in *.c) clang -O1 -c "$s" -I "$deps/xxhash" -o "$o" ;; *) clang++ "${flags[@]}" -c "$s" -o "$o" ;; esac
    objs+=("$o")
done
clang++ -fuse-ld=lld -Wl,--gc-sections "${objs[@]}" "$absl_lib" -lpthread -o "$out/aurora-shader-dump"

wgsl=/src/build/shaders/gx
rm -rf "$wgsl"; mkdir -p "$wgsl"
"$out/aurora-shader-dump" "$wgsl"

spv=/src/spikes/vulkan/aurora
rm -rf "$spv"; mkdir -p "$spv"
for w in "$wgsl"/*.wgsl; do
    name=$(basename "$w" .wgsl)
    for pair in vs_main:vert fs_main:frag; do # aurora's two entry points, one SPIR-V module each
        ep=${pair%%:*} stage=${pair#*:}
        "$tint_build/tint" --format spirv --ep "$ep" --output-name "$spv/$name.$stage.spv" "$w"
        spirv-val --target-env vulkan1.1 "$spv/$name.$stage.spv"
        "$tint_build/tint" --format spirv --ep "$ep" --output-name /tmp/inspect.spv --dump-inspector-bindings "$w" > "$spv/$name.$stage.bindings.txt"
    done
    printf '%s: WGSL %s bytes -> SPIR-V %s + %s bytes, both valid for Vulkan\n' "$name" "$(stat -c %s "$w")" \
        "$(stat -c %s "$spv/$name.vert.spv")" "$(stat -c %s "$spv/$name.frag.spv")"
done

# 5 the header Spike 2 part B builds pipelines from
python3 -I /src/scripts/aurora_shaders_header.py "$spv" "$wgsl"

# 6 check every pipeline on the build machine (Mesa's software Vulkan, Khronos validation layer), before the console
clang++ -std=c++20 -O1 -Wall -I "$spv" /src/tools/aurora-pipeline-check/main.cpp -lvulkan -o /cache/build/aurora-pipeline-check
/cache/build/aurora-pipeline-check

# 7 our runtime compiler (ps5/tint_compile, which the console will use) must give the CLI's SPIR-V, word for word
tint_defs=(-DNDEBUG -DTINT_BUILD_GLSL_VALIDATOR=0 -DTINT_BUILD_GLSL_WRITER=0 -DTINT_BUILD_HLSL_WRITER=0
    -DTINT_BUILD_IR_BINARY=0 -DTINT_BUILD_IS_LINUX=1 -DTINT_BUILD_IS_MAC=0 -DTINT_BUILD_IS_WIN=0
    -DTINT_BUILD_MSL_WRITER=0 -DTINT_BUILD_NULL_WRITER=0 -DTINT_BUILD_SPV_READER=0 -DTINT_BUILD_SPV_WRITER=1
    -DTINT_BUILD_TINTD=0 -DTINT_BUILD_WGSL_READER=1 -DTINT_BUILD_WGSL_WRITER=1)
tint_libs=$(find "$tint_build" -name 'libtint*.a' -o -name 'libSPIRV-Tools*.a' -o -name 'libabsl*.a' | sort | tr '\n' ' ')
clang++ -std=c++20 -O1 "${tint_defs[@]}" -I /cache/deps/dawn -I /cache/deps/dawn/include -I /src/ps5 \
    /src/tools/tint-compile-check/main.cpp /src/ps5/tint_compile.cpp \
    -Wl,--start-group $tint_libs -Wl,--end-group -lpthread -o /cache/build/tint-compile-check
/cache/build/tint-compile-check "$wgsl" "$spv"
