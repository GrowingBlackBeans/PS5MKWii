"""Check that every WebGPU call aurora makes has a row in ps5/webgpu/map.tsv (option A's call-by-call map).

    python3 -I scripts/webgpu_map_check.py build/webgpu/calls.tsv ps5/webgpu/map.tsv

calls.tsv comes from scripts/aurora_webgpu_calls.sh (call, aurora files). Fails on a call with no row; warns on an
exact row that aurora no longer calls. Prints a summary by area and size.
"""
import fnmatch
import sys
from collections import Counter


def read_tsv(path):
    with open(path, encoding="utf-8") as f:
        return [line.rstrip("\n").split("\t") for line in f if line.strip() and not line.startswith("#")]


def main(calls_path, map_path):
    calls = {row[0]: row[1].split(",") for row in read_tsv(calls_path)}
    rows = read_tsv(map_path)
    for row in rows:
        if len(row) < 4 or row[2] not in ("S", "M", "L"):
            print(f"map.tsv: bad row {row!r}", file=sys.stderr)
            return 1
    exact = {row[0]: row for row in rows if "*" not in row[0]}
    patterns = [row for row in rows if "*" in row[0]]

    unmapped, used, by_area, by_size = [], set(), Counter(), Counter()
    for call in sorted(calls):
        row = exact.get(call) or next((r for r in patterns if fnmatch.fnmatchcase(call, r[0])), None)
        if row is None:
            unmapped.append(call)
            continue
        by_area[row[1]] += 1
        if row[0] not in used:  # sizes count work items (map rows), not the 35 calls one pattern row covers
            by_size[row[2]] += 1
        used.add(row[0])

    stale = sorted(name for name in exact if name not in used)
    for name in stale:
        print(f"warning: map.tsv row {name} is no longer called by aurora")
    area = ", ".join(f"{a} {n}" for a, n in sorted(by_area.items(), key=lambda kv: -kv[1]))
    print(f"mapped {len(calls) - len(unmapped)} of {len(calls)} calls: {area}")
    print(f"{len(used)} map rows; size: S {by_size['S']}, M {by_size['M']}, L {by_size['L']}")
    if unmapped:
        print(f"{len(unmapped)} calls with no row in ps5/webgpu/map.tsv:", file=sys.stderr)
        for call in unmapped:
            print(f"  {call}  ({', '.join(calls[call])})", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    sys.exit(main(sys.argv[1], sys.argv[2]))
