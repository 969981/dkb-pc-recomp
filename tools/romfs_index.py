"""Build the RomFS index the runtime binary-searches (runtime/romfs.c) and its romfs_config.h.

Adapted from MacNativeGames games/totk/scripts/prepare_romfs_backend.py @ b75be8cf (MIT, Copyright (c) 2026
MacNativeGames contributors).

Input: <romfs>/index.json ({status, romfs_size, romfs_sha256, files: [{path, offset, size}]}) as tools/extract.py
writes it, and <romfs>/romfs.bin, whose size must match. Output, both in the build directory (never in the repo):

    romfs-index.bin   TOTKRFS1 layout: header <8sQQ (magic, count, strings offset), count 24-byte rows <QQII (offset,
                      size, name offset, name length including the NUL), then the NUL-terminated names; rows sorted by
                      the UTF-8 bytes of the path, which is the order strcmp sees
    romfs_config.h    ROMFS_IMAGE_SIZE, ROMFS_IMAGE_SHA256, ROMFS_INDEX_SHA256, ROMFS_FILE_COUNT

A manifest with "loose" (the setup's "use the RomFS where it is", installer/bananza.py Data.in_place) has no romfs.bin:
its offsets are where the files would sit in a packed image, and the runtime reads each file from that folder
(romfs_dir, runtime/romfs.c). open_image gives the setup's RomFS tools one way to read either kind. A manifest with "nup" (tools/extract_nup.py --map)
has no romfs.bin either: <romfs>/romfs-nup.bin maps each file to its extent in the .nup files, which the runtime reads in
place (romfs_nup) and NupImage reads here.

Both are rewritten only when their bytes change, so Ninja does not rebuild romfs.c for nothing.

    .venv\\Scripts\\python tools\\romfs_index.py --romfs build\\extracted\\v121\\romfs --out build\\v121

Standard library only.
"""
import argparse
import hashlib
import json
import struct
import sys
import time
from pathlib import Path

from check_content import GENERATED_MARKER

MAGIC = b'TOTKRFS1'
HEADER = struct.Struct('<8sQQ')
ROW = struct.Struct('<QQII')


def build_index(manifest):
    """The index bytes for an index.json manifest; exits on a malformed one."""
    files = sorted(manifest['files'], key=lambda e: e['path'].encode())
    size = manifest['romfs_size']
    strings = bytearray()
    rows = bytearray()
    previous = None
    for item in files:
        path = item['path']
        name = path.encode()
        if not name or name.startswith(b'/') or b'\\' in name or b'\0' in name:
            sys.exit(f'romfs_index: malformed path in index.json (entry {len(rows) // ROW.size})')
        if name == previous:
            sys.exit('romfs_index: duplicate path in index.json')
        previous = name
        if item['offset'] < 0 or item['size'] < 0 or item['offset'] + item['size'] > size:
            sys.exit(f'romfs_index: entry {len(rows) // ROW.size} lies outside the image')
        rows += ROW.pack(item['offset'], item['size'], len(strings), len(name) + 1)
        strings += name + b'\0'
    return HEADER.pack(MAGIC, len(files), HEADER.size + len(rows)) + bytes(rows) + bytes(strings)


class LooseImage:
    """The seek/read calls the RomFS tools make on romfs.bin, served from the loose folder: a seek to a file's offset
    then a read of up to its size reads that file."""

    def __init__(self, manifest):
        self.root = Path(manifest['loose'])
        self.at = {e['offset']: e for e in manifest['files'] if e['size']}
        self.pos = 0

    def seek(self, offset):
        self.pos = offset

    def read(self, n):
        if not n:
            return b''
        e = self.at[self.pos]
        with open(self.root / e['path'], 'rb') as f:
            return f.read(min(n, e['size']))

    def __enter__(self):
        return self

    def __exit__(self, *_):
        return False


