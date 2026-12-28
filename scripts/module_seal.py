"""End game.elf with its checksum, which the app reads first (ps5/module/game_module.cpp): a copy cut short or damaged on its way to
the console then ends in a message. python3 -I scripts/module_seal.py <game.elf>
"""
import sys
import zlib

with open(sys.argv[1], "r+b") as f:
    data = f.read()
    f.write(b"PS5MKWii" + zlib.crc32(data).to_bytes(4, "little"))
