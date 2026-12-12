"""installer/fsr4fi.py and the setup step dkb_fsr4fi (installer/bananza.py Fsr4fi): the pack of AMD FSR 4 frame
generation made by setup on Linux from AMD's frame generation DLL file. The "DLL" and its description are the ones
tests/fsr4fi_describe_test.py makes (nothing of AMD's), served with a stand-in license by a local HTTP server as the
repository (no network).

The step runs through the installer's own runner (run_steps) with a BananzaContext, so its key and current decide as
in a real setup. Checked: accept fetches the license and the file into the work folder, makes dest/fsr4fi-pack with
static.py, records it and puts the license beside it, and nothing loadable beside the game; a second run is current
and fetches and writes nothing; a new description makes the pack again; verify hashes what current only sizes; off
keeps the pack and its record, and a later accept takes the pack as setup's own; a deleted pack is made again; each
failure (the download, a file of another release, spirv-as or spirv-dis missing, no description, a pack the
description refuses) is a warning, setup goes on, an old pack stays and the next setup tries again; a pack made by hand
is never touched, nor a folder setup made that now holds a file setup never wrote (fsr4fi.owner, row by row); nothing
on Windows or macOS. Also: --fsr4fi in the window's command line and in the setup's help, every text in each language
of the window, and the step's place after dkb_fsr4.

A DLL file put in by the player (Task 4b): state() over the plan's table, row by row, with the file in fsr_dir or
beside the game, and the file read only when its size is the pinned one and its hash not cached by path, size and
time; the fsr_dir setting read as the game reads it; prepare() makes the pack, records it as setup's, and a second call
writes nothing; another release put in its place is named and nothing is built; a pack that differs is made again; the
launcher (play_now) warms the shaders, then prepares, then starts the game, also when prepare fails or raises; and
--fsr4fi-pack. Not covered: the window's Play button (installer/gui.py play), which needs a display; it calls the same
before_play.

A game folder setup did not install (BareFolderTest, a test per row of the plan's case table): prepare() makes the pack
where the game is, keeps its record in the pack (fsr4fi.MARK) and never makes up a dkb-install.json; a broken mark, a
link or another file leaves the folder alone; owner() against a plainly written reference over random folders.
"""
import contextlib
import copy
import hashlib
import http.server
import io
import json
import os
import re
import shutil
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / 'tests'))
sys.path.insert(0, str(ROOT / 'tools' / 'fsr4fi'))
import describe  # noqa: E402
import fsr4fi_describe_test as fx  # noqa: E402
from installer import bananza as b  # noqa: E402
from installer import fsr4  # noqa: E402
from installer.events import Reporter  # noqa: E402
from installer.runner import run_steps  # noqa: E402

try:
    from installer import fsr4fi  # noqa: E402
except ImportError:          # before installer/fsr4fi.py exists: every test fails on it
    fsr4fi = None

REAL_PLATFORM = b.fsr4fi_platform   # before any test replaces it
REAL_DESCRIPTION_PATH = fsr4fi.description_path if fsr4fi else None
SIZES = [(1920, 1080), (2560, 1440)]
FG_PATH = 'Kits/FidelityFX/signedbin/fg.dll'
LICENSE = b'Stand-in license: MIT for the listed files.\n' * 40
TOOLS = all(shutil.which(t) for t in ('spirv-as', 'spirv-dis'))


def entry(path, name, data):
    return (path, name, len(data), hashlib.sha256(data).hexdigest())


class Handler(http.server.BaseHTTPRequestHandler):
    served = {}
    hits = []

    def do_GET(self):
        path = self.path.split('/', 2)[-1]
        Handler.hits.append(path)
        data = Handler.served.get(path)
        if data is None:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass


def files(folder):
    return {p.name: p.read_bytes() for p in sorted(Path(folder).iterdir())} if Path(folder).is_dir() else None


class Base(unittest.TestCase):
    """The synthetic DLL file, its description and the repository, pinned in place of AMD's for each test."""
    @classmethod
    def setUpClass(cls):
        cls.base = Path(tempfile.mkdtemp())
        recs = [fx.pair(cls.base / 'rec', s, seed=5) for s in SIZES]
        cls.dll = cls.base / 'fg.dll'
        fx.fake_dll(cls.dll, recs[0][0], seed=5)
        cls.dll_bytes = cls.dll.read_bytes()
        cls.desc = describe.describe(str(cls.dll), recs)
        cls.desc_path = cls.base / 'desc.json'
        describe.write(cls.desc, cls.desc_path)
        cls.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        cls.repo = f'http://127.0.0.1:{cls.server.server_port}/tag/'

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        shutil.rmtree(cls.base)

    def setUp(self):
        self.assertIsNotNone(fsr4fi, 'installer/fsr4fi.py cannot be imported')
        Handler.served, Handler.hits = {'docs/license.md': LICENSE, FG_PATH: self.dll_bytes}, []
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir)
        self.dest, self.temp = self.dir / 'game', self.dir / 'work'
        self.temp.mkdir()
        self.description = self.desc_path
        for p in (mock.patch.object(fsr4, 'REPO', self.repo),
                  mock.patch.object(fsr4, 'LICENSE', entry('docs/license.md', 'LICENSE-amd.md', LICENSE)),
                  mock.patch.object(fsr4, 'FG_FILE', entry(FG_PATH, 'amd_fidelityfx_framegeneration_vk.dll',
                                                           self.dll_bytes)),
                  mock.patch.object(fsr4fi, 'description_path', side_effect=lambda tools: self.description),
                  mock.patch.object(b, 'fsr4fi_platform', return_value=True)):
            p.start()
            self.addCleanup(p.stop)


