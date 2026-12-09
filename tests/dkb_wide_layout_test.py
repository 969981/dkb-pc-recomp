"""Synthetic layout/animation regression tests; no extracted game content."""
from pathlib import Path
import json
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from dkb_wide_layout import (BACKGROUNDS, BACKGROUNDS_458752, CAPTURES, HUD_ANCHORS, TITLE_EFFECT_PATHS, members,
                            patch_archive, patch_title_effect, zstd)


def archive(entries):
    names, nodes, payload = bytearray(), bytearray(), bytearray()
    for name, content in entries:
        offset = len(names) // 4
        names.extend(name.encode() + b'\0')
        names.extend(b'\0' * (-len(names) % 4))
        nodes.extend(struct.pack('<4I', 0, 0x1000000 | offset, len(payload), len(payload) + len(content)))
        payload.extend(content)
    start = 20 + 12 + len(nodes) + 8 + len(names)
    header = b'SARC' + struct.pack('<HHIII', 20, 0xfeff, start + len(payload), start, 0x100)
    raw = header + b'SFAT' + struct.pack('<HHI', 12, len(entries), 0x65) + nodes
    raw += b'SFNT' + struct.pack('<HH', 8, 0) + names + payload
    return zstd.compress(raw)


def layout_header(magic, sections):
    return magic + struct.pack('<HHIIHH', 0xfeff, 20, 0, 20 + sum(map(len, sections)), len(sections), 0) + b''.join(sections)


def pane(name, x):
    p = bytearray(84)
    p[:4] = b'pan1'
    struct.pack_into('<I', p, 4, len(p))
    p[12:12 + len(name)] = name.encode()
    struct.pack_into('<10f', p, 44, x, 472, 0, 0, 0, 0, 1, 1, 100, 100)
    return p


def animation(name):
    section = bytearray(24)
    section[:4] = b'pai1'
    struct.pack_into('<HII', section, 14, 1, 20, 24)
    entry = bytearray(36)
    entry[:len(name)] = name.encode()
    entry[28] = 1
    struct.pack_into('<I', entry, 32, 36)
    tag = bytearray(12)
    tag[:4], tag[4] = b'FLPA', 1
    struct.pack_into('<I', tag, 8, 12)
    curve = bytearray(12)
    curve[2] = 2  # Hermite X translation, two keys with nonzero tangents.
    struct.pack_into('<H', curve, 4, 2)
    struct.pack_into('<I', curve, 8, 12)
    section += entry + tag + curve + struct.pack('<6f', 0, -905, 2, 15, -885, -2)
    struct.pack_into('<I', section, 4, len(section))
    return layout_header(b'FLAN', [section])


def fixture(omit=None, wrong=False):
    panes = [pane('Unrelated', 123)]
    for name, (x, _) in HUD_ANCHORS['HudStatus'].items():
        if name != omit:
            panes.append(pane(name, x + (1 if wrong else 0)))
    return archive([('blyt/HudStatus.bflyt', layout_header(b'FLYT', panes)),
                    ('anim/Appear.bflan', animation('N_Hp_00')),
                    ('untouched.bin', b'opaque data stays identical')])


def unpack(raw):
    d = zstd.decompress(raw)
    return {name: d[lo:hi] for name, lo, hi in members(d)}


