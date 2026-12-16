# Sourced by scripts/build_full.sh: WiiCompiled's whole product, with the synthetic DOL's translation, compiled
# unmodified for the PS5 (scripts/ps5_product_build.py). Made by scripts/synthetic_recompile.sh.
cfg=${SYNTHETIC_PS5_CFG:-/cache/build/synthetic-ps5-cfg}
[[ -f $cfg/build.ninja ]] || { echo "no PS5 configuration: run scripts/synthetic_recompile.sh, not build_full.sh directly" >&2; exit 2; }
mapfile -t product_inputs < <(python3 -I /src/scripts/ps5_product_build.py "$cfg" "$work" "$pv" "$sdk_root")
objects+=("${product_inputs[@]}")
