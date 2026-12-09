"""Generate Bananza 1.0.0/3.2.0 ultrawide background and HUD overlays from the user's RomFS.

The camera patches retain a centered UI. These named background panes extend to
the wider edges without stretching text, controls, logos, or guide movie panes.
The optional edge HUD moves named corner containers and their animation keys.
Output contains game data and stays under build/, or an installer's owned build staging directory.
"""
import argparse
import hashlib
import json
import math
from pathlib import Path
import struct

try:
    from compression import zstd
except ImportError:  # Python 3.12/3.13 development environments.
    import zstandard as zstd
import romfs_index
from ultrawide_layout import anim_keys

# Stretch captures of the already-wide framebuffer horizontally. Flat colour
# and fade panes also extend horizontally. Decorative background art covers the
# frame with a uniform enlargement, preserving its proportions and cropping y.
BACKGROUNDS = {
    'Boot': {'P_Bs_00': 'wide'},
    # The skill point heading (every fifth banana): a cracked plate with the captured characters composited over it.
    # The plate is textured art, so it covers; P_3d_00/01/02 and P_3dSdw_00 are 1920x1080 pic1 panes with
    # DynamicCaptureOn, i.e. a live 3D pass whose aspect is the display's, so they go wide like the Capture* panes and
    # the 2.4:1 pass lands one to one instead of being squashed by 1/1.35 onto a 16:9 quad.
    'HeadingPwUp': {'P_Crack_00': 'cover',
                    'P_3d_00': 'wide', 'P_3d_01': 'wide', 'P_3d_02': 'wide', 'P_3dSdw_00': 'wide'},
    # The Bananza style heading ("Ostrich Bananza!" and the other four forms), same structure as HeadingPwUp: the live
    # capture goes wide, the magenta plate it is composited over covers. The per-form crack art, the two side
    # radiation strips and the two 480-wide blur bands are authored pieces at their own offsets, not full-frame plates.
    'HeadingGetStyle': {'P_Bg_00': 'cover',
                        'P_3d_00': 'wide', 'P_3d_01': 'wide', 'P_3d_02': 'wide', 'P_3dSdw_00': 'wide'},
    # The boss intro name card (every boss shares this layout). The backdrop plates are authored 2880x1620 = 16:9 art,
    # so cover. The Eft plates and the crack in/out art are left alone.
    #
    # The boss and its shadow do not go through the game camera the camera patches widen: they are a portrait pass whose
    # projection is not touched, so their content keeps its authored ratio and the display factor does not describe
    # them. A wide quad (2592x1080) stretched them visibly fatter at 3840x1600 (#689), and leaving the authored
    # 1920x1080 squeezed them by about 4% -- both visible on DK's face and the barrel's round holes.
    #
    # 2230 is the width that matches the 16:9 render at 3840x1600 pixel for pixel, found by bisection against it: 1422
    # too narrow, 1920 narrow, 2100 narrow, 2280 close, 2240 closer, 2230 exact. 2230/1920 = 1.1615, so the capture's
    # content is about 1.53:1 rather than 16:9 or the display's 2.4:1. The value is per layout and does not follow
    # factor, which is why it is written out.
    #
    # The picture panes draw the boss; the shadow comes from the top-level capture nodes, and widening only the picture
    # panes left it compressed. Widening the boss's own nodes (N_Capture_00, N_Capture_01) scaled it a second time, so
    # only the shadow's nodes are listed.
    'DemoEnemyName': {'P_Bg_00': 'cover', 'P_BgGorongo_00': 'cover', 'P_BgKingKRool_00': 'cover',
                      'P_Enemy_00': 'w=2230', 'P_Enemy_01': 'w=2230', 'P_Enemy_02': 'w=2230',
                      'P_CaptureSdw_00': 'w=2230', 'P_CaptureEnemy_00': 'w=2230',
                      'P_CaptureGorongoSdw_00': 'w=2230', 'P_CaptureGorongo_00': 'w=2230',
                      'N_CaptureSdw_00': 'w=2230', 'N_CaptureGorongoSdw_00': 'w=2230'},
    'MenuContinue': {'P_BlackBg_00': 'wide', 'P_Bg_00': 'cover'},
    'MenuMain': {'P_CaptureBg_00': 'wide', 'P_PauseBgCrack_00': 'cover'},
    'MenuModeSelectFirst': {'P_BlackBg_00': 'wide'},
    'MenuHelp': {'P_Bg_00': 'cover', 'P_BgColor_00': 'wide'},
    'MenuSetting': {'P_Bg_00': 'cover', 'P_BgColor_00': 'wide'},
    'MenuSettingOperation': {'P_Bg_00': 'cover', 'P_BgColor_00': 'wide'},
    'MenuSave': {'P_PauseBg_00': 'cover', 'P_PauseBgColor_00': 'wide'},
    'MenuSkill': {'P_BgCapture_00': 'wide'},
    'MenuAmiibo': {'P_Bg_00': 'cover', 'P_BgColor_00': 'wide'},
    'MusicList': {'P_BgCapture_00': 'wide'},
    'MapStage': {'P_CaptureBg_00': 'wide', 'P_CircleBg_00': 'cover'},
    'MapElevator': {'P_BgBlack_00': 'wide', 'P_Bg_00': 'cover',
                    'P_SkyBg_00': 'cover', 'P_SkyBg_01': 'cover', 'P_Wipe_00': 'cover'},
    'Shop': {'P_Blur_00': 'wide', 'P_Blur_01': 'wide', 'P_Bg_00': 'cover'},
    'Wardrobe': {'P_BlackBlur_00': 'wide', 'P_GoldBlur_00': 'wide'},
    # Full-frame plates that no entry reached, so they kept their 1920x1080 quad and were squashed by hud_x on a wider
    # display. Only layouts whose every full-frame plate is one of the two kinds already handled above are listed: a
    # flat fill (*BgColor*, Gradation, Fade) has nothing to distort, and the blurred or real-time frame of the scene
    # (BgCapture, Capture, WindowCapture, BlackBlur) is already the display's aspect, so wide reaches the edges
    # undistorted for both. A layout that mixes one of these with textured art (P_Bg_00, P_Bg_01, P_Img_*,
    # P_CircleBg_00, P_VoidBg_00) is deliberately absent: that art needs cover, which crops 140 px off the top and
    # bottom on 2.4:1, and those plates have not been looked at yet.
    'CollectionList': {'P_BgCapture_00': 'wide'},
    'SculptureMouse': {'P_LightBgColor_00': 'wide'},
    'DemoTowerInsert': {'P_Gradation_00': 'wide', 'P_BlackBlur_00': 'wide'},
    'Snapshot': {'P_CrackCapture_00': 'wide', 'P_Crack_00': 'cover',
                 'P_CaptureBlur_00': 'wide', 'P_BlackBlur_00': 'wide', 'P_BlackBlur_01': 'wide'},
    'DialogConfirm': {'P_Bg_00': 'cover', 'P_DarkBgColor_00': 'wide',
                      'P_LightBgColor_00': 'wide', 'P_LightBgColor_01': 'wide'},
    'DialogInformation': {'P_BgTop_00': 'cover', 'P_BgBottom_00': 'cover'},
    'TitleLogo': {'P_Fade_00': 'wide'},
    'TransitionFadeBlack': {'P_Fade_00': 'wide'},
    'TransitionFadeWhite': {'P_Fade_00': 'wide'},
    'TransitionMap': {'P_CaptureBg_00': 'wide'},
    'TransitionTitleLogo': {'P_Bg_00': 'wide'},
    'TransitionMiss': {'P_Bg_00': 'cover'},
    'TransitionTimeUp': {'P_Bg_00': 'cover'},
    'TransitionSkip': {'P_CrackIn_00': 'cover', 'P_CrackOut_00': 'cover'},
}

