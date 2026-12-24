#!/usr/bin/env bash
# Let the player's game play itself for a few minutes, and keep two things that make the PS5 build smoother:
#   translated.profdata   where the game spends its time, for the compiler (profile-guided optimisation). WiiCompiled ships such a
#                         profile, but a newer compiler made it: the PS5 toolchain's clang 18 cannot read it, and upstream's CMake
#                         then goes on without one;
#   pipelines.db          the graphics pipelines the game asked for. The game stops while it makes one it has not met before, which
#                         is what dropped frames in the menus (console runs 2026-12-24/03 and 04). Those in this list are made
#                         behind the start screen. Upstream's list, the start of ours, lacks some menus and split screens.
#   PS5MKWII_GAME_DIR=<extracted disc> scripts/dock.sh 'scripts/game_profile.sh [one two four menus]'   (after game_native.sh, frame_loop_check.sh and
#                                                                               setup_radv_host.sh; then game_ps5.sh uses it)
# It comes from the player's game, so it stays in the cache volume (/cache/build/game-profile) and in the app built from it.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/game_profile.sh" >&2; exit 2; }
[[ -f /game/sys/main.dol ]] || { echo "set PS5MKWII_GAME_DIR to the extracted disc" >&2; exit 2; }
ws=/cache/stage/game train=/cache/build/game-train out=/cache/build/game-profile
radv=/cache/build/radv-host/src/amd/vulkan/radeon_devenv_icd.$(uname -m).json # draws nothing, so the game runs at full speed
[[ -f $radv ]] || { echo "run scripts/setup_radv_host.sh first" >&2; exit 2; }
mkdir -p "$out"

cmake -S "$ws/runtime" -B "$train" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang \
    -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
    -DMKW_BUILD_PRODUCTS=ON -DMKW_BUILD_PLATFORM_TESTS=OFF -DMKW_AURORA_DIR="$ws/aurora-main" \
    -DSDL_UNIX_CONSOLE_BUILD=ON -DMKW_TRANSLATED_PGO=GENERATE > "$train.configure.log" 2>&1 || { tail -30 "$train.configure.log" >&2; exit 1; }
ninja -C "$train" WiiCompiled > "$train.build.log" 2>&1 || { grep -E 'error|FAILED|Killed' "$train.build.log" | head -20 >&2; exit 1; }

