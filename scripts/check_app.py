"""Our own gate on a built PS5 app folder, on top of the boilerplate's checks.

- eboot.bin is a fake-signed SELF (magic 0x1D3D154F). Unresolved imports are refused earlier, by lld at link time.
- sce_sys/param.json carries a title ID of the form PPSA#####, and sce_module/libc.prx is present.

Usage: python3 -I scripts/check_app.py build/out/<app>/<TITLE_ID>
"""
import json
import os
import struct
import sys

FSELF_MAGIC = 0x1D3D154F


def fail(msg):
    print(f'check_app: FAIL {msg}')
    sys.exit(1)


def main(folder):
    eboot = os.path.join(folder, 'eboot.bin')
    if not os.path.isfile(eboot):
        fail('no eboot.bin')
    with open(eboot, 'rb') as f:
        magic = struct.unpack('<I', f.read(4))[0]
    if magic != FSELF_MAGIC:
        fail(f'eboot.bin magic {magic:#010x}, expected {FSELF_MAGIC:#010x} (fake-signed SELF)')
    param_path = os.path.join(folder, 'sce_sys', 'param.json')
    try:
        param = json.load(open(param_path, encoding='utf-8'))
    except (OSError, ValueError) as e:
        fail(f'param.json unreadable: {e}')
    title = param.get('titleId', '')
    if not (len(title) == 9 and title.startswith('PPSA') and title[4:].isdigit()):
        fail(f'bad titleId {title!r}')
    if os.path.basename(os.path.normpath(folder)) != title:
        fail(f'folder name does not match titleId {title}')
    if not os.path.isfile(os.path.join(folder, 'sce_module', 'libc.prx')):
        fail('sce_module/libc.prx missing')
    size = os.path.getsize(eboot)
    print(f'check_app: OK {title} {param.get("contentVersion")} eboot.bin {size} bytes, fake-signed')


if __name__ == '__main__':
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    main(sys.argv[1])