# Entries that only 3.2.0 has: merged over BACKGROUNDS when the RomFS being read is 3.2.0, so a 1.0.0 install neither
# reads a layout it does not ship nor looks for a pane that is not in the one it does. The criterion for each mode is
# the one above.
BACKGROUNDS_458752 = {
    # These five are 3.2.0 layouts; 1.0.0 has no such files.
    'EventDialog': {'P_BgCapture_00': 'wide', 'P_DarkBgColor_00': 'wide'},
    'EventResult': {'P_BgCapture_00': 'wide'},
    'Reward': {'P_BgCapture_00': 'wide'},
    'RewardDialog': {'P_BgCapture_00': 'wide', 'P_DarkBgColor_00': 'wide'},
    'TalkVoid': {'P_Capture_00': 'wide', 'P_BgColor_00': 'wide'},
    # 1.0.0's MapStage has neither window capture; they came with 3.2.0's map.
    'MapStage': {'P_WindowCapture_00': 'wide', 'P_WindowCaptureOut_00': 'wide'},
}

# Live 3D captures in a pane smaller than the frame, with their authored size. The capture pass is drawn through the
# game camera, whose aspect is now the display's, so on a wider display its content is already wide; the pane keeps the
# UV window it was authored with, so mapped onto the authored quad the characters were squeezed by 1/factor (#658: DK
# and Pauline in the skills menu's status tab and the wardrobe, which shows the same capture). Widening the quad by the
# factor about its own centre gives them their proportions back; the pane's position is kept.
CAPTURES = {
    'MenuSkill': {'P_3d_00': (1150, 1150)},
}

