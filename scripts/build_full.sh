#!/usr/bin/env bash
# Build an app on the full route: C++ with exceptions and RTTI, static libc++/libc++abi/libunwind, and
# mihawk-99's platform layer (libps5platform: direct-memory heap, threads, memfd_create, clock_nanosleep, ...),
# optionally with RADV (Vulkan). This is the route WiiCompiled's runtime will take. Inside the container:
#   scripts/dock.sh scripts/build_full.sh spikes/threads
#
# An app folder has src/ (.c/.cpp), sce_sys/param.json, and optionally:
#   upstream_sources.txt   files of third_party/wiicompiled copied unchanged onto the include path
#   vulkan                 (empty file) link RADV and the AGC import stubs
#   shaders/*.vert|frag|comp  GLSL compiled to SPIR-V arrays in shaders.h (needs the vulkan marker)
#   prebuild.sh            sourced before compiling; may add to the objects array, and to app_files the files and
#                          folders to copy beside eboot.bin (/app0 on the console)
# It includes "common/..." to get apps/common.
#
# The recipe is PS5_Vulkan's (tools/build-radv-title.sh, tools/radv-link.sh, Copyright (C) 2026 Mihawk-99,
# GPL-3.0-or-later), run from the pinned checkout in /cache/deps (scripts/setup_vulkan.sh), with our sources.
# Output: build/out/<name>/<TITLE_ID>/, checked by scripts/check_app.py.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/build_full.sh <app>" >&2; exit 2; }
arg=${1:?usage: build_full.sh <name under apps/ | path to an app folder>}
if [[ $arg == */* ]]; then dir=$arg; else dir=apps/$arg; fi
[[ $dir =~ ^[a-z0-9-]+(/[a-z0-9-]+)*$ && -d /src/$dir/src && -f /src/$dir/sce_sys/param.json ]] ||
    { echo "no app at $dir (needs src/ and sce_sys/param.json)" >&2; exit 2; }
name=${arg//\//-}

pv=/cache/deps/PS5_Vulkan
sdk_root=$pv/.deps/native/ps5-payload-sdk
archive=$pv/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a
native=$pv/tooling/native
tool=$pv/build/host/ps5-native-tool
[[ -f $archive && -x $sdk_root/bin/prospero-lld ]] || { echo "run scripts/setup_vulkan.sh first" >&2; exit 2; }
if [[ ! -x $tool ]]; then # PS5_Vulkan's host tool (PS5 ELF conversion, FSELF), compiled as its tools/build.sh does
    zlib_a=$(find "$pv/.deps/native/zlib/root" -name libz.a -print -quit)
    mkdir -p "$(dirname "$tool")"
    c++ -std=c++20 -O2 -Wall -Wextra -I "$pv/.deps/native/zlib/root/usr/include" \
        "$native/native_app_builder.cpp" "$native/self_container.cpp" "$native/elf_object.cpp" \
        "$native/sce_module_writer.cpp" "$zlib_a" -o "$tool"
fi
module_sdk=0x02000009 companion_sdk=0x08050001 fself_magic=0x1D3D154F

work=/cache/full/$name
rm -rf "$work"; mkdir -p "$work/obj" "$work/stubs" "$work/gen" "$work/src" "$work/upstream"
cp -a "/src/$dir/src/." "$work/src/"
if grep -rqs '#include "common/' "/src/$dir/src"; then cp -a /src/apps/common "$work/src/common"; fi
if [[ -f /src/$dir/upstream_sources.txt ]]; then
    while read -r f; do
        [[ -z $f || $f == \#* ]] && continue
        cp "/src/third_party/wiicompiled/$f" "$work/upstream/"
    done < "/src/$dir/upstream_sources.txt"
fi
vulkan=false; [[ -f /src/$dir/vulkan ]] && vulkan=true

cc() { PS5_PAYLOAD_SDK="$sdk_root" USE_CCACHE=1 sh "$pv/tooling/prospero-clang18" "$@"; }
includes=(-I "$work/src" -I "$work/upstream" -I "$work/gen")
$vulkan && includes+=(-I "$pv/.deps/native/radv-release/include")
# Generated, git-ignored inputs an app may have (Spike 2's aurora shaders, from scripts/aurora_shaders.sh)
[[ -d /src/$dir/aurora ]] && includes+=(-I "/src/$dir/aurora")
# Apps with a `tint` marker compile WGSL on the console: ps5/tint_compile.cpp and Tint's PS5 libraries
# (scripts/setup_tint.sh ps5). The definitions are the ones Tint's own build uses.
tint=false; [[ -f /src/$dir/tint ]] && tint=true
tint_libs=()
if $tint; then
    [[ -f /cache/build/tint-ps5/src/tint/libtint_api.a ]] || { echo "run scripts/setup_tint.sh ps5 first" >&2; exit 2; }
    includes+=(-I /cache/deps/dawn -I /cache/deps/dawn/include -I /src/ps5 -DSPIKE_TINT=1
        -DNDEBUG -DTINT_BUILD_GLSL_VALIDATOR=0 -DTINT_BUILD_GLSL_WRITER=0 -DTINT_BUILD_HLSL_WRITER=0
        -DTINT_BUILD_IR_BINARY=0 -DTINT_BUILD_IS_LINUX=1 -DTINT_BUILD_IS_MAC=0 -DTINT_BUILD_IS_WIN=0
        -DTINT_BUILD_MSL_WRITER=0 -DTINT_BUILD_NULL_WRITER=0 -DTINT_BUILD_SPV_READER=0 -DTINT_BUILD_SPV_WRITER=1
        -DTINT_BUILD_TINTD=0 -DTINT_BUILD_WGSL_READER=1 -DTINT_BUILD_WGSL_WRITER=1)
    cp /src/ps5/tint_compile.cpp "$work/src/"
    mapfile -t tint_libs < <(find /cache/build/tint-ps5 -name '*.a' | sort)
fi

if $vulkan && compgen -G "/src/$dir/shaders/*" > /dev/null; then
    : > "$work/gen/shaders.h"
    for s in /src/$dir/shaders/*; do
        base=$(basename "$s"); var=shader_${base//./_}
        glslangValidator -V --target-env vulkan1.0 --vn "$var" "$s" -o "$work/gen/$base.h" > /dev/null
        cat "$work/gen/$base.h" >> "$work/gen/shaders.h"
    done
fi

objects=() app_files=()
# An app may make objects of its own: its prebuild.sh is sourced here, with cc, $work, $pv, $sdk_root and this
# objects array (spikes/platform-tests builds WiiCompiled's platform tests this way).
if [[ -f /src/$dir/prebuild.sh ]]; then
    # shellcheck source=/dev/null
    source "/src/$dir/prebuild.sh"
fi
# BOOT_TRACE=1: a breadcrumb trail of the app's start in /data/ps5mkwii/boot-trace.txt (ps5/diagnostics/boot_trace.c),
# for a crash before the app's own log. It runs the startup routines itself and wraps main; never in a normal build.
if [[ ${BOOT_TRACE:-0} == 1 ]]; then
    cc -std=c11 -O2 -Wall -Wextra -c /src/ps5/diagnostics/boot_trace.c -o "$work/obj/ps5_boot_trace.o"
    rm -f "$work/obj/libps5mkwii_boot_trace.a"
    cc -std=c++20 -O2 -Wall -Wextra -fexceptions -frtti -c /src/ps5/diagnostics/boot_trace_terminate.cpp \
        -o "$work/obj/ps5_boot_trace_terminate.o"
    llvm-ar-18 rcs "$work/obj/libps5mkwii_boot_trace.a" "$work/obj/ps5_boot_trace.o" "$work/obj/ps5_boot_trace_terminate.o"
    objects+=(--whole-archive "$work/obj/libps5mkwii_boot_trace.a" --no-whole-archive)
    LINK_EXTRA="${LINK_EXTRA:-} --wrap=main"
    echo "BOOT_TRACE: breadcrumb trail built in (/data/ps5mkwii/boot-trace.txt)"
fi
while IFS= read -r -d '' s; do
    rel=${s#"$work/"}; o=$work/obj/${rel//\//_}.o
    case $s in
        *.c) cc -std=c11 -O2 -Wall -Wextra -ffunction-sections -fdata-sections "${includes[@]}" -c "$s" -o "$o" ;;
        *) cc -std=c++20 -O2 -Wall -Wextra -Wno-missing-field-initializers -fexceptions -frtti -ffunction-sections -fdata-sections \
               "${includes[@]}" -c "$s" -o "$o" ;;
    esac
    objects+=("$o")
done < <(find "$work/src" -type f \( -name '*.c' -o -name '*.cc' -o -name '*.cpp' \) -print0 | sort -z)
for n in app_crt app_cpp_runtime; do
    cc -std=c++20 -O2 -Wall -Wextra -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections \
        -c "$native/$n.cpp" -o "$work/obj/$n.o"
done

stub_inputs=() stub_args=()
if $vulkan; then
    for pair in libSceAgc:vendor/ps5/sdk/stubs/agc_canary_link_stub.c \
                libSceAgcDriver:vendor/ps5/sdk/stubs/agc_driver_canary_link_stub.c; do
        lib=${pair%%:*} src=${pair#*:}
        cc -std=c11 -O2 -fPIC -c "$pv/$src" -o "$work/obj/${lib}_stub.o"
        "$sdk_root/bin/prospero-lld" --shared -soname "$lib.prx" -o "$work/stubs/$lib.so" "$work/obj/${lib}_stub.o"
        stub_inputs+=("$work/stubs/$lib.so"); stub_args+=(--stub "$work/stubs/$lib.so")
    done
fi

# Clang's x86_64 builtins archive, which radv-link.sh links for __emutls_get_address. An arm64 host has none, so
# build the parts titles need from LLVM 18.1.8's compiler-rt sources, pinned by hash (emutls as EglantinePS5 pins it,
# and the x86 CPU model), with the PS5
# compiler. It is put where radv-link.sh looks; the container is fresh each run, so this runs every build (<1 s).
builtins="$(clang-18 --print-resource-dir)/lib/linux/libclang_rt.builtins-x86_64.a"
if [[ ! -f $builtins ]]; then
    crt=/cache/deps/compiler-rt-18.1.8
    mkdir -p "$crt"
    while read -r f h; do
        mkdir -p "$(dirname "$crt/$f")"
        if [[ ! -f $crt/$f ]] || ! echo "$h  $crt/$f" | sha256sum --check --status; then
            curl -fsSL "https://raw.githubusercontent.com/llvm/llvm-project/llvmorg-18.1.8/compiler-rt/lib/builtins/$f" \
                -o "$crt/$f"
            echo "$h  $crt/$f" | sha256sum --check --quiet
        fi
    done <<'PINS'
emutls.c a4437f3e329a0835adbc7df38e36df12f358d05c073b11813c409f849c2345d2
int_endianness.h ec5175561075845b7b16a92ad5ecdfd42a284de2736dd07e4ca7011b75c37709
int_lib.h b31130f10484636895daa13b91b63d47ea82b45547f29e4dd136b48a67854d30
int_types.h 26517abcfb05e989f4ac18b38779bc118637e0a5b3e44536c3733cc47b33026e
int_util.h 63d06198ab720a75c20bfd84be895c2746581b129168bae6201e7384bbb0473b
cpu_model/x86.c 76e43483ff498d8849b933d04e63d9710bca1ae7624057a044bb117b6477aa51
cpu_model/cpu_model.h cfb51c855bbffc0216e21f64a0f792d0354a6f07e693c56564a309bbe2e17757
PINS
    cc -std=c11 -O2 -fPIC -c "$crt/emutls.c" -o "$work/obj/emutls.o"
    cc -std=c11 -O2 -fPIC -c "$crt/cpu_model/x86.c" -o "$work/obj/cpu_model_x86.o"   # __cpu_model, Mesa's CPU checks
    mkdir -p "$(dirname "$builtins")"
    llvm-ar-18 rcs "$builtins" "$work/obj/emutls.o" "$work/obj/cpu_model_x86.o"
fi

# shellcheck source=/dev/null
source "$pv/tools/radv-link.sh"
radv_link_recipe "$pv" "$sdk_root" "$archive" || exit 2
inputs=("${radv_link_inputs[@]}")
if ! $vulkan; then # same libraries, without the RADV archive
    inputs=(); skip=0
    for x in "${radv_link_inputs[@]}"; do
        if [[ $x == --whole-archive ]]; then skip=1; continue; fi
        if [[ $skip == 1 ]]; then skip=2; continue; fi
        if [[ $skip == 2 && $x == --no-whole-archive ]]; then skip=0; continue; fi
        inputs+=("$x")
    done
fi
# --no-dynamic-linker: Mesa's entrypoint tables reference optional driver functions as undefined weak symbols, which
# must resolve to 0. lld 18 would export them as imports the packager has no stub for; this flag stops that (it
# otherwise only drops PT_INTERP, which the PS5 link script has none of). Learned from EglantinePS5's
# tools/link-headless-native.sh; lld 21+ behaves this way by default.
# LINK_EXTRA (optional): more linker flags, e.g. --error-limit=0 to list every undefined symbol.
read -ra link_extra <<< "${LINK_EXTRA:-}"
"$sdk_root/bin/prospero-lld" "${radv_linker_script[@]}" --eh-frame-hdr --no-dynamic-linker "${radv_link_flags[@]}" \
    ${link_extra[@]+"${link_extra[@]}"} \
    --version-script "$native/app-symbols.map" --exclude-libs=ALL -e _start -o "$work/llvm-pie.elf" \
    "$work/obj/app_crt.o" "$work/obj/app_cpp_runtime.o" "${objects[@]}" "${stub_inputs[@]}" \
    ${tint_libs[@]+--start-group "${tint_libs[@]}" --end-group} \
    "${inputs[@]}" --as-needed "$sdk_root"/target/lib/*.so
# Gate: every function the app imports must be provided by a library it links against (the SDK's system-library
# stubs, and the app's own stubs). The packaging tool accepts an import nobody provides, which only fails on the console
# (16 Dec: a --wrap'd lstat whose wrapper was not linked would have shipped that way). Weak imports may stay unresolved.
unprovided=$(comm -23 \
    <(llvm-nm-18 -u "$work/llvm-pie.elf" | awk '$1 == "U" { print $2 }' | sort -u) \
    <(for lib in "$sdk_root"/target/lib/*.so ${stub_inputs[@]+"${stub_inputs[@]}"}; do
          llvm-nm-18 -D --defined-only "$lib" 2>/dev/null; done | awk '{ print $NF }' | sort -u))
if [[ -n $unprovided ]]; then
    echo "these imports are provided by no library the app links against:" >&2
    printf '  %s\n' $unprovided >&2
    exit 1
fi
# And a --wrap'd call's wrapper is always the app's own: imported, it binds to whatever system module happens to export
# that name (on 16 Dec an unlinked __wrap_lstat bound to libScePosixForWebKit's, and every check above passed).
wrappers=$(llvm-nm-18 -u "$work/llvm-pie.elf" | awk '$1 == "U" && $2 ~ /^__wrap_/ { print $2 }')
if [[ -n $wrappers ]]; then
    echo "these wrappers are imported from a system library instead of linked into the app:" >&2
    printf '  %s\n' $wrappers >&2
    exit 1
fi
# And no import may rest on libkernel_sys or libScePosixForWebKit alone: on the console those left fork, isatty, mkstemp,
# pathconf and readlink empty, so a call jumps to address 0 (21 Dec 2026: the whole product's boot trace, run
# 2026-12-21/01; ps5/platform/missing_imports.c gives the app its own). Only the names below were seen filled in there.
# A new name here needs the app's own version (--wrap), or a console run showing it filled in (BOOT_TRACE=1 lists every
# empty import), before it joins the list.
console_proven_only_there="fchown"
untrusted=$(comm -23 \
    <(llvm-nm-18 -u "$work/llvm-pie.elf" | awk '$1 == "U" { print $2 }' | sort -u) \
    <(for lib in "$sdk_root"/target/lib/*.so ${stub_inputs[@]+"${stub_inputs[@]}"}; do
          case $(basename "$lib" .so) in libkernel_sys|libScePosixForWebKit) continue ;; esac
          llvm-nm-18 -D --defined-only "$lib" 2>/dev/null; done | awk '{ print $NF }' | sort -u) |
    grep -vxF -f <(tr ' ' '\n' <<< "$console_proven_only_there") || true)
if [[ -n $untrusted ]]; then
    echo "these imports come only from libkernel_sys or libScePosixForWebKit, which the console may leave empty:" >&2
    printf '  %s\n' $untrusted >&2
    exit 1
fi
"$tool" link --in "$work/llvm-pie.elf" --out "$work/eboot.elf" --stub-dir "$sdk_root/target/lib" "${stub_args[@]}" \
    --module-sdk "$module_sdk" --companion-sdk "$companion_sdk" --file-name eboot.elf

title_id=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["titleId"])' "/src/$dir/sce_sys/param.json")
out=/src/build/out/$name
app=$out/$title_id
rm -rf "$out"; mkdir -p "$app/sce_sys" "$app/sce_module"
"$tool" self --sign --in "$work/eboot.elf" --out "$app/eboot.bin" --magic "$fself_magic"
cp "/src/$dir/sce_sys/param.json" "$app/sce_sys/param.json"
for asset in icon0.png pic0.dds pic1.dds snd0.at9; do   # the app's own art, or the boilerplate's placeholder
    if [[ -f /src/$dir/sce_sys/$asset ]]; then
        cp "/src/$dir/sce_sys/$asset" "$app/sce_sys/$asset"
    elif [[ -f /src/$dir/sce_sys/$asset.xz ]]; then
        python3 -I -c 'import lzma,shutil,sys; shutil.copyfileobj(lzma.open(sys.argv[1]), open(sys.argv[2], "wb"))' \
            "/src/$dir/sce_sys/$asset.xz" "$app/sce_sys/$asset"
    else
        cp "/src/third_party/ps5-native-app-boilerplate/sce_sys/$asset" "$app/sce_sys/$asset"
    fi
done
bash /src/third_party/ps5-native-app-boilerplate/tools/validate-assets.sh "$app/sce_sys"
[[ -f $pv/runtime/libc.prx ]] || (cd "$pv" && bash tools/rebuild-libc.sh >/dev/null)
(cd "$pv/runtime" && sha256sum --check --strict --quiet libc.prx.sha256)
cp "$pv/runtime/libc.prx" "$app/sce_module/libc.prx"
"$tool" self --inspect --file "$app/sce_module/libc.prx" | grep -q "integrity: valid"
"$tool" self --inspect --file "$app/eboot.bin" | grep -q "integrity: valid"
cp "$work/llvm-pie.elf" "$out/$title_id-llvm-pie.elf"
for f in ${app_files[@]+"${app_files[@]}"}; do cp -r "$f" "$app/"; done
(cd "$out" && python3 -m zipfile -c "$title_id.zip" "$title_id")
printf 'full route: %s%s\n' "$title_id" "$($vulkan && echo ' (with RADV)')"
python3 -I /src/scripts/check_app.py "$app"
