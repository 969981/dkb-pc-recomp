"""The pack reader and the frame rule of frame_gen_by = fsr4 (runtime/fsr4fi_plan.h) on the CPU, without game files
or a GPU.

The plans tools/fsr4fi/mkpack.py must write for the pack test's two recordings (tests/fsr4fi_pack_test.py expected,
which that test holds mkpack.py to) are handed to the reader too: what the tool writes, the runtime reads.

Usage: python tests/fsr4fi_plan_test.py --cc <clang>
"""
import argparse
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tests'))
import fsr4fi_pack_test  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', required=True)
    args = ap.parse_args()
    out = ROOT / 'build/tests/fsr4fi-plan'
    out.mkdir(parents=True, exist_ok=True)
    plans = []
    for marked in (False, True):
        plans.append(out / f'written-{int(marked)}.txt')
        plans[-1].write_text('\n'.join(fsr4fi_pack_test.expected(marked)) + '\n')
    for opt in ('-O0', '-O2'):
        exe = out / f'fsr4fi-plan-{opt[1:]}.exe'
        subprocess.run([args.cc, '-std=gnu11', opt, '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'runtime'),
                        str(ROOT / 'tests/fsr4fi_plan_test.c'), '-o', str(exe), '-lm'], check=True)
        subprocess.run([str(exe)] + [str(p) for p in plans], check=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
