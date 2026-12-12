"""What a Bananza release must carry for setup to make the FSR 4 frame generation pack (installer/fsr4fi.py), checked
on the release makers' own functions, without building a release:

  - tools/make_release.py copy_tools puts tools/fsr4fi (the pack maker, what it imports, and the description of AMD's
    file) into a Bananza release's tools/, and installer/fsr4fi.py loads both from that copy alone; a TotK release gets
    none of it;
  - tools/make_release_linux.py asks the AppImage's folder for bin/spirv-as and bin/spirv-dis, the pack maker and the
    two licenses (required_payload), pins the SPIRV-Tools release and the SPIRV-Headers commit that release names, builds
    them against the release's sysroot with libstdc++ linked in (spirv_tools_configure), and takes a finished build only
    by its stamp (build_spirv_tools).

Not covered here: the build itself (cmake, the release's LLVM and the sniper sysroot); tools/make_release_linux.py
check_glibc then checks the two programs with every other ELF file of the folder.

    python tests/release_fsr4fi_test.py
"""
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(ROOT))
import make_release as mr  # noqa: E402
import make_release_linux as ml  # noqa: E402

NEEDED = ('static.py', 'describe.py', 'mkpack.py', 'fp8rewrite.py', 'fp8soft.py', 'halfimage_rewrite.py',
          'i64tex_rewrite.py', 'desc/fg-d002dabff8c5.json')


class ToolsTest(unittest.TestCase):
    def copy(self, game):
        out = Path(tempfile.mkdtemp())
        self.addCleanup(__import__('shutil').rmtree, out)
        with mock.patch.object(mr, 'GAME', game):
            mr.copy_tools(out)
        return out

    def test_bananza_release_has_the_pack_maker(self):
        out = self.copy('dkb')
        have = {p.relative_to(out / 'tools' / 'fsr4fi').as_posix() for p in (out / 'tools' / 'fsr4fi').rglob('*')
                if p.is_file()}
        self.assertEqual(set(NEEDED) - have, set())
        self.assertFalse([n for n in have if '__pycache__' in n or n.endswith('.md')])
        # every module the pack maker imports from its own folder is in the copy
        for name in (n for n in have if n.endswith('.py')):
            text = (out / 'tools' / 'fsr4fi' / name).read_text(encoding='utf-8')
            for module in re.findall(r'^import (\w+)\s+# noqa: E402', text, re.M):
                self.assertIn(module + '.py', have, f'{name} imports {module}')
        # installer/fsr4fi.py finds the description and loads the pack maker from the copy alone
        code = ('import sys\nfrom pathlib import Path\nfrom installer import fsr4fi\ntools = Path(sys.argv[1])\n'
                'desc = fsr4fi.load_description(tools)\nst = fsr4fi.static(tools)\n'
                'assert desc is not None and len(desc["sizes"]) == 11, "description"\n'
                'assert Path(st.__file__).resolve().is_relative_to(tools.resolve()), st.__file__\n'
                'assert Path(st.describe.__file__).resolve().is_relative_to(tools.resolve()), st.describe.__file__\n'
                'assert st.describe.VERSION == desc["version"]\nprint("loaded")\n')
        r = subprocess.run([sys.executable, '-c', code, str(out / 'tools')], cwd=ROOT, capture_output=True, text=True)
        self.assertEqual((r.returncode, r.stdout.strip()), (0, 'loaded'), r.stderr[-600:])

    def test_totk_release_has_none_of_it(self):
        self.assertFalse((self.copy('totk') / 'tools' / 'fsr4fi').exists())


