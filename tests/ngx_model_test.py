"""runtime/ngx_model.h on Linux: the DLSS model scan (ngx_model_path) and the strict UTF-8 decoder (ngx_utf8_wide), with
the real header, a stand-in for plat_exe_path that points into a folder the test builds, and a stat-based
plat_file_exists (a folder is not a file, as runtime/platform/linux.c plat_file_exists).

The scan follows NGX's own rule (any file whose name begins with libnvidia-ngx-<feature>.so; ngx_model_path's comment
has the runs that showed it): a table, then random folders compared with that rule written plainly in Python. The decoder
is compared with bytes.decode('utf-8') (strict), on a table and on random input from a fixed seed. Exits 0 only when every
check passes, 77 (skipped) off Linux.

Usage: python tests/ngx_model_test.py --cc <clang> [--header <ngx_model.h to test instead of the real one>]
"""
import argparse
from pathlib import Path
import random
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
SEED = 20261211

HARNESS = r'''
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "ngx_model.h"

static char exe_path[PLAT_PATH_MAX];
static int exe_known;
int plat_exe_path(char *out, size_t cap) {
    if (!exe_known || strlen(exe_path) >= cap) return 0;
    strcpy(out, exe_path);
    return 1;
}
int plat_file_exists(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int hexval(int c) { return c <= '9' ? c - '0' : c - 'a' + 10; }

// One command per line on stdin, one answer line on stdout:
//   S <stem> <cap> <exe>   -> ngx_model_path with plat_exe_path = exe ("-" fails); prints "<ret> <out>"
//   U <cap> <hex bytes>    -> ngx_utf8_wide; prints "<ret> <canary ok> <code points in hex, space separated>"
int main(void) {
    char line[8192];
    setvbuf(stdout, NULL, _IOLBF, 0);
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        if (line[0] == 'S') {
            char stem[64], exe[PLAT_PATH_MAX];
            size_t cap;
            if (sscanf(line + 2, "%63s %zu %1023s", stem, &cap, exe) != 3) return 2;
            exe_known = strcmp(exe, "-") != 0;
            strcpy(exe_path, exe_known ? exe : "");
            char *out = malloc(cap + 8);
            memset(out, 'Z', cap + 8);
            int r = ngx_model_path(stem, out, cap);
            int canary = 1;
            for (size_t i = cap; i < cap + 8; i++) canary &= out[i] == 'Z';
            if (!cap) printf("%d - %d\n", r, canary);
            else printf("%d %s %d\n", r, out[0] ? out : "-", canary);
            free(out);
        } else if (line[0] == 'U') {
            size_t cap;
            int off;
            if (sscanf(line + 2, "%zu %n", &cap, &off) < 1) return 2;
            const char *h = line + 2 + off;
            char bytes[4096];
            size_t n = 0;
            for (; h[0] && h[1]; h += 2) bytes[n++] = (char)(hexval(h[0]) << 4 | hexval(h[1]));
            bytes[n] = 0;
            wchar_t *out = malloc((cap + 4) * sizeof *out);
            for (size_t i = 0; i < cap + 4; i++) out[i] = (wchar_t)0x55555555;
            int r = ngx_utf8_wide(bytes, out, cap);
            int canary = 1;
            for (size_t i = cap; i < cap + 4; i++) canary &= out[i] == (wchar_t)0x55555555;
            printf("%d %d", r, canary);
            if (r) for (size_t i = 0; i < cap && out[i]; i++) printf(" %x", (unsigned)out[i]);
            printf("\n");
            free(out);
        }
    }
    return 0;
}
'''

failed = 0
total = 0


def check(ok, what):
    global failed, total
    total += 1
    if not ok:
        failed += 1
        print('FAIL:', what)


