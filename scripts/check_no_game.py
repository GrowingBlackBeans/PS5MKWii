"""Prove that an app holds nothing of the game: no piece of the player's disc, and no translated function.

    python3 -I scripts/check_no_game.py <app folder, e.g. build/out/apps-ps5mkwii/PPSA98639> <extracted disc> <app's unpackaged ELF>

Every 32-byte piece of main.dol and StaticR.rel, at every 32nd byte, is looked for at every byte of every file of the app. Pieces that
say nothing are left out: fewer than 12 different byte values, such as padding, or fewer than 6 different steps between them, such as
counting tables, which fonts and code pages hold too. What the Wii itself defines is named below. For a release: run it
on the exact folder that is zipped. Exits with 1 if anything is found.
"""
import itertools
import pathlib
import re
import struct
import subprocess
import sys

SIZE = 32
app, disc, elf = (pathlib.Path(a) for a in sys.argv[1:4])


def table(name):
    """A table of the app's own, by its symbol."""
    lines = subprocess.run(["llvm-readelf-18", "-sW", "-C", str(elf)], check=True, capture_output=True, text=True).stdout.splitlines()
    at, size = next((int(l.split()[1], 16), int(l.split()[2])) for l in lines if l.endswith(" " + name))
    for l in subprocess.run(["llvm-readelf-18", "-lW", str(elf)], check=True, capture_output=True, text=True).stdout.splitlines():
        f = l.split()
        if f[:1] == ["LOAD"] and int(f[2], 16) <= at < int(f[2], 16) + int(f[4], 16):
            offset = int(f[1], 16) + at - int(f[2], 16)
            return elf.read_bytes()[offset:offset + size]
    sys.exit(f"{name} is not in the app")


# What the game and WiiCompiled's published source both hold because the Wii does, not because one came from the other:
published = b"\0".join([
    table("Wiimote::ExtCrypto::Detail::kKeygenSbox") + table("Wiimote::ExtCrypto::Detail::kSboxes"),  # the Wii Remote's extension cipher
    # how a Wii Remote describes itself over Bluetooth: its reports 0x10 to 0x3f (runtime/src/hle/bluetooth)
    bytes.fromhex("010600ff09019100" "8511950109019100" "8512950209019100" "8513950109019100" "8514950109019100" "8515950109019100"
                  "8516951509019100" "8517950609019100" "8518951509019100" "8519950109019100" "851a950109019100" "8520950609018100"
                  "8521951509018100" "8522950409018100" "8530950209018100" "8531950509018100" "8532950a09018100" "8533951109018100"
                  "8534951509018100" "8535951509018100" "8536951509018100" "8537951509018100" "853d951509018100"),
    b"/title/00000001/00000002/data/setting.txt",  # a file of the Wii's own system
    b"Jan\0Feb\0Mar\0Apr\0May\0Jun\0Jul\0Aug\0Sep\0Oct\0Nov\0Dec\0",
    # the system files for a first start, as WiiCompiled publishes them (from Dolphin): they hold the game's old web addresses
    *(p.read_bytes() for p in sorted(pathlib.Path("/src/third_party/wiicompiled/runtime/assets/wii").rglob("*")) if p.is_file()),
])
pieces = {}
for name in ("sys/main.dol", "files/rel/StaticR.rel"):
    data = (disc / name).read_bytes()
    for at in range(0, len(data) - SIZE, SIZE):
        piece = data[at:at + SIZE]
        pairs = struct.unpack(">16H", piece)
        steps = min(len({(b - a) % 256 for a, b in zip(piece, piece[1:])}), len({b - a for a, b in zip(pairs, pairs[1:])}))
        if len(set(piece)) >= 12 and steps >= 6 and piece not in published:
            pieces.setdefault(piece, f"{name}+{at:#x}")
# Looking each up by its first 8 bytes, as one number, keeps this to seconds.
starts = {int.from_bytes(piece[:8], sys.byteorder) for piece in pieces}
found = []
files = [p for p in app.rglob("*") if p.is_file()] + [elf]
for path in files:
    data = path.read_bytes()
    for shift in range(8):
        words = memoryview(data)[shift:shift + (len(data) - shift) // 8 * 8].cast("Q")
        for index in itertools.compress(itertools.count(), map(starts.__contains__, words)):
            at = shift + index * 8
            if (where := pieces.get(data[at:at + SIZE])) is not None:
                found.append(f"{path.name}+{at:#x} holds {where}")
symbols = subprocess.run(["llvm-nm-18", "--defined-only", "--format=just-symbols", str(elf)], check=True, capture_output=True, text=True).stdout.split()
functions = [s for s in symbols if re.fullmatch(r"(func|fn|loc)_80[0-9A-F]{6}.*", s)]
print(f"{len(pieces)} pieces of the game looked for in {len(files)} files, {sum(p.stat().st_size for p in files) / 1e6:.0f} MB: {len(found)} found")
print(f"translated functions: {len(functions)} of {len(symbols)} symbols")
for line in found[:20] + functions[:10]:
    print("  " + line)
sys.exit(1 if found or functions else 0)