@unittest.skipUnless(TOOLS, 'spirv-as and spirv-dis are not on PATH')
class Fsr4fiStepTest(Base):
    def setup(self, choice=None):
        """One setup run of the step: (result, events, the saved state)."""
        out = io.StringIO()
        rep = Reporter(out=out)
        old = b.statefile.load(self.dest, b.STATE)
        layout = SimpleNamespace(release='r1', tools=ROOT / 'tools', root=ROOT, dev=True, dlls=())
        ctx = b.BananzaContext(layout, self.dest, self.temp, rep, SimpleNamespace(), state=old)
        ctx.info = {'from_saved_folder': False}
        b.fsr4fi_choice(ctx.state, choice, rep)
        result = run_steps([b.Fsr4fi()], ctx)
        self.ctx = ctx
        return result, [json.loads(line) for line in out.getvalue().splitlines()], b.statefile.load(self.dest, b.STATE)

    def warnings(self, events):
        return [e['id'] for e in events if e['type'] == 'warning']

    def step_state(self, events):
        return [e['state'] for e in events if e['type'] == 'step' and e['step'] == 'dkb_fsr4fi']

    def pack(self):
        return files(self.dest / fsr4fi.PACK)

    def test_accept_builds_then_current_then_off(self):
        result, events, state = self.setup()
        self.assertEqual((result, self.warnings(events)), ('ok', []))
        self.assertIsNone(self.pack())
        self.assertEqual(Handler.hits, [])                      # not asked for: nothing fetched
        result, events, state = self.setup('accept')
        self.assertEqual((result, self.warnings(events)), ('ok', []), events)
        self.assertEqual(state['fsr4fi'], fsr4.TAG)
        rec = state['steps']['dkb_fsr4fi']
        self.assertTrue(rec['pack'])
        pack = self.pack()
        self.assertEqual(set(pack), set(self.desc['pack']))     # every size of the description
        self.assertTrue(all(describe.pack_hash(n, d) == self.desc['pack'][n] for n, d in pack.items()))
        self.assertEqual(rec['files'], {n: len(d) for n, d in pack.items()})
        self.assertEqual(sorted(p.name for p in self.dest.iterdir()), sorted([fsr4fi.PACK, 'LICENSE-amd.md', b.STATE]))
        self.assertEqual((self.dest / 'LICENSE-amd.md').read_bytes(), LICENSE)
        self.assertEqual((self.temp / 'fsr4fi' / 'amd_fidelityfx_framegeneration_vk.dll').read_bytes(),
                         self.dll_bytes)                         # in the work folder, not beside the game
        self.assertTrue(b.Fsr4fi().verify(self.ctx, rec))
        # a second setup: current, nothing fetched, nothing written
        times = {p.name: p.stat().st_mtime_ns for p in (self.dest / fsr4fi.PACK).iterdir()}
        Handler.hits = []
        result, events, state = self.setup()
        self.assertEqual((result, self.step_state(events), Handler.hits), ('ok', ['skipped'], []))
        self.assertEqual({p.name: p.stat().st_mtime_ns for p in (self.dest / fsr4fi.PACK).iterdir()}, times)
        # a new description (a later setup's) makes the pack again, though the files are as recorded
        self.description = self.dir / 'newer.json'
        describe.write(dict(self.desc, note='a later description'), self.description)
        result, events, state = self.setup()
        self.assertEqual((result, self.step_state(events), self.warnings(events)), ('ok', ['started', 'done'], []))
        self.assertEqual(self.pack(), pack)
        self.description = self.desc_path
        result, events, state = self.setup()
        self.assertEqual((result, self.step_state(events)), ('ok', ['started', 'done']))
        # a byte changed in place: current (sizes) does not see it, verify (hashes) does
        plan = self.dest / fsr4fi.PACK / 'plan-1920x1080.txt'
        plan.write_bytes(plan.read_bytes().replace(b'size 1920 1080', b'size 1920 1081'))
        self.assertTrue(b.Fsr4fi().current(self.ctx, rec))
        self.assertFalse(b.Fsr4fi().verify(self.ctx, rec))
        # off: the pack and the record of who made it stay; accept again takes the pack as setup's own
        result, events, state = self.setup('off')
        self.assertEqual((result, self.warnings(events)), ('ok', []))
        self.assertNotIn('fsr4fi', state)
        self.assertFalse(state['steps']['dkb_fsr4fi']['pack'])
        self.assertEqual(state['steps']['dkb_fsr4fi']['files'], rec['files'])
        self.assertIsNotNone(self.pack())
        Handler.hits = []
        result, events, state = self.setup('accept')
        self.assertEqual((result, self.warnings(events)), ('ok', []), events)
        self.assertEqual(Handler.hits, [])                      # the file in the work folder has the pinned hash
        self.assertEqual(self.pack(), pack)                     # made again: the changed plan is the described one
        # a pack the player deleted is made again
        shutil.rmtree(self.dest / fsr4fi.PACK)
        result, events, state = self.setup()
        self.assertEqual((result, self.warnings(events), self.pack()), ('ok', [], pack))

    def failing(self, warning, prepare=None, old_pack=True):
        """A setup whose step fails: a warning with its own text, setup goes on, an old pack stays, and the next setup
        (with the fault gone) runs the step again and makes the pack."""
        if old_pack:
            self.assertEqual(self.setup('accept')[0], 'ok')
            plan = self.dest / fsr4fi.PACK / 'plan-1920x1080.txt'
            plan.write_bytes(plan.read_bytes() + b'\n')         # another size: not current, the step runs again
            before = self.pack()
        else:
            before = None
        with contextlib.ExitStack() as stack:
            if prepare:
                prepare(stack)
            result, events, state = self.setup('accept')
        self.assertEqual(result, 'ok', events)
        self.assertEqual(self.warnings(events), [warning])
        self.assertFalse(state['steps']['dkb_fsr4fi']['pack'])
        self.assertEqual(self.pack(), before)
        self.assertEqual(self.step_state(self.setup()[1]), ['started', 'done'])   # not current: tried again
        self.assertEqual(set(self.pack()), set(self.desc['pack']))

    def test_download_fails(self):
        del Handler.served[FG_PATH]
        self.failing('warn.dkb_fsr4fi_fetch_failed', lambda s: s.callback(Handler.served.__setitem__, FG_PATH,
                                                                          self.dll_bytes), old_pack=False)

    def test_file_of_another_release(self):
        def other(stack):
            Handler.served[FG_PATH] = self.dll_bytes[:-1] + b'!'
            shutil.rmtree(self.temp / 'fsr4fi')                 # as on a machine that never fetched it
            stack.callback(Handler.served.__setitem__, FG_PATH, self.dll_bytes)
        self.failing('warn.dkb_fsr4fi_fetch_failed', other)

    def test_tools_missing(self):
        def no_tools(stack):
            empty = self.dir / 'empty'
            empty.mkdir()
            stack.enter_context(mock.patch.dict(os.environ, {'PATH': str(empty)}))
        self.failing('warn.dkb_fsr4fi_tools', no_tools)

    def test_no_description(self):
        def gone(stack):
            self.description = self.dir / 'missing.json'
            stack.callback(setattr, self, 'description', self.desc_path)
        self.failing('warn.dkb_fsr4fi_description', gone)

    def test_pack_refused(self):
        def spoiled(stack):
            d = copy.deepcopy(self.desc)
            d['pack']['weights.bin'] = '0' * 64
            self.description = self.dir / 'spoiled.json'
            describe.write(d, self.description)
            stack.callback(setattr, self, 'description', self.desc_path)
        self.failing('warn.dkb_fsr4fi_refused', spoiled)

    def test_hand_made_pack_left_alone(self):
        own = self.dest / fsr4fi.PACK
        own.mkdir(parents=True)
        (own / 'plan.txt').write_text('a pack made from a recording\n')
        result, events, state = self.setup('accept')
        self.assertEqual((result, self.warnings(events)), ('ok', ['warn.dkb_fsr4fi_foreign']))
        self.assertEqual(self.pack(), {'plan.txt': b'a pack made from a recording\n'})
        self.assertEqual(Handler.hits, [])
        self.assertNotIn('files', state['steps']['dkb_fsr4fi'])

    def test_not_on_windows(self):
        with mock.patch.object(b, 'fsr4fi_platform', return_value=False):
            result, events, state = self.setup('accept')
        self.assertEqual((result, self.warnings(events), Handler.hits, self.pack()), ('ok', [], [], None))
        with mock.patch.object(b.sys, 'platform', 'win32'), mock.patch.object(b.os, 'name', 'nt'):
            self.assertFalse(REAL_PLATFORM())
        with mock.patch.object(b.sys, 'platform', 'darwin'):
            self.assertFalse(REAL_PLATFORM())
        with mock.patch.object(b.sys, 'platform', 'linux'):
            self.assertTrue(REAL_PLATFORM())

    def test_setup_pack_with_other_files_left_alone(self):
        # A folder setup made, with a file setup never wrote (a pack made from a recording put in its place): not
        # setup's any more. The game's pipeline cache does not count.
        self.assertEqual(self.setup('accept')[0], 'ok')
        own = self.dest / fsr4fi.PACK
        (own / 'tensor-2560x1440.bin').unlink()                 # not current: the step runs
        (own / 'pipelines.cache').write_bytes(b'cache')
        result, events, state = self.setup()
        self.assertEqual((result, self.warnings(events)), ('ok', []), events)
        self.assertEqual(set(self.pack()), set(self.desc['pack']))
        (own / 'tensor-2560x1440.bin').unlink()
        (own / 'plan.txt').write_text('a pack made from a recording\n')
        before = self.pack()
        result, events, state = self.setup()
        self.assertEqual((result, self.warnings(events)), ('ok', ['warn.dkb_fsr4fi_foreign']))
        self.assertEqual(self.pack(), before)
        self.assertFalse(state['steps']['dkb_fsr4fi']['pack'])
        self.assertIn('files', state['steps']['dkb_fsr4fi'])     # setup's once: the record of it stays

    def test_owner(self):
        # installer/fsr4fi.py owner(), row by row: no folder; no record; record without files; a link; only recorded
        # names (with or without the cache, some missing); another name.
        pack = self.dir / 'p'
        rec = {'files': {'a': 1, 'b': 2}}
        self.assertEqual(fsr4fi.owner(pack, rec), 'none')
        pack.mkdir()
        self.assertEqual(fsr4fi.owner(pack, rec), 'setup')
        (pack / 'a').write_bytes(b'x')
        (pack / fsr4fi.CACHE).write_bytes(b'x')
        self.assertEqual(fsr4fi.owner(pack, rec), 'setup')
        self.assertEqual(fsr4fi.owner(pack, None), 'hand')
        self.assertEqual(fsr4fi.owner(pack, {'pack': False}), 'hand')
        (pack / 'c').write_bytes(b'x')
        self.assertEqual(fsr4fi.owner(pack, rec), 'hand')
        link = self.dir / 'l'
        link.symlink_to(self.dir / 'q', target_is_directory=True)
        self.assertEqual(fsr4fi.owner(link, rec), 'hand')         # a dangling link too: never written through
        (self.dir / 'q').mkdir()
        self.assertEqual(fsr4fi.owner(link, rec), 'hand')
        (self.dir / 'f').write_bytes(b'x')
        self.assertEqual(fsr4fi.owner(self.dir / 'f', rec), 'hand')


