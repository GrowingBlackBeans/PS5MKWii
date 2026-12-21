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
# PS5MKWii's WebGPU layer (ps5/webgpu, option A) in place of Dawn: aurora's WebGPU calls on RADV's Vulkan. Compiled
# against the very WebGPU headers the product compiles with (the Dawn release aurora pins), and archived whole like
# the platform layer below, so its symbols stay internal. Tint (for its shader modules) comes from the app's `tint`
# marker, RADV from its `vulkan` marker.
webgpu_include=$cfg/_deps/dawn_prebuilt-src/include
[[ -f $webgpu_include/webgpu/webgpu.h ]] || { echo "no Dawn headers in the PS5 configuration" >&2; exit 2; }
webgpu_objects=()
for src in /src/ps5/webgpu/src/*.cpp; do
    o=$work/obj/ps5_webgpu_$(basename "$src").o
    cc -std=c++20 -O2 -Wall -Wextra -Wno-missing-field-initializers -fexceptions -frtti -ffunction-sections \
        -fdata-sections -I "$webgpu_include" -I /src/ps5/webgpu/src -I /src/ps5/webgpu/include -I /src/ps5 \
        -I "$pv/.deps/native/radv-release/include" -c "$src" -o "$o"
    webgpu_objects+=("$o")
done
rm -f "$work/obj/libps5mkwii_webgpu.a"
llvm-ar-18 rcs "$work/obj/libps5mkwii_webgpu.a" "${webgpu_objects[@]}"
objects+=(--whole-archive "$work/obj/libps5mkwii_webgpu.a" --no-whole-archive)

# Frames on the screen, since the synthetic game draws none (frames/frame_loop.cpp), run where the product shuts aurora
# down. In an archive, so that __wrap_aurora_shutdown stays internal, as the platform fixes below.
aurora_dir=$(sed -n 's/^MKW_AURORA_DIR:[A-Z]*=//p' "$cfg/CMakeCache.txt")
cc -std=c++20 -O2 -Wall -Wextra -fexceptions -frtti -ffunction-sections -fdata-sections -DAURORA -DTARGET_PC=1 \
    -I "$aurora_dir/include" -I "$webgpu_include" -I /src/ps5/webgpu/include -c "/src/$dir/frames/frame_loop.cpp" -o "$work/obj/synthetic_frame_loop.o"
rm -f "$work/obj/libps5mkwii_frames.a"
llvm-ar-18 rcs "$work/obj/libps5mkwii_frames.a" "$work/obj/synthetic_frame_loop.o"
objects+=(--whole-archive "$work/obj/libps5mkwii_frames.a" --no-whole-archive)
LINK_EXTRA="${LINK_EXTRA:-} --wrap=aurora_shutdown"

# RADV's archive carries its own zlib (1.3.1), and the product links zlib-ng built with zlib's names: 78 symbols defined
# twice (16 Dec 2026). Each keeps its own: the app links a copy of RADV's archive with every name it shares with the product's
# archives renamed (radv_<name>), in RADV's definitions and in RADV's calls alike. build_full.sh links $archive.
radv_dupes=$work/obj/radv-shared-names.txt
strong() { llvm-nm-18 --defined-only --extern-only "$@" 2>/dev/null | awk '$2 ~ /^[TDBRC]$/ { print $3 }'; } # weak copies never clash
comm -12 <(strong "$archive" | sort -u) \
    <(for a in "${product_inputs[@]}"; do [[ $a == *.a ]] && strong "$a"; done | sort -u) > "$radv_dupes"
if [[ -s $radv_dupes ]]; then
    awk '{ print $1, "radv_" $1 }' "$radv_dupes" > "$work/obj/radv-renames.txt"
    llvm-objcopy-18 --redefine-syms "$work/obj/radv-renames.txt" "$archive" "$work/obj/libvulkan_radeon.renamed.a"
    archive=$work/obj/libvulkan_radeon.renamed.a
    echo "RADV: $(wc -l < "$radv_dupes") names it shares with the product renamed in its own copy"
fi

# The product's own PS5 setup (ps5/product: its data folder on /data), in the same archive as the platform fixes below.
product_setup=(/src/ps5/product/*.c)

# PS5MKWii's POSIX fixes for the console (ps5/platform: lstat answered by stat, link and symlink refused, realpath and the imports the console leaves empty worked out by the app), bound with --wrap as the link recipe
# binds libc names (build_full.sh reads LINK_EXTRA at the link).
LINK_EXTRA="${LINK_EXTRA:-} --wrap=lstat --wrap=link --wrap=symlink --wrap=realpath --wrap=readlink --wrap=isatty --wrap=pathconf --wrap=fork --wrap=mkstemp --wrap=lroundf"
# They go in an archive: the link's --exclude-libs=ALL keeps archive symbols internal, so __wrap_lstat is not exported
# (the PS5 packaging tool refuses app exports), as with the platform layer's own wrappers.
platform_objects=()
for src in /src/ps5/platform/*.c "${product_setup[@]}"; do
    o=$work/obj/ps5_platform_$(basename "$src").o
    cc -std=c11 -O2 -Wall -Wextra -ffunction-sections -fdata-sections -c "$src" -o "$o"
    platform_objects+=("$o")
done
rm -f "$work/obj/libps5mkwii_platform.a"
llvm-ar-18 rcs "$work/obj/libps5mkwii_platform.a" "${platform_objects[@]}"
# Whole: the callers (libc++'s filesystem code among them) come later on the link line than this archive.
objects+=(--whole-archive "$work/obj/libps5mkwii_platform.a" --no-whole-archive)