# Authored x and the edge (-1 left, +1 right). Move containers once, not their
# children; world-space markers, aiming, centered messages and menus are untouched.
HUD_ANCHORS = {
    'HudMain': {
        'N_Hint_00': (0, -1), 'N_Piece': (-890, -1),
        'N_Gold_00': (925, 1), 'N_Chip_00': (925, 1), 'N_Item_00': (925, 1),
        'N_Reward_00': (760, 1), 'N_ReturnBalloon_00': (-870, -1),
        'N_BottleLife_00': (-785, -1), 'N_BottleAdrenaline_00': (-692, -1),
        'N_BottleAdrenaline_01': (-692, -1), 'P_ExplanationPopUp_00': (893, 1),
    },
    # The Bananergy ring (N_Adrenaline_00), its Bananza badges (N_Style_00), their key guide and the ring's timer gauge
    # (HudAdrenalineTimer N_Gauge_00) stay in the centred 16:9 area. The badges sit in a scissor pane (S_Scissor_00), and
    # the game turns that pane into a pixel rectangle for a canvas filling the whole width and clamps it to the target
    # before the draw is recorded; moved to the edge, the rectangle lies wholly left of x 0 and the game drops the badges,
    # so the ring would be empty (#659). vk_exec.c dkb_wide_ui_scissor narrows only rectangles that reach the GPU.
    'HudStatus': {'N_Hp_00': (-905, -1)},
    'HudActionGuide': {'L_Movie_00': (680, 1)},
    'HudDepth': {'N_All': (61, 1)},
    'HudRace': {'N_Tutorial_00': (890, 1)},
    'HudAdrenalineTimer': {'N_BottleAdrenaline_00': (-692, -1)},
    # Saving draws its shadow into a local capture before compositing it beside
    # the banana. Move only the final icon/shadow; keep the capture at its origin.
    'Saving': {'P_IcnSdw_01': (-910, -1), 'P_Icn_00': (-910, -1)},
    'Loading': {'T_Text_00': (813, 1), 'N_Down_00': (810, 1),
                'N_EvUp_00': (810, 1), 'N_EvDown_00': (810, 1),
                'N_Common_00': (810, 1), 'N_Common_01': (810, 1), 'N_Common_02': (810, 1)},
}

TITLE_EFFECT_PATH = 'Effect/static.Nin_Ounce_NVN2.esetb.byml.zs'
TITLE_EFFECT_PATHS = {'dkb100': TITLE_EFFECT_PATH,
                      'dkb458752': 'Effect/static.Product.200.Nin_Ounce_NVN2.esetb.byml.zs'}


