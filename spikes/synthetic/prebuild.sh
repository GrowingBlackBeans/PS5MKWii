# Sourced by scripts/build_full.sh: WiiCompiled's whole product with the synthetic DOL's translation, for the PS5.
# Made by scripts/synthetic_recompile.sh.
cfg=${SYNTHETIC_PS5_CFG:-/cache/build/synthetic-ps5-cfg}
[[ -f $cfg/build.ninja ]] || { echo "no PS5 configuration: run scripts/synthetic_recompile.sh, not build_full.sh directly" >&2; exit 2; }
# shellcheck source=/dev/null
source /src/ps5/product/product_prebuild.sh

# Frames on the screen, since the synthetic game draws none (frames/frame_loop.cpp), run where the product shuts aurora
# down. In an archive, so that __wrap_aurora_shutdown stays internal, as the platform fixes below.
aurora_dir=$(sed -n 's/^MKW_AURORA_DIR:[A-Z]*=//p' "$cfg/CMakeCache.txt")
cc -std=c++20 -O2 -Wall -Wextra -fexceptions -frtti -ffunction-sections -fdata-sections -DAURORA -DTARGET_PC=1 \
    -I "$aurora_dir/include" -I "$webgpu_include" -I /src/ps5/webgpu/include -c "/src/$dir/frames/frame_loop.cpp" -o "$work/obj/synthetic_frame_loop.o"
rm -f "$work/obj/libps5mkwii_frames.a"
llvm-ar-18 rcs "$work/obj/libps5mkwii_frames.a" "$work/obj/synthetic_frame_loop.o"
objects+=(--whole-archive "$work/obj/libps5mkwii_frames.a" --no-whole-archive)
LINK_EXTRA="${LINK_EXTRA:-} --wrap=aurora_shutdown"
