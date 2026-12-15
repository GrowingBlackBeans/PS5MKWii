"""Refuse game files in the repo.

Checks every file git would commit (tracked, staged, and untracked-but-not-ignored), or with --history every blob
ever committed, for Wii/GameCube disc images, Nintendo file formats, build outputs, and oversized files.
Upstream submodules are skipped (they are pinned public code, checked by their own projects).

Usage:  python3 -I tools/verify_clean.py [--history] [repo]
Exit 0 when clean, 1 when anything is found.
"""
import os
import subprocess
import sys

BANNED_EXT = {
    '.iso', '.wbfs', '.rvz', '.wia', '.gcz', '.ciso', '.nkit', '.bca', '.dol', '.rel', '.szs', '.brres', '.brstm',
    '.brsar', '.thp', '.kmp', '.kcl', '.tpl', '.bmg', '.rkg', '.ffpkg', '.self', '.elf', '.prx', '.pack',
}
BANNED_NAMES = {'rksys.dat', 'eboot.bin'}
# (offset, bytes, what)
MAGIC = [
    (0x18, b'\x5d\x1c\x9e\xa3', 'Wii disc image'),
    (0x1c, b'\xc2\x33\x9f\x3d', 'GameCube disc image'),
    (0, b'WBFS', 'WBFS image'),
    (0, b'WIA\x01', 'WIA image'),
    (0, b'RVZ\x01', 'RVZ image'),
    (0, b'Yaz0', 'Yaz0-compressed Nintendo archive'),
    (0, b'\x55\xaa\x38\x2d', 'U8 archive'),
    (0, b'bres', 'BRRES model/texture archive'),
    (0, b'RSTM', 'BRSTM music'),
    (0, b'RSAR', 'BRSAR sound archive'),
    (0, b'THP\x00', 'THP video'),
    (0, b'RKMD', 'KMP course data'),
    (0, b'MESGbmg1', 'BMG message file'),
    (0, b'\x00\x20\xaf\x30', 'TPL texture'),
    (0, b'RKGD', 'RKG ghost'),
    (0, b'RKSD', 'Mario Kart Wii save'),
]
MAX_BYTES = 5 * 1024 * 1024
SIZE_ALLOW = {'LICENSE'}


def git(repo, *args, data=None):
    return subprocess.run(['git', '-C', repo, *args], capture_output=True, input=data, check=True).stdout


def check(name, head, size):
    found = []
    base = os.path.basename(name).lower()
    ext = os.path.splitext(base)[1]
    if ext in BANNED_EXT or base in BANNED_NAMES or '.nkit' in base or base.endswith('-dumpinfo.txt'):
        found.append('banned file type')
    for off, magic, what in MAGIC:
        if head[off:off + len(magic)] == magic:
            found.append(what)
    if size > MAX_BYTES and name not in SIZE_ALLOW:
        found.append(f'larger than {MAX_BYTES // (1024 * 1024)} MB ({size} bytes)')
    return found


def submodule_paths(repo):
    try:
        out = git(repo, 'config', '--file', '.gitmodules', '--get-regexp', r'\.path$').decode()
    except subprocess.CalledProcessError:
        return set()
    return {line.split(' ', 1)[1] for line in out.splitlines()}


def scan_tree(repo):
    subs = submodule_paths(repo)
    names = git(repo, 'ls-files', '-z', '--cached', '--others', '--exclude-standard').decode().split('\0')
    for name in filter(None, names):
        if any(name == s or name.startswith(s + '/') for s in subs):
            continue
        path = os.path.join(repo, name)
        if not os.path.isfile(path) or os.path.islink(path):
            continue
        with open(path, 'rb') as f:
            head = f.read(64)
        yield name, check(name, head, os.path.getsize(path))


def scan_history(repo):
    listing = git(repo, 'rev-list', '--all', '--objects').decode().splitlines()
    names = {}
    for line in listing:
        sha, _, name = line.partition(' ')
        if name:
            names.setdefault(sha, name)
    if not names:
        return
    batch = git(repo, 'cat-file', '--batch-check=%(objectname) %(objecttype) %(objectsize)',
                data='\n'.join(names).encode()).decode().splitlines()
    blobs = [(l.split()[0], int(l.split()[2])) for l in batch if l.split()[1] == 'blob']
    for sha, size in blobs:
        head = git(repo, 'cat-file', 'blob', sha)[:64] if size else b''
        yield f'{names[sha]} ({sha[:10]})', check(names[sha], head, size)


def main(argv):
    history = '--history' in argv
    rest = [a for a in argv if a != '--history']
    repo = rest[0] if rest else os.getcwd()
    scanned, bad = 0, 0
    for name, found in (scan_history(repo) if history else scan_tree(repo)):
        scanned += 1
        if found:
            bad += 1
            print(f'REFUSED {name}: {", ".join(found)}')
    print(f'verify_clean: {scanned} files checked{" (all history)" if history else ""}, {bad} refused')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
