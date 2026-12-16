#!/usr/bin/env bash
# WiiCompiled's synthetic-DOL recompile (upstream's Launcher/Test-Recompilation.ps1), for the PS5. No game data:
# the "game" is four made-up PowerPC instructions (li r3,40; addi r3,r3,2; nop; blr).
#   scripts/dock.sh scripts/setup_vulkan.sh        (once)
#   scripts/dock.sh scripts/synthetic_recompile.sh
#
# 1 writes the same synthetic DOL, function map and recomp.yml as upstream's script, byte for byte;
# 2 runs WiiCompiled's translator on it (translate-recursive, generate-data-init, emit-build-shards), as upstream;
# 3 builds the product for the PS5 (scripts/synthetic_product_ps5.sh).
# Output stays in the cache volume: translated C++ never goes in the repo, even from synthetic input.
set -euo pipefail
[[ -f /.dockerenv ]] || { echo "run inside the container: scripts/dock.sh scripts/synthetic_recompile.sh" >&2; exit 2; }
upstream=/src/third_party/wiicompiled
ws=/cache/stage/synthetic
rm -rf "$ws"; mkdir -p "$ws"

# The workspace: WiiCompiled's runtime with our PS5 patches (the translator reads runtime/src for native
# registrations), as upstream copies its runtime into a fresh stage.
rsync -a "$upstream/runtime" "$ws/"
# And aurora, which the product builds from: our patches reach it too (0005: its surface is the PS5's display).
rsync -a --exclude .git "$upstream/aurora-main" "$ws/"
for p in /src/ps5/patches/wiicompiled/*.patch; do (cd "$ws" && git apply -p1 "$p"); done

# 1 the synthetic DOL, as Test-Recompilation.ps1 writes it, at one address of our own: the product always starts the
#   game at 0x800060A4 (kDefaultEntryAddress, runtime/include/system_bridge.h), where Mario Kart Wii's entry is.
#   Upstream's script only links the product, so its function sits at 0x80001000 and would never run; ours runs on the
#   console, so it sits where the product looks, and logs its answer ("=> 0x2a (42)").
entry=0x800060A4
python3 -I - "$ws" "$entry" <<'EOF'
import struct, sys, os
ws = sys.argv[1]
entry, text_size = int(sys.argv[2], 16), 0x10
data_offset = 0x100 + text_size
dol = bytearray(data_offset + 4)
def be32(off, value): struct.pack_into(">I", dol, off, value)
be32(0x00, 0x100)         # text[0] file offset
be32(0x48, entry)         # text[0] guest address
be32(0x90, text_size)     # text[0] length
be32(0x1C, data_offset)   # data[0] file offset
be32(0x64, 0x80600000)    # data[0] guest address
be32(0xAC, 4)             # data[0] length
be32(0xD8, 0x80601000)    # BSS address
be32(0xDC, 32)            # BSS length
be32(0xE0, entry)         # entry point
be32(0x100, 0x38600028)   # li r3,40
be32(0x104, 0x38630002)   # addi r3,r3,2
be32(0x108, 0x60000000)   # nop
be32(0x10C, 0x4E800020)   # blr
be32(data_offset, 0x12345678)
open(os.path.join(ws, "synthetic.dol"), "wb").write(dol)
open(os.path.join(ws, "synthetic-functions.txt"), "w").write(f"{entry:08X} func_{entry:08X}")
open(os.path.join(ws, "recomp.yml"), "w").write(f"""schema_version: 1
workspace_root: .
project:
  id: ci-synthetic-dol
  display_name: CI Synthetic DOL
memory:
  base: 0x80000000
  size: 0x01800000
  sda_base: 0x80600000
  sda2_base: 0x80600000
inputs:
  dol:
    path: synthetic.dol
translation:
  entry_points: [0x{entry:08X}]
  function_map:
    path: synthetic-functions.txt
  allow_unsupported_instructions: false
runtime:
  native_abi_directories: []
  native_registration_root: runtime/src
output:
  root: generated
""")
EOF

# 2 the translator, built as upstream builds it, from a copy: dotnet writes obj/ folders beside each project, and
#   the submodule must stay untouched
tsrc=/cache/stage/wiicompiled-translator
rsync -a --delete --exclude .git --exclude aurora-main --exclude 'obj/' --exclude 'bin/' "$upstream/" "$tsrc/"
dotnet build "$tsrc/translator/src/Translator.Cli/Translator.Cli.csproj" -c Release --disable-build-servers \
    -o /cache/build/translator > /cache/build/translator.build.log 2>&1 || { tail -20 /cache/build/translator.build.log >&2; exit 1; }
translator() { (cd "$ws" && dotnet /cache/build/translator/Translator.Cli.dll "$@"); }
translator translate-recursive "$entry" --project recomp.yml --output-metadata generated/base_translation_output.json \
    --threads "$(nproc)" > "$ws/translate.log" 2>&1 || { tail -20 "$ws/translate.log" >&2; exit 1; }
python3 -I -c 'import json,sys; m=json.load(open(sys.argv[1])); want=int(sys.argv[2], 16)
e=[f["entryPoint"] for f in m["functions"]]
sys.exit(0 if any((x if isinstance(x, int) else int(str(x), 16)) == want for x in e) else f"synthetic function {want:#x} was not translated")' \
    "$ws/generated/base_translation_output.json" "$entry"
translator generate-data-init --project recomp.yml > "$ws/data-init.log" 2>&1 || { tail -20 "$ws/data-init.log" >&2; exit 1; }
translator emit-build-shards --project recomp.yml > "$ws/shards.log" 2>&1 || { tail -20 "$ws/shards.log" >&2; exit 1; }
echo "translated: $(find "$ws/generated" -type f | wc -l) generated files"

# 3 upstream's own check, on the build machine: configure, compile and link the full product (runtime, aurora with
#   Dawn and SDL3, the translated shards) with this synthetic "game", as Test-Recompilation.ps1 does on Windows.
#   The container has no desktop (X11 or Wayland), so SDL is told so with its own SDL_UNIX_CONSOLE_BUILD switch:
#   the product only has to link here, not open a window.
aurora=$ws/aurora-main # staged and patched
native=/cache/build/synthetic-native
if [[ ${SKIP_NATIVE:-0} != 1 ]]; then
    rm -rf "$native"
    cmake -S "$ws/runtime" -B "$native" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang \
        -DCMAKE_CXX_COMPILER=clang++ -DMKW_BUILD_PRODUCTS=ON -DMKW_BUILD_PLATFORM_TESTS=OFF \
        -DMKW_AURORA_DIR="$aurora" -DSDL_UNIX_CONSOLE_BUILD=ON > "$native.configure.log" 2>&1 || { tail -30 "$native.configure.log" >&2; exit 1; }
    ninja -C "$native" WiiCompiled > "$native.build.log" 2>&1 || { grep -E 'error|FAILED' "$native.build.log" | head -30 >&2; exit 1; }
    [[ -x $native/WiiCompiled ]] || { echo "no linked product" >&2; exit 1; }
    echo "build machine: synthetic product linked ($(stat -c %s "$native/WiiCompiled") bytes)"
fi

# 4 the PS5: configure the same product with the PS5 compiler and headers (ps5/cmake/ps5-as-linux.cmake: the PS5
#   presented to upstream's CMake as Linux), compile every source for the PS5 (spikes/synthetic/prebuild.sh), and
#   link it with the full-route recipe. Until the SDL shim and the option A layer exist the link cannot finish;
#   the undefined symbols are then sorted by which of them must provide each (build/synthetic/undefined.json).
cfg=/cache/build/synthetic-ps5-cfg
sdk=/cache/deps/PS5_Vulkan/.deps/native/ps5-payload-sdk
[[ -f $sdk/toolchain/prospero.cmake ]] || { echo "run scripts/setup_vulkan.sh first" >&2; exit 2; }
rm -rf "$cfg"; mkdir -p "$cfg/.cmake/api/v1/query"
touch "$cfg/.cmake/api/v1/query/codemodel-v2"
cmake -S "$ws/runtime" -B "$cfg" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=/src/ps5/cmake/ps5-as-linux.cmake -DPS5_SDK_TOOLCHAIN="$sdk/toolchain/prospero.cmake" \
    -DMKW_BUILD_PRODUCTS=ON -DMKW_BUILD_PLATFORM_TESTS=OFF -DMKW_AURORA_DIR="$aurora" -DSDL_UNIX_CONSOLE_BUILD=ON \
    > "$cfg.configure.log" 2>&1 || { tail -30 "$cfg.configure.log" >&2; exit 1; }
report=/src/build/synthetic
mkdir -p "$report"
if SYNTHETIC_PS5_CFG=$cfg LINK_EXTRA=--error-limit=0 /src/scripts/build_full.sh spikes/synthetic > "$report/ps5-build.log" 2>&1; then
    tail -2 "$report/ps5-build.log"
else
    grep -E '^product for the PS5|^  [a-zA-Z_0-9-]+: [0-9]+ of' "$report/ps5-build.log" || true
    grep -q 'undefined symbol' "$report/ps5-build.log" || { tail -30 "$report/ps5-build.log" >&2; exit 1; }
    python3 -I /src/scripts/undefined_report.py "$report/ps5-build.log" "$report/undefined.json" || true
fi
cp "/cache/full/spikes-synthetic/product-report.json" "$report/" 2>/dev/null || true
