# Sourced by scripts/build_full.sh: WiiCompiled's whole product, with the synthetic DOL's translation, compiled
# unmodified for the PS5 (scripts/ps5_product_build.py). Made by scripts/synthetic_recompile.sh.
cfg=${SYNTHETIC_PS5_CFG:-/cache/build/synthetic-ps5-cfg}
[[ -f $cfg/build.ninja ]] || { echo "no PS5 configuration: run scripts/synthetic_recompile.sh, not build_full.sh directly" >&2; exit 2; }
mapfile -t product_inputs < <(python3 -I /src/scripts/ps5_product_build.py "$cfg" "$work" "$pv" "$sdk_root")
objects+=("${product_inputs[@]}")
# The PS5 SDL shim (ps5/sdl), in place of SDL3, against the same SDL headers the product compiles with.
sdl_include=$cfg/_deps/sdl-src/include
for src in /src/ps5/sdl/*.cpp; do
    o=$work/obj/sdl_shim_$(basename "$src").o
    cc -std=c++20 -O2 -Wall -Wextra -fexceptions -frtti -ffunction-sections -fdata-sections -I "$sdl_include" \
        -c "$src" -o "$o"
    objects+=("$o")
done
# PS5MKWii's POSIX fixes for the console (ps5/platform: lstat answered by stat, link refused), bound with --wrap as the link recipe
# binds libc names (build_full.sh reads LINK_EXTRA at the link).
LINK_EXTRA="${LINK_EXTRA:-} --wrap=lstat --wrap=link"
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
