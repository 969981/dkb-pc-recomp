"""installer/renhdrum.py: RenHDrum's download, against a local HTTP server with stand-in files (no network, no real DLL).

The pinned table (FILES) is replaced by stand-ins pointing at the local server. Checked: fetch() puts the DLL and the
license files in place and installed() then holds; a file whose bytes differ is refused and leaves no file and no .part
behind; the real table is one RenHDrum release with a size and a SHA-256 on every file, the DLL and the licenses of
MIT OR Apache-2.0 among them.
"""
import hashlib
import http.server
import re
import shutil
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from unittest import mock
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from installer import bananza, renhdrum  # noqa: E402
from installer.runner import Context  # noqa: E402

BLOBS = {'dll': b'MZ renhdrum' + bytes(range(256)) * 20, 'mit': b'Stand-in MIT.\n' * 5, 'apache': b'Stand-in Apache.\n' * 9}
NAMES = {'dll': 'renhdrum.dll', 'mit': 'RenHDrum-LICENSE-MIT', 'apache': 'RenHDrum-LICENSE-APACHE'}


class Handler(http.server.BaseHTTPRequestHandler):
    served = {}

    def do_GET(self):
        data = Handler.served.get(self.path.lstrip('/'))
        if data is None:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass


class RenhdrumTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        cls.base = f'http://127.0.0.1:{cls.server.server_port}/'

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()

    def setUp(self):
        Handler.served = dict(BLOBS)
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir)
        files = tuple((self.base + key, NAMES[key], len(data), hashlib.sha256(data).hexdigest())
                      for key, data in BLOBS.items())
        self.pins = mock.patch.object(renhdrum, 'FILES', files)
        self.pins.start()
        self.addCleanup(self.pins.stop)

    def test_fetch_and_keep(self):
        self.assertFalse(renhdrum.installed(self.dir))
        seen = []
        renhdrum.fetch(self.dir, seen.append)
        self.assertTrue(renhdrum.installed(self.dir))
        self.assertEqual(seen[-1], renhdrum.total_bytes())
        Handler.served = {}   # present with the pinned hash: kept, so no request is needed
        renhdrum.fetch(self.dir)

    def test_upgrade_old_library(self):
        (self.dir / "renhdrum.dll").write_bytes(b"old version")
        renhdrum.fetch(self.dir)
        self.assertEqual((self.dir / "renhdrum.dll").read_bytes(), BLOBS["dll"])

    def test_wrong_bytes_refused(self):
        Handler.served['dll'] = BLOBS['dll'][:-1] + b'!'
        with self.assertRaises(renhdrum.FetchError) as caught:
            renhdrum.fetch(self.dir)
        self.assertEqual(caught.exception.args[0], 'renhdrum.dll')
        self.assertFalse((self.dir / 'renhdrum.dll').exists())
        self.assertFalse((self.dir / 'renhdrum.dll.part').exists())

    def test_pinned_release(self):
        self.pins.stop()
        licenses = ['RenHDrum-LICENSE-MIT', 'RenHDrum-LICENSE-APACHE', 'RenHDrum-NOTICE']
        self.assertEqual([name for _, name, _, _ in renhdrum.WINDOWS_FILES], ['renhdrum.dll', *licenses])
        self.assertEqual([name for _, name, _, _ in renhdrum.LINUX_FILES], ['librenhdrum.so', *licenses])
        header = ROOT / 'runtime/third_party/renhdrum/renhdrum.h'
        version = re.search(r'^#define RENHDRUM_VERSION (0x[0-9a-fA-F]+)$', header.read_text(encoding='utf-8'), re.MULTILINE)
        self.assertIsNotNone(version)
        major, minor, patch = map(int, renhdrum.TAG.removeprefix('v').split('.'))
        # The installer and vendored header must agree on the complete release.
        self.assertEqual(int(version[1], 16), major << 16 | minor << 8 | patch)
        self.assertEqual(renhdrum.WINDOWS_FILES[0][2:], (2088960, '4961f1d3d03e64c74fbb0905c4b96c677b0744475defee9678a7007993885bfc'))
        self.assertEqual(renhdrum.LINUX_X64_FILES[0][2:], (2067688, '1f0c099bd1eab0a6c5da78a65486fbaf2d2164c90256fd4879e571d2e352d391'))
        self.assertEqual(renhdrum.LINUX_ARM64_FILES[0][2:], (1942256, '78fb4e6afc331bb34c167445f1215692088b0eafb628809e84c189f482c7cb0c'))
        for _, name, size, sha in renhdrum.LICENSES:
            data = (header.parent / name.removeprefix('RenHDrum-')).read_bytes()
            self.assertEqual((len(data), hashlib.sha256(data).hexdigest()), (size, sha))
        for url, _, size, sha in renhdrum.WINDOWS_FILES + renhdrum.LINUX_FILES:
            self.assertTrue(url.startswith('https://'))
            self.assertIn(renhdrum.TAG, url)
            self.assertGreater(size, 0)
            self.assertEqual(len(sha), 64)
        self.pins.start()

    def test_library_for_this_host(self):
        self.pins.stop()
        try:
            if sys.platform.startswith('linux'):
                self.assertEqual(renhdrum.FILES[0][1], 'librenhdrum.so')
            elif sys.platform == 'win32':
                self.assertEqual(renhdrum.FILES[0][1], 'renhdrum.dll')
            else:
                self.skipTest('setup fetches RenHDrum on Windows and Linux only')
        finally:
            self.pins.start()


class RenhdrumPlanTest(unittest.TestCase):
    def test_disabled_plan(self):
        step = bananza.Renhdrum()
        for supported, choice in ((True, 'off'), (False, 'on')):
            for records in ({}, {step.id: {'key': 'old', 'files': True}}):
                for forced in ((), (step.id,)):
                    with self.subTest(supported=supported, choice=choice, records=records, forced=forced):
                        ctx = Context(SimpleNamespace(release='test'), None, None, None, None,
                                      state={'release': 'old', 'steps': records, 'renhdrum': choice})
                        ctx.steps = [step]
                        with mock.patch.object(bananza, 'renhdrum_platform', return_value=supported):
                            ctx.plan(forced=forced)
                        self.assertFalse(ctx.will_run(step.id))
                        self.assertEqual(ctx.reasons[step.id], 'disabled')

    def test_unticked_warns_about_old_library(self):
        with tempfile.TemporaryDirectory() as tmp:
            reporter = mock.Mock()
            ctx = SimpleNamespace(dest=Path(tmp), reporter=reporter)
            step = bananza.Renhdrum()
            with mock.patch.object(bananza, 'renhdrum_platform', return_value=True):
                step.on_skip(ctx, 'disabled')
                reporter.warning.assert_not_called()   # no library, nothing to warn about
                (Path(tmp) / renhdrum.FILES[0][1]).write_bytes(b'old version')
                step.on_skip(ctx, 'disabled')
            reporter.warning.assert_called_once_with('warn.dkb_renhdrum_old')

    def test_enabled_plan_without_record(self):
        step = bananza.Renhdrum()
        ctx = Context(SimpleNamespace(release='test'), None, None, None, None,
                      state={'release': 'old', 'steps': {}})
        ctx.steps = [step]
        with mock.patch.object(bananza, 'renhdrum_platform', return_value=True):
            ctx.plan()
        self.assertTrue(ctx.will_run(step.id))


if __name__ == '__main__':
    unittest.main()