NAME = 'amd_fidelityfx_framegeneration_vk.dll'


class DropIn(Base):
    """A folder setup installed (dkb-install.json), with the DLL file put in by hand; file_sha256 counted."""
    def setUp(self):
        super().setUp()
        self.n = 0
        self.fresh()
        self.hashed = []
        real = fsr4fi.file_sha256
        p = mock.patch.object(fsr4fi, 'file_sha256', side_effect=lambda path: self.hashed.append(Path(path)) or
                              real(path))
        p.start()
        self.addCleanup(p.stop)

    def fresh(self):
        self.n += 1
        self.dest, self.fsr = self.dir / f'game{self.n}', self.dir / f'fsr{self.n}'
        self.dest.mkdir()
        self.fsr.mkdir()
        b.statefile.save(self.dest, b.statefile.empty('r1'), b.STATE)

    def put(self, where, kind):
        """The file named as AMD's in where: pinned, other (same size), longer, short, folder or dangling (a link)."""
        path = where / NAME
        data = {'pinned': self.dll_bytes, 'other': self.dll_bytes[:-1] + b'!', 'longer': self.dll_bytes + b'!',
                'short': self.dll_bytes[:-100]}.get(kind)
        if data is not None:
            path.write_bytes(data)
        elif kind == 'folder':
            path.mkdir()
        elif kind == 'dangling':
            path.symlink_to(where / 'gone.dll')
        return path

    def record(self):
        return b.statefile.load(self.dest, b.STATE)['steps'].get('dkb_fsr4fi', {})

    def pack(self):
        return files(self.dest / fsr4fi.PACK)


@unittest.skipUnless(TOOLS, 'spirv-as and spirv-dis are not on PATH')
class StateTest(DropIn):
    """installer/fsr4fi.py state(), the plan's table row by row (Task 4b), over folders made here. The pack's files are
    stand-ins of the recorded sizes: state() reads sizes and the record, never a pack file's bytes."""
    def fake_pack(self, kind):
        """none; setup (made by setup, current); differs (a recorded file now of another size); stale (made from
        another description); hand (no record of setup's)."""
        if kind == 'none':
            return
        folder = self.dest / fsr4fi.PACK
        folder.mkdir()
        sizes = {n: i + 1 for i, n in enumerate(sorted(self.desc['pack']))}
        for n, size in sizes.items():
            (folder / n).write_bytes(b'x' * size)
        state = b.statefile.load(self.dest, b.STATE)
        if kind != 'hand':
            made = fsr4fi.made(ROOT / 'tools')
            if kind == 'stale':
                made = dict(made, description='0' * 64)
            state['steps']['dkb_fsr4fi'] = {'files': sizes, 'made': made}
        if kind == 'differs':
            (folder / sorted(sizes)[0]).write_bytes(b'')
        b.statefile.save(self.dest, state, b.STATE)

    def kind(self, fsr_dir='fsr'):
        return fsr4fi.state(self.dest, self.fsr if fsr_dir == 'fsr' else fsr_dir, ROOT / 'tools')

    def test_table(self):
        rows = [(None, 'none', 'absent'), (None, 'setup', 'ready'), (None, 'hand', 'foreign'),
                (None, 'differs', 'absent'), (None, 'stale', 'absent'),
                ('pinned', 'none', 'build'), ('pinned', 'setup', 'ready'), ('pinned', 'differs', 'build'),
                ('pinned', 'stale', 'build'), ('pinned', 'hand', 'foreign')]
        rows += [(dll, pack, 'unknown-release') for dll in ('other', 'longer') for pack in ('none', 'setup', 'hand')]
        rows += [(dll, pack, 'unreadable') for dll in ('short', 'folder', 'dangling') for pack in ('none', 'setup')]
        for dll, pack, want in rows:
            for where in ('fsr', 'dest'):
                with self.subTest(dll=dll, pack=pack, where=where):
                    self.fresh()
                    self.fake_pack(pack)
                    path = self.put(self.fsr if where == 'fsr' else self.dest, dll) if dll else None
                    self.hashed = []
                    kind, detail = self.kind()
                    self.assertEqual(kind, want)
                    self.assertEqual(detail['dll'], str(path) if path else '')
                    # hashed only when the size is the pinned one
                    self.assertEqual(self.hashed, [path] if dll in ('pinned', 'other') else [])

    def test_first_folder_wins(self):
        self.put(self.fsr, 'pinned')
        self.put(self.dest, 'other')
        self.assertEqual(self.kind()[0], 'build')
        self.assertEqual(self.kind(None)[0], 'unknown-release')          # no fsr_dir: beside the game only
        self.fresh()
        self.put(self.fsr, 'other')
        self.put(self.dest, 'pinned')
        self.assertEqual(self.kind(), ('unknown-release', self.kind()[1]))
        self.assertEqual(self.kind(self.dir / 'missing')[0], 'build')    # an fsr_dir that does not exist

    def test_hash_cache(self):
        # The hash is kept by path, size and modification time (the assumption: same size and time, same file).
        path = self.put(self.dest, 'pinned')
        kind, detail = self.kind()
        self.assertEqual((kind, len(self.hashed)), ('build', 1))
        state = b.statefile.load(self.dest, b.STATE)
        state['steps']['dkb_fsr4fi'] = {'dll_cache': detail['cache']}
        b.statefile.save(self.dest, state, b.STATE)
        self.assertEqual((self.kind()[0], len(self.hashed)), ('build', 1))   # cached: not read again
        st = path.stat()
        os.utime(path, ns=(st.st_atime_ns, st.st_mtime_ns + 1_000_000_000))
        self.assertEqual((self.kind()[0], len(self.hashed)), ('build', 2))   # another time: read again
        path.write_bytes(self.dll_bytes[:-1] + b'!')
        os.utime(path, ns=(st.st_atime_ns, st.st_mtime_ns))
        state['steps']['dkb_fsr4fi'] = {'dll_cache': dict(detail['cache'], mtime_ns=st.st_mtime_ns)}
        b.statefile.save(self.dest, state, b.STATE)
        self.assertEqual(self.kind()[0], 'build')    # same size and time: taken as the same file, as documented
        self.assertEqual(fsr4fi.state(self.dest, self.fsr, ROOT / 'tools', cache=False)[0], 'unknown-release')

    def test_fsr_dir_setting(self):
        # runtime/cfg.c's reading of dkb.ini: case, an optional DKB_ prefix, quotes, the later line, an empty value
        # (unset), comments; the environment first; a relative folder is the game folder's (the launcher starts the
        # game there).
        ini = self.dest / 'dkb.ini'
        self.assertIsNone(fsr4fi.fsr_dir(self.dest, {}))
        ini.write_text('[display]\n# fsr_dir = /no\nfsr_dir = amd\n')
        self.assertEqual(fsr4fi.fsr_dir(self.dest, {}), self.dest / 'amd')
        ini.write_text('﻿DKB_FSR_DIR = "/opt/amd lib"\nfsr_dir =\n; fsr_dir = /no\n')
        self.assertEqual(fsr4fi.fsr_dir(self.dest, {}), Path('/opt/amd lib'))
        ini.write_text('fsr_dir = /a\r\nFsr_Dir = /b\r\n')
        self.assertEqual(fsr4fi.fsr_dir(self.dest, {}), Path('/b'))
        self.assertEqual(fsr4fi.fsr_dir(self.dest, {'DKB_FSR_DIR': '/env'}), Path('/env'))
        self.assertEqual(fsr4fi.fsr_dir(self.dest, {'DKB_FSR_DIR': ''}), Path('/b'))


