# Sourced by the game_*.sh scripts: which program they build. PRODUCT=game (the default) is Mario Kart Wii; PRODUCT=retro is
# WiiCompiled's second one, the same game with the Retro Rewind mod translated in and online play through Retro-WFC.
# Put it inside dock.sh's quotes: scripts/dock.sh 'PRODUCT=retro scripts/game_native.sh'
PRODUCT=${PRODUCT:-game}
case $PRODUCT in
    game) target=WiiCompiled app=apps/mkwii ;;
    retro) target=RetroRewind app=apps/retro-rewind ;;
    app) target=WiiCompiled app=apps/ps5mkwii ;; # the app without the game, and game.elf: from PRODUCT=game's sources
    *) echo "PRODUCT is game, retro or app, not $PRODUCT" >&2; exit 2 ;;
esac
sources=$PRODUCT; [[ $PRODUCT != app ]] || sources=game
ws=/cache/stage/$sources native=/cache/build/$sources-native cfg=/cache/build/$PRODUCT-ps5-cfg
export PRODUCT
