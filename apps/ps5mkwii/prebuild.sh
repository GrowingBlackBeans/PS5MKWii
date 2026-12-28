# Sourced by scripts/build_full.sh: the app that can be shared. As apps/mkwii, but the game's code goes in a file of its own, game.elf,
# which the player builds from their own disc and the app loads (ps5/module). Made by PRODUCT=app scripts/game_ps5.sh.
product_split=1 product_cfg=/cache/build/app-ps5-cfg product_ws=/cache/stage/game
product_pipelines=upstream # scripts/game_profile.sh's list comes from the player's game
# shellcheck source=/dev/null
source /src/apps/mkwii/prebuild.sh