def patch_title_effect(raw, factor):
    """Cover the title with its existing wall and atmosphere, preserving proportions.

    Bananza 1.0.0's BootMenuEnv has two camera-facing 16 by 9 particles.
    Enlarge both axes together so neither the wall nor the haze ends inside a
    wide viewport. The logo, debris, timing, materials and textures are untouched.
    This uses the Ounce EMTR layout verified against the local 1.0.0 resources;
    older NintendoWare particle layouts have different field offsets.
    """
    if not math.isfinite(factor) or factor < 1:
        raise ValueError('title background factor must be finite and at least one')
    data = bytearray(zstd.decompress(raw))
    if data[:4] != b'YB\x05\x00':
        raise ValueError('title effects: expected little-endian BYML version 5')
    # The name also occurs in BYML's string table. Accept only the ESET header
    # occurrence, then follow bounded child/sibling offsets inside that set.
    sets = []
    pos = 0
    while (pos := data.find(b'BootMenuEnv\0', pos)) >= 0:
        start = pos - 0x30
        if start >= 0 and data[start:start + 4] == b'ESET':
            sets.append(start)
        pos += 1
    if len(sets) != 1:
        raise ValueError('title effects: expected one BootMenuEnv emitter set')
    start = sets[0]
    size, child = struct.unpack_from('<2I', data, start + 4)
    end = start + size
    if not 0x40 <= child < size or end > len(data):
        raise ValueError('title effects: invalid emitter set bounds')
    pos = start + child
    found = set()
    while True:
        if pos + 0x18 > end or data[pos:pos + 4] != b'EMTR':
            raise ValueError('title effects: invalid emitter header')
        size, _, sibling, _, offset = struct.unpack_from('<5I', data, pos + 4)
        body = pos + offset
        if size < 0x18 or pos + size > end or offset < 0x18 or body + 0xfac > pos + size:
            raise ValueError('title effects: invalid emitter bounds')
        name = bytes(data[body + 0x10:body + 0x50]).split(b'\0', 1)[0]
        if name in (b'Wall', b'Atmos'):
            if name in found or struct.unpack_from('<3f', data, body + 0xfa0) != (16, 9, 1):
                raise ValueError('title effects: unexpected background scale')
            found.add(name)
            struct.pack_into('<2f', data, body + 0xfa0, 16 * factor, 9 * factor)
        if sibling == 0xffffffff:
            break
        if sibling < size or pos + sibling >= end:
            raise ValueError('title effects: invalid emitter sibling')
        pos += sibling
    if found != {b'Wall', b'Atmos'}:
        raise ValueError('title effects: missing wall or atmosphere')
    return zstd.compress(data, level=9)


def members(data):
    if data[:4] != b'SARC' or data[6:8] != b'\xff\xfe':
        raise ValueError('expected a little-endian SARC')
    header, size, start = struct.unpack_from('<HxxII', data, 4)
    if size != len(data) or data[header:header + 4] != b'SFAT':
        raise ValueError('invalid SARC header')
    count = struct.unpack_from('<H', data, header + 6)[0]
    names = header + 12 + count * 16
    if data[names:names + 4] != b'SFNT':
        raise ValueError('missing SARC names')
    names += 8
    for i in range(count):
        _, attr, lo, hi = struct.unpack_from('<4I', data, header + 12 + i * 16)
        name = data[names + (attr & 0xffffff) * 4:].split(b'\0', 1)[0].decode()
        if not 0 <= lo <= hi <= len(data) - start:
            raise ValueError('SARC member outside archive')
        yield name, start + lo, start + hi


