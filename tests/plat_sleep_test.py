"""Test of the macOS host sleep (runtime/platform/darwin.c, plat_sleep_ns) against a preemption inside its loop.

Usage: python tests/plat_sleep_test.py --cc /path/to/clang

tests/plat_sleep.c includes darwin.c with a clock that jumps forward on one chosen reading, as a preemption would, and
checks that each sleep returns within 200 ms; a sleep that never returns fails on the 60 s limit. Only macOS has this file; elsewhere the test is skipped.
"""
import sys
import argparse
import os
from pathlib import Path
import shutil
import subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import host_cc  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=os.environ.get('CC') or shutil.which('clang'))
    args = parser.parse_args()
    if not host_cc.DARWIN:
        print('skipped: darwin.c is the macOS platform layer')
        return 0
    if not args.cc:
        parser.error('pass --cc with the project Clang executable')
    out = ROOT / 'build' / 'tests' / 'plat-sleep'
    out.mkdir(parents=True, exist_ok=True)
    exe = out / 'plat_sleep'
    subprocess.run([args.cc, '-std=gnu11', '-O2', '-Wall', '-fno-strict-aliasing', '-I', str(ROOT / 'runtime'),
                    '-I', '/opt/homebrew/include', '-L', '/opt/homebrew/lib', str(ROOT / 'tests' / 'plat_sleep.c'),
                    *host_cc.GC_SECTIONS, *host_cc.PLATFORM_LIBS, '-o', str(exe)], check=True)
    try:
        return subprocess.run([str(exe)], timeout=60).returncode
    except subprocess.TimeoutExpired:
        print('FAIL: a sleep did not return within 60 s')
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
