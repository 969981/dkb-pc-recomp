"""hos_sdl_init (runtime/input.c) takes one SDL reference per subsystem, however often it is asked.

The RenHDrum bridge asks for SDL's audio every 5 s while a DualSense shows no audio device. SDL counts its callers in 8
bits, so 256 references made it start its audio over and free the game's output stream (#762, #821).

Usage: python tests/sdl_init_ref_test.py [--cc clang] [--out DIR]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess

from nvn2_compute_c0_test import function

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
static uint8_t refs[32];
static int starts, fail;
static bool SDL_InitSubSystem(uint32_t flags) {   // SDL.c: one 8-bit count per subsystem; 0 starts it, again if need be
    if (fail) return false;
    for (int i = 0; i < 32; i++)
        if (flags >> i & 1 && refs[i]++ == 0) starts++;
    return true;
}
%s
int main(void) {
    fail = 1;
    assert(!hos_sdl_init(0x10) && !starts);
    fail = 0;
    for (int i = 0; i < 1000; i++) assert(hos_sdl_init(0x10));
    assert(starts == 1 && refs[4] == 1);
    assert(hos_sdl_init(0x10 | 0x2000) && starts == 2 && refs[4] == 1 && refs[13] == 1);
    puts("hos_sdl_init: one reference per subsystem after 1000 calls");
    return 0;
}
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', default=os.environ.get('CC') or shutil.which('clang'))
    ap.add_argument('--out', type=Path, default=ROOT / 'build' / 'tests' / 'sdl-init-ref')
    args = ap.parse_args()
    if not args.cc:
        ap.error('pass --cc with a C compiler')
    args.out.mkdir(parents=True, exist_ok=True)
    source = args.out / 'sdl_init_ref.c'
    source.write_text(HARNESS % function((ROOT / 'runtime' / 'input.c').read_text(encoding='utf-8'),
                                         'int hos_sdl_init(uint32_t subsystems)'), encoding='utf-8')
    exe = args.out / ('sdl_init_ref.exe' if os.name == 'nt' else 'sdl_init_ref')
    env = dict(os.environ, PATH=str(Path(args.cc).parent) + os.pathsep + os.environ.get('PATH', ''))
    subprocess.run([args.cc, '-std=gnu11', '-O1', '-Wall', '-Wno-unused-function', str(source), '-o', str(exe)],
                   check=True, env=env)
    subprocess.run([str(exe)], check=True, env=env)


if __name__ == '__main__':
    main()
