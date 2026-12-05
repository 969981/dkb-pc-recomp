"""Tests for the pipeline cache autosave timing in runtime/vk_pipeline.c (autosave_once).

Compiles the real autosave_once with a fake clock, fake pipeline counts and a fake pipeline_save, then checks:
1. A save waits for DKB_PCACHE_QUIET ms (default 3000) without a new pipeline, so it does not land in a burst.
2. Builds that never stop still get a save 2 minutes after the first one since the last save.
3. Saves stay at least 20 s apart, and nothing is saved when no pipeline was built.
4. DKB_PCACHE_QUIET=0 saves at the first tick past 20 s, as before.
5. A save the cache gate refused (pipeline_save(1) returns 0) is retried at the next tick.
6. GPL stage libraries built into the cache count as builds: a stream of them alone holds the save back.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from pcache_gate_test import extract_function, find_cc  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]

HEAD = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t fake_now;
static uint64_t plat_now_ms(void) { return fake_now; }
static const char *fake_quiet;
static const char *cfg_get(const char *name) { return !strcmp(name, "DKB_PCACHE_QUIET") ? fake_quiet : NULL; }
static void rt_log(const char *fmt, ...) { (void)fmt; }
enum { LIB_VI, LIB_PR, LIB_FS, LIB_FO };
static struct { int ready; int lock; struct { uint64_t lib_n[4]; } g; } P = {.ready = 1};
static int lock_depth;
static void plat_mutex_lock_shared(int *m) { (void)m; lock_depth++; }
static void plat_mutex_unlock_shared(int *m) { (void)m; lock_depth--; }
static struct { uint32_t pend_n; } K;
static void keys_flush(void) {}
static void gfx_shader_record_flush(int force) { (void)force; }
typedef struct { uint64_t graphics, compute; } VkPipeStats;
static uint64_t built;
static void vk_pipeline_stats(VkPipeStats *s) { memset(s, 0, sizeof *s); s->graphics = built; }
static int saves, refuse;
static uint64_t save_at[64];
static int pipeline_save(int try_only) {
    if (!try_only) abort();
    if (refuse) { refuse--; return 0; }
    save_at[saves++] = fake_now;
    return 1;
}
'''

TAIL = r'''
// One autosave tick every 500 ms, as the autosave thread runs it; a pipeline is built at each tick in [from, to).
static void run(uint64_t until, uint64_t from, uint64_t to) {
    for (; fake_now <= until; fake_now += 500) {
        if (fake_now >= from && fake_now < to) built++;
        autosave_once();
    }
}

#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); return 1; } } while (0)

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    fake_now = 100000;   // the clock does not start at 0
    if (!strcmp(mode, "burst")) {
        run(100000, 100000, 100001);   // one pipeline: saved 3 s later, once no other came
        run(130000, 0, 0);
        CHECK(saves == 1 && save_at[0] == 103000, "first save at %llu, %d saves", (unsigned long long)save_at[0], saves);
        run(160000, 140000, 150000);   // a 10 s burst 37 s after the save, its last build at 149.5 s
        CHECK(saves == 2 && save_at[1] == 152500, "burst save at %llu, %d saves", (unsigned long long)save_at[1], saves);
        run(200000, 0, 0);
        CHECK(saves == 2, "saved with no new pipeline");
    } else if (!strcmp(mode, "steady")) {
        run(400000, 100000, 1000000);   // a build at every tick, never quiet
        CHECK(saves == 2, "%d saves", saves);
        CHECK(save_at[0] == 220000 && save_at[1] == 340500, "saves at %llu, %llu", (unsigned long long)save_at[0],
              (unsigned long long)save_at[1]);
    } else if (!strcmp(mode, "spacing")) {
        run(100000, 100000, 100001);
        run(110000, 108000, 108001);   // a pipeline 5 s after the first save: quiet by 111 s, but 20 s not yet passed
        run(130000, 0, 0);
        CHECK(saves == 2 && save_at[1] == 123000, "second save at %llu, %d saves", (unsigned long long)save_at[1],
              saves);
    } else if (!strcmp(mode, "zero")) {
        fake_quiet = "0";
        run(100000, 100000, 100001);
        CHECK(saves == 1 && save_at[0] == 100000, "first save at %llu", (unsigned long long)save_at[0]);
        run(150000, 110000, 150000);
        CHECK(saves == 3 && save_at[1] == 120000 && save_at[2] == 140000, "saves at %llu, %llu (%d)",
              (unsigned long long)save_at[1], (unsigned long long)save_at[2], saves);
    } else if (!strcmp(mode, "libs")) {
        run(100000, 100000, 100001);   // one pipeline, then stage libraries only, one per tick up to 109.5 s
        for (; fake_now <= 120000; fake_now += 500) {
            if (fake_now >= 101000 && fake_now < 110000) P.g.lib_n[fake_now % 1000 ? LIB_PR : LIB_FS]++;
            P.g.lib_n[LIB_VI]++, P.g.lib_n[LIB_FO]++;   // shaderless libraries: not built into the cache, not counted
            autosave_once();
        }
        CHECK(lock_depth == 0, "P.lock left held");
        CHECK(saves == 1 && save_at[0] == 112500, "save at %llu (%d saves), not 3 s after the last library",
              (unsigned long long)save_at[0], saves);
    } else if (!strcmp(mode, "refused")) {
        refuse = 2;
        run(110000, 100000, 100001);
        CHECK(saves == 1 && save_at[0] == 104000, "save at %llu after two refusals", (unsigned long long)save_at[0]);
    } else {
        return 2;
    }
    return 0;
}
'''


class PcacheAutosaveTest(unittest.TestCase):
    cc = None
    out_dir = None
    exe = None

    @classmethod
    def setUpClass(cls):
        text = (ROOT / 'runtime' / 'vk_pipeline.c').read_text(encoding='utf-8')
        cls.tmp = tempfile.TemporaryDirectory()
        work = Path(cls.out_dir) if cls.out_dir else Path(cls.tmp.name)
        work.mkdir(parents=True, exist_ok=True)
        src = work / 'pcache_autosave_harness.c'
        cls.exe = work / ('pcache_autosave_harness.exe' if os.name == 'nt' else 'pcache_autosave_harness')
        src.write_text(HEAD + extract_function(text, 'autosave_once') + TAIL, encoding='utf-8')
        res = subprocess.run([find_cc(cls.cc), '-std=gnu11', '-O2', '-Wall', '-Wextra', str(src), '-o', str(cls.exe)],
                             capture_output=True, text=True)
        if res.returncode:
            raise AssertionError(f'compile failed:\n{res.stderr}')

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def scenario(self, mode):
        run = subprocess.run([str(self.exe), mode], capture_output=True, text=True, timeout=15)
        self.assertEqual(run.returncode, 0, f'{mode}: {run.stderr}')

    def test_save_waits_for_a_quiet_period(self):
        self.scenario('burst')

    def test_steady_builds_save_every_two_minutes(self):
        self.scenario('steady')

    def test_saves_stay_twenty_seconds_apart(self):
        self.scenario('spacing')

    def test_quiet_zero_saves_as_before(self):
        self.scenario('zero')

    def test_refused_save_retries(self):
        self.scenario('refused')

    def test_stage_libraries_count_as_builds(self):
        self.scenario('libs')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=os.environ.get('CC'))
    parser.add_argument('--out', default=None)
    args, rest = parser.parse_known_args()
    PcacheAutosaveTest.cc = args.cc
    PcacheAutosaveTest.out_dir = args.out
    unittest.main(argv=[sys.argv[0]] + rest)
