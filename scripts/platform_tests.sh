#!/usr/bin/env bash
# WiiCompiled's own platform tests (MKW_PLATFORM_TESTS_ONLY), built for the PS5 on the full route as one app,
# spikes/platform-tests (PPSA98634). Inside the container:
#   scripts/dock.sh scripts/setup_vulkan.sh        (once)
#   scripts/dock.sh scripts/platform_tests.sh
#
# 1 runs the tests natively on the build machine first, as upstream does (they must pass there), then again as
#   one program through our harness (tools/platform-tests-host), which must not change any result;
#   then again with the patches applied and the PS5's file path (MKW_NO_HARD_LINKS) switched on;
# 2 stages a copy of WiiCompiled's runtime with our patches (ps5/patches/wiicompiled) and configures it as x86_64 Linux, the nearest target upstream knows, only so CMake describes
#   each test (file API); nothing is built there;
# 3 turns that into a plan (scripts/platform_tests_plan.py) and builds the app with scripts/build_full.sh, whose
#   prebuild step compiles every test for the PS5 (scripts/platform_tests_build.py).
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/platform_tests.sh" >&2; exit 2; }
runtime=/src/third_party/wiicompiled/runtime
common=(-G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
        -DMKW_PLATFORM_TESTS_ONLY=ON -DMKW_BUILD_PRODUCTS=OFF)

host=/cache/build/wc-tests-host
rm -rf "$host"; mkdir -p "$host/.cmake/api/v1/query"
touch "$host/.cmake/api/v1/query/codemodel-v2"
cmake -S "$runtime" -B "$host" "${common[@]}" > "$host.configure.log" 2>&1 || { tail -20 "$host.configure.log" >&2; exit 1; }
ninja -C "$host" > "$host.build.log" 2>&1 || { grep -E 'error|FAILED' "$host.build.log" | head -20 >&2; exit 1; }
(cd "$host" && ctest --output-on-failure -j8 > "$host.ctest.log" 2>&1) || { tail -30 "$host.ctest.log" >&2; exit 1; }
echo "build machine: $(grep -E 'tests passed' "$host.ctest.log")"

# The same tests through our one-program harness, still on the build machine: they must pass here too.
hw=/cache/build/wc-tests-harness
rm -rf "$hw"; mkdir -p "$hw/gen"
python3 -I /src/scripts/platform_tests_plan.py "$host" "$host/plan.json"
mapfile -t harness_objects < <(python3 -I /src/scripts/platform_tests_build.py "$host/plan.json" "$hw" host - 2> "$hw.log")
clang++ -std=c++17 -O1 -I "$hw/gen" /src/tools/platform-tests-host/main.cpp "${harness_objects[@]}" -lpthread \
    -o "$hw/platform-tests-host"
(cd "$hw" && TMPDIR=$hw timeout 300 ./platform-tests-host > "$hw.run.log" 2>&1) || { grep -E '^(FAIL|NOT BUILT)' "$hw.run.log" >&2; exit 1; }
tail -1 "$hw.run.log"

