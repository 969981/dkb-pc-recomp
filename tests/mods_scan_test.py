"""Standalone check of runtime/mods_scan.h on synthetic a mods tree; no game data, no GPU."""
import os
import sys
import argparse
from pathlib import Path
import subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import host_cc  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', required=True)
    ap.add_argument('--opt', choices=('0', '2'), default='2')
    ap.add_argument('--out', type=Path, default=ROOT / 'build/tests/mods-scan')
    args = ap.parse_args()
    out = args.out.resolve()
    out.relative_to((ROOT / 'build').resolve())
    out.mkdir(parents=True, exist_ok=True)
    exe = out / 'mods_scan_test.exe'
    rt = ROOT / 'runtime'
    command = [args.cc, '-std=gnu11', '-O' + args.opt, '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers', '-Wno-sign-compare',
               '-Wno-unused-parameter', '-I', rt,
               ROOT / 'tests/mods_scan_test.c', rt / 'platform' / host_cc.PLATFORM_SOURCE, rt / 'platform/common.c',
               '-o', exe, *host_cc.PLATFORM_LIBS]
    compiled = subprocess.run([str(x) for x in command], capture_output=True, text=True, timeout=120)
    if compiled.returncode:
        print(compiled.stdout + compiled.stderr)
        return compiled.returncode
    result = subprocess.run([str(exe), str(out / 'tree')], capture_output=True, text=True, timeout=30)
    print(result.stdout + result.stderr, end='')
    return result.returncode


if __name__ == '__main__':
    raise SystemExit(main())
