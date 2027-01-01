"""RenHDrum's library (detailed haptics for DualSense, Switch Pro and Xbox pads), fetched from the project's own
GitHub release: renhdrum.dll on Windows, librenhdrum.so on Linux. runtime/input.c loads it from the game's folder when
renhdrum = auto (runtime/third_party/renhdrum/).

RenHDrum is MIT OR Apache-2.0, so unlike installer/fsr4.py and installer/dlss.py there is no license to accept: the
release is pinned (TAG) and so is each file's size and SHA-256, and the two license texts and the NOTICE of that tag go
next to the library, as the licenses ask of copies. The download and hash check are installer/fsr4.py's; a failure is a
warning and setup goes on without the library. A newer release is taken by bumping TAG and the hashes: the pin is what
lets setup check each file. --renhdrum off (the window's checkbox) fetches nothing and leaves files already there alone.
"""
import sys
import platform
from pathlib import Path

from .fsr4 import FetchError, _get, _sha256

TAG = 'v0.9.1'
RELEASE = 'https://github.com/trzz1214/RenHDrum/releases/download/' + TAG + '/'
RAW = 'https://raw.githubusercontent.com/trzz1214/RenHDrum/' + TAG + '/'
# (url, name in the install folder, size, SHA-256)
LICENSES = (
    (RAW + 'LICENSE-MIT', 'RenHDrum-LICENSE-MIT', 1067,
     'c5da914f2cab69c1719b4729f9a8af6db1dda3a721589846d3f06ec0703e9baf'),
    (RAW + 'LICENSE-APACHE', 'RenHDrum-LICENSE-APACHE', 11340,
     '484dc440af8a5875f0da8a64b127a155a9eca0c9006437e7d2bf811a84ab36af'),
    (RAW + 'NOTICE', 'RenHDrum-NOTICE', 9661,
     'd525ce3db07b22ce60705e22ddc0e065da728304fd01d17ebd560745697f4a22'),
)
WINDOWS_FILES = ((RELEASE + 'renhdrum.dll', 'renhdrum.dll', 2088960,
                  '4961f1d3d03e64c74fbb0905c4b96c677b0744475defee9678a7007993885bfc'),) + LICENSES
LINUX_X64_FILES = ((RELEASE + 'librenhdrum-linux-x64.so', 'librenhdrum.so', 2067688,
                    '1f0c099bd1eab0a6c5da78a65486fbaf2d2164c90256fd4879e571d2e352d391'),) + LICENSES
LINUX_ARM64_FILES = ((RELEASE + 'librenhdrum-linux-arm64.so', 'librenhdrum.so', 1942256,
                      '78fb4e6afc331bb34c167445f1215692088b0eafb628809e84c189f482c7cb0c'),) + LICENSES
LINUX_FILES = LINUX_ARM64_FILES if platform.machine().lower() in ('aarch64', 'arm64') else LINUX_X64_FILES
FILES = LINUX_FILES if sys.platform.startswith('linux') else WINDOWS_FILES

__all__ = ['FetchError', 'TAG', 'FILES', 'WINDOWS_FILES', 'LINUX_FILES', 'total_bytes', 'installed', 'fetch', 'outdated']


def total_bytes():
    return sum(size for _, _, size, _ in FILES)


def installed(folder):
    """True when the library and the license files are in folder with their pinned size and SHA-256."""
    try:
        return all((Path(folder) / name).stat().st_size == size and _sha256(Path(folder) / name) == sha
                   for _, name, size, sha in FILES)
    except OSError:
        return False


def outdated(folder):
    """True when folder holds a library other than the pinned one."""
    _, name, _, sha = FILES[0]
    try:
        return _sha256(Path(folder) / name) != sha
    except OSError:
        return False


def fetch(folder, progress=None):
    """Fetches the library and the license files of TAG into folder, each checked before it takes its name. A file
    already there with the pinned hash is kept. progress(done_bytes) reports the bytes fetched so far."""
    folder = Path(folder)
    try:
        folder.mkdir(parents=True, exist_ok=True)
    except OSError as e:
        raise FetchError(str(folder), str(e)) from e
    done = 0
    for url, name, size, sha in FILES:
        out = folder / name
        try:
            keep = out.stat().st_size == size and _sha256(out) == sha
        except OSError:
            keep = False
        if not keep:
            _get(url, size, sha, out, progress, done)
        done += size
        if progress:
            progress(done)
