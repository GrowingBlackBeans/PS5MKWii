# Sourced by scripts/build_full.sh. RADV and Tint call readlink, isatty and mkstemp, which the console leaves empty: the app's own
# versions (ps5/platform/missing_imports.c), in an archive so that they stay internal, as in ps5/product/product_prebuild.sh.
LINK_EXTRA="${LINK_EXTRA:-} --wrap=readlink --wrap=isatty --wrap=pathconf --wrap=fork --wrap=mkstemp"
cc -std=c11 -O2 -Wall -Wextra -ffunction-sections -fdata-sections -c /src/ps5/platform/missing_imports.c -o "$work/obj/ps5_missing_imports.o"
rm -f "$work/obj/libps5mkwii_platform.a"
llvm-ar-18 rcs "$work/obj/libps5mkwii_platform.a" "$work/obj/ps5_missing_imports.o"
objects+=(--whole-archive "$work/obj/libps5mkwii_platform.a" --no-whole-archive)