# The PS5 build uses a staged copy of WiiCompiled with our patches applied (ps5/patches/wiicompiled/*.patch);
# upstream's checkout stays untouched, and the native run above used it as is.
stage=/cache/stage/wiicompiled
rm -rf "$stage"; mkdir -p "$stage"
rsync -a --delete /src/third_party/wiicompiled/runtime "$stage/"
for p in /src/ps5/patches/wiicompiled/*.patch; do
    (cd "$stage" && git apply -p1 --include='runtime/*' "$p") # the runtime only: aurora is not staged here
done
runtime=$stage/runtime

# The patched tests natively once more, with the PS5's file path switched on (ps5_publish.h: publishing without
# link(2), which ends the app on the console), so WiiCompiled's own host_file and nand_settings tests check it here.
ps5files=/cache/build/wc-tests-host-ps5files
rm -rf "$ps5files"; mkdir -p "$ps5files.wrappers"
# The app's realpath (ps5/platform/realpath_compat.c) first against the build machine's own...
cc -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra /src/tools/realpath-check/main.c /src/ps5/platform/realpath_compat.c \
    -o "$ps5files.wrappers/realpath-check"
mkdir -p "$ps5files.wrappers/tree"; "$ps5files.wrappers/realpath-check" "$ps5files.wrappers/tree"
# ...and the app's fork, isatty, mkstemp, pathconf and readlink (ps5/platform/missing_imports.c), which the console
# leaves unresolved. Bound below too, except fork and readlink: there nand_commit really starts a child, and
# platform_paths really reads /proc/self/exe (both fail on the console by design).
cc -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra /src/tools/missing-imports-check/main.c /src/ps5/platform/missing_imports.c \
    -o "$ps5files.wrappers/missing-imports-check"
mkdir -p "$ps5files.wrappers/tree2"; "$ps5files.wrappers/missing-imports-check" "$ps5files.wrappers/tree2"
# ...then bound into every test as on the console (--wrap, with the C++ library linked statically so its filesystem
# code is bound too), with lstat and link: WiiCompiled's own host_file and runtime_config_io tests go through it.
# symlink() is refused (posix_compat.c, as on the console, where it ends the app): the wrappers rest on there being no
# links, so host_file's link part is skipped, as it is there.
wrapper_objects=()
for src in /src/ps5/platform/posix_compat.c /src/ps5/platform/realpath_compat.c /src/ps5/platform/missing_imports.c; do
    cc -std=c11 -O2 -c "$src" -o "$ps5files.wrappers/$(basename "$src").o"
    wrapper_objects+=("$ps5files.wrappers/$(basename "$src").o")
done
cmake -S "$runtime" -B "$ps5files" "${common[@]}" -DCMAKE_CXX_FLAGS=-DMKW_NO_HARD_LINKS=1 \
    "-DCMAKE_EXE_LINKER_FLAGS=-static-libstdc++ -Wl,--wrap=lstat,--wrap=link,--wrap=realpath,--wrap=symlink,--wrap=isatty,--wrap=pathconf,--wrap=mkstemp ${wrapper_objects[*]}" \
    > "$ps5files.configure.log" 2>&1 || { tail -20 "$ps5files.configure.log" >&2; exit 1; }
ninja -C "$ps5files" > "$ps5files.build.log" 2>&1 || { grep -E 'error|FAILED' "$ps5files.build.log" | head -20 >&2; exit 1; }
(cd "$ps5files" && ctest --output-on-failure -j8 > "$ps5files.ctest.log" 2>&1) || { tail -40 "$ps5files.ctest.log" >&2; exit 1; }
echo "build machine, PS5 file path (MKW_NO_HARD_LINKS): $(grep -E 'tests passed' "$ps5files.ctest.log")"

x64=/cache/build/wc-tests-x64
rm -rf "$x64"; mkdir -p "$x64/.cmake/api/v1/query"
touch "$x64/.cmake/api/v1/query/codemodel-v2"
# Threads and pthread.h are pre-answered: the arm64 container has no x86_64 C library to probe, and the PS5's
# libc++ and libps5platform provide them.
cmake -S "$runtime" -B "$x64" "${common[@]}" -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=x86_64 \
    -DCMAKE_C_COMPILER_TARGET=x86_64-linux-gnu -DCMAKE_CXX_COMPILER_TARGET=x86_64-linux-gnu \
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY -DCMAKE_HAVE_LIBC_PTHREAD=1 \
    > "$x64.configure.log" 2>&1 || { tail -20 "$x64.configure.log" >&2; exit 1; }
python3 -I /src/scripts/platform_tests_plan.py "$x64" "$x64/plan.json"

PLATFORM_TESTS_PLAN=$x64/plan.json /src/scripts/build_full.sh spikes/platform-tests
