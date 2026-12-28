"""Write the table of the app's symbols that game.elf may use (ps5/module/game_module.h).

    python3 -I scripts/module_exports.py <list of names, one a line> <out.S>

Sorted by name as strcmp sorts, because the loader searches it by halves. It is assembly because the names are the linker's, of
functions and variables alike.
"""
import sys

names = sorted({line.strip() for line in open(sys.argv[1], encoding="ascii") if line.strip() and not line.startswith("#")})
if not names:
    sys.exit("no names")
out = ["/* made by scripts/module_exports.py */", '    .section .rodata.ps5mkwii_names,"a"']
out += [f'.Lname{i}: .asciz "{n}"' for i, n in enumerate(names)]
out += ['    .section .data.rel.ro.ps5mkwii_exports,"aw"', "    .balign 8", "    .globl ps5mkwii_exports", "ps5mkwii_exports:"]
out += [f'    .quad .Lname{i}, "{n}"' for i, n in enumerate(names)]
out += ['    .section .rodata.ps5mkwii_export_count,"a"', "    .balign 4", "    .globl ps5mkwii_export_count", f"ps5mkwii_export_count: .long {len(names)}",
        '    .section .note.GNU-stack,"",@progbits', ""]
open(sys.argv[2], "w", encoding="ascii").write("\n".join(out))
print(f"{len(names)} exports")