def patch_archive(raw, layout, factor, hud_edges=False, version='dkb100', tall=False):
    """Extend the background panes by factor: across on a wider display; down on a taller one (tall), where the UI
    keeps a centred 16:9 area (Vert+) and the panes fill the bands above and below it."""
    data = bytearray(zstd.decompress(raw))
    entries = list(members(data))
    backgrounds = BACKGROUNDS.get(layout, {})
    # Merge in the layouts and panes only 3.2.0 has, before the expected set is built from it.
    if version == 'dkb458752':
        backgrounds = {**backgrounds, **BACKGROUNDS_458752.get(layout, {})}
    # 3.2.0's DialogConfirm removed this duplicate light background. Keep the other panes and their geometry
    # mandatory; accepting a missing pane globally would hide an unsupported 1.0.0 resource revision.
    if version == 'dkb458752' and layout == 'DialogConfirm':
        backgrounds = {name: mode for name, mode in backgrounds.items() if name != 'P_LightBgColor_01'}
    anchors = HUD_ANCHORS.get(layout, {}) if hud_edges else {}
    captures = CAPTURES.get(layout, {}) if not tall else {}
    dx = 960 * (factor - 1)
    found = set()
    for name, lo, hi in entries:
        if name != f'blyt/{layout}.bflyt':
            continue
        if data[lo:lo + 4] != b'FLYT':
            raise ValueError(f'{layout}: not BFLYT')
        pos = lo + struct.unpack_from('<H', data, lo + 6)[0]
        while pos + 8 <= hi:
            tag = data[pos:pos + 4]
            size = struct.unpack_from('<I', data, pos + 4)[0]
            if size < 8 or pos + size > hi:
                raise ValueError(f'{layout}: invalid BFLYT section')
            if tag in (b'pan1', b'pic1', b'txt1', b'prt1', b'wnd1', b'bnd1'):
                pane = data[pos + 12:pos + 36].split(b'\0', 1)[0].decode()
                if pane in anchors:
                    base, side = anchors[pane]
                    x = struct.unpack_from('<f', data, pos + 44)[0]
                    if x != base or pane in found:
                        raise ValueError(f'{layout}/{pane}: unexpected HUD baseline {x}')
                    found.add(pane)
                    struct.pack_into('<f', data, pos + 44, x + side * dx)
                if pane in captures:
                    w, h = struct.unpack_from('<2f', data, pos + 76)
                    if (w, h) != captures[pane] or pane in found:
                        raise ValueError(f'{layout}/{pane}: unexpected capture size {w}x{h}')
                    found.add(pane)
                    struct.pack_into('<f', data, pos + 76, w * factor)
                if pane in backgrounds:
                    x, y = struct.unpack_from('<2f', data, pos + 44)
                    w, h = struct.unpack_from('<2f', data, pos + 76)
                    # The full frame size is what matters; small authored offsets are normal (a shadow capture sits
                    # at 24, -52), so the origin is bounded rather than pinned. This still catches a layout revision
                    # that reshapes or rescales the pane.
                    if (w, h) != (1920, 1080) or not (-200 <= x <= 200 and -200 <= y <= 200) or pane in found:
                        raise ValueError(f'{layout}/{pane}: unexpected baseline geometry')
                    found.add(pane)
                    mode = backgrounds[pane]
                    if isinstance(mode, str) and mode.startswith('w=') and not tall:
                        # A capture whose content is not at the display's aspect (DemoEnemyName): the authored width that
                        # matches its content, written out because it is not factor times the frame. It was measured
                        # in the wide layout's units (1080 = the screen's height); a taller display keeps the wide
                        # treatment it had before (the height extended by factor).
                        struct.pack_into('<f', data, pos + 76, float(mode[2:]))
                    else:
                        if mode == 'cover' or not tall:
                            struct.pack_into('<f', data, pos + 76, w * factor)
                        if mode == 'cover' or tall:
                            struct.pack_into('<f', data, pos + 80, h * factor)
            pos += size
    expected = set(backgrounds) | set(anchors) | set(captures)
    if found != expected:
        raise ValueError(f'{layout}: missing panes {expected - found}')
    for name, lo, hi in entries:
        if not name.endswith('.bflan'):
            continue
        for pane, (_, side) in anchors.items():
            for keys in anim_keys(data, lo, pane, b'FLPA', 0):
                for key in keys:
                    value = struct.unpack_from('<f', data, key + 4)[0]
                    struct.pack_into('<f', data, key + 4, value + side * dx)
        for pane in captures:
            for keys in anim_keys(data, lo, pane, b'FLPA', 8):
                for key in keys:
                    value, slope = struct.unpack_from('<2f', data, key + 4)
                    struct.pack_into('<2f', data, key + 4, value * factor, slope * factor)
        for pane, mode in backgrounds.items():
            if isinstance(mode, str) and mode.startswith('w=') and not tall:
                continue   # an absolute width already covers the keys; scaling them by factor would double it
            for target in ((8, 9) if mode == 'cover' else (9,) if tall else (8,)):
                for keys in anim_keys(data, lo, pane, b'FLPA', target):
                    for key in keys:
                        value, slope = struct.unpack_from('<2f', data, key + 4)
                        struct.pack_into('<2f', data, key + 4, value * factor, slope * factor)
    return zstd.compress(data, level=9)


