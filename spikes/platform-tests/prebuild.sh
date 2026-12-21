# Sourced by scripts/build_full.sh: WiiCompiled's platform tests, compiled unmodified for the PS5, one isolated
# object per test program (scripts/platform_tests_build.py). The plan comes from scripts/platform_tests.sh.
plan=${PLATFORM_TESTS_PLAN:-/cache/build/wc-tests-x64/plan.json}
[[ -f $plan ]] || { echo "no test plan: run scripts/platform_tests.sh, not build_full.sh directly" >&2; exit 2; }
mapfile -t ptest_objects < <(python3 -I /src/scripts/platform_tests_build.py "$plan" "$work" "$pv" "$sdk_root")
objects+=("${ptest_objects[@]}")
# PS5MKWii's POSIX fixes for the console (ps5/platform: lstat answered by stat, link and symlink refused, realpath and the imports the console leaves empty worked out by the app), bound with --wrap as the link recipe
# binds libc names (build_full.sh reads LINK_EXTRA at the link).
LINK_EXTRA="${LINK_EXTRA:-} --wrap=lstat --wrap=link --wrap=symlink --wrap=realpath --wrap=readlink --wrap=isatty --wrap=pathconf --wrap=fork --wrap=mkstemp"
# They go in an archive: the link's --exclude-libs=ALL keeps archive symbols internal, so __wrap_lstat is not exported
# (the PS5 packaging tool refuses app exports), as with the platform layer's own wrappers.
platform_objects=()
for src in /src/ps5/platform/*.c; do
    o=$work/obj/ps5_platform_$(basename "$src").o
    cc -std=c11 -O2 -Wall -Wextra -ffunction-sections -fdata-sections -c "$src" -o "$o"
    platform_objects+=("$o")
done
rm -f "$work/obj/libps5mkwii_platform.a"
llvm-ar-18 rcs "$work/obj/libps5mkwii_platform.a" "${platform_objects[@]}"
# Whole: the callers (libc++'s filesystem code among them) come later on the link line than this archive.
objects+=(--whole-archive "$work/obj/libps5mkwii_platform.a" --no-whole-archive)
