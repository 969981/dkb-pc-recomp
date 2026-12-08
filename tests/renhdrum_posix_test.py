"""The Win32 compat header of the RenHDrum bridge on Linux (runtime/third_party/renhdrum/renhdrum_posix.h).

Usage: python tests/renhdrum_posix_test.py --cc /path/to/clang

Compiles and runs tests/renhdrum_posix.c under a timeout.
"""
import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import host_cc  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=os.environ.get('CC') or shutil.which('clang'))
    parser.add_argument('--out', type=Path, default=ROOT / 'build' / 'tests' / 'renhdrum-posix')
    args = parser.parse_args()
    if not args.cc:
        parser.error('pass --cc with the project Clang executable')
    out = args.out
    out.mkdir(parents=True, exist_ok=True)
    exe = out / 'renhdrum_posix'
    subprocess.run([args.cc, '-std=gnu11', '-O2', '-Wall', '-Werror', str(ROOT / 'tests' / 'renhdrum_posix.c'),
                    *host_cc.GC_SECTIONS, '-pthread', '-o', str(exe)], check=True)
    return subprocess.run([str(exe)], timeout=60).returncode


if __name__ == '__main__':
    raise SystemExit(main())
