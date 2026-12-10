"""Modules through the real spirv_inline (runtime/spirv_inline.c, DKB_SPIRV_INLINE), each output checked with spirv-val.
No Vulkan, GPU or game runs.

A fragment module calls a one-block helper twice. The helper extracts component 3 of its vec4 parameter, whose id is
also 3, so a literal renumbered as an id would show, and multiplies it under NoContraction. The test checks that both
calls are gone, that the literal stays 3, that each copy of the multiply keeps NoContraction, and that a helper with a
local variable is left alone. With --cache (a folder of the game's .spv modules, build/<version>/shader-cache) every
module the pass changes is checked with spirv-val too.
"""
import argparse
from pathlib import Path
import struct
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
OP_DECORATE, OP_FUNCTION_CALL, OP_COMPOSITE_EXTRACT, NO_CONTRACTION = 71, 57, 81, 42


def instr(op, *words):
    return [(len(words) + 1) << 16 | op, *words]


def module(local_variable=False):
    MAIN, VOID, H_P, FNV, FLOAT, V4, POUT, OUT, FNH, C2, CV, H, H_L, H_X, H_MUL, ML, R1, R2, S, VV = range(1, 21)
    PF, VAR = 21, 22
    w = [0x07230203, 0x00010300, 0, 23 if local_variable else 21, 0]
    w += instr(17, 1) + instr(14, 0, 1)
    w += instr(15, 4, MAIN, 0x6e69616d, 0, OUT) + instr(16, MAIN, 7)
    w += instr(OP_DECORATE, OUT, 30, 0) + instr(OP_DECORATE, H_MUL, NO_CONTRACTION)
    w += instr(19, VOID) + instr(33, FNV, VOID) + instr(22, FLOAT, 32) + instr(23, V4, FLOAT, 4)
    w += instr(32, POUT, 3, V4) + instr(59, POUT, OUT, 3) + instr(33, FNH, FLOAT, V4)
    if local_variable:
        w += instr(32, PF, 7, FLOAT)
    w += instr(43, FLOAT, C2, 0x40000000) + instr(44, V4, CV, C2, C2, C2, C2)
    w += instr(54, FLOAT, H, 0, FNH) + instr(55, V4, H_P) + instr(248, H_L)
    if local_variable:
        w += instr(59, PF, VAR, 7)
    w += instr(OP_COMPOSITE_EXTRACT, FLOAT, H_X, H_P, 3)          # literal 3, the same number as the parameter's id
    w += instr(133, FLOAT, H_MUL, H_X, C2)                         # OpFMul
    w += instr(254, H_MUL) + instr(56)
    w += instr(54, VOID, MAIN, 0, FNV) + instr(248, ML)
    w += instr(OP_FUNCTION_CALL, FLOAT, R1, H, CV) + instr(OP_FUNCTION_CALL, FLOAT, R2, H, CV)
    w += instr(129, FLOAT, S, R1, R2) + instr(80, V4, VV, S, S, S, S) + instr(62, OUT, VV)
    w += instr(253) + instr(56)
    return w


def ops(words):
    i, out = 5, []
    while i < len(words):
        n = words[i] >> 16
        out.append((words[i] & 0xffff, words[i + 1:i + n]))
        i += n
    return out


class Inline(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        args.out.mkdir(parents=True, exist_ok=True)
        harness = args.out / 'harness.c'
        harness.write_text(r'''#include <stdio.h>
#include <stdlib.h>
#include "spirv_inline.h"
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    static uint32_t w[1 << 22];
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    size_t n = fread(w, 4, 1 << 22, f);
    fclose(f);
    uint64_t out_n = 0;
    unsigned calls = 0;
    uint32_t *o = spirv_inline(w, n, &out_n, &calls);
    if (!o) return 3;
    f = fopen(argv[2], "wb");
    fwrite(o, 4, out_n, f);
    fclose(f);
    free(o);
    printf("%u\n", calls);
    return 0;
}
''', encoding='utf-8')
        cls.exe = args.out / 'harness.exe'
        subprocess.run([str(args.cc), '-O1', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'runtime'), str(harness),
                        str(ROOT / 'runtime/spirv_inline.c'), '-o', str(cls.exe)], check=True, capture_output=True,
                       text=True, timeout=120)

    def run_pass(self, name, src):
        dst = args.out / (name + '.out.spv')
        run = subprocess.run([str(self.exe), str(src), str(dst)], capture_output=True, text=True, timeout=30)
        if run.returncode == 3:
            return None
        self.assertEqual(run.returncode, 0, run.stderr)
        check = subprocess.run([str(args.spirv_val), '--target-env', 'vulkan1.3', str(dst)], capture_output=True,
                               text=True, timeout=30)
        self.assertEqual(check.returncode, 0, name + ': ' + check.stdout + check.stderr)
        data = dst.read_bytes()
        return int(run.stdout), list(struct.unpack(f'<{len(data) // 4}I', data))

    def write(self, name, words):
        src = args.out / (name + '.in.spv')
        src.write_bytes(struct.pack(f'<{len(words)}I', *words))
        return src

    def test_both_calls_are_inlined_with_literals_and_decorations_kept(self):
        calls, words = self.run_pass('helper', self.write('helper', module()))
        self.assertEqual(calls, 2)
        found = ops(words)
        self.assertEqual(sum(op == OP_FUNCTION_CALL for op, _ in found), 0)
        extracts = [a for op, a in found if op == OP_COMPOSITE_EXTRACT]
        self.assertEqual(len(extracts), 3)                          # the helper's own and one per call
        self.assertTrue(all(a[3] == 3 for a in extracts), extracts)
        self.assertEqual(sum(op == OP_DECORATE and a[1] == NO_CONTRACTION for op, a in found), 3)
        self.assertEqual(words[3], 25)                              # two new ids per call

    def test_a_helper_with_a_local_variable_is_left_alone(self):
        self.assertIsNone(self.run_pass('local', self.write('local', module(local_variable=True))))

    def test_the_game_modules_stay_valid(self):
        if not args.cache or not args.cache.is_dir():
            self.skipTest('no --cache folder of the game modules')
        changed = 0
        for src in sorted(args.cache.glob('*.spv')):
            if self.run_pass('cache', src) is not None:
                changed += 1
        self.assertGreater(changed, 0)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--cc', type=Path, required=True)
    parser.add_argument('--spirv-val', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--cache', type=Path)
    args, rest = parser.parse_known_args()
    unittest.main(argv=[__file__, *rest])