class NupImage:
    """The same seek/read calls, served from the .nup files through romfs-nup.bin (the layout is in
    tools/extract_nup.py map_romfs). A raw file is read from its extent, a zstd file is decompressed whole."""

    def __init__(self, romfs, manifest):
        blob = (romfs / 'romfs-nup.bin').read_bytes()
        if blob[:8] != b'DKBNUP1\0':
            sys.exit(f'romfs_index: {romfs / "romfs-nup.bin"} is not a .nup map')
        containers, rows = struct.unpack_from('<II', blob, 8)
        pos, self.paths = 16, []
        for _ in range(containers):
            length, = struct.unpack_from('<I', blob, pos + 40)
            self.paths.append(blob[pos + 44:pos + 44 + length].decode())
            pos += 44 + length
        self.at = {}
        for e, row in zip(manifest['files'], struct.iter_unpack('<QQIB3x', blob[pos:pos + rows * 24])):
            if e['size']:
                self.at[e['offset']] = (e['size'], *row)
        self.pos = 0

    def seek(self, offset):
        self.pos = offset

    def read(self, n):
        if not n:
            return b''
        size, ext_off, stored, container, codec = self.at[self.pos]
        with open(self.paths[container], 'rb') as f:
            f.seek(ext_off)
            if not codec:
                return f.read(min(n, size))
            import extract_nup
            return b''.join(extract_nup.Zstd().stream(f, stored))[:n]

    def __enter__(self):
        return self

    def __exit__(self, *_):
        return False


def open_image(romfs, manifest):
    """romfs.bin opened for reading, or for a loose or .nup-mapped manifest the same reads from where its files are."""
    if manifest.get('nup'):
        return NupImage(romfs, manifest)
    return LooseImage(manifest) if manifest.get('loose') else (romfs / 'romfs.bin').open('rb')


def write_if_changed(path, data):
    if path.exists() and path.read_bytes() == data:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def write(romfs, out):
    """Write romfs-index.bin and romfs_config.h into out. Returns (file count, index bytes, seconds)."""
    t0 = time.monotonic()
    manifest = json.loads((romfs / 'index.json').read_text(encoding='utf-8'))
    if manifest.get('status') != 'pass':
        sys.exit(f'romfs_index: {romfs / "index.json"} does not record a verified extraction')
    image = romfs / 'romfs.bin'
    if manifest.get('loose'):
        if not Path(manifest['loose']).is_dir():
            sys.exit(f'romfs_index: the RomFS folder {manifest["loose"]} that {romfs / "index.json"} reads is missing')
    elif manifest.get('nup'):
        missing = [p for p in manifest['nup'] if not Path(p).is_file()]
        if missing or not (romfs / 'romfs-nup.bin').is_file():
            sys.exit(f'romfs_index: the .nup file {missing[0] if missing else romfs / "romfs-nup.bin"} that '
                     f'{romfs / "index.json"} reads is missing')
    elif not image.is_file() or image.stat().st_size != manifest['romfs_size']:
        sys.exit(f'romfs_index: {image} is missing or its size differs from index.json')
    index = build_index(manifest)
    count = len(manifest['files'])
    write_if_changed(out / 'romfs-index.bin', index)
    config = (f'// RomFS image and index identity, written by tools/romfs_index.py; do not edit. {GENERATED_MARKER}\n'
              '#pragma once\n'
              f'#define ROMFS_IMAGE_SIZE {manifest["romfs_size"]}ull\n'
              f'#define ROMFS_IMAGE_SHA256 "{manifest["romfs_sha256"].lower()}"\n'
              f'#define ROMFS_INDEX_SHA256 "{hashlib.sha256(index).hexdigest()}"\n'
              f'#define ROMFS_FILE_COUNT {count}ull\n')
    write_if_changed(out / 'romfs_config.h', config.encode())
    return count, len(index), time.monotonic() - t0


def write_placeholder(out):
    """romfs_config.h without a RomFS (no extracted game on this machine): dkb.exe builds, and fs_init stops with a
    named fatal."""
    (out / 'romfs-index.bin').unlink(missing_ok=True)
    config = (f'// No RomFS found by tools/romfs_index.py; do not edit. {GENERATED_MARKER}\n'
              '#pragma once\n'
              '#define ROMFS_MISSING 1\n'
              '#define ROMFS_IMAGE_SIZE 0ull\n'
              '#define ROMFS_IMAGE_SHA256 ""\n'
              '#define ROMFS_INDEX_SHA256 ""\n'
              '#define ROMFS_FILE_COUNT 0ull\n')
    write_if_changed(out / 'romfs_config.h', config.encode())


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--romfs', type=Path, required=True, help='directory with romfs.bin and index.json')
    ap.add_argument('--out', type=Path, required=True, help='build directory')
    args = ap.parse_args()
    count, size, dt = write(args.romfs.resolve(), args.out.resolve())
    print(f'romfs index: {count} files, {size:,} bytes, {dt:.1f} s')


if __name__ == '__main__':
    main()
