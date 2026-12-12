"""tools/fsr4fi/static.py on the recordings and the "DLL" of tests/fsr4fi_describe_test.py (nothing of AMD's): the pack
it makes from the DLL file and a description alone, and the files it refuses.

static.py slices the shaders and the weights out of the DLL file by the offsets of a description and writes the pack
with mkpack.py's own writer, so its pack must be the one mkpack.py makes from a recording of the same size. Its
shortcuts and what each rests on:
  - a slice is taken by offset and length: the file is the pinned one (its size and SHA-256 are checked first) and the
    description's offsets are right (each slice's SHA-256 is checked too);
  - a finished file is compared with the generator word of a SPIR-V header zeroed: only that word depends on the
    version of spirv-as;
  - the pack is written into <pack>.tmp and renamed: a refusal or an interruption leaves the old pack, or none.

Checked: the pack of every size, and of one size alone, equals mkpack.py's (--sized) from that size's recordings, file
for file; each refusal (file size, file SHA-256, a slice's SHA-256, a size not described, spirv-as or spirv-dis
missing, a finished file unlike the description) leaves an existing pack as it was and no .tmp; 200 random one-byte
changes of the "DLL" are all refused; a spirv-as that writes another generator word gives an accepted pack equal to the
first but for that word, one that changes another word is refused with its version in the message; a write interrupted
after half the shaders leaves no pack folder, or the old pack; a .tmp left by a killed run is replaced.

Usage: python tests/fsr4fi_static_test.py
"""
import copy
import os
import random
import shutil
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools' / 'fsr4fi'))
sys.path.insert(0, str(ROOT / 'tests'))
import describe  # noqa: E402
import fsr4fi_describe_test as fx  # noqa: E402
import mkpack  # noqa: E402

try:
    import static  # noqa: E402
except ImportError:          # before static.py exists: main() reports it as a failure
    static = None

TOOLS = all(shutil.which(t) for t in ('spirv-as', 'spirv-dis'))
FAKE_AS = '''#!{python}
# A spirv-as of "another release" for tests/fsr4fi_static_test.py: the real one, then word {word} of the output's
# header set to {value:#x}.
import os, shutil, struct, subprocess, sys
if sys.argv[1:] == ['--version']:
    print('SPIRV-Tools vFAKE-{word}')
    sys.exit(0)
here = os.path.dirname(os.path.abspath(__file__))
path = os.pathsep.join(p for p in os.environ['PATH'].split(os.pathsep) if p and os.path.abspath(p) != here)
r = subprocess.run([shutil.which('spirv-as', path=path)] + sys.argv[1:])
if r.returncode:
    sys.exit(r.returncode)
out = sys.argv[sys.argv.index('-o') + 1]
b = bytearray(open(out, 'rb').read())
struct.pack_into('<I', b, 4 * {word}, {value})
open(out, 'wb').write(b)
'''


def files(folder):
    return {p.name: p.read_bytes() for p in Path(folder).iterdir()}


def fake_as(folder, word, value):
    """A folder with a spirv-as that writes `value` into header word `word`, and the real spirv-dis beside it."""
    folder.mkdir()
    p = folder / 'spirv-as'
    p.write_text(FAKE_AS.format(python=sys.executable, word=word, value=value))
    p.chmod(0o755)
    os.symlink(shutil.which('spirv-dis'), folder / 'spirv-dis')
    return folder


