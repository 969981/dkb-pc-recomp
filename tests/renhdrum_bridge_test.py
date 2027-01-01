"""Compile and link the RenHDrum bridge without a controller or game files."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', required=True)
    args = ap.parse_args()
    libs = (['-lole32', '-luuid', '-lpropsys', '-lwinmm'] if os.name == 'nt'
            else ['-ldl', '-pthread', '-lm'])
    with tempfile.TemporaryDirectory() as temp:
        exe = Path(temp) / ('bridge.exe' if os.name == 'nt' else 'bridge')
        subprocess.run([args.cc, '-std=gnu11', '-O1', str(ROOT / 'tests/renhdrum_bridge_test.c'),
                        '-o', str(exe), *libs], check=True)
        subprocess.run([str(exe)], check=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
