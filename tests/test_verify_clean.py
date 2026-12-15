"""verify_clean must refuse game files and pass ordinary source. Builds throwaway repos; needs git and pytest."""
import os
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..', 'tools'))
import verify_clean  # noqa: E402


def make_repo(tmp_path, files):
    subprocess.run(['git', 'init', '-q', str(tmp_path)], check=True)
    for name, data in files.items():
        p = tmp_path / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
    return str(tmp_path)


def refused(repo):
    return {name for name, found in verify_clean.scan_tree(repo) if found}


def test_clean_source_passes(tmp_path):
    repo = make_repo(tmp_path, {'ps5/platform.c': b'int main(void){return 0;}\n', 'README.md': b'# hi\n'})
    assert refused(repo) == set()


def test_wii_disc_magic_refused_even_when_renamed(tmp_path):
    header = bytearray(64)
    header[0x18:0x1c] = b'\x5d\x1c\x9e\xa3'
    repo = make_repo(tmp_path, {'notes/harmless.txt': bytes(header)})
    assert refused(repo) == {'notes/harmless.txt'}


def test_nintendo_formats_refused(tmp_path):
    repo = make_repo(tmp_path, {'a.bin': b'Yaz0' + bytes(60), 'b.bin': b'RSTM' + bytes(60), 'c.bin': b'RKGD' + bytes(60)})
    assert refused(repo) == {'a.bin', 'b.bin', 'c.bin'}


def test_banned_extensions_refused(tmp_path):
    # force-add past .gitignore isn't needed here: the throwaway repo has no .gitignore
    repo = make_repo(tmp_path, {'main.dol': b'x', 'StaticR.rel': b'x', 'out/eboot.bin': b'x'})
    assert refused(repo) == {'main.dol', 'StaticR.rel', 'out/eboot.bin'}


def test_oversized_refused(tmp_path):
    repo = make_repo(tmp_path, {'big.bin': bytes(verify_clean.MAX_BYTES + 1)})
    assert refused(repo) == {'big.bin'}