class LayoutTests(unittest.TestCase):
    def test_updated_dialog_accepts_only_the_version_specific_missing_pane(self):
        path = 'Layout/DialogConfirm.Nin_Ounce_NVN2.blarc.zs'
        raw = resource_files('dkb458752')[path]
        with self.assertRaisesRegex(ValueError, 'missing panes'):
            patch_archive(raw, 'DialogConfirm', 3440 / 2560)
        changed = unpack(patch_archive(raw, 'DialogConfirm', 3440 / 2560, version='dkb458752'))
        self.assertNotEqual(changed, unpack(raw))
        missing = archive([('blyt/DialogConfirm.bflyt', layout_header(b'FLYT', []))])
        with self.assertRaisesRegex(ValueError, 'missing panes'):
            patch_archive(missing, 'DialogConfirm', 3440 / 2560, version='dkb458752')

    def test_one_point_oh_is_not_asked_for_the_320_only_entries(self):
        # A 1.0.0 install has neither these layouts nor MapStage's window captures. Reading its RomFS must not ask for
        # them, or setup builds no ultrawide overlay at all for that game version.
        only_320 = set(BACKGROUNDS_458752) - set(BACKGROUNDS)
        self.assertEqual({'EventDialog', 'EventResult', 'Reward', 'RewardDialog', 'TalkVoid'}, only_320)
        for name in sorted(only_320):
            path = f'Layout/{name}.Nin_Ounce_NVN2.blarc.zs'
            self.assertNotIn(path, resource_files('dkb100'))
            self.assertIn(path, resource_files('dkb458752'))
        raw = resource_files('dkb100')['Layout/MapStage.Nin_Ounce_NVN2.blarc.zs']
        self.assertNotEqual(unpack(raw), unpack(patch_archive(raw, 'MapStage', 3440 / 2560)))
        with self.assertRaisesRegex(ValueError, 'missing panes'):
            patch_archive(raw, 'MapStage', 3440 / 2560, version='dkb458752')

    def test_tall_extends_flat_panes_down_and_art_in_both_axes(self):
        def bg(layout, name):
            p = pane(name, 0)
            struct.pack_into('<f', p, 48, 0)
            struct.pack_into('<2f', p, 76, 1920, 1080)
            return archive([(f'blyt/{layout}.bflyt', layout_header(b'FLYT', [p]))])
        factor = (16 / 9) / (1920 / 1200)
        for layout, name, size in (('Boot', 'P_Bs_00', (1920, 1080 * factor)),
                                   ('TransitionMiss', 'P_Bg_00', (1920 * factor, 1080 * factor))):
            out = unpack(patch_archive(bg(layout, name), layout, factor, tall=True))[f'blyt/{layout}.bflyt']
            got = struct.unpack_from('<2f', out, 20 + 76)
            self.assertAlmostEqual(got[0], size[0], places=2)
            self.assertAlmostEqual(got[1], size[1], places=2)

    def test_capture_widens_about_its_centre_and_fails_closed_on_another_size(self):
        def capture(w, h):
            p = pane('P_3d_00', -300)
            struct.pack_into('<2f', p, 76, w, h)
            bg = pane('P_BgCapture_00', 0)   # MenuSkill's full-frame backdrop, also patched
            struct.pack_into('<2f', bg, 44, 0, 0)
            struct.pack_into('<2f', bg, 76, 1920, 1080)
            return archive([('blyt/MenuSkill.bflyt', layout_header(b'FLYT', [p, bg]))])
        factor = (3840 / 1600) / (16 / 9)
        out = unpack(patch_archive(capture(1150, 1150), 'MenuSkill', factor))['blyt/MenuSkill.bflyt']
        self.assertEqual(struct.unpack_from('<f', out, 20 + 44)[0], -300)
        w, h = struct.unpack_from('<2f', out, 20 + 76)
        self.assertAlmostEqual(w, 1150 * factor, places=2)
        self.assertEqual(h, 1150)
        tall = unpack(patch_archive(capture(1150, 1150), 'MenuSkill', (16 / 9) / (1920 / 1200), tall=True))
        self.assertEqual(struct.unpack_from('<2f', tall['blyt/MenuSkill.bflyt'], 20 + 76), (1150, 1150))
        with self.assertRaisesRegex(ValueError, 'unexpected capture size'):
            patch_archive(capture(1000, 1150), 'MenuSkill', factor)

    def test_absolute_width_sets_the_pane_and_leaves_a_width_key_alone(self):
        # DemoEnemyName's captures are not at the display's aspect, so their pane width is written out (2230 for
        # 1920x1080) instead of scaled by factor, and a width key on that pane is not scaled on top of it.
        def layout():
            panes = []
            for name in BACKGROUNDS['DemoEnemyName']:
                p = pane(name, 0)
                struct.pack_into('<2f', p, 44, 0, 0)
                struct.pack_into('<2f', p, 76, 1920, 1080)
                panes.append(p)
            return archive([('blyt/DemoEnemyName.bflyt', layout_header(b'FLYT', panes))])
        factor = (3840 / 1600) / (16 / 9)
        out = unpack(patch_archive(layout(), 'DemoEnemyName', factor))['blyt/DemoEnemyName.bflyt']
        names = list(BACKGROUNDS['DemoEnemyName'])
        boss = 20 + names.index('P_Enemy_00') * 84 + 76      # pane() writes 84-byte records
        plate = 20 + names.index('P_Bg_00') * 84 + 76
        self.assertEqual(struct.unpack_from('<2f', out, boss), (2230, 1080))
        self.assertEqual(struct.unpack_from('<2f', out, plate), (1920 * factor, 1080 * factor))
        # 16:10 extends the boss panes down as it did before, rather than writing the wide layout's width
        tall_factor = (16 / 9) / (2560 / 1600)
        out = unpack(patch_archive(layout(), 'DemoEnemyName', tall_factor, tall=True))['blyt/DemoEnemyName.bflyt']
        self.assertEqual(struct.unpack_from('<2f', out, boss), struct.unpack('<2f', struct.pack('<2f', 1920, 1080 * tall_factor)))

    def test_edges_translate_without_scaling_or_changing_animation_tangents(self):
        original = unpack(fixture())
        moved = unpack(patch_archive(fixture(), 'HudStatus', 3440 / 1440 / (16 / 9), True))
        before, after = original['blyt/HudStatus.bflyt'], moved['blyt/HudStatus.bflyt']
        self.assertEqual(before[:104], after[:104])  # Header and unrelated pane.
        for at in range(104, len(before), 84):
            self.assertAlmostEqual(struct.unpack_from('<f', after, at + 44)[0],
                                   struct.unpack_from('<f', before, at + 44)[0] - 330)
            self.assertEqual(before[at:at + 44], after[at:at + 44])
            self.assertEqual(before[at + 48:at + 84], after[at + 48:at + 84])
        self.assertEqual(moved['untouched.bin'], original['untouched.bin'])
        self.assertEqual(moved['anim/Appear.bflan'][:-24], original['anim/Appear.bflan'][:-24])
        self.assertEqual(struct.unpack('<6f', moved['anim/Appear.bflan'][-24:]), (0, -1235, 2, 15, -1215, -2))

    def test_centered_and_identity_preserve_every_byte(self):
        original = unpack(fixture())
        self.assertEqual(unpack(patch_archive(fixture(), 'HudStatus', 2, False)), original)
        self.assertEqual(unpack(patch_archive(fixture(), 'HudStatus', 1, True)), original)

    def test_unknown_layout_revision_fails_closed(self):
        with self.assertRaisesRegex(ValueError, 'baseline'):
            patch_archive(fixture(wrong=True), 'HudStatus', 2, True)
        with self.assertRaisesRegex(ValueError, 'missing panes'):
            patch_archive(fixture(omit='N_Hp_00'), 'HudStatus', 2, True)

    def test_status_indicators_move_only_final_anchors(self):
        for name in ('Saving', 'Loading'):
            panes = [pane('N_Capture_00', 0), pane('P_IcnSdw_00', 0)]
            panes += [pane(n, x) for n, (x, _) in HUD_ANCHORS[name].items()]
            file = f'blyt/{name}.bflyt'
            raw = archive([(file, layout_header(b'FLYT', panes))])
            before = unpack(raw)[file]
            for factor in (3440 / 2560, 2):
                with self.subTest(layout=name, factor=factor):
                    self.assertEqual(unpack(patch_archive(raw, name, factor, False))[file], before)
                    after = unpack(patch_archive(raw, name, factor, True))[file]
                    expected = bytearray(before)
                    for i, (_, (x, side)) in enumerate(HUD_ANCHORS[name].items()):
                        struct.pack_into('<f', expected, 20 + (i + 2) * 84 + 44,
                                         x + side * 960 * (factor - 1))
                    self.assertEqual(after, expected)


