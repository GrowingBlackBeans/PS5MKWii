"""Sort the undefined symbols of a failed PS5 link by the layer that must provide them.

    python3 -I scripts/undefined_report.py <link log> <report.json>

Reads lld's "undefined symbol: X" lines (with --error-limit=0 every one is listed) and the "referenced by" line
under each. SDL3 and WebGPU (Dawn) are replaced on the PS5, by our SDL shim and the option A layer; anything else
is a gap in the PS5 platform (libc, libc++, the OS) or in what we compiled. Exits 0 when nothing is undefined.
"""
import json
import re
import sys
from collections import defaultdict


def layer(symbol):
    if symbol.startswith("SDL_"):
        return "SDL3 (our PS5 shim)"
    if symbol.startswith("wgpu") or symbol.startswith("dawn::") or "dawn" in symbol.lower():
        return "WebGPU / Dawn (option A layer)"
    return "PS5 platform or build"


def main(log_path, out_path):
    text = open(log_path, encoding="utf-8", errors="replace").read().splitlines()
    found = defaultdict(set)
    for i, line in enumerate(text):
        m = re.search(r"undefined symbol: (.+)$", line)
        if not m:
            continue
        symbol = m.group(1).strip()
        ref = ""
        for nxt in text[i + 1:i + 4]:
            r = re.search(r">>> referenced by (\S+)", nxt)
            if r:
                ref = r.group(1)
                break
        found[symbol].add(ref)
    groups = defaultdict(dict)
    for symbol, refs in sorted(found.items()):
        groups[layer(symbol)][symbol] = sorted(r for r in refs if r)
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(groups, f, indent=1)
    print(f"undefined at the PS5 link: {len(found)} symbols")
    for name, symbols in sorted(groups.items(), key=lambda kv: -len(kv[1])):
        print(f"  {name}: {len(symbols)}")
        if name.startswith("PS5"):
            for s in list(symbols)[:40]:
                print(f"    {s}")
    return 0 if not found else 1


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    sys.exit(main(*sys.argv[1:]))