@unittest.skipUnless(TOOLS, 'spirv-as and spirv-dis are not on PATH')
class PrepareTest(DropIn):
    """prepare(): makes the pack when state() says build, records it as setup's, and writes nothing when it is ready."""
    def prepare(self, fsr_dir=None):
        return fsr4fi.prepare(self.dest, fsr_dir, tools=ROOT / 'tools')

    def times(self):
        paths = [self.dest / b.STATE, *(self.dest / fsr4fi.PACK).iterdir()]
        return {p.name: p.stat().st_mtime_ns for p in paths}

    def test_drop_in_then_ready(self):
        self.put(self.dest, 'pinned')
        seen = []
        kind, detail = fsr4fi.prepare(self.dest, None, seen.append, tools=ROOT / 'tools')
        self.assertEqual(kind, 'made', detail)
        self.assertEqual(seen, ['fsr4fi'])
        pack = self.pack()
        self.assertEqual(set(pack), set(self.desc['pack']))
        self.assertTrue(all(describe.pack_hash(n, d) == self.desc['pack'][n] for n, d in pack.items()))
        rec = self.record()
        self.assertEqual(rec['files'], {n: len(d) for n, d in pack.items()})
        self.assertEqual(rec['made'], fsr4fi.made(ROOT / 'tools'))
        self.assertEqual(rec['dll_cache']['sha256'], hashlib.sha256(self.dll_bytes).hexdigest())
        self.assertIsNone(fsr4fi.notice(kind, detail))
        # a second prepare: ready, nothing read again, nothing written
        before, self.hashed = self.times(), []
        self.assertEqual(self.prepare()[0], 'ready')
        self.assertEqual((self.times(), self.hashed), (before, []))
        # the DLL file replaced by another release: nothing built, the pack left, one notice naming the release
        path = self.dest / NAME
        path.write_bytes(self.dll_bytes[:-1] + b'!')
        st = path.stat()
        os.utime(path, ns=(st.st_atime_ns, st.st_mtime_ns + 2_000_000_000))
        kind, detail = self.prepare()
        self.assertEqual(kind, 'unknown-release')
        self.assertEqual(self.pack(), pack)
        id, params = fsr4fi.notice(kind, detail)
        self.assertEqual((id, params['release'], params['dll']), ('dkb.ui.fsr4fi_unknown_release', fsr4.TAG,
                                                                  str(path)))
        # and back: the pack made before is current, so nothing is made
        path.write_bytes(self.dll_bytes)
        before = self.times()
        self.assertEqual(self.prepare()[0], 'ready')
        self.assertEqual({k: v for k, v in self.times().items() if k != b.STATE},
                         {k: v for k, v in before.items() if k != b.STATE})

    def test_made_again_when_it_differs(self):
        self.put(self.fsr, 'pinned')
        self.assertEqual(self.prepare(self.fsr)[0], 'made')
        pack = self.pack()
        (self.dest / fsr4fi.PACK / 'weights.bin').write_bytes(b'')
        self.assertEqual(self.prepare(self.fsr)[0], 'made')
        self.assertEqual(self.pack(), pack)

    def test_hand_made_pack(self):
        self.put(self.dest, 'pinned')
        (self.dest / fsr4fi.PACK).mkdir()
        (self.dest / fsr4fi.PACK / 'plan.txt').write_text('mine\n')
        kind, detail = self.prepare()
        self.assertEqual(kind, 'foreign')
        self.assertEqual(self.pack(), {'plan.txt': b'mine\n'})
        self.assertEqual(fsr4fi.notice(kind, detail)[0], 'dkb.ui.fsr4fi_foreign')
        self.fresh()                       # a hand-made pack and no DLL file: nothing to say
        (self.dest / fsr4fi.PACK).mkdir()
        (self.dest / fsr4fi.PACK / 'plan.txt').write_text('mine\n')
        kind, detail = self.prepare()
        self.assertEqual(kind, 'foreign')
        self.assertIsNone(fsr4fi.notice(kind, detail))

    def test_failures(self):
        self.put(self.dest, 'pinned')
        empty = self.dir / 'empty'
        empty.mkdir()
        with mock.patch.dict(os.environ, {'PATH': str(empty)}):
            kind, detail = self.prepare()
        self.assertEqual(kind, 'failed')
        self.assertIn('spirv-as', detail['why'])
        self.assertEqual(fsr4fi.notice(kind, detail)[0], 'dkb.ui.fsr4fi_failed')
        self.assertIsNone(self.pack())
        self.assertNotIn('files', self.record())
        self.description = self.dir / 'missing.json'
        self.assertEqual(self.prepare()[0], 'failed')
        self.description = self.desc_path
        (self.dest / b.STATE).unlink()     # not a folder setup installed: nothing is made
        self.assertEqual(self.prepare()[0], 'failed')
        self.assertIsNone(self.pack())