class Harness:
    def __init__(self, exe):
        self.p = subprocess.Popen([str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)

    def ask(self, line):
        self.p.stdin.write(line + '\n')
        self.p.stdin.flush()
        return self.p.stdout.readline().rstrip('\n')

    def close(self):
        self.p.stdin.close()
        self.p.wait()

    def scan(self, stem, exe, cap=1024):
        parts = self.ask(f'S {stem} {cap} {exe}').split(' ', 2)
        return int(parts[0]), ('' if parts[1] == '-' else parts[1]), parts[2] == '1'

    def utf8(self, data, cap):
        f = self.ask(f'U {cap} ' + data.hex()).split(' ')
        return int(f[0]), f[1] == '1', [int(x, 16) for x in f[2:]]


def make_dir(base, name, files):
    d = base / name
    d.mkdir(parents=True)
    for f, kind in files:
        if kind == 'dir':
            (d / f).mkdir()
        else:
            (d / f).write_text('model')
    return d


REAL = 'libnvidia-ngx-dlss.so.310.9.16'

# folder holds -> (stem, found, which file is the result or None); the plan's "Model scan" table
SCAN_ROWS = [
    ('real file', [(REAL, 'f')], 'dlss', True, [REAL]),
    ('other version', [('libnvidia-ngx-dlss.so.2.5', 'f')], 'dlss', True, ['libnvidia-ngx-dlss.so.2.5']),
    ('single number version', [('libnvidia-ngx-dlss.so.310', 'f')], 'dlss', True, ['libnvidia-ngx-dlss.so.310']),
    # a renamed copy counts: NGX loads it (NGX run with .aside, .x310, .so., .so and .sox, ngx_model_path's comment)
    ('bak only', [(REAL + '.bak', 'f')], 'dlss', True, [REAL + '.bak']),
    ('old only', [(REAL + '.old', 'f')], 'dlss', True, [REAL + '.old']),
    ('tilde only', [(REAL + '~', 'f')], 'dlss', True, [REAL + '~']),
    ('aside only (NGX run)', [(REAL + '.aside', 'f')], 'dlss', True, [REAL + '.aside']),
    ('prefix and a dot (NGX run)', [('libnvidia-ngx-dlss.so.', 'f')], 'dlss', True, ['libnvidia-ngx-dlss.so.']),
    ('version x310 (NGX run)', [('libnvidia-ngx-dlss.so.x310', 'f')], 'dlss', True, ['libnvidia-ngx-dlss.so.x310']),
    ('no version (NGX run)', [('libnvidia-ngx-dlss.so', 'f')], 'dlss', True, ['libnvidia-ngx-dlss.so']),
    ('.sox (NGX run)', [('libnvidia-ngx-dlss.sox', 'f')], 'dlss', True, ['libnvidia-ngx-dlss.sox']),
    ('real file and a .bak copy', [(REAL, 'f'), (REAL + '.bak', 'f')], 'dlss', True, [REAL, REAL + '.bak']),
    # names that do not begin with the prefix (NGX run: it did not make the feature from these either)
    ('another feature\'s name (NGX run)', [('libnvidia-ngx-dldenoiser.so.1', 'f')], 'dlss', False, None),
    ('libnvidia-ngx-x (NGX run)', [('libnvidia-ngx-x', 'f')], 'dlss', False, None),
    ('nvngx-dlss.so.310.9.16 (NGX run)', [('nvngx-dlss.so.310.9.16', 'f')], 'dlss', False, None),
    ('no .so', [('libnvidia-ngx-dlss', 'f')], 'dlss', False, None),
    ('shorter stem', [('libnvidia-ngx-dls.so.310', 'f')], 'dlss', False, None),
    ('prefix not at the start', [('x' + REAL, 'f')], 'dlss', False, None),
    ('another letter case', [('libnvidia-ngx-DLSS.so.310.9.16', 'f')], 'dlss', False, None),
    ('dlssg only, stem dlss', [('libnvidia-ngx-dlssg.so.310.9.16', 'f')], 'dlss', False, None),
    ('dlssg only, stem dlssg', [('libnvidia-ngx-dlssg.so.310.9.16', 'f')], 'dlssg', True, ['libnvidia-ngx-dlssg.so.310.9.16']),
    ('dlss only, stem dlssg', [(REAL, 'f')], 'dlssg', False, None),
    ('folder named like the model', [(REAL, 'dir')], 'dlss', False, None),
    ('two versions', [(REAL, 'f'), ('libnvidia-ngx-dlss.so.310.10.0', 'f')], 'dlss', True,
     [REAL, 'libnvidia-ngx-dlss.so.310.10.0']),
    ('folder and a real file', [(REAL, 'dir'), ('libnvidia-ngx-dlss.so.310.10.0', 'f')], 'dlss', True,
     ['libnvidia-ngx-dlss.so.310.10.0']),
    ('unrelated files', [('readme.txt', 'f'), ('libnvidia-ngx.so.1', 'f')], 'dlss', False, None),
    ('empty folder', [], 'dlss', False, None),
]


def scan_tests(h, base):
    for name, files, stem, found, want in SCAN_ROWS:
        d = make_dir(base, 'row-' + name.replace(' ', '-').replace(',', ''), files)
        ret, out, canary = h.scan(stem, d / 'dkb')
        check(bool(ret) == found, f'scan "{name}": returned {ret}, want {int(found)}')
        check(canary, f'scan "{name}": wrote past the buffer')
        if found:
            check(out in [str(d / w) for w in want], f'scan "{name}": out {out!r}, want one of {want}')
        else:
            check(out == f'{d}/libnvidia-ngx-{stem}.so*', f'scan "{name}": out {out!r}, want the pattern looked for')

    # The executable's folder unknown: plat_exe_path fails, or its path has no separator.
    ret, out, _ = h.scan('dlss', '-')
    check(ret == 0 and out == '', f'executable unknown: got {ret} {out!r}, want 0 and ""')
    ret, out, _ = h.scan('dlss', 'dkb')
    check(ret == 0 and out == '', f'executable without a folder: got {ret} {out!r}, want 0 and ""')

    # Path longer than out: one short fails, the exact fit (path and 0) works.
    d = make_dir(base, 'long', [(REAL, 'f')])
    path = str(d / REAL)
    ret, _, canary = h.scan('dlss', d / 'dkb', len(path))
    check(ret == 0 and canary, f'out one short of the path: returned {ret}, want 0')
    ret, out, canary = h.scan('dlss', d / 'dkb', len(path) + 1)
    check(ret == 1 and out == path and canary, f'out of exactly the path and its 0: got {ret} {out!r}')
    ret, _, canary = h.scan('dlss', d / 'dkb', 1)
    check(ret == 0 and canary, f'out of 1 byte: returned {ret}, want 0')
    ret, _, canary = h.scan('dlss', d / 'dkb', 0)
    check(ret == 0 and canary, f'out of 0 bytes: returned {ret}, want 0')


# Pieces of random folder entries: names around the prefix, files or folders.
HEADS = ['libnvidia-ngx-dlss.so', 'libnvidia-ngx-dlssg.so', 'libnvidia-ngx-dlss', 'libnvidia-ngx-dls', 'libnvidia-ngx.so',
         'xlibnvidia-ngx-dlss.so', 'libnvidia-ngx-DLSS.so', 'readme']
TAILS = ['', '.', '.310', '.310.9.16', '.310.9.16.bak', 'x', '~', '.so.1', '.txt']


def random_scan_tests(h, base, rng):
    """Random folders against NGX's rule written plainly: found exactly when some regular file's name begins with
    libnvidia-ngx-<stem>.so, and then out names one of those files."""
    found_rows = 0
    for i in range(300):
        stem = rng.choice(('dlss', 'dlssg'))
        prefix = f'libnvidia-ngx-{stem}.so'
        heads = [prefix, prefix] + HEADS   # the stem's own prefix more often, so that about a third of folders hold one
        entries = {}
        for _ in range(rng.randint(0, 4)):
            entries[rng.choice(heads) + rng.choice(TAILS)] = rng.choice(('f', 'f', 'f', 'dir'))
        d = make_dir(base, f'random-{i}', list(entries.items()))
        want = [n for n, kind in entries.items() if kind == 'f' and n.startswith(prefix)]
        ret, out, canary = h.scan(stem, d / 'dkb')
        check(canary, f'random folder {i}: wrote past the buffer')
        check(bool(ret) == bool(want), f'random folder {i} {sorted(entries.items())} stem {stem}: returned {ret}, want {int(bool(want))}')
        if want:
            found_rows += 1
            check(out in [str(d / w) for w in want], f'random folder {i}: out {out!r}, want one of {want}')
        else:
            check(out == f'{d}/{prefix}*', f'random folder {i}: out {out!r}, want the pattern looked for')
    check(60 < found_rows < 240, f'{found_rows} of 300 random folders held a model; the mix would not bite')


# bytes -> code points, or None when invalid; the plan's UTF-8 table, written by hand
UTF8_ROWS = [
    (b'', []),
    (b'abc', [0x61, 0x62, 0x63]),
    (b'/home/u/Spiel', [ord(c) for c in '/home/u/Spiel']),
    (b'\xc3\xa9', [0xE9]),
    (b'\xc2\x80', [0x80]),
    (b'\xdf\xbf', [0x7FF]),
    (b'\xe2\x82\xac', [0x20AC]),
    (b'\xe0\xa0\x80', [0x800]),
    (b'\xed\x9f\xbf', [0xD7FF]),
    (b'\xee\x80\x80', [0xE000]),
    (b'\xef\xbf\xbf', [0xFFFF]),
    (b'\xf0\x9f\x98\x80', [0x1F600]),
    (b'\xf0\x90\x80\x80', [0x10000]),
    (b'\xf4\x8f\xbf\xbf', [0x10FFFF]),
    (b'/h\xc3\xb6me/\xe6\x97\xa5\xe6\x9c\xac/\xf0\x9f\x8e\xae', [ord(c) for c in '/höme/日本/🎮']),
    # stray continuation bytes
    (b'\x80', None), (b'\xbf', None), (b'a\x80', None), (b'\xc3\xa9\xa9', None),
    # C0, C1 and F5-FF never start a sequence
    (b'\xc0\x80', None), (b'\xc1\xbf', None), (b'\xf5\x80\x80\x80', None), (b'\xf8\x88\x80\x80\x80', None),
    (b'\xfe', None), (b'\xff', None),
    # truncated at the end, or cut off by an ASCII byte
    (b'\xc3', None), (b'\xe2\x82', None), (b'\xf0\x9f\x98', None), (b'abc\xc3', None),
    (b'\xc3A', None), (b'\xe2\x82A', None), (b'\xf0\x9f\x98A', None),
    # overlong forms
    (b'\xe0\x80\x80', None), (b'\xe0\x9f\xbf', None), (b'\xf0\x80\x80\x80', None), (b'\xf0\x8f\xbf\xbf', None),
    # surrogates
    (b'\xed\xa0\x80', None), (b'\xed\xbf\xbf', None), (b'\xed\xaf\xbf\xed\xbf\xbf', None),
    # above U+10FFFF
    (b'\xf4\x90\x80\x80', None), (b'\xf7\xbf\xbf\xbf', None),
]


def utf8_ref(data):
    try:
        return [ord(c) for c in data.decode('utf-8')]
    except UnicodeDecodeError:
        return None


def utf8_check(h, data, want, label):
    # Big buffer: the answer and the code points. Then exact fit and one short.
    ret, canary, cps = h.utf8(data, 4096)
    check(canary, f'utf8 {label}: wrote past the buffer')
    if want is None:
        check(ret == 0, f'utf8 {label}: accepted, want rejected')
        return
    check(ret == 1 and cps == want, f'utf8 {label}: got {ret} {cps}, want {want}')
    ret, canary, cps = h.utf8(data, len(want) + 1)
    check(ret == 1 and cps == want and canary, f'utf8 {label}: exact fit (cap {len(want) + 1}) got {ret} {cps}')
    ret, canary, _ = h.utf8(data, len(want))
    check(ret == 0 and canary, f'utf8 {label}: one short (cap {len(want)}) returned {ret}, want 0')


def utf8_tests(h, rng):
    for data, want in UTF8_ROWS:
        check(utf8_ref(data) == want, f'the table row {data!r} disagrees with Python: {utf8_ref(data)} against {want}')
        utf8_check(h, data, want, repr(data))
    check(h.utf8(b'abc', 0)[0] == 0, 'utf8: cap 0 returned 1')
    n_valid = 0
    for _ in range(6000):
        r = rng.random()
        if r < 0.4:   # random bytes, biased to 0x80-0xFF, never 0 (a string ends there)
            data = bytes(rng.choice((rng.randint(0x80, 0xFF), rng.randint(0x80, 0xFF), rng.randint(1, 0x7F)))
                         for _ in range(rng.randint(0, 12)))
        else:   # valid text, then maybe one byte changed, one dropped or one inserted
            cps = [rng.choice((rng.randint(1, 0x7F), rng.randint(0x80, 0x7FF), rng.randint(0x800, 0xD7FF),
                               rng.randint(0xE000, 0xFFFF), rng.randint(0x10000, 0x10FFFF)))
                   for _ in range(rng.randint(0, 5))]
            b = bytearray(''.join(map(chr, cps)).encode('utf-8'))
            m = rng.random()
            if b and m < 0.3:
                b[rng.randrange(len(b))] = rng.randint(1, 255)
            elif b and m < 0.5:
                del b[rng.randrange(len(b))]
            elif m < 0.6:
                b.insert(rng.randint(0, len(b)), rng.randint(0x80, 0xFF))
            data = bytes(b)
        want = utf8_ref(data)
        n_valid += want is not None
        utf8_check(h, data, want, repr(data))
    check(0.1 < n_valid / 6000 < 0.9, f'{n_valid} of 6000 random byte strings were valid; the mix would not bite')
    # every 1-, 2- and 3-byte prefix pair over all byte values: the whole second-byte range of each lead byte
    for lead in range(0x80, 0x100):
        for second in range(0x00 + 1, 0x100):
            for tail in (b'', b'\x80\x80'):
                data = bytes([lead, second]) + tail
                want = utf8_ref(data)
                ret, canary, cps = h.utf8(data, 16)
                check(ret == (want is not None) and (want is None or cps == want) and canary,
                      f'utf8 {data!r}: got {ret} {cps}, Python {want}')


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', required=True)
    ap.add_argument('--header', help='an ngx_model.h to test instead of runtime/ngx_model.h')
    args = ap.parse_args()
    if sys.platform != 'linux':
        print('SKIP: ngx_model.h is the Linux part of the header')
        return 77   # tools/test.py SKIP_EXIT: a skip, never a pass
    out = ROOT / 'build/tests/ngx-model'
    shutil.rmtree(out, ignore_errors=True)
    (out / 'hdr').mkdir(parents=True)
    (out / 'harness.c').write_text(HARNESS)
    inc = ['-I', str(ROOT / 'runtime')]
    if args.header:
        shutil.copy(args.header, out / 'hdr/ngx_model.h')
        inc = ['-I', str(out / 'hdr')] + inc
    exe = out / 'ngx-model.exe'
    subprocess.run([args.cc, '-std=gnu11', '-O1', '-Wall', '-fuse-ld=lld', *inc, str(out / 'harness.c'), '-o', str(exe)],
                   check=True)
    rng = random.Random(SEED)
    print('random seed', SEED)
    h = Harness(exe)
    scan_tests(h, out / 'tree')
    random_scan_tests(h, out / 'tree', rng)
    utf8_tests(h, rng)
    h.close()
    print(f'{total} checks, {failed} failed')
    return 1 if failed else 0


if __name__ == '__main__':
    raise SystemExit(main())
