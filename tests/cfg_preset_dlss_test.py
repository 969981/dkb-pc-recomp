"""The performance presets' choice of DLSS on Linux (runtime/cfg.c cfg_preset_resolve), with the real cfg.c and the real
runtime/ngx_model.h. The GPU probe (vk_hw_probe), dlopen and dlclose and plat_exe_path are the test's own; the rest of the
host calls are stubs. DLSS is chosen only when the GPU reports NVIDIA, a file whose name begins with libnvidia-ngx-dlss.so
(the model, which NGX takes under any such name, runtime/ngx_model.h ngx_model_path) is next to the executable and
libnvidia-ngx.so.1 loads (NVK and nouveau report an NVIDIA GPU and have no such core); every other row gets FSR 3.1. cfg_preset_resolve runs once per process, so each row is one run of the harness.

Usage: python tests/cfg_preset_dlss_test.py --cc <clang> [--cfg <another cfg.c to test instead of runtime/cfg.c>]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''
#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <sys/stat.h>
#include "cfg.h"
#include "platform/platform.h"

const int rt_game_version = 0;
void rt_fatal(const char *f, ...) { (void)f; abort(); }
void rt_log(const char *f, ...) { (void)f; }
void plat_mutex_lock(PlatMutex *m) { (void)m; }
void plat_mutex_unlock(PlatMutex *m) { (void)m; }
int64_t plat_file_size(const char *p) { (void)p; return -1; }
int plat_file_write_atomic(const char *p, const void *d, size_t n) { (void)p; (void)d; (void)n; return 0; }
void plat_mem_info(float *u, float *t, float *p) { *u = *t = *p = 0; }
uint32_t plat_cpu_usable(void) { return 1; }
int plat_setenv(const char *n, const char *v) { (void)n; (void)v; return 1; }
uint8_t *plat_file_read(const char *p, uint64_t *s) { (void)p; (void)s; return NULL; }
void plat_firmware_ids(char a[64], char b[64], char c[64], char d[64]) { a[0] = b[0] = c[0] = d[0] = 0; }

// A file, not a folder, as runtime/platform/linux.c plat_file_exists.
int plat_file_exists(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}
int plat_exe_path(char *out, size_t cap) {
    const char *e = getenv("HARNESS_EXE");
    if (!e || strlen(e) >= cap) return 0;
    strcpy(out, e);
    return 1;
}

// The GPU: HARNESS_NVIDIA=1 reports an NVIDIA GPU (vendor 0x10de), as nouveau and NVK do too.
int vk_hw_probe(unsigned *vram_mib, int *integrated, int *nvidia) {
    *vram_mib = 12000, *integrated = 0, *nvidia = getenv("HARNESS_NVIDIA") && getenv("HARNESS_NVIDIA")[0] == '1';
    return 1;
}

// The NGX core: HARNESS_CORE=1 lets libnvidia-ngx.so.1 load (a dummy handle), anything else fails like NVK and nouveau.
static int opened, closed, bad_name;
static char handle;
void *dlopen(const char *name, int flags) {
    (void)flags;
    opened++;
    if (!name || strcmp(name, "libnvidia-ngx.so.1")) bad_name++;
    return getenv("HARNESS_CORE") && getenv("HARNESS_CORE")[0] == '1' ? (void *)&handle : NULL;
}
int dlclose(void *h) {
    if (h == (void *)&handle) closed++;
    return 0;
}

int main(void) {
    cfg_preset_resolve();
    const char *u = cfg_get("DKB_UPSCALER");
    printf("%s opened=%d closed=%d bad_name=%d\n", u ? u : "(none)", opened, closed, bad_name);
    return 0;
}
'''

REAL = 'libnvidia-ngx-dlss.so.310.9.16'

# nvidia, model files in the folder, core loads, preset level -> upscaler; the plan's "Preset choice" table, then more
ROWS = [
    # (name, nvidia, files, core, level, want)
    ('no NVIDIA, model, core', 0, [(REAL, 'f')], 1, 4, 'fsr3'),
    ('no NVIDIA, no model, no core', 0, [], 0, 4, 'fsr3'),
    ('NVIDIA, model, core', 1, [(REAL, 'f')], 1, 4, 'dlss'),
    ('NVIDIA, model, no core (NVK, nouveau)', 1, [(REAL, 'f')], 0, 4, 'fsr3'),
    ('NVIDIA, no model, core', 1, [], 1, 4, 'fsr3'),
    ('NVIDIA, .bak copy only, core (NGX loads it too)', 1, [(REAL + '.bak', 'f')], 1, 4, 'dlss'),
    ('NVIDIA, copy renamed without a version, core', 1, [('libnvidia-ngx-dlss.so', 'f')], 1, 4, 'dlss'),
    ('NVIDIA, folder named like the model, core', 1, [(REAL, 'dir')], 1, 4, 'fsr3'),
    ('NVIDIA, model of another feature, core', 1, [('libnvidia-ngx-dlssg.so.310.9.16', 'f')], 1, 4, 'fsr3'),
    ('NVIDIA, model and .bak copy, core', 1, [(REAL, 'f'), (REAL + '.bak', 'f')], 1, 4, 'dlss'),
    ('NVIDIA, model, core, level 3 (Medium)', 1, [(REAL, 'f')], 1, 3, 'dlss'),
    ('NVIDIA, model, core, level 5 (Ultra)', 1, [(REAL, 'f')], 1, 5, 'dlss'),
    ('NVIDIA, model, no core, level 3', 1, [(REAL, 'f')], 0, 3, 'fsr3'),
    ('NVIDIA, model, no core, level 5', 1, [(REAL, 'f')], 0, 5, 'fsr3'),
    ('NVIDIA, model, core, level 2 (Low: the game\'s upscaler)', 1, [(REAL, 'f')], 1, 2, 'fsr'),
    ('NVIDIA, model, core, level 1 (Minimum: the game\'s upscaler)', 1, [(REAL, 'f')], 1, 1, 'fsr'),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', required=True)
    ap.add_argument('--cfg', help='a cfg.c to test instead of runtime/cfg.c')
    args = ap.parse_args()
    if sys.platform != 'linux':
        print('SKIP: the Linux preset check')
        return 77   # tools/test.py SKIP_EXIT: a skip, never a pass
    out = ROOT / 'build/tests/cfg-preset-dlss'
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    (out / 'harness.c').write_text(HARNESS)
    cfg = args.cfg or str(ROOT / 'runtime/cfg.c')
    exe = out / 'cfg-preset-dlss.exe'
    subprocess.run([args.cc, '-std=gnu11', '-O1', '-Wall', '-fuse-ld=lld', '-I', str(ROOT / 'runtime'),
                    str(out / 'harness.c'), cfg, '-o', str(exe)], check=True)
    failed = 0
    for i, (name, nvidia, files, core, level, want) in enumerate(ROWS):
        d = out / f'row{i}'
        d.mkdir()
        for f, kind in files:
            (d / f).mkdir() if kind == 'dir' else (d / f).write_text('model')
        env = {k: v for k, v in os.environ.items() if not k.startswith('DKB_')}
        env.update(DKB_PRESET=str(level), HARNESS_NVIDIA=str(nvidia), HARNESS_CORE=str(core), HARNESS_EXE=str(d / 'dkb'))
        r = subprocess.run([str(exe)], env=env, capture_output=True, text=True)
        got = r.stdout.split()[0] if r.returncode == 0 and r.stdout.split() else f'(exit {r.returncode})'
        counts = dict(kv.split('=') for kv in r.stdout.split()[1:])
        ok = got == want
        # whatever the core's answer, every handle opened is closed again, and only the NGX core is asked for
        loaded = counts.get('closed') == str(1 if counts.get('opened') == '1' and core else 0) and counts.get('bad_name') == '0'
        if not ok or not loaded:
            failed += 1
            print(f'FAIL: {name}: upscaler {got}, want {want}; dlopen calls {counts}')
    print(f'{len(ROWS)} rows, {failed} failed')
    return 1 if failed else 0


if __name__ == '__main__':
    raise SystemExit(main())