@unittest.skipUnless(TOOLS, 'spirv-as and spirv-dis are not on PATH')
class LauncherTest(DropIn):
    """The launcher's order before play (installer/gui.py play_now): the shader warm-up, then prepare, then the game; a
    prepare that fails or raises still starts the game. And --fsr4fi-pack on the setup's command line."""
    def play(self, prepare=None):
        from installer import gui
        calls = []
        (self.dest / ('dkb' + b.EXE)).write_bytes(b'')
        (self.dest / 'shader-prepared.bin').write_bytes(b'')
        real = fsr4fi.prepare
        patches = [mock.patch.object(gui, 'install_state', return_value='ready'),
                   mock.patch.object(gui, '_run_precompile_proc', side_effect=lambda *a, **k: calls.append('warm')),
                   mock.patch.object(gui.subprocess, 'call', side_effect=lambda *a, **k: calls.append('game') or 0),
                   mock.patch.object(fsr4fi, 'prepare', side_effect=lambda *a, **k: calls.append('fsr4fi') or
                                     (prepare or real)(*a, **k)),
                   mock.patch.object(fsr4fi, 'platform', return_value=True)]
        err = io.StringIO()
        with contextlib.ExitStack() as stack:
            for p in patches:
                stack.enter_context(p)
            stack.enter_context(contextlib.redirect_stderr(err))
            stack.enter_context(contextlib.redirect_stdout(io.StringIO()))
            layout = SimpleNamespace(release='r1', tools=ROOT / 'tools', root=ROOT)
            code = gui.play_now(str(self.dest), layout=layout)
        return code, calls, err.getvalue()

    def test_order(self):
        self.put(self.dest, 'pinned')
        code, calls, err = self.play()
        self.assertEqual((code, calls), (0, ['warm', 'fsr4fi', 'game']))
        self.assertNotIn('--play:', err)                       # made: nothing to say
        self.assertEqual(set(self.pack()), set(self.desc['pack']))

    def test_failing_prepare_still_plays(self):
        def boom(*a, **k):
            raise RuntimeError('broken')
        code, calls, err = self.play(boom)
        self.assertEqual((code, calls), (0, ['warm', 'fsr4fi', 'game']))
        self.assertIn('broken', err)
        self.put(self.dest, 'other')
        code, calls, err = self.play()
        self.assertEqual((code, calls), (0, ['warm', 'fsr4fi', 'game']))
        self.assertIn(fsr4.TAG, err)

    def test_not_on_other_systems(self):
        called = []
        with mock.patch.object(fsr4fi, 'platform', return_value=False), \
                mock.patch.object(fsr4fi, 'prepare', side_effect=lambda *a, **k: called.append(1)):
            self.assertIsNone(fsr4fi.before_play(self.dest, None))
        self.assertEqual(called, [])
        with mock.patch.object(fsr4fi.sys, 'platform', 'win32'):
            self.assertFalse(fsr4fi.platform())

    def test_command_line(self):
        from installer import cli, gui
        self.assertIn('--fsr4fi-pack', gui.CLI_OPTIONS)
        def run():
            out = io.StringIO()
            with contextlib.redirect_stdout(out), mock.patch.object(fsr4fi, 'TOOLS', ROOT / 'tools'):
                code = cli.main(['--dest', str(self.dest), '--fsr4fi-pack'])
            return code, out.getvalue()
        self.assertEqual(run()[0], 0)                                  # no DLL: nothing to do
        self.put(self.dest, 'pinned')
        code, out = run()
        self.assertEqual(code, 0)
        self.assertIn(str(self.dest / fsr4fi.PACK), out)
        self.assertEqual(set(self.pack()), set(self.desc['pack']))
        self.assertEqual(run()[0], 0)                                  # ready
        self.put(self.dest, 'longer')
        code, out = run()
        self.assertEqual(code, 1)
        self.assertIn(fsr4.TAG, out)