def title_effect():
    # Minimal synthetic container with the same bounded emitter links. Include
    # an unrelated particle and a string-table name to catch overly broad edits.
    data = bytearray(b'YB\x05\x00' + b'BootMenuEnv\0' + bytes(241))
    start = len(data)
    data.extend(bytes(0x80))
    data[start:start + 4] = b'ESET'
    data[start + 0x30:start + 0x3c] = b'BootMenuEnv\0'
    struct.pack_into('<I', data, start + 8, 0x80)
    for i, name in enumerate((b'Wall', b'Debris', b'Atmos')):
        pos = len(data)
        data.extend(bytes(0x1000))
        data[pos:pos + 4] = b'EMTR'
        struct.pack_into('<5I', data, pos + 4, 0x1000, 0xffffffff,
                         0x1000 if i < 2 else 0xffffffff, 0xffffffff, 0x20)
        data[pos + 0x30:pos + 0x30 + len(name)] = name
        struct.pack_into('<3f', data, pos + 0x20 + 0xfa0, 16, 9, 1)
    struct.pack_into('<I', data, start + 4, len(data) - start)
    return data, start


class TitleEffectTests(unittest.TestCase):
    def test_only_wall_and_haze_scale_uniformly(self):
        original, start = title_effect()
        raw = zstd.compress(original)
        for factor in (1, 3440 / 2560, 2):
            changed = zstd.decompress(patch_title_effect(raw, factor))
            expected = original.copy()
            for i in (0, 2):
                struct.pack_into('<2f', expected, start + 0x80 + i * 0x1000 + 0x20 + 0xfa0,
                                 16 * factor, 9 * factor)
            self.assertEqual(changed, expected)

    def test_unknown_and_malformed_emitters_fail_closed(self):
        for fault in ('scale', 'bounds', 'sibling', 'missing'):
            data, start = title_effect()
            first = start + 0x80
            if fault == 'scale':
                struct.pack_into('<f', data, first + 0x20 + 0xfa0, 17)
            elif fault == 'bounds':
                struct.pack_into('<I', data, first + 0x14, 0xfffffff0)
            elif fault == 'sibling':
                struct.pack_into('<I', data, first + 0xc, 0)
            else:
                data[first + 0x2000 + 0x30] = ord('X')
            with self.subTest(fault=fault), self.assertRaises(ValueError):
                patch_title_effect(zstd.compress(data), 2)