def generate(romfs, out, w, h, hud, version='dkb100'):
    index = json.loads((romfs / 'index.json').read_text(encoding='utf-8'))
    if index.get('status') != 'pass':
        raise ValueError('RomFS index has not passed extraction verification')
    files = {e['path']: e for e in index['files']}
    outputs = []
    with romfs_index.open_image(romfs, index) as source:
        def read(path):
            entry = files[path]
            if entry['offset'] < 0 or entry['size'] < 0 or entry['offset'] + entry['size'] > index['romfs_size']:
                raise ValueError(f'{path}: packed resource outside image')
            source.seek(entry['offset'])
            raw = source.read(entry['size'])
            # Loose-folder packs record the whole image hash; some extractors also supply individual hashes.
            if (len(raw) != entry['size'] or
                    ('sha256' in entry and hashlib.sha256(raw).hexdigest() != entry['sha256'])):
                raise ValueError(f'{path}: packed resource checksum mismatch')
            return raw

        tall = w * 9 < h * 16
        factor = (16 / 9) / (w / h) if tall else (w / h) / (16 / 9)
        # 1.0.0 does not ship the 3.2.0-only layouts, so it is not asked to read them.
        extra = BACKGROUNDS_458752 if version == 'dkb458752' else {}
        layouts = dict.fromkeys((*BACKGROUNDS, *extra, *CAPTURES, *(HUD_ANCHORS if hud == 'edges' else ())))
        for layout in layouts:
            path = f'Layout/{layout}.Nin_Ounce_NVN2.blarc.zs'
            raw = read(path)
            patched = patch_archive(raw, layout, factor, hud == 'edges', version, tall)
            outputs.append((path, raw, patched))
        # In 3.2.0 BootMenuEnv lives in the Product.200 effect archive, not the general static archive.
        title_path = TITLE_EFFECT_PATHS[version]
        raw = read(title_path)
        outputs.append((title_path, raw, patch_title_effect(raw, factor)))
    # Validate every requested pane before publishing any replacement files.
    lines = ['# path\tsize\tsha256\toriginal_sha256 (tools/dkb_wide_layout.py)']
    for path, raw, patched in outputs:
        dest = out / path
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(patched)
        lines.append('\t'.join((path, str(len(patched)), hashlib.sha256(patched).hexdigest(),
                                hashlib.sha256(raw).hexdigest())))
    manifest = out / 'manifest.tsv'
    temporary = out / 'manifest.tsv.tmp'
    temporary.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    temporary.replace(manifest)
    print(f'Validated {len(outputs)} UI/background resources for {w}x{h}, HUD {hud}: {out}')


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--romfs', type=Path, required=True)
    ap.add_argument('--version', choices=tuple(TITLE_EFFECT_PATHS), default='dkb100')
    ap.add_argument('--out', type=Path, required=True)
    sizes = ap.add_mutually_exclusive_group(required=True)
    sizes.add_argument('--aspect', help='e.g. 3440x1440')
    sizes.add_argument('--presets', nargs='+', help='prepare both HUD variants in named subfolders for these sizes')
    ap.add_argument('--hud', choices=('centered', 'edges'), default='centered')
    ap.add_argument('--installer-workspace', type=Path, help='owned installer workspace containing build staging')
    args = ap.parse_args()
    build = (Path(__file__).resolve().parents[1] / 'build').resolve()
    if args.installer_workspace:
        workspace = args.installer_workspace.resolve()
        owner = json.loads((workspace / '.dkb-setup-owner.json').read_text(encoding='utf-8'))
        if (Path(owner['temporary']).resolve() != workspace or
                owner['game'] not in ('dkb100', 'dkb458752')):
            ap.error('invalid installer workspace owner')
        build = workspace / 'build'
    out = args.out.resolve()
    if not out.is_relative_to(build) or out == build:
        ap.error('game-derived overlays must be in a dedicated directory under build/')
    parsed = []
    for size in args.presets or [args.aspect]:
        try:
            w, h = map(int, size.split('x'))
        except ValueError:
            ap.error('aspect must be WxH')
        # Wider than 16:9, or from 16:10 to 16:9 (the shapes runtime/dkb_wide.c accepts with Vert+).
        if not (640 <= w <= 7680 and 360 <= h <= 4320 and w % 2 == h % 2 == 0 and w * 9 != h * 16 and
                w * 10 >= h * 16):
            ap.error('aspect must be an even output resolution wider than 16:9 or from 16:10 to 16:9')
        parsed.append((w, h))
    for w, h in parsed:
        # The edge HUD moves corner containers sideways: a taller display has no extra width for it.
        tall = w * 9 < h * 16
        if tall and args.hud == 'edges' and not args.presets:
            ap.error('the edge HUD needs a display wider than 16:9')
        for hud in (('centered',) if tall else ('centered', 'edges')) if args.presets else (args.hud,):
            folder = f'romfs-patches-{w}x{h}' + ('-hud-edges' if hud == 'edges' else '')
            generate(args.romfs, out / folder if args.presets else out, w, h, hud, args.version)


if __name__ == '__main__':
    main()