@unittest.skipUnless(TOOLS, 'spirv-as and spirv-dis are not on PATH')
class BareFolderTest(DropIn):
    """A game folder setup did not install (no dkb-install.json), holding the game and the DLL file: prepare() makes the
    pack and keeps its record in the pack as fsr4fi.MARK. One test per row of the plan's case table
    (build/sl200-claude/fsr4fi-bare/plan.md), named by its number; owner() against a plainly written reference."""
    def bare(self, exe=True):
        """A fresh game folder without dkb-install.json, with the game's executable or not."""
        self.fresh()
        (self.dest / b.STATE).unlink()
        if exe:
            (self.dest / 'dkb').write_bytes(b'')

    def prepare(self):
        return fsr4fi.prepare(self.dest, None, tools=ROOT / 'tools')

    def mark_path(self):
        return self.dest / fsr4fi.PACK / fsr4fi.MARK

    def mark(self):
        return json.loads(self.mark_path().read_text(encoding='utf-8'))

    def tree(self):
        """Every file under the game folder: {relative path: (bytes, modification time)}."""
        return {str(p.relative_to(self.dest)): (p.read_bytes(), p.stat().st_mtime_ns)
                for p in sorted(self.dest.rglob('*')) if p.is_file() and not p.is_symlink()}

    def made(self):
        """Row 1's folder: a bare folder with the game, the pinned file beside it and the pack made with its mark."""
        self.bare()
        self.put(self.dest, 'pinned')
        kind, detail = self.prepare()
        self.assertEqual(kind, 'made', detail)
        return detail

    def make_calls(self):
        """Counts static.make's calls (the real one still runs)."""
        st = fsr4fi.static(ROOT / 'tools')
        calls = []
        real = st.make
        p = mock.patch.object(st, 'make', side_effect=lambda *a, **k: calls.append(1) or real(*a, **k))
        p.start()
        self.addCleanup(p.stop)
        return calls

    def test_row_01_made_with_mark(self):
        detail = self.made()
        pack = self.pack()
        self.assertEqual(set(pack), set(self.desc['pack']) | {fsr4fi.MARK})
        self.assertTrue(all(describe.pack_hash(n, d) == self.desc['pack'][n] for n, d in pack.items()
                            if n != fsr4fi.MARK))
        mark = self.mark()
        self.assertEqual(set(mark), {'files', 'made', 'dll_cache'})
        self.assertEqual(mark['files'], {n: len(d) for n, d in pack.items() if n != fsr4fi.MARK})
        self.assertEqual(mark['made'], fsr4fi.made(ROOT / 'tools'))
        self.assertEqual(mark['dll_cache'], detail['cache'])
        self.assertEqual(mark['dll_cache']['sha256'], hashlib.sha256(self.dll_bytes).hexdigest())
        self.assertFalse((self.dest / b.STATE).exists())            # no install record made up
        self.assertEqual(sorted(p.name for p in self.dest.iterdir()), sorted(['dkb', NAME, fsr4fi.PACK]))

    def test_row_02_ready_writes_nothing(self):
        self.made()
        calls = self.make_calls()
        before, self.hashed = self.tree(), []
        self.assertEqual(self.prepare()[0], 'ready')
        self.assertEqual((self.tree(), calls, self.hashed), (before, [], []))

    def test_row_03_size_changed_made_again(self):
        self.made()
        pack, mark = self.pack(), self.mark()
        weights = self.dest / fsr4fi.PACK / 'weights.bin'
        weights.write_bytes(weights.read_bytes() + b'!')
        calls = self.make_calls()
        self.assertEqual(self.prepare()[0], 'made')
        self.assertEqual((calls, self.pack()), ([1], pack))
        self.assertEqual(self.mark(), mark)                          # rewritten: the pack it describes is the same

    def test_row_04_touched_dll_only_the_hash_entry_changes(self):
        self.made()
        mark = self.mark()
        path = self.dest / NAME
        st = path.stat()
        os.utime(path, ns=(st.st_atime_ns, st.st_mtime_ns + 1_000_000_000))
        calls = self.make_calls()
        pack, self.hashed = {k: v for k, v in self.tree().items() if not k.endswith(fsr4fi.MARK)}, []
        kind, detail = self.prepare()
        self.assertEqual((kind, calls, self.hashed), ('ready', [], [path]))       # read once
        self.assertEqual(self.mark(), dict(mark, dll_cache=detail['cache']))
        self.assertEqual(self.mark()['dll_cache']['mtime_ns'], st.st_mtime_ns + 1_000_000_000)
        self.assertEqual({k: v for k, v in self.tree().items() if not k.endswith(fsr4fi.MARK)}, pack)
        self.hashed = []
        self.assertEqual((self.prepare()[0], self.hashed), ('ready', []))       # the new entry is used

    def test_row_05_hand_made_pack_left_alone(self):
        self.bare()
        self.put(self.dest, 'pinned')
        (self.dest / fsr4fi.PACK).mkdir()
        (self.dest / fsr4fi.PACK / 'plan.txt').write_text('a pack made from a recording\n')
        before = self.tree()
        self.assertEqual(self.prepare()[0], 'foreign')
        self.assertEqual(self.tree(), before)

    def test_row_06_another_file_beside_the_mark(self):
        calls = self.make_calls()
        for touched in (False, True):
            with self.subTest(touched=touched):
                self.made()
                (self.dest / fsr4fi.PACK / 'plan.txt').write_text('a pack made from a recording\n')
                if touched:            # a new hash entry is not written into a folder setup does not own
                    st = (self.dest / NAME).stat()
                    os.utime(self.dest / NAME, ns=(st.st_atime_ns, st.st_mtime_ns + 1_000_000_000))
                before = self.tree()
                calls.clear()
                self.assertEqual(self.prepare()[0], 'foreign')
                self.assertEqual((self.tree(), calls), (before, []))

    def test_row_07_broken_mark(self):
        calls = self.make_calls()
        for broken in ('not JSON', 'a list', 'no files', 'files not a dict', 'a link'):
            with self.subTest(mark=broken):
                self.made()
                mark = self.mark_path()
                if broken == 'a link':     # a good mark, but reached through a link: not read
                    good = self.dest / 'good-mark.json'
                    shutil.copyfile(mark, good)
                    mark.unlink()
                    mark.symlink_to(good)
                else:
                    good = self.mark()
                    mark.write_text({'not JSON': '{"files": ', 'a list': '[1, 2]',
                                     'no files': json.dumps(dict(good, files=None)),
                                     'files not a dict': json.dumps(dict(good, files=[1]))}[broken])
                self.assertEqual(fsr4fi.read_mark(self.dest), {})
                before = self.tree()
                calls.clear()
                self.assertEqual(self.prepare()[0], 'foreign')
                self.assertEqual((self.tree(), calls), (before, []))
                self.assertEqual(mark.is_symlink(), broken == 'a link')

    def test_row_08_no_game_in_the_folder(self):
        self.bare(exe=False)
        self.put(self.dest, 'pinned')
        before = sorted(p.name for p in self.dest.iterdir())
        kind, detail = self.prepare()
        self.assertEqual(kind, 'failed')
        self.assertIn(f'no game (dkb) in {self.dest}', detail['why'])
        self.assertEqual(sorted(p.name for p in self.dest.iterdir()), before)
        self.assertEqual(fsr4fi.notice(kind, detail)[0], 'dkb.ui.fsr4fi_failed')

    def test_row_09_no_dll(self):
        self.bare()
        self.assertEqual(self.prepare()[0], 'absent')
        self.assertEqual(sorted(p.name for p in self.dest.iterdir()), ['dkb'])

    def test_row_10_dll_gone_pack_stays_ready(self):
        self.made()
        (self.dest / NAME).unlink()
        before = self.tree()
        self.assertEqual(self.prepare()[0], 'ready')
        self.assertEqual(self.tree(), before)

    def test_row_16_mark_cannot_be_written(self):
        """The record cannot be written: it is written in the folder the pack is made in, before that is put in place
        (static.make before_place), so nothing is made, the old pack (or none) is as it was, and the next call makes
        the pack. Never a pack in place without its record."""
        real = fsr4fi.write_mark

        def fails(pack, record):   # as a full disk: the part is begun, then the write fails
            Path(pack, fsr4fi.MARK + '.part').write_text('{')
            raise PermissionError(13, 'Permission denied', str(Path(pack) / (fsr4fi.MARK + '.part')))
        for old_pack in (False, True):
            with self.subTest(old_pack=old_pack):
                if old_pack:           # a pack setup made here before, one file of it changed since
                    self.made()
                    (self.dest / fsr4fi.PACK / 'weights.bin').write_bytes(b'changed')
                else:
                    self.bare()
                    self.put(self.dest, 'pinned')
                before = self.tree()
                with mock.patch.object(fsr4fi, 'write_mark', side_effect=fails):
                    kind, detail = self.prepare()
                self.assertEqual(kind, 'failed')
                self.assertIn(fsr4fi.MARK, detail['why'])
                self.assertIn('Permission denied', detail['why'])
                self.assertEqual(self.tree(), before)                       # no pack, or the old one byte for byte
                self.assertEqual((self.dest / fsr4fi.PACK).exists(), old_pack)
                self.assertFalse(Path(str(self.dest / fsr4fi.PACK) + '.tmp').exists())
                self.assertIs(fsr4fi.write_mark, real)
                self.assertEqual(self.prepare()[0], 'made')                 # not "foreign": the next call makes it
                pack = self.pack()
                self.assertEqual(set(pack), set(self.desc['pack']) | {fsr4fi.MARK})
                self.assertEqual(self.mark()['files'], {n: len(d) for n, d in pack.items() if n != fsr4fi.MARK})
                self.assertEqual(self.prepare()[0], 'ready')

    def test_mark_and_pack_appear_together(self):
        """The mark is in the folder before static.make puts it in place: at no moment is there a pack without it."""
        self.bare()
        self.put(self.dest, 'pinned')
        st = fsr4fi.static(ROOT / 'tools')
        real, seen = st.swap, []

        def swap(tmp, out):
            seen.append((Path(tmp, fsr4fi.MARK).is_file(), Path(out).exists()))
            return real(tmp, out)
        with mock.patch.object(st, 'swap', side_effect=swap):
            self.assertEqual(self.prepare()[0], 'made')
        self.assertEqual(seen, [(True, False)])

    def test_hash_entry_that_cannot_be_written(self):
        """The DLL file touched, the pack folder read-only: the new hash entry cannot be kept. It only saves reading
        the file again, so the pack is ready all the same, nothing raises and nothing is left behind."""
        self.made()
        st = (self.dest / NAME).stat()
        os.utime(self.dest / NAME, ns=(st.st_atime_ns, st.st_mtime_ns + 1_000_000_000))
        pack = self.dest / fsr4fi.PACK
        pack.chmod(0o555)
        self.addCleanup(lambda: pack.exists() and pack.chmod(0o755))
        before = self.tree()
        self.assertEqual(self.prepare()[0], 'ready')
        self.assertEqual(self.tree(), before)
        with contextlib.redirect_stdout(io.StringIO()) as out:
            code = fsr4fi.pack_main(SimpleNamespace(root=None, dest=str(self.dest)))
        self.assertEqual(code, 0, out.getvalue())
        self.assertEqual(self.tree(), before)

    def test_mark_part_left_behind(self):
        """A process killed between writing the new mark and renaming it leaves setup-made.json.part: the folder is
        still setup's, and the next write replaces the part."""
        self.made()
        part = self.mark_path().with_name(fsr4fi.MARK + '.part')
        part.write_text('{"files": {')
        self.assertEqual(self.prepare()[0], 'ready')
        st = (self.dest / NAME).stat()
        os.utime(self.dest / NAME, ns=(st.st_atime_ns, st.st_mtime_ns + 1_000_000_000))
        kind, detail = self.prepare()
        self.assertEqual(kind, 'ready')
        self.assertEqual(self.mark()['dll_cache'], detail['cache'])
        self.assertFalse(part.exists())
        # a part alone is not a mark: a hand-made folder that holds one stays someone else's
        self.mark_path().unlink()
        part.write_text('{}')
        self.assertEqual(self.prepare()[0], 'foreign')

    def install(self, record=None):
        """Sets the folder up after the pack was made: a dkb-install.json with another step's record and this step's
        record (without files unless given), as a setup with the box unticked leaves it."""
        state = b.statefile.empty('r1')
        state['steps']['other'] = {'key': 'o', 'release': 'r1'}
        state['steps']['dkb_fsr4fi'] = record if record is not None else {'key': 'k', 'release': 'r1', 'pack': False}
        b.statefile.save(self.dest, state, b.STATE)
        return state

    def test_row_11_record_moves_into_the_install(self):
        self.made()
        mark = self.mark()
        state = self.install()
        pack = {k: v for k, v in self.tree().items() if not k.endswith(fsr4fi.MARK) and k != b.STATE}
        self.assertEqual(self.prepare()[0], 'ready')
        saved = b.statefile.load(self.dest, b.STATE)
        self.assertEqual(saved['steps']['dkb_fsr4fi'], {'key': 'k', 'release': 'r1', 'pack': False, **mark})
        self.assertEqual(saved['steps']['other'], state['steps']['other'])
        self.assertFalse(os.path.lexists(self.mark_path()))           # one place holds the record
        self.assertEqual({k: v for k, v in self.tree().items() if k != b.STATE}, pack)
        before, self.hashed = self.tree(), []
        self.assertEqual(self.prepare()[0], 'ready')                    # a second call: nothing written
        self.assertEqual((self.tree(), self.hashed), (before, []))

    def test_row_12_made_again_into_the_install(self):
        self.made()
        pack = {k: v for k, v in self.pack().items() if k != fsr4fi.MARK}
        self.install()
        weights = self.dest / fsr4fi.PACK / 'weights.bin'
        weights.write_bytes(weights.read_bytes() + b'!')
        self.assertEqual(self.prepare()[0], 'made')
        self.assertEqual(self.pack(), pack)                             # no mark in the new folder
        rec = b.statefile.load(self.dest, b.STATE)['steps']['dkb_fsr4fi']
        self.assertEqual((rec['key'], rec['pack'], rec['files']), ('k', False, {n: len(d) for n, d in pack.items()}))
        self.assertEqual(rec['made'], fsr4fi.made(ROOT / 'tools'))

    def test_row_13_the_install_record_wins(self):
        self.made()
        mark = self.mark()
        self.install(dict(mark, key='k', pack=False))
        other = dict(mark, files={n: size + 1 for n, size in mark['files'].items()})
        self.mark_path().write_text(json.dumps(other))
        calls, before = self.make_calls(), self.tree()
        self.assertEqual(fsr4fi.read_mark(self.dest), other)
        self.assertEqual(self.prepare()[0], 'ready')                    # the mark's sizes would make it again
        self.assertEqual((self.tree(), calls), (before, []))

    def step(self, choice):
        """A setup run of the step through the installer's runner (Fsr4fiStepTest.setup): (result, warnings, state)."""
        result, events, state = Fsr4fiStepTest.setup(self, choice)
        return result, Fsr4fiStepTest.warnings(self, events), state

    def test_row_14_setup_takes_the_pack_as_its_own(self):
        for first in ('accept', 'off'):
            with self.subTest(first=first):
                self.made()
                mark = self.mark()
                self.install()
                if first == 'off':    # unticked: the step keeps the mark's record in dkb-install.json
                    before = self.tree()
                    result, warnings, state = self.step('off')
                    self.assertEqual((result, warnings), ('ok', []))
                    self.assertEqual({k: state['steps']['dkb_fsr4fi'][k] for k in fsr4fi.KEPT}, mark)
                    self.assertEqual({k: v for k, v in self.tree().items() if k != b.STATE},
                                     {k: v for k, v in before.items() if k != b.STATE})
                result, warnings, state = self.step('accept')
                self.assertEqual((result, warnings), ('ok', []))
                rec = state['steps']['dkb_fsr4fi']
                self.assertTrue(rec['pack'])
                self.assertEqual(set(self.pack()), set(self.desc['pack']))   # made again: no mark in it
                self.assertEqual(rec['files'], {n: len(d) for n, d in self.pack().items()})

    def test_row_15_setup_leaves_a_hand_made_pack(self):
        self.bare()
        self.install()
        (self.dest / fsr4fi.PACK).mkdir()
        (self.dest / fsr4fi.PACK / 'plan.txt').write_text('a pack made from a recording\n')
        before = self.pack()
        result, warnings, state = self.step('accept')
        self.assertEqual((result, warnings), ('ok', ['warn.dkb_fsr4fi_foreign']))
        self.assertEqual(self.pack(), before)
        self.assertNotIn('files', state['steps']['dkb_fsr4fi'])

    def test_unreadable_install_is_not_replaced_by_a_mark(self):
        # A dkb-install.json that cannot be read (a newer setup's, or damaged) is an install all the same: no pack is
        # made, as before this change, and no mark is written beside a record setup cannot read.
        self.bare()
        self.put(self.dest, 'pinned')
        (self.dest / b.STATE).write_text('{"steps": ')
        kind, detail = self.prepare()
        self.assertEqual(kind, 'failed')
        self.assertIn(f'{self.dest / b.STATE} cannot be read', detail['why'])
        self.assertIsNone(self.pack())

    def test_owner_reference(self):
        # owner() over random folders against the set rule spelled out: no folder is 'none'; a link, a file or a
        # record without a files dict is 'hand'; a folder is 'setup' when each name in it is a recorded file, the
        # game's pipeline cache, the mark or the mark's part file, else 'hand'.
        import random
        rng = random.Random(4)
        recorded = ['weights.bin', 'i12.bin', 'plan-1920x1080.txt']
        others = ['plan.txt', fsr4fi.MARK + '.part', 'p001.spv', fsr4fi.MARK + '.old']

        def reference(shape, names, record):
            if shape == 'absent':
                return 'none'
            files = record.get('files') if isinstance(record, dict) else None
            if shape != 'folder' or not isinstance(files, dict):
                return 'hand'
            for name in names:
                if name not in files and name not in (fsr4fi.CACHE, fsr4fi.MARK, fsr4fi.MARK + '.part'):
                    return 'hand'
            return 'setup'
        seen = set()
        for i in range(300):
            shape = rng.choice(['absent', 'folder', 'folder', 'folder', 'folder', 'link', 'file'])
            # each of setup's names in half the folders, another name in one of six: so that folders holding only
            # setup's names, the mark among them, come up often
            names = {n for n in recorded + [fsr4fi.CACHE, fsr4fi.MARK] if rng.random() < 0.5}
            names |= {n for n in others if rng.random() < 1 / 6}
            record = rng.choice([None, {}, {'pack': False}, {'files': []}] +
                                [{'files': {n: 1 for n in recorded if rng.random() < 0.8}}] * 4)
            root = self.dir / f'o{i}'
            root.mkdir()
            pack, real = root / 'pack', root / 'real'
            real.mkdir()
            for name in names:
                (real / name).write_bytes(b'x')
            if shape == 'folder':
                real.rename(pack)
            elif shape == 'link':
                pack.symlink_to(real, target_is_directory=True)
            elif shape == 'file':
                pack.write_bytes(b'x')
            want = reference(shape, names, record)
            seen.add((want, fsr4fi.MARK in names, fsr4fi.CACHE in names))
            with self.subTest(i=i, shape=shape, names=sorted(names), record=record):
                self.assertEqual(fsr4fi.owner(pack, record), want)
        # every answer came up, and setup's folder with and without the mark and the cache
        self.assertEqual({w for w, _, _ in seen}, {'none', 'setup', 'hand'})
        self.assertTrue({('setup', m, c) for m in (False, True) for c in (False, True)} <= seen, seen)

    def test_pack_main_rows_01_and_08(self):
        def run():
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                code = fsr4fi.pack_main(SimpleNamespace(root=None, dest=str(self.dest)))
            return code, out.getvalue().splitlines()
        self.bare(exe=False)
        self.put(self.dest, 'pinned')
        code, lines = run()                                             # row 8
        self.assertEqual((code, len(lines)), (1, 1), lines)
        self.assertIn(f'no game (dkb) in {self.dest}', lines[0])
        self.assertIsNone(self.pack())
        (self.dest / 'dkb').write_bytes(b'')
        code, lines = run()                                             # row 1
        self.assertEqual(code, 0, lines)
        self.assertEqual(lines, [f'fsr4fi: making the pack in {self.dest / fsr4fi.PACK}',
                                 f'Made the FSR 4 frame generation pack in {self.dest / fsr4fi.PACK} from '
                                 f'{self.dest / NAME}.'])
        self.assertTrue(self.mark_path().is_file())


