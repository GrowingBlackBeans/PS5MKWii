#!/usr/bin/env bash
# Name each step of a boot-trace.txt (ps5/diagnostics/boot_trace.c) with the function at its address. Inside the
# container, with the unpackaged ELF of the very build that wrote the trace:
#   scripts/dock.sh 'bash scripts/decode_boot_trace.sh <boot-trace.txt> build/out/spikes-synthetic/PPSA98635-llvm-pie.elf'
# Prints the trace with "anchor+0x..." replaced by the function name, and says which step ran last.
set -euo pipefail
trace=${1:?usage: decode_boot_trace.sh <boot-trace.txt> <app-llvm-pie.elf>}
elf=${2:?usage: decode_boot_trace.sh <boot-trace.txt> <app-llvm-pie.elf>}
anchor=$(llvm-nm-18 "$elf" | awk '$3 == "anchor" && !found { print $1; found = 1 }')
[[ -n $anchor ]] || { echo "no boot-trace anchor in $elf: not a BOOT_TRACE=1 build" >&2; exit 2; }
symbols=$(mktemp)
llvm-nm-18 -n --defined-only "$elf" | awk '$2 ~ /^[tTwW]$/' | llvm-cxxfilt-18 > "$symbols"
imports=$(mktemp)  # import slot -> name, for the trace's EMPTY lines
llvm-readelf-18 -rW "$elf" | awk '$3 == "R_X86_64_GLOB_DAT" || $3 == "R_X86_64_JUMP_SLOT" || $3 == "R_X86_64_64" { print $1, $5 }' > "$imports"
python3 -I - "$trace" "$symbols" "$anchor" "$imports" <<'EOF'
import bisect, re, sys
trace, symbols, anchor = sys.argv[1], sys.argv[2], int(sys.argv[3], 16)
slots = {}
for line in open(sys.argv[4]):
    parts = line.split()
    if len(parts) == 2:
        slots[int(parts[0], 16)] = parts[1]
table = []
for line in open(symbols):
    parts = line.rstrip("\n").split(" ", 2)
    if len(parts) == 3:
        table.append((int(parts[0], 16), parts[2]))
table.sort()
starts = [a for a, _ in table]
def name(address):
    i = bisect.bisect_right(starts, address) - 1
    if i < 0:
        return hex(address)
    base, symbol = table[i]
    return f"{symbol}+{address - base:#x}" if address != base else symbol
def replace(match):
    sign, value = match.group(1), int(match.group(2), 16)
    address = anchor + value if sign == "+" else anchor - value
    return f"{name(address)} [{address:#x}]"
lines = [l.rstrip("\n") for l in open(trace, errors="replace")]
empty = []
for l in lines:
    if l.startswith("EMPTY"):
        empty += [int(x, 16) for x in l.split()[1:]]
        continue
    print(re.sub(r"anchor([+-])0x([0-9a-f]+)", replace, l))
named = sorted({slots[o] for o in empty if o in slots})
if empty:
    print(f"IMPORTS THE CONSOLE LEFT EMPTY: {len(named)} (of {len(empty)} zero words scanned)")
    for n in named:
        print("  " + n)
last = next((l for l in reversed(lines) if l.strip()), "(empty)")
print("---")
for l in lines:
    if l.startswith("TERMINATE"):
        print("UNCAUGHT C++ EXCEPTION: " + l[len("TERMINATE "):])
if last.startswith("RUN "):
    print("LAST STEP STARTED AND NEVER FINISHED: " + re.sub(r"anchor([+-])0x([0-9a-f]+)", replace, last))
elif last.startswith("CRASH"):
    print("CRASHED: " + re.sub(r"anchor([+-])0x([0-9a-f]+)", replace, last))
else:
    print("last line: " + last)
EOF
rm -f "$symbols" "$imports"
