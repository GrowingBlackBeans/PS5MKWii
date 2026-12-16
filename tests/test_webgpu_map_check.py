"""webgpu_map_check must pass a fully mapped call list and fail when a call has no row. Needs pytest."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..', 'scripts'))
import webgpu_map_check  # noqa: E402

MAP = '# comment\nwgpuQueueSubmit\tsync\tM\tvkQueueSubmit\t\nwgpu*Release\tlifetime\tM\t(count)\t\n'


def write(tmp_path, name, text):
    p = tmp_path / name
    p.write_text(text)
    return str(p)


def test_exact_and_pattern_rows_cover_calls(tmp_path):
    calls = write(tmp_path, 'calls.tsv', 'wgpuQueueSubmit\tlib/a.cpp\nwgpuBufferRelease\tlib/a.cpp,lib/b.cpp\n')
    assert webgpu_map_check.main(calls, write(tmp_path, 'map.tsv', MAP)) == 0


def test_unmapped_call_fails(tmp_path, capsys):
    calls = write(tmp_path, 'calls.tsv', 'wgpuQueueSubmit\tlib/a.cpp\nwgpuDeviceCreateBuffer\tlib/a.cpp\n')
    assert webgpu_map_check.main(calls, write(tmp_path, 'map.tsv', MAP)) == 1
    assert 'wgpuDeviceCreateBuffer' in capsys.readouterr().err


def test_bad_size_fails(tmp_path):
    calls = write(tmp_path, 'calls.tsv', 'wgpuQueueSubmit\tlib/a.cpp\n')
    assert webgpu_map_check.main(calls, write(tmp_path, 'map.tsv', 'wgpuQueueSubmit\tsync\tXL\tx\n')) == 1