class ChoiceTest(unittest.TestCase):
    def test_choice(self):
        self.assertIsNotNone(fsr4fi, 'installer/fsr4fi.py cannot be imported')
        rep = mock.Mock()
        state = {}
        b.fsr4fi_choice(state, 'accept', rep)
        self.assertEqual(state, {'fsr4fi': fsr4.TAG})
        b.fsr4fi_choice(state, None, rep)
        self.assertEqual(state, {'fsr4fi': fsr4.TAG})            # kept
        b.fsr4fi_choice(state, 'off', rep)
        self.assertEqual(state, {})
        state = {'fsr4fi': 'v0.0.1'}                            # accepted for another release: asked again
        b.fsr4fi_choice(state, None, rep)
        self.assertEqual(state, {})
        rep.warning.assert_called_once_with('warn.dkb_fsr4fi_new_release', release=fsr4.TAG)

    def test_pinned_file(self):
        path, name, size, sha = fsr4.FG_FILE
        self.assertEqual(path, 'Kits/FidelityFX/signedbin/amd_fidelityfx_framegeneration_vk.dll')
        self.assertEqual((name, size), ('amd_fidelityfx_framegeneration_vk.dll', 36806928))
        self.assertEqual(sha, 'd002dabff8c5e71eaa715fc99438cd4dc81230262a7897b16bc402efec3498b4')

    def test_committed_description(self):
        """The description in the repository is of the pinned file, of this version, for the eleven output sizes, and
        every size fills the one template: what setup makes a pack from on a player's machine."""
        tools = ROOT / 'tools'
        self.assertEqual(REAL_DESCRIPTION_PATH(tools).name, 'fg-d002dabff8c5.json')
        desc = json.loads(REAL_DESCRIPTION_PATH(tools).read_text(encoding='utf-8'))
        self.assertEqual(desc['version'], describe.VERSION)
        self.assertEqual(desc['dll'], {'size': 36806928, 'sha256': fsr4.FG_FILE[3]})
        self.assertEqual(sorted(desc['sizes'], key=describe.parse_size),
                         ['1280x720', '1280x800', '1600x900', '1920x1080', '1920x1200', '2560x1080', '2560x1440',
                          '2560x1600', '3440x1440', '3840x1600', '3840x2160'])
        self.assertEqual(len(desc['pipelines']), 195)
        end = 0
        for part in list(desc['pipelines'].values()) + [desc['weights']]:
            self.assertTrue(0 <= part['offset'] and part['offset'] + part['length'] <= desc['dll']['size'])
            self.assertRegex(part['sha256'], '^[0-9a-f]{64}$')
            end = max(end, part['offset'] + part['length'])
        names = {'weights.bin', 'i12.bin', 'AMD-LICENSE.txt'} | {'p%03d.spv' % int(n) for n in desc['pipelines']}
        for size in desc['sizes']:
            lists = describe.lists_for(desc, describe.parse_size(size))   # raises unless every slot has a value
            self.assertEqual([len(x) for x in lists], [len(x) for x in desc['lists']])
            names |= {'plan-%s.txt' % size, 'tensor-%s.bin' % size}
        self.assertEqual(set(desc['pack']), names)
        # nothing of AMD's code or weights: the longest value is a size's tensor-size block, a few kB of numbers
        text = REAL_DESCRIPTION_PATH(tools).read_text(encoding='utf-8')
        longest = max(len(v) for v in re.findall(r'"([^"]*)"', text))
        self.assertLess(longest, 4096)

    def test_texts(self):
        # Every text the step and the window use, in each language of the window (installer/guilogic.py UI_LANGUAGES).
        ids = ['step.dkb_fsr4fi', 'phase.dkb_fsr4fi.dkb_fetch', 'phase.dkb_fsr4fi.dkb_pack', 'dkb.ui.fsr4fi']
        ids += ['warn.dkb_fsr4fi_' + w for w in ('fetch_failed', 'tools', 'description', 'refused', 'foreign',
                                                  'new_release')]
        ids += ['dkb.ui.fsr4fi_' + w for w in ('title', 'intro', 'loading', 'fetch_failed', 'accept', 'decline',
                                                'unknown_release', 'unreadable', 'foreign', 'failed', 'absent',
                                                'ready', 'made')]
        ids += ['ui.precompile_fsr4fi']
        source = (ROOT / 'installer' / 'bananza.py').read_text(encoding='utf-8')
        for id in ids:
            if id.startswith('warn.'):
                self.assertIn(f"'{id}'", source)
        from installer.guilogic import UI_LANGUAGES
        for lang in UI_LANGUAGES:
            texts = json.loads((ROOT / 'installer' / 'text' / f'{lang}.json').read_text(encoding='utf-8'))
            self.assertEqual([i for i in ids if not texts.get(i)], [], lang)

    def test_command_line(self):
        from installer.guilogic import Form
        for choice in ('accept', 'off'):
            cmd = Form(game='bananza', dest='/d', fsr4fi=choice).command('python')
            self.assertEqual(cmd[cmd.index('--fsr4fi') + 1], choice)
        self.assertNotIn('--fsr4fi', Form(game='bananza', dest='/d').command('python'))
        self.assertNotIn('--fsr4fi', Form(game='totk', dest='/d', fsr4fi='accept').command('python'))
        from installer import cli
        out = io.StringIO()
        with contextlib.redirect_stdout(out), self.assertRaises(SystemExit) as caught:
            cli.main(['--help'])
        self.assertEqual(caught.exception.code, 0)
        plain = re.sub(r'\x1b\[[0-9;]*m', '', out.getvalue())   # Python 3.14's argparse may colour its help
        self.assertIn('--fsr4fi {accept,off}', plain)

    def test_step_order(self):
        ids = [s.id for s in b.all_steps()]
        self.assertEqual(ids[ids.index('dkb_fsr4') + 1], 'dkb_fsr4fi')
        from installer.guilogic import DKB_STEP_ORDER
        self.assertEqual(DKB_STEP_ORDER[DKB_STEP_ORDER.index('dkb_fsr4') + 1], 'dkb_fsr4fi')


if __name__ == '__main__':
    unittest.main()
