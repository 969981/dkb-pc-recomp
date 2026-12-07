"""recomp/gen.py run_chunks: a worker that dies abruptly must not hang the emit (multiprocessing.Pool would wait
forever, bpo-22393); the chunks without a result run again. Synthetic tasks, no game."""
import multiprocessing as mp
import os
import sys
import tempfile
import threading
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'recomp'))
import gen  # noqa: E402

DIE = 'GEN_WORKER_DEATH_MARKERS'   # folder of marker files, one per task number that kills its worker once


def work(task):
    marker = Path(os.environ[DIE]) / str(task)
    if task in (3, 5) and not marker.exists():
        marker.write_text('x')
        os._exit(1)
    return task * 2


def always_dies(task):
    if mp.parent_process() is not None:   # in a worker; the serial fallback runs in the parent
        os._exit(1)
    return task * 2


class WorkerDeathTest(unittest.TestCase):
    def run_with_timeout(self, fn):
        out = []
        t = threading.Thread(target=lambda: out.extend(gen.run_chunks(
            mp.get_context('spawn'), 2, ({}, {}, None, {}), list(range(8)), fn)), daemon=True)
        t.start()
        t.join(120)
        self.assertFalse(t.is_alive(), 'run_chunks hangs')
        return out

    def test_a_dead_worker_loses_no_chunk(self):
        with tempfile.TemporaryDirectory() as markers:
            os.environ[DIE] = markers
            self.assertEqual(sorted(self.run_with_timeout(work)), [t * 2 for t in range(8)])
            self.assertTrue((Path(markers) / '3').exists())

    def test_workers_that_keep_dying_fall_back_to_this_process(self):
        self.assertEqual(sorted(self.run_with_timeout(always_dies)), [t * 2 for t in range(8)])


if __name__ == '__main__':
    unittest.main()
