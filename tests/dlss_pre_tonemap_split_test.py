"""Unit tests for frame-scoped pre-tonemap DLSS state across split submits and abandoned frames."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def function(source, declaration):
    start = source.index(declaration)
    brace = source.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', default=os.environ.get('CC') or shutil.which('clang'))
    ap.add_argument('--deps', type=Path, required=True, help='runtime deps directory containing include/vulkan and include/vma')
    ap.add_argument('--source-root', type=Path, default=ROOT)
    args = ap.parse_args()
    if not args.cc:
        ap.error('pass --cc')
    include = args.deps / 'include' if (args.deps / 'include').is_dir() else args.deps

    sidecar_src = (args.source_root / 'runtime/vk_sidecar.c').read_text(encoding='utf-8')
    exec_src = (args.source_root / 'runtime/vk_exec.c').read_text(encoding='utf-8')

    pre_start = exec_src.index('// ---- Pre-tonemap DLSS state & frame boundary scanner')
    pre_end = exec_src.index('// ---- command buffer parts')
    exec_block = '#define CALL_DEPTH 16\n' + exec_src[pre_start:pre_end]

    fixture = (ROOT / 'tests/dlss_pre_tonemap_split_test.c').read_text(encoding='utf-8')
    fixture = fixture.replace('/* PRODUCTION_SIDECAR */', sidecar_src)
    fixture = fixture.replace('/* PRODUCTION_EXEC */', exec_block)

    with tempfile.TemporaryDirectory(prefix='dkb-pre-pt-split-') as tmp:
        src = Path(tmp) / 'fixture.c'
        src.write_text(fixture, encoding='utf-8')
        for opt in ('-O0', '-O2'):
            exe = Path(tmp) / (f'split-{opt[1:]}' + ('.exe' if os.name == 'nt' else ''))
            subprocess.run([args.cc, '-std=gnu11', opt, '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-I', str(args.source_root / 'runtime'), '-I', str(include),
                            '-I', str(include / 'vma'), str(src), '-o', str(exe)], check=True)
            res = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
            print(res.stdout.strip())
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