def main():
    bad = 0

    def check(name, ok, detail=''):
        nonlocal bad
        if not ok:
            bad += 1
            print('FAIL: %s %s' % (name, detail))

    if static is None:
        print('FAIL: tools/fsr4fi/static.py cannot be imported')
        print('fsr4fi static: 1 failures')
        return 1

    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        sizes = [(1920, 1080), (2560, 1440), (3840, 2160)]
        recs = [fx.pair(t / 'rec', s, seed=7) for s in sizes]
        dll = t / 'fg.dll'
        fx.fake_dll(dll, recs[0][0], seed=7)
        desc = describe.describe(str(dll), recs)

        # The static pack equals mkpack.py's from each size's recordings, file for file.
        whole = t / 'whole'
        r = static.make(str(dll), desc, str(whole))
        check('report', r.get('pipelines') == 4 and r.get('copying') == (1 if fx.pack_test.FP8_PASS else 0), r)
        got = files(whole)
        shared = None
        for (plain, hud), s in zip(recs, sizes):
            mk = t / ('mk%dx%d' % s)
            mkpack.make_pack(plain, str(mk), hud, sized=True)
            want = files(mk)
            check('%dx%d: every file of the recording\'s pack is in the static pack, the same' % s,
                  all(got.get(n) == b for n, b in want.items()), sorted(n for n, b in want.items() if got.get(n) != b))
            shared = shared or {n: b for n, b in want.items() if not n.startswith(('plan-', 'tensor-'))}
            one = t / ('one%dx%d' % s)
            static.make(str(dll), desc, str(one), sizes=[s])
            check('%dx%d alone: the recording\'s pack exactly' % s, files(one) == want, sorted(files(one)))
        # AMD's notice (mkpack.AMD_NOTICE) goes with the parts of AMD's file, as in a pack made from a recording
        check('static pack: AMD-LICENSE.txt with AMD\'s notice',
              got.get('AMD-LICENSE.txt', b'').decode('utf-8').endswith(fx.pack_test.mkpack.AMD_NOTICE + '\n'))
        check('static pack: shared files once, a plan and a tensor block per size', set(got) == set(shared) | {
            n for s in sizes for n in mkpack.sized_names(s)}, sorted(got))
        check('sizes as text', files(t / 'one1920x1080') == (static.make(str(dll), desc, str(t / 'text'),
                                                                         sizes=['1920x1080']) and files(t / 'text')))

        # Refusals: each before the pack is replaced, leaving an old pack as it was and no .tmp folder.
        old = {'plan.txt': b'an old pack\n', 'pipelines.cache': b'cache'}
        out = t / 'pack'

        def reset():
            shutil.rmtree(out, ignore_errors=True)
            out.mkdir()
            for n, b in old.items():
                (out / n).write_bytes(b)

        def untouched():
            return files(out) == old and not Path(str(out) + '.tmp').exists()

        def refused(name, words, dll_path=dll, d=desc, exc=None, **kw):
            reset()
            try:
                static.make(str(dll_path), d, str(out), **kw)
            except (exc or static.Refused) as x:
                check(name, words in str(x), '(refused, but with: %s)' % x)
            else:
                check(name, False, '(made, expected a refusal)')
            check(name + ': the old pack is as it was', untouched(), sorted(files(out)))

        data = dll.read_bytes()
        (t / 'short.dll').write_bytes(data[:-1])
        refused('a file cut short', 'the DLL file is %d bytes' % (len(data) - 1), t / 'short.dll')
        (t / 'long.dll').write_bytes(data + b'\0')
        refused('a longer file', 'the DLL file is %d bytes' % (len(data) + 1), t / 'long.dll')
        d = copy.deepcopy(desc)
        d['pipelines']['192']['offset'] += 1
        refused('a shader slice at the wrong offset', "pipeline 192's shader at", d=d)
        d = copy.deepcopy(desc)
        d['pipelines']['191']['sha256'] = '0' * 64
        refused('a shader slice with another SHA-256', "pipeline 191's shader at", d=d)
        d = copy.deepcopy(desc)
        d['weights']['offset'] += 4
        refused('the weights at the wrong offset', 'the weights at', d=d)
        refused('a size not described', 'output size 1280x720 is not in the description', sizes=[(1280, 720)])
        d = copy.deepcopy(desc)
        d['pack']['weights.bin'] = '0' * 64
        refused('a finished file unlike the description', 'weights.bin of the pack made has SHA-256', d=d)
        d = copy.deepcopy(desc)
        d['pack']['plan-2560x1440.txt'] = '0' * 64
        refused('a finished plan unlike the description', 'plan-2560x1440.txt of the pack made', d=d)
        d = copy.deepcopy(desc)
        d['version'] = 99
        refused('a description of another version', 'description version 99', d=d)
        # A description that is not one (a file cut short and mended by hand, another tool's JSON): refused like the
        # rest, never another exception, which setup's step and --fsr4fi-pack would not catch.
        for key in ('dll', 'weights', 'image', 'sampler', 'hudless', 'pipelines', 'lists', 'sizes', 'pack'):
            d = copy.deepcopy(desc)
            del d[key]
            refused('a description without "%s"' % key, 'the description', d=d)
        rng = random.Random(23)
        wrong = (None, 7, 'x', [], {}, [1, 'x'], {'x': 1}, -1, 1 << 40, 'zz')
        other, made = 0, 0
        for _ in range(300):
            d = copy.deepcopy(desc)
            at = d
            while True:   # a random place in the description: a key of a dict or an index of a list
                keys = list(at) if isinstance(at, dict) else list(range(len(at)))
                k = rng.choice(keys)
                if not isinstance(at[k], (dict, list)) or not at[k] or rng.random() < 0.3:
                    break
                at = at[k]
            if rng.random() < 0.4:
                del at[k]
            else:
                at[k] = copy.deepcopy(rng.choice(wrong))
            reset()
            try:
                static.make(str(dll), d, str(out))
            except static.Refused:
                other += not untouched()
            except Exception as x:   # noqa: BLE001 (what the test is for)
                other += 1
                print('      %s: %s' % (type(x).__name__, x))
            else:   # the change did not matter to the pack: it is then the pack of the whole description
                made += 1
                other += files(out) != got
        check('300 spoiled descriptions: refused with the old pack as it was, or the same pack made', other == 0,
              '%d otherwise (%d made)' % (other, made))
        # spirv-as and spirv-dis: beside the setup (tools=), then on PATH
        path = os.environ.get('PATH', '')
        empty = t / 'empty'
        empty.mkdir()
        os.environ['PATH'] = str(empty)
        try:
            refused('no SPIR-V tools', 'not found beside the setup or on PATH: spirv-as, spirv-dis',
                    exc=static.ToolsMissing)
            if TOOLS:
                half = t / 'half'
                half.mkdir()
                os.symlink(shutil.which('spirv-as', path=path), half / 'spirv-as')
                refused('spirv-dis missing', 'on PATH: spirv-dis', exc=static.ToolsMissing, tools=str(half))
                os.symlink(shutil.which('spirv-dis', path=path), half / 'spirv-dis')
                reset()
                static.make(str(dll), desc, str(out), tools=str(half))
                check('the tools beside the setup alone', files(out) == got)
        finally:
            os.environ['PATH'] = path
        check('PATH as it was', os.environ.get('PATH', '') == path)

        # Any one byte changed anywhere in the DLL file is refused before anything is written.
        rng = random.Random(11)
        flips = 0
        reset()
        for _ in range(200):
            b = bytearray(data)
            b[rng.randrange(len(b))] ^= rng.randint(1, 255)
            (t / 'flip.dll').write_bytes(b)
            try:
                static.make(str(t / 'flip.dll'), desc, str(out))
            except static.Refused as x:
                flips += 'SHA-256' in str(x)
        check('200 one-byte changes refused', flips == 200 and untouched(), '%d refused' % flips)

        # Another spirv-as: another generator word is accepted, another word anywhere else is not.
        if TOOLS and os.name != 'nt' and fx.pack_test.FP8_PASS:
            gen = fake_as(t / 'gen', 2, 0x00070063)
            other = t / 'other'
            static.make(str(dll), desc, str(other), tools=str(gen))
            o = files(other)
            check('another generator word: accepted, and the fake spirv-as was the one used',
                  struct.unpack_from('<I', o['p000.spv'], 8)[0] == 0x00070063 and o['p000.spv'] != got['p000.spv'])
            check('another generator word: the same pack otherwise', set(o) == set(got) and all(
                describe.pack_hash(n, o[n]) == describe.pack_hash(n, got[n]) for n in got))
            refused('a spirv-as that changes another word', 'spirv-as here: SPIRV-Tools vFAKE-3',
                    tools=str(fake_as(t / 'bound', 3, 0x7fff)))
        else:
            print('fsr4fi static: no SPIR-V tools, or Windows; the spirv-as of another release was SKIPPED')

        # An interrupted write leaves no pack (or the old one) and no .tmp; a .tmp left by a killed run is replaced.
        real = mkpack.rewrite_shader

        def stop_after_half(exc):
            seen = set()

            def rewrite(src, dst, *a):
                seen.add(dst)
                if len(seen) > 2:
                    raise exc
                return real(src, dst, *a)
            return rewrite
        fresh = t / 'fresh'
        for exc, before in ((KeyboardInterrupt(), None), (RuntimeError('stopped'), old)):
            shutil.rmtree(fresh, ignore_errors=True)
            if before:
                fresh.mkdir()
                for n, b in before.items():
                    (fresh / n).write_bytes(b)
            mkpack.rewrite_shader = stop_after_half(exc)
            try:
                static.make(str(dll), desc, str(fresh))
            except type(exc):
                pass
            else:
                check('interrupted (%s): raised' % type(exc).__name__, False)
            finally:
                mkpack.rewrite_shader = real
            check('interrupted (%s): no .tmp' % type(exc).__name__, not Path(str(fresh) + '.tmp').exists())
            check('interrupted (%s): the pack as before' % type(exc).__name__,
                  (files(fresh) == before) if before else not fresh.exists())
        stale = Path(str(fresh) + '.tmp')
        stale.mkdir()
        (stale / 'p000.spv').write_bytes(b'half')
        static.make(str(dll), desc, str(fresh))
        check('a .tmp left by a killed run is replaced', files(fresh) == got and not stale.exists())
        check('an old pack is replaced whole', files(out) != got and (static.make(str(dll), desc, str(out)) and
                                                                      files(out) == got))

        # before_place: called with the folder the pack was written and checked in, just before it is put in place.
        seen = []

        def add_file(folder):
            seen.append((sorted(files(folder)) == sorted(got), Path(folder).name, files(out) == old))
            Path(folder, 'extra.json').write_text('{}')
        reset()
        static.make(str(dll), desc, str(out), before_place=add_file)
        check('before_place: given the checked pack in the .tmp folder, the old pack still in place',
              seen == [(True, out.name + '.tmp', True)], seen)
        check('before_place: what it wrote goes into place with the pack',
              files(out) == dict(got, **{'extra.json': b'{}'}) and not Path(str(out) + '.tmp').exists(),
              sorted(set(files(out)) ^ set(got)))
        for exc in (PermissionError(13, 'Permission denied', 'extra.json'), KeyboardInterrupt()):
            def fails(folder, exc=exc):
                Path(folder, 'extra.json.part').write_text('{')
                raise exc
            reset()
            try:
                static.make(str(dll), desc, str(out), before_place=fails)
                check('before_place raising %s: raised' % type(exc).__name__, False)
            except static.Refused as x:
                check('before_place raising an OSError: refused, naming it',
                      isinstance(exc, OSError) and 'Permission denied' in str(x) and 'extra.json' in str(x), str(x))
            except KeyboardInterrupt:
                check('before_place interrupted: the interruption goes up', isinstance(exc, KeyboardInterrupt))
            check('before_place raising %s: the old pack as it was, no .tmp' % type(exc).__name__, untouched(),
                  sorted(files(out)))
        shutil.rmtree(fresh)
        try:
            static.make(str(dll), desc, str(fresh), before_place=fails)
        except KeyboardInterrupt:
            pass
        check('before_place failing with no old pack: none made', not fresh.exists()
              and not Path(str(fresh) + '.tmp').exists())
    print('fsr4fi static: %d failures' % bad)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
