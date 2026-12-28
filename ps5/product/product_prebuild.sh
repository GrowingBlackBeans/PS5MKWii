# Sourced by an app's prebuild.sh (itself sourced by scripts/build_full.sh): WiiCompiled's whole product, compiled
# unmodified for the PS5 (scripts/ps5_product_build.py), with our replacements for what the PS5 lacks. Shared by the
# made-up game (spikes/synthetic) and the real one (apps/mkwii). Needs $cfg: the runtime configured for the PS5
# (scripts/configure_product_ps5.sh).
mapfile -t product_inputs < <(python3 -I /src/scripts/ps5_product_build.py "$cfg" "$work" "$pv" "$sdk_root" "${product_target:-WiiCompiled}")
((${#product_inputs[@]})) || { echo "WiiCompiled's product did not compile: no objects to link" >&2; exit 1; }
# product_split=1 (apps/ps5mkwii): the app without the game, which can be shared, and the game as game.elf beside it (ps5/module).
if [[ ${product_split:-0} == 1 ]]; then
    game_inputs=() app_inputs=()
    for f in "${product_inputs[@]}"; do
        case $(basename "$f") in
            mkw_base_registration.*|mkw_base_sensitive.*|mkw_retro_*|mkw_game_data.*|libmkw_base_shared.a) game_inputs+=("$f") ;;
            *_product.cpp.o) ;; # ps5/module/product.cpp answers from the game instead
            *) app_inputs+=("$f") ;;
        esac
    done
    product_inputs=("${app_inputs[@]}")
    module_flags=(-std=c++20 -O2 -Wall -Wextra -fPIC -fexceptions -I /src/ps5/module -I "$product_ws/runtime/include"
        "-DPS5MKWII_BUILD_ID=\"$(/src/scripts/module_build_id.sh "$product_ws")\"")
    cc "${module_flags[@]}" -DPS5MKWII_RETRO="$([[ ${product_target:-WiiCompiled} == RetroRewind ]] && echo 1 || echo 0)" \
        -c /src/ps5/module/game_info.cpp -o "$work/obj/game_info.o"
    /src/scripts/module_link.sh "$work/game.elf" "$work/obj/game_info.o" "${game_inputs[@]}"
    for m in game_module game_host product; do
        cc "${module_flags[@]}" -c "/src/ps5/module/$m.cpp" -o "$work/obj/module_$m.o"
        objects+=("$work/obj/module_$m.o")
    done
    python3 -I /src/scripts/module_exports.py /src/ps5/module/imports.txt "$work/gen/module_exports.S"
    cc -c "$work/gen/module_exports.S" -o "$work/obj/module_exports.o"
    objects+=("$work/obj/module_exports.o")
fi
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
    cc -std=c11 -O2 -Wall -Wextra -ffunction-sections -fdata-sections ${product_data_home:+-DPS5MKWII_DATA_HOME="\"$product_data_home\""} \
        -c "$src" -o "$o"
    platform_objects+=("$o")
done
rm -f "$work/obj/libps5mkwii_platform.a"
llvm-ar-18 rcs "$work/obj/libps5mkwii_platform.a" "${platform_objects[@]}"
# Whole: the callers (libc++'s filesystem code among them) come later on the link line than this archive.
objects+=(--whole-archive "$work/obj/libps5mkwii_platform.a" --no-whole-archive)
