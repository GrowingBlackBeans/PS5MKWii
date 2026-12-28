# Sourced by scripts/build_full.sh: WiiCompiled's whole product with the player's own game, for the PS5.
# Made by scripts/game_ps5.sh.
cfg=${product_cfg:-/cache/build/game-ps5-cfg}
[[ -f $cfg/build.ninja ]] || { echo "no PS5 configuration: run scripts/game_ps5.sh, not build_full.sh directly" >&2; exit 2; }
# shellcheck source=/dev/null
source /src/ps5/product/product_prebuild.sh
# What upstream's build puts beside the program, which looks for it there: the DSP's coefficients, the Wii's system files for
# a first start, aurora's starting pipelines, and the web certificates. All from upstream's repo, nothing from the game.
assets=/src/third_party/wiicompiled/runtime/assets
cp -r "$assets/wii" "$work/wii_bootstrap"
# The font of the messages over the game (patch 0008): Roboto, Apache 2.0, from the ImGui sources the product is built with.
app_files+=("$cfg/_deps/imgui-src/misc/fonts/Roboto-Medium.ttf")
# The graphics pipelines to make behind the start screen: ours, if scripts/game_profile.sh has run, else upstream's.
cp "$assets/pipeline/initial_pipeline_cache.db" "$work/initial_pipeline_cache.db"
[[ ${product_pipelines:-} == upstream || ! -f /cache/build/game-profile/pipelines.db ]] || cp /cache/build/game-profile/pipelines.db "$work/initial_pipeline_cache.db"
app_files+=("$assets/dsp/dsp_coef.bin" "$assets/certs/cacert.pem" "$work/initial_pipeline_cache.db" "$work/wii_bootstrap")
