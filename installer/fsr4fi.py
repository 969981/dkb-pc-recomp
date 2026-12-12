"""The pack of AMD FSR 4 frame generation (frame_gen_by = fsr4, runtime/vk_fsr4fi.c), made on the player's machine from
AMD's frame generation DLL file (installer/fsr4.py FG_FILE) and this repository's description of exactly that file
(tools/fsr4fi/desc/, written by tools/fsr4fi/describe.py) by tools/fsr4fi/static.py. Nothing of AMD's is in this
project: setup's step dkb_fsr4fi (installer/bananza.py Fsr4fi) fetches the file from AMD's repository after the user
accepts AMD's license, into setup's work folder, since nothing loads it.

The pack is the folder fsr4fi-pack beside the game, which the game reads when the fsr4fi_pack setting is empty. Setup
makes it only where it made the pack before or where there is none: a folder it did not make (a pack made by hand from
a recording, tools/fsr4fi/mkpack.py) is never touched (owner()). Who made the pack, and from what, is kept in the
step's record in dkb-install.json (KEPT), or, in a game folder setup did not install, in the pack itself (MARK,
setup-made.json), which a later setup into that folder goes by (record_for()).

A player who did not tick the box may put the DLL file in the fsr_dir folder or beside the game, as with the
upscaler's library (docs/dkb-dlss.md). Before each play the launcher calls before_play() after the shader warm-up, and
`--fsr4fi-pack` on the setup's command line runs the same: state() says what the folder holds, prepare() makes the pack
when the file is the pinned one and the pack is missing or not the one its description gives. `--fsr4fi-pack` also
works in a folder setup did not install (the game built another way, tools/build_game.py), when it holds the game
(dkb). No license window: the player obtained the file. The game itself only names the file in its log
(runtime/fsr4fi_plan.h fsr4fi_dll_hint).
"""
import contextlib
import hashlib
import importlib.util
import json
import os
import shutil
import stat
import sys
from pathlib import Path

from . import fsr4
from . import guilogic
from . import ini
from . import state as statefile

PACK = 'fsr4fi-pack'
CACHE = 'pipelines.cache'   # the game's pipeline cache in the pack folder (runtime/vk_fsr4fi.c, CACHE_NAME)
WORK = 'fsr4fi'             # the folder of the DLL file under setup's work folder
STATE = 'dkb-install.json'  # installer/bananza.py STATE
STEP = 'dkb_fsr4fi'         # the setup step whose record holds the fields below
# The fields of the step's record that say who made the pack and from what. The setup step keeps them when it does
# not make the pack itself: files ({name: size}, the pack setup made), made (made()'s value then), dll_cache (the
# hash of the DLL file found beside the game or in fsr_dir, by path, size and modification time).
KEPT = ('files', 'made', 'dll_cache')
# The same fields in the pack folder, for a pack prepare() made in a game folder setup did not install (no
# dkb-install.json to keep them in): the mark that the folder is setup's (owner()).
MARK = 'setup-made.json'
TOOLS = Path(__file__).resolve().parents[1] / 'tools'   # installer/ and tools/ sit side by side, in a release too


def platform():
    """Where the pack is made, by setup and before play: Linux, the only system it has been made and run on."""
    return sys.platform.startswith('linux')

_static = {}