def resource_files(version='dkb100'):
    """Complete synthetic RomFS inputs for the installer/generator integration test, shaped like the version asked for:
    1.0.0 does not ship the 3.2.0-only layouts, so it gets no such files."""
    backgrounds = {name: dict(panes) for name, panes in BACKGROUNDS.items()}
    if version == 'dkb458752':
        for name, panes in BACKGROUNDS_458752.items():
            backgrounds.setdefault(name, {}).update(panes)
    files = {}
    for name in dict.fromkeys((*backgrounds, *CAPTURES, *HUD_ANCHORS)):
        panes = []
        for key in dict.fromkeys((*backgrounds.get(name, {}), *CAPTURES.get(name, {}), *HUD_ANCHORS.get(name, {}))):
            if version == 'dkb458752' and name == 'DialogConfirm' and key == 'P_LightBgColor_01':
                continue
            p = pane(key, HUD_ANCHORS.get(name, {}).get(key, (0, 0))[0])
            if key in backgrounds.get(name, {}):
                struct.pack_into('<2f', p, 44, 0, 0)
                struct.pack_into('<2f', p, 76, 1920, 1080)
            if key in CAPTURES.get(name, {}):
                struct.pack_into('<2f', p, 76, *CAPTURES[name][key])
            panes.append(p)
        files[f'Layout/{name}.Nin_Ounce_NVN2.blarc.zs'] = archive([
            (f'blyt/{name}.bflyt', layout_header(b'FLYT', panes))])
    files[TITLE_EFFECT_PATHS[version]] = zstd.compress(title_effect()[0])
    return files


class GeneratorTests(unittest.TestCase):
    def command(self, romfs, out, *args):
        return subprocess.run([sys.executable, str(Path(__file__).resolve().parents[1] / 'tools/dkb_wide_layout.py'),
                               '--romfs', str(romfs), '--out', str(out), *map(str, args)],
                              capture_output=True, text=True)

    def test_installer_workspace_does_not_allow_unowned_or_outside_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary).resolve()
            marker = work / '.dkb-setup-owner.json'
            marker.write_text(json.dumps({'game': 'dkb100', 'temporary': str(work / 'other')}))
            staged = work / 'build' / 'overlays'
            result = self.command(work / 'romfs', staged, '--installer-workspace', work, '--presets', '3440x1440')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('invalid installer workspace owner', result.stderr)
            self.assertFalse(staged.exists())
            marker.write_text(json.dumps({'game': 'dkb100', 'temporary': str(work)}))
            outside = work / 'outside'
            result = self.command(work / 'romfs', outside, '--installer-workspace', work, '--presets', '3440x1440')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('dedicated directory under build/', result.stderr)
            self.assertFalse(outside.exists())

    def test_manual_single_aspect_and_recorded_resource_hash_validation(self):
        root = Path(__file__).resolve().parents[1]
        build = root / 'build'
        build.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=build) as temporary:
            work = Path(temporary)
            loose, packed = work / 'loose', work / 'packed'
            for name, raw in resource_files().items():
                path = loose / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(raw)
            result = subprocess.run([sys.executable, str(root / 'tools/dkb_pack_romfs.py'), '--dir', str(loose),
                                     '--out', str(packed)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = self.command(packed, work / 'centered', '--aspect', '3440x1440')
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertTrue((work / 'centered' / 'manifest.tsv').is_file())
            index = json.loads((packed / 'index.json').read_text())
            index['files'][0]['sha256'] = '0' * 64
            (packed / 'index.json').write_text(json.dumps(index))
            result = self.command(packed, work / 'bad', '--aspect', '3440x1440')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('checksum mismatch', result.stderr)
            self.assertFalse((work / 'bad').exists())


if __name__ == '__main__':
    unittest.main()
