"""tools/fnprof_diff.py on a synthetic DKB_FNPROF tsv: cumulative dumps become per-window counts."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import fnprof_diff as fd

# before: a=5 b=2; map: a=+5 (10 total), b=+0, c=+7; after: a=+1, c=+0, d=+3
TSV = """before\tmain+0x10\t5
before\tmain+0x20\t2
before\t#dropped\t0
map\tmain+0x10\t10
map\tmain+0x20\t2
map\tmain+0x30\t7
map\t#dropped\t0
after\tmain+0x10\t11
after\tmain+0x20\t2
after\tmain+0x30\t7
after\tsdk+0x40\t3
after\t#dropped\t0
""".splitlines(True)


class T(unittest.TestCase):
    def test_windows(self):
        w = dict(fd.windows(TSV))
        self.assertEqual(w['map'], {'main+0x10': 5, 'main+0x30': 7})
        self.assertEqual(w['after'], {'main+0x10': 1, 'sdk+0x40': 3})

    def test_select(self):
        w = fd.windows(TSV)
        self.assertEqual(fd.select(w, ['map'], ['before', 'after']), [('main+0x30', 7)])
        self.assertEqual(fd.select(w, ['after'], ['map'], True), [('main+0x30', 7)])
        self.assertEqual(fd.select(w, ['after'], ['before', 'map']), [('sdk+0x40', 3)])


if __name__ == '__main__':
    unittest.main()