def static(tools):
    """tools/fsr4fi/static.py of the tools folder (the layout's tools/), loaded once under a name of its own."""
    path = (Path(tools) / 'fsr4fi' / 'static.py').resolve()
    if path not in _static:
        spec = importlib.util.spec_from_file_location('dkb_fsr4fi_static', path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        _static[path] = module
    return _static[path]


def description_path(tools):
    """The description of fsr4.FG_FILE: tools/fsr4fi/desc/fg-<first 12 hex digits of its SHA-256>.json, the name
    tools/fsr4fi/static.py description_path gives."""
    return Path(tools) / 'fsr4fi' / 'desc' / f'fg-{fsr4.FG_FILE[3][:12]}.json'


def load_description(tools):
    """The description as a dict, or None when it is missing, unreadable or not one (no pack list)."""
    try:
        desc = json.loads(description_path(tools).read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return None
    return desc if isinstance(desc, dict) and isinstance(desc.get('pack'), dict) else None


def description_digest(tools):
    """SHA-256 of the description file, or 'none': part of the step's key, so a new description makes the pack again."""
    try:
        return hashlib.sha256(description_path(tools).read_bytes()).hexdigest()
    except OSError:
        return 'none'


def owner(pack, record):
    """Who made the folder pack: 'none' (no folder), 'setup' or 'hand'. record: the step's record in dkb-install.json,
    or the mark's fields when that has no files (record_for()).

    It is setup's when the record lists the files setup made there ('files') and the folder holds no other name but
    the game's pipeline cache, the mark and the part file a write of the mark was stopped in (write_mark; without a
    record listing files that name alone makes nothing setup's). Assumption: a folder holding only names setup wrote
    is the pack setup made, changed or not, and is made again; nobody makes a pack by hand with exactly those names
    and a mark listing them. A folder with any other file (plan.txt of a pack made from a recording), a link, or a
    folder setup never recorded is someone else's and is left alone."""
    if not os.path.lexists(pack):
        return 'none'
    files = (record or {}).get('files')
    if not isinstance(files, dict) or Path(pack).is_symlink() or not Path(pack).is_dir():
        return 'hand'
    try:
        names = {p.name for p in Path(pack).iterdir()}
    except OSError:
        return 'hand'
    return 'setup' if names <= set(files) | {CACHE, MARK, MARK + '.part'} else 'hand'


def matches(tools, pack, desc):
    """True when every file the description lists is in the folder pack with the description's SHA-256 (the generator
    word of a SPIR-V module zeroed, tools/fsr4fi/describe.py pack_hash). Reads every file."""
    pack_hash = static(tools).describe.pack_hash
    try:
        return all(pack_hash(name, (Path(pack) / name).read_bytes()) == sha for name, sha in desc['pack'].items())
    except OSError:
        return False


def made(tools):
    """What a pack is made from: the pinned DLL file and the description, by its SHA-256. A pack setup made with another
    is not current."""
    return {'dll': fsr4.FG_FILE[3], 'description': description_digest(tools)}


def place_license(work, dest):
    """Copies AMD's license (fsr4.LICENSE), fetched into work, beside the game: its MIT part asks that the notice go
    with copies, and the pack holds parts of the DLL file. Raises fsr4.FetchError."""
    name = fsr4.LICENSE[1]
    part = Path(dest) / (name + '.part')
    try:
        shutil.copyfile(Path(work) / name, part)
        os.replace(part, Path(dest) / name)
    except OSError as e:
        part.unlink(missing_ok=True)
        raise fsr4.FetchError(name, str(e)) from e


# ---- the DLL file put in by the player (Task 4b)

def file_sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        while block := f.read(1 << 20):
            h.update(block)
    return h.hexdigest()


def fsr_dir(dest, environ=None):
    """The fsr_dir setting as the game reads it (runtime/vk_fsr4.c library_dir): DKB_FSR_DIR from the environment, else
    dkb.ini's fsr_dir. A relative folder is the game folder's, where the launcher starts the game. None when unset."""
    value = (os.environ if environ is None else environ).get('DKB_FSR_DIR')
    if not value:
        try:
            value = ini.get_value((Path(dest) / 'dkb.ini').read_text(encoding='utf-8', errors='replace'), 'fsr_dir')
        except OSError:
            value = None
    if not value:
        return None
    return Path(dest) / value if not Path(value).is_absolute() else Path(value)


def read_install(dest):
    """(the install's state, this step's record) of dest/dkb-install.json; (None, {}) when there is none or it cannot be
    read."""
    try:
        state = statefile.load(Path(dest), STATE)
    except (statefile.StateError, OSError, ValueError):
        return None, {}
    if not isinstance(state, dict) or not isinstance(state.get('steps'), dict):
        return None, {}
    record = state['steps'].get(STEP)
    return state, record if isinstance(record, dict) else {}


def read_mark(dest):
    """The mark dest/fsr4fi-pack/setup-made.json as a dict with a files dict, else {}: missing, unreadable, not JSON,
    not a dict, no files dict, or a link (the mark or the pack folder), which is never read through, as owner() never
    takes a link for setup's."""
    pack = Path(dest) / PACK
    try:
        if pack.is_symlink() or (pack / MARK).is_symlink():
            return {}
        mark = json.loads((pack / MARK).read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return {}
    return mark if isinstance(mark, dict) and isinstance(mark.get('files'), dict) else {}


def record_for(dest, record):
    """The step's record to go by for the pack in dest: record (the step's record in dkb-install.json) when it lists
    the files setup made, else the mark's fields (KEPT only) laid over it, so pack, key and the runner's fields stay.
    Assumptions: the mark was written by prepare() and describes the pack folder it is in, also when copied with it;
    and the install's record, when it has files, is at least as new as a mark beside it, so it wins. Both exist after
    a setup run that did not make the pack (the box unticked: bananza.Fsr4fi.run copies these fields into its record
    and leaves the mark), and they then say the same; every later change is written to the install's record alone,
    and a pack made again has no mark, static.make having replaced the folder."""
    record = record if isinstance(record, dict) else {}
    if isinstance(record.get('files'), dict):
        return record
    mark = read_mark(dest)
    return dict(record, **{k: mark[k] for k in KEPT if k in mark}) if mark else record


def load_record(dest):
    """(the install's state or None, this step's record by record_for()) of the folder dest."""
    install, record = read_install(dest)
    return install, record_for(dest, record)


def write_mark(pack, record):
    """Writes record's KEPT fields as the mark in the pack folder pack: into setup-made.json.part, then renamed over
    the mark, so a reader finds the old mark or the new one, never half of one. Raises OSError (no .part left)."""
    pack = Path(pack)
    part = pack / (MARK + '.part')
    try:
        with open(part, 'w', encoding='utf-8', newline='\n') as f:
            json.dump({k: record[k] for k in KEPT if k in record}, f, indent=1, ensure_ascii=False)
            f.write('\n')
            f.flush()
            os.fsync(f.fileno())
        os.replace(part, pack / MARK)
    except OSError:
        with contextlib.suppress(OSError):
            part.unlink(missing_ok=True)
        raise


def pack_state(dest, record, tools):
    """'none', 'hand' (owner()), 'current' (setup's, made from the pinned file and this description, every recorded
    file of its recorded size) or 'differs' (setup's, otherwise). Sizes only, as the setup step's current."""
    pack = Path(dest) / PACK
    who = owner(pack, record)
    if who != 'setup':
        return who
    try:
        same = all((pack / name).stat().st_size == size for name, size in record['files'].items())
    except (OSError, AttributeError, TypeError):
        same = False
    return 'current' if same and record.get('made') == made(tools) else 'differs'


def find_dll(dest, fsr_dir, cache=None):
    """The DLL file in fsr_dir, else beside the game: the first path where something has its name, as the game looks
    for the upscaler's library. (path or None, kind, cache entry or None, detail): kind is missing, pinned, other
    (another size, or the pinned size with another SHA-256), short (less than the pinned size: a copy not finished, or
    another release; nothing is built either way) or unreadable. The file is read only when its size is the pinned
    one, and not when cache (the record's dll_cache, from dkb-install.json or the mark) has the same path, size and
    modification time: the assumption is that a file of the same size and time is the same file (state(cache=False)
    reads it whatever the record says)."""
    _, name, size, sha = fsr4.FG_FILE
    folders = [Path(fsr_dir)] if fsr_dir else []
    folders.append(Path(dest))
    for folder in folders:
        path = folder / name
        if not os.path.lexists(path):
            continue
        try:
            st = path.stat()
        except OSError as e:
            return path, 'unreadable', None, str(e)
        if not stat.S_ISREG(st.st_mode):
            return path, 'unreadable', None, 'not a file'
        if st.st_size < size:
            return path, 'short', None, f'{st.st_size} of {size} bytes'
        if st.st_size != size:
            return path, 'other', None, f'{st.st_size} bytes, not {size}'
        entry = {'path': str(path), 'size': st.st_size, 'mtime_ns': st.st_mtime_ns}
        if isinstance(cache, dict) and {k: cache.get(k) for k in entry} == entry and cache.get('sha256'):
            entry['sha256'] = cache['sha256']
        else:
            try:
                entry['sha256'] = file_sha256(path)
            except OSError as e:
                return path, 'unreadable', None, str(e)
        if entry['sha256'] != sha:
            return path, 'other', entry, f'SHA-256 {entry["sha256"]}'
        return path, 'pinned', entry, ''
    return None, 'missing', None, ''


# What state() returns, by the DLL file found and the pack (the plan's table; a row each in
# tests/installer_fsr4fi_test.py StateTest). Without the file nothing can be made, so a pack setup made that differs is
# left as it is ('absent').
KINDS = {('missing', 'none'): 'absent', ('missing', 'current'): 'ready', ('missing', 'hand'): 'foreign',
         ('missing', 'differs'): 'absent', ('pinned', 'none'): 'build', ('pinned', 'current'): 'ready',
         ('pinned', 'differs'): 'build', ('pinned', 'hand'): 'foreign'}


def state(dest, fsr_dir, tools=None, cache=True):
    """(kind, detail) of the folder dest: absent, ready, foreign, build, unknown-release or unreadable. Reads the
    folder, its dkb-install.json and the mark (load_record()), writes nothing. detail: dll (the path found, or ''),
    pack, why (for the two refusals), cache (the hash entry to keep in the record, or None). cache=False reads the file
    whatever the record says."""
    tools = Path(tools or TOOLS)
    _, record = load_record(dest)
    pack = pack_state(dest, record, tools)
    path, found, entry, why = find_dll(dest, fsr_dir, record.get('dll_cache') if cache else None)
    detail = {'dll': str(path) if path else '', 'pack': str(Path(dest) / PACK), 'why': why, 'cache': entry,
              'release': fsr4.TAG}
    if found in ('other',):
        return 'unknown-release', detail
    if found in ('short', 'unreadable'):
        return 'unreadable', detail
    return KINDS[found, pack], detail


def prepare(dest, fsr_dir, on_progress=None, tools=None, bin_dir=None):
    """Makes the pack when state() says build, and keeps the DLL file's hash in the record. (kind, detail): kind is
    state()'s, made for a pack made now, or failed (detail['why'] says why; the old pack, if any, is as it was).
    on_progress('fsr4fi') before the pack is made. bin_dir: where spirv-as and spirv-dis are looked for before PATH.

    The record goes into dkb-install.json when the folder has one, else into the mark in the pack folder (a game folder
    setup did not install: the game built another way, the DLL file put beside it). Without dkb-install.json the pack
    is made only in a folder holding the game. Writes only when something changed, so a second call over a ready
    folder writes nothing."""
    tools = Path(tools or TOOLS)
    dest = Path(dest)
    kind, detail = state(dest, fsr_dir, tools)
    install, own = read_install(dest)
    record = record_for(dest, own)
    in_mark = isinstance(record.get('files'), dict) and not isinstance(own.get('files'), dict)   # the mark's fields
    if kind == 'build':
        if install is None and os.path.lexists(dest / STATE):   # an install all the same: no mark beside it
            return 'failed', dict(detail, why=f'{dest / STATE} cannot be read')
        # Without an install, the game's executable stands for "this is a game folder". Assumption: a wrong --dest
        # holds no file named dkb; without the check a DLL file found in fsr_dir would put a pack into any folder.
        if install is None and not (dest / guilogic.GAME_EXE).is_file():
            return 'failed', dict(detail, why=f'no game ({guilogic.GAME_EXE}) in {dest}')
        desc = load_description(tools)
        if desc is None:
            return 'failed', dict(detail, why=f'no description of FidelityFX SDK {fsr4.TAG}\'s file at '
                                              f'{description_path(tools)}')
        if on_progress:
            on_progress('fsr4fi')
        st = static(tools)
        made_record = {}

        def record_in(folder):
            # Called by static.make with the folder the pack was written in, before it is put in place. Without an
            # install the record goes into that folder as the mark, so the pack and its record appear together: a
            # mark that cannot be written leaves no pack (static.make refuses), never a pack setup would then take
            # for one made by hand.
            files = {name: (Path(folder) / name).stat().st_size for name in desc['pack']}
            made_record.update(record, files=files, made=made(tools), dll_cache=detail['cache'])
            if install is None:
                write_mark(folder, made_record)
        try:
            st.make(detail['dll'], desc, str(dest / PACK), tools=str(bin_dir) if bin_dir else None,
                    before_place=record_in)
        except st.Refused as e:
            return 'failed', dict(detail, why=str(e))
        record = made_record
        kind = 'made'
        if install is None:
            return kind, detail
    elif install is None and not in_mark:
        return kind, detail   # no record of a pack anywhere: no hash entry to keep
    elif in_mark and owner(dest / PACK, record) != 'setup':
        return kind, detail   # a mark in a folder holding another file: someone else's, never written to
    elif install is not None and in_mark:
        # The folder was set up after the pack was made: the record moves into dkb-install.json (below), so one place
        # holds it, whether or not the hash entry changed.
        if detail['cache']:
            record = dict(record, dll_cache=detail['cache'])
    elif not detail['cache'] or record.get('dll_cache') == detail['cache']:
        return kind, detail
    else:
        record = dict(record, dll_cache=detail['cache'])
    if install is None:
        # Only the hash entry is new here. It saves reading the DLL file again and nothing else, so a mark that cannot
        # be rewritten (a read-only folder) changes no answer: the file is read again next time.
        with contextlib.suppress(OSError):
            write_mark(dest / PACK, record)
        return kind, detail
    install['steps'][STEP] = record
    statefile.save(dest, install, STATE)
    if in_mark:
        # Deleted after the save, since until then the mark is the only record. A mark that cannot be deleted is
        # harmless: the install's record, now with files, wins (record_for).
        with contextlib.suppress(OSError):
            (dest / PACK / MARK).unlink()
    return kind, detail


def notice(kind, detail):
    """What the launcher shows before play, as (text id, params), or None: only when the player put a DLL file in and
    nothing could be made from it."""
    params = {'dll': detail.get('dll', ''), 'pack': detail.get('pack', ''), 'release': fsr4.TAG,
              'detail': detail.get('why', '')}
    if kind == 'unknown-release':
        return 'dkb.ui.fsr4fi_unknown_release', params
    if kind == 'unreadable':
        return 'dkb.ui.fsr4fi_unreadable', params
    if kind == 'foreign' and params['dll']:
        return 'dkb.ui.fsr4fi_foreign', params
    if kind == 'failed':
        return 'dkb.ui.fsr4fi_failed', params
    return None


def before_play(dest, layout, on_progress=None):
    """The launcher's step before play, after the shader warm-up (installer/gui.py play and play_now): prepare() for the
    game folder, never raising: a failure becomes the notice, and the game starts anyway. None on other systems."""
    if not platform():
        return None
    try:
        tools = layout.tools if layout is not None else TOOLS
        bin_dir = Path(layout.root) / 'bin' if layout is not None else None
        kind, detail = prepare(dest, fsr_dir(dest), on_progress, tools, bin_dir if bin_dir and bin_dir.is_dir() else
                               None)
    except Exception as e:   # the game starts whatever happens here
        kind, detail = 'failed', {'why': f'{type(e).__name__}: {e}'}
    return notice(kind, detail)


def pack_main(args):
    """--fsr4fi-pack: prepare() for --dest, one line of English on stdout. 0 when the pack is ready or made, or there is
    nothing to make it from; 1 otherwise."""
    from . import layout as layouts
    from .events import load_catalog, render
    layout = layouts.find(args.root)
    dest = Path(args.dest).resolve()
    bin_dir = Path(layout.root) / 'bin'
    folder = fsr_dir(dest)
    kind, detail = prepare(dest, folder, lambda phase: print(f'fsr4fi: making the pack in {dest / PACK}', flush=True),
                           layout.tools, bin_dir if bin_dir.is_dir() else None)
    if kind == 'foreign':   # with or without a DLL file: the folder is someone else's
        shown = ('warn.dkb_fsr4fi_foreign', {'path': str(dest / PACK)})
    else:
        shown = notice(kind, detail) or (f'dkb.ui.fsr4fi_{kind}', {
            'pack': str(dest / PACK), 'dll': detail.get('dll', ''),
            'folders': ', '.join(str(f) for f in ([folder] if folder else []) + [dest])})
    print(render(load_catalog(), shown[0], shown[1]), flush=True)
    return 0 if kind in ('absent', 'ready', 'made') else 1