# A session's pads (tools/fake-sce, FAKE_SCE_PADS): one argument a player, for the ones who play.
hold() { local a=("$@") p; { for ((p = 0; p < players; ++p)); do echo "${a[p]:-}"; done; } > "$pads.new"; mv "$pads.new" "$pads"; }
press() { local wait=$1 p; shift; hold "$@"; sleep "${HELD:-0.25}"; hold; sleep "$wait"; }
screen() { grep '^\[rehearsal\]' "$dir/run.log" 2>/dev/null | tail -1 | sed -nE 's/.*section (0x[0-9a-f]+).*/\1/p'; }
frame() { grep '^\[rehearsal\]' "$dir/run.log" 2>/dev/null | tail -1 | awk '{ print int($3) }'; }
until_screen() { # <screens> <what each player holds>: press it until one of them is up
    local screens=$1; shift
    for ((i = 0; i < 40; ++i)); do [[ " $screens " == *" $(screen) "* ]] && return; press 3 "$@"; done
    echo "stuck on screen $(screen)" >&2; return 1
}
# race <players>: through the menus into a race, resting on the screens that show film clips, then a while of driving
race() {
    local everyone=(cross cross cross cross) p i
    if ((players == 1)); then press 8 cross; else
        for ((p = 1; p < players; ++p)); do HELD=0.08 press 1.5 right; done # 2, 3 or 4 players; a longer press moves twice
        press 3 cross
        for ((p = 1; p < players; ++p)); do local one=("" "" "" ""); one[p]=cross; press 2.5 "${one[@]}"; done
        press 3 cross
    fi
    local races=("" 0x1e 0x21 0x22 0x23) # Grand Prix, then VS for 2, 3 and 4
    until_screen "${races[players]}" "${everyone[@]}"
    for ((i = 0; i < 9; ++i)); do hold "${everyone[@]}"; sleep 4; hold cross+stick-left cross+stick-right+r2 cross+l1 cross+r2; sleep 1; done
}
# wander: anything, anywhere, from a fixed seed
wander() {
    local keys=(cross cross cross circle up down left right down right options)
    RANDOM=20261224
    for ((i = 0; i < 110; ++i)); do press 0.9 "${keys[RANDOM % ${#keys[@]}]}"; done
}
session() { # <name> <players> <race or wander>
    local players=$2 dir=$out/$1; local pads=$dir/pads.txt ok=0
    rm -rf "$dir"; mkdir -p "$dir"; hold
    MKW_PGO_OUT=$dir/raw REHEARSAL_NATIVE=$train REHEARSAL_OUT=$dir REHEARSAL_PADS=$pads REHEARSAL_EVERY=60 REHEARSAL_PICTURES=0 \
        MKW_CAPTURE_4K=1 VK_DRIVER_FILES=$radv NIR_DEBUG=novalidate /src/scripts/game_rehearsal.sh 420 > "$dir/session.log" 2>&1 &
    local game=$!
    for ((i = 0; i < 120; ++i)); do [[ $(frame) -ge 1200 ]] && break; sleep 1; done
    { until_screen 0x41 cross && sleep 8 && "$3"; } || ok=1 # 0x41: the main menu, once there is a licence
    echo "$1: ended on screen $(screen), frame $(frame)"
    sleep 9 # the profile is written every 4 s
    pkill -KILL -f "^$dir/product" || ok=1 # it must still be running
    wait "$game" || true
    return $ok
}
# Two at a time: each needs over a gigabyte.
status=0
sessions=("$@"); ((${#sessions[@]})) || sessions=(one two four menus)
while ((${#sessions[@]})); do
    running=()
    for name in "${sessions[@]:0:2}"; do
        case $name in
            one) session one 1 race & ;; two) session two 2 race & ;; four) session four 4 race & ;; menus) session menus 1 wander & ;;
            *) echo "no session called $name" >&2; exit 2 ;;
        esac
        running+=($!)
    done
    for job in "${running[@]}"; do wait "$job" || status=1; done
    sessions=("${sessions[@]:2}")
done
((status == 0)) || { tail -n 4 "$out"/*/session.log >&2; exit 1; }

raws=()
for dir in "$out"/{one,two,four,menus}; do # those not played again count as they were; each session writes two files in turn, and marks a whole one with .done
    newest=$(ls -t "$dir"/raw.?.profraw.done | head -1); raws+=("${newest%.done}")
done
llvm-profdata-18 merge -o "$out/translated.profdata" "${raws[@]}"
llvm-profdata-18 show "$out/translated.profdata" | grep -E 'Total functions'
python3 -I - "$train/initial_pipeline_cache.db" "$out" <<'PY'
import glob, shutil, sqlite3, sys
seed, out = sys.argv[1:]
shutil.copyfile(seed, f"{out}/pipelines.new")
db = sqlite3.connect(f"{out}/pipelines.new")
count = lambda: db.execute("SELECT count(*) FROM pipeline_cache").fetchone()[0]
print(f"pipelines: {count()} from upstream's list")
for path in sorted(glob.glob(f"{out}/*/data/WiiCompiled/Cache/pipeline_cache.db")):
    rows = sqlite3.connect(path).execute("SELECT type, hash, config_version, config_size, config, first_frame_used FROM pipeline_cache").fetchall()
    before = count()
    db.executemany("INSERT OR IGNORE INTO pipeline_cache (type, hash, config_version, config_size, config, first_frame_used) VALUES (?, ?, ?, ?, ?, ?)", rows)
    print(f"  {path.split('/')[-5]}: {count() - before} more")
db.commit(); db.execute("VACUUM"); db.close()
shutil.move(f"{out}/pipelines.new", f"{out}/pipelines.db")
PY
rm -rf "$out"/*/{frames,product}
