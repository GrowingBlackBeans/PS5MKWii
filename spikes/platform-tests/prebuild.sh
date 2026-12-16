# Sourced by scripts/build_full.sh: WiiCompiled's platform tests, compiled unmodified for the PS5, one isolated
# object per test program (scripts/platform_tests_build.py). The plan comes from scripts/platform_tests.sh.
plan=${PLATFORM_TESTS_PLAN:-/cache/build/wc-tests-x64/plan.json}
[[ -f $plan ]] || { echo "no test plan: run scripts/platform_tests.sh, not build_full.sh directly" >&2; exit 2; }
mapfile -t ptest_objects < <(python3 -I /src/scripts/platform_tests_build.py "$plan" "$work" "$pv" "$sdk_root")
objects+=("${ptest_objects[@]}")