class AppImageTest(unittest.TestCase):
    def test_required_payload(self):
        dkb, totk = ml.required_payload('dkb'), ml.required_payload('totk')
        for name in ('bin/spirv-as', 'bin/spirv-dis', 'tools/fsr4fi/static.py', 'licenses/SPIRV-Tools-LICENSE.txt',
                     'licenses/SPIRV-Headers-LICENSE.txt'):
            self.assertIn(name, dkb)
            self.assertNotIn(name, totk)
        self.assertLessEqual(set(totk) - {'totk-setup.desktop', 'totk-setup.png', 'runtime/totk.png'}, set(dkb))

    def test_audit_names_a_missing_tool(self):
        out = Path(tempfile.mkdtemp())
        self.addCleanup(__import__('shutil').rmtree, out)
        with mock.patch.object(ml, 'GAME', 'dkb'):
            for name in ml.required_payload('dkb'):
                (out / name).parent.mkdir(parents=True, exist_ok=True)
                (out / name).write_text('')
            ml.check_payload(out)   # everything there: no exit
            (out / 'bin' / 'spirv-dis').unlink()
            with self.assertRaises(SystemExit) as stop:
                ml.check_payload(out)
        self.assertIn('missing: bin/spirv-dis', str(stop.exception))
        self.assertNotIn('bin/spirv-as', str(stop.exception))

    def test_pins(self):
        for name, part in (('spirv-tools-src', f'/SPIRV-Tools/archive/refs/tags/v{ml.SPIRV_TOOLS_VERSION}.tar.gz'),
                           ('spirv-headers-src', f'/SPIRV-Headers/archive/{ml.SPIRV_HEADERS_COMMIT}.tar.gz')):
            url, sha = ml.PINS[name]
            self.assertTrue(url.startswith('https://github.com/KhronosGroup') and url.endswith(part), url)
            self.assertRegex(sha, '^[0-9a-f]{64}$')
            self.assertEqual(mr.PINS[name], (url, sha))   # the one download cache knows it
        self.assertRegex(ml.SPIRV_HEADERS_COMMIT, '^[0-9a-f]{40}$')
        src, headers, build = ml.spirv_tools_dirs()
        self.assertEqual(len({src, headers, build}), 3)
        with mock.patch.object(ml, 'SPIRV_TOOLS_VERSION', '2099.9'):
            self.assertTrue({src, build}.isdisjoint(ml.spirv_tools_dirs()))
        with mock.patch.object(ml, 'SPIRV_HEADERS_COMMIT', 'f' * 40):
            self.assertTrue({headers, build}.isdisjoint(ml.spirv_tools_dirs()))
        deps = src / 'DEPS'   # the headers pin is the one the tools' release names, when its source is unpacked here
        if deps.is_file():
            self.assertIn(f"'spirv_headers_revision': '{ml.SPIRV_HEADERS_COMMIT}'", deps.read_text(encoding='utf-8'))
        else:
            print('release fsr4fi: SPIRV-Tools is not unpacked here; its DEPS was not compared', file=sys.stderr)

    def test_configure(self):
        cmd = [str(c) for c in ml.spirv_tools_configure(Path('/s'), Path('/h'), Path('/b'), Path('/llvm'), Path('/sys'),
                                                        Path('/out/bin/ninja'))]
        self.assertEqual(cmd[:7], ['cmake', '-S', '/s', '-B', '/b', '-G', 'Ninja'])
        for want in ('-DCMAKE_MAKE_PROGRAM=/out/bin/ninja', '-DCMAKE_C_COMPILER=/llvm/bin/clang',
                     '-DCMAKE_CXX_COMPILER=/llvm/bin/clang++', '-DCMAKE_CXX_FLAGS=--target=x86_64-linux-gnu --sysroot=/sys',
                     '-DCMAKE_C_FLAGS=--target=x86_64-linux-gnu --sysroot=/sys', '-DSPIRV-Headers_SOURCE_DIR=/h',
                     '-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld -static-libstdc++ -static-libgcc', '-DSPIRV_SKIP_TESTS=ON'):
            self.assertIn(want, cmd)

    def test_a_build_is_taken_only_by_its_stamp(self):
        work = Path(tempfile.mkdtemp())
        self.addCleanup(__import__('shutil').rmtree, work)
        ran = []
        with mock.patch.object(ml, 'WORK', work), mock.patch.object(ml, 'run', side_effect=lambda c, **k: ran.append(c)), \
                mock.patch.object(ml, 'tar_extract', side_effect=lambda *a, **k: ran.append(a[0])):
            build = ml.spirv_tools_dirs()[2]
            (build / 'tools').mkdir(parents=True)
            for name in ml.SPIRV_PROGRAMS:
                (build / 'tools' / name).write_text('old')
            # programs without the stamp (a build that was cut): not taken; here cmake is "missing", so it stops
            with mock.patch.object(ml.shutil, 'which', return_value=None), self.assertRaises(SystemExit) as stop:
                ml.build_spirv_tools(Path('/llvm'), Path('/sys'), Path('/ninja'))
            self.assertIn('cmake', str(stop.exception))
            self.assertEqual(ran, [])
            # the stamp without one of the programs: not taken either
            (build / '.built').write_text('')
            (build / 'tools' / 'spirv-dis').unlink()
            with mock.patch.object(ml.shutil, 'which', return_value=None), self.assertRaises(SystemExit):
                ml.build_spirv_tools(Path('/llvm'), Path('/sys'), Path('/ninja'))
            # both programs and the stamp: taken, nothing is run
            (build / 'tools' / 'spirv-dis').write_text('old')
            got = ml.build_spirv_tools(Path('/llvm'), Path('/sys'), Path('/ninja'))
            self.assertEqual([p.name for p in got], list(ml.SPIRV_PROGRAMS))
            self.assertEqual(ran, [])
            # another pin: the old build is not taken
            with mock.patch.object(ml, 'SPIRV_TOOLS_VERSION', '2099.9'), \
                    mock.patch.object(ml.shutil, 'which', return_value=None), self.assertRaises(SystemExit):
                ml.build_spirv_tools(Path('/llvm'), Path('/sys'), Path('/ninja'))


if __name__ == '__main__':
    unittest.main(verbosity=1)
