"""Makes the pack runtime/vk_fsr4fi.c loads (frame_gen_by = fsr4) from AMD's frame generation DLL file and a
description of that file (tools/fsr4fi/describe.py), without a recording and without running anything of AMD's.

    python3 tools/fsr4fi/static.py <dll> <description.json> <pack folder> [--size WxH ...] [--tools <folder>]

The pack has the shaders, weights.bin and i12.bin once, and plan-<W>x<H>.txt and tensor-<W>x<H>.bin for each output
size (every size of the description unless --size names some). It is written by mkpack.py's own writer
(mkpack.write_pack), so the rewrites, the weights copy and the plan text are the ones a recording gets.

What it takes on trust, and what it checks instead:
  - The shaders and the weights are taken out of the DLL file by offset and length. That is right only for the file
    the description was made from: the file's size and SHA-256 are checked before anything else, and then each
    slice's SHA-256, which also catches a description whose offsets are wrong.
  - spirv-as and spirv-dis (SPIRV-Tools) do the text rewrites. They are looked for in --tools (the setup's own bin
    folder, where the Linux AppImage carries them) first, then on PATH, where the source package's prerequisites put
    them (the spirv-tools package, tools/release/setup.sh --check). A spirv-as of another release writes its own
    generator word (word 2 of a module's header) and, as far as the pack is concerned, nothing else: every finished
    file is compared with the description's SHA-256 with that word zeroed (describe.pack_hash). Any other difference
    refuses the pack and names the spirv-as found.
  - The pack is written into <pack folder>.tmp and renamed over the old one only when every file is checked, so a
    refusal, an error or an interruption leaves the old pack as it was (or none), never half of one. A .tmp left by a
    run that was killed is removed first.
"""
import contextlib
import hashlib
import json
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import describe              # noqa: E402
import mkpack                # noqa: E402

TOOLS = ("spirv-as", "spirv-dis")
# The descriptions in this repository, by the first 12 hex digits of the DLL file's SHA-256.
DESC_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "desc")


class Refused(Exception):
    """The pack was not made; the old one, if any, is as it was."""


class ToolsMissing(Refused):
    def __init__(self, missing):
        self.missing = list(missing)
        super().__init__("spirv-as and spirv-dis (SPIRV-Tools) make the pack; not found beside the setup or on PATH: "
                         + ", ".join(self.missing))


def description_path(sha256):
    return os.path.join(DESC_DIR, "fg-%s.json" % sha256[:12])


def load(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def find_tools(folder=None):
    """{name: path} of spirv-as and spirv-dis: in folder first, then on PATH. ToolsMissing names those found nowhere."""
    found, missing = {}, []
    for name in TOOLS:
        p = (shutil.which(name, path=str(folder)) if folder else None) or shutil.which(name)
        if p:
            found[name] = p
        else:
            missing.append(name)
    if missing:
        raise ToolsMissing(missing)
    return found


def tool_version(path):
    try:
        r = subprocess.run([path, "--version"], capture_output=True, text=True, timeout=30)
        return (r.stdout.strip().splitlines() or ["(no version)"])[0]
    except (OSError, subprocess.SubprocessError):
        return "(no version)"


@contextlib.contextmanager
def tools_first(folder):
    """The rewrites run spirv-as and spirv-dis by name: with folder first on PATH they run the ones find_tools found
    (folder first, then PATH, the same order). PATH is set back afterwards."""
    if not folder:
        yield
        return
    old = os.environ.get("PATH")
    os.environ["PATH"] = str(folder) + (os.pathsep + old if old else "")
    try:
        yield
    finally:
        if old is None:
            os.environ.pop("PATH", None)
        else:
            os.environ["PATH"] = old


def pinned(dll_path, desc):
    """The DLL file's bytes, refused unless their size and SHA-256 are the description's."""
    want = desc["dll"]
    try:
        size = os.path.getsize(dll_path)
        data = b""
        if size == want["size"]:
            with open(dll_path, "rb") as f:
                data = f.read()
    except OSError as x:
        raise Refused("the DLL file cannot be read: %s" % x) from x
    sha = hashlib.sha256(data).hexdigest() if data else ""
    if size != want["size"] or sha != want["sha256"]:
        raise Refused("the DLL file is %d bytes%s; the description is of %d bytes with SHA-256 %s"
                      % (size, " with SHA-256 " + sha if sha else "", want["size"], want["sha256"]))
    return data


def piece(data, part, what):
    """A slice of the DLL file by the description's offset and length, refused unless its SHA-256 is the
    description's."""
    off, length = part["offset"], part["length"]
    blob = data[off:off + length] if 0 <= off and 0 < length and off + length <= len(data) else b""
    sha = hashlib.sha256(blob).hexdigest()
    if sha != part["sha256"]:
        raise Refused("%s at %d (%d bytes) in the DLL file has SHA-256 %s; the description says %s"
                      % (what, off, length, sha, part["sha256"]))
    return blob


def material(data, desc):
    """What mkpack.write_pack writes a pack from, as mkpack.material gives it for a recording, for every size of the
    description."""
    sizes = {}
    for name, s in desc["sizes"].items():
        sizes[describe.parse_size(name)] = {
            "images": {int(k[1:]): tuple(v) for k, v in s["images"].items()},
            "scratch": s["buffers"]["scratch"],
            "lists": describe.fill(desc["lists"], s["slots"]),
            "tensor": bytes.fromhex(s["tensor"])}
    return {"shaders": {int(n): piece(data, p, "pipeline %s's shader" % n) for n, p in desc["pipelines"].items()},
            "final": {},
            "pipelines": {int(n): (p["entry"], p["subgroup"], list(p["bindings"]))
                          for n, p in desc["pipelines"].items()},
            "sampler": tuple(desc["sampler"]),
            "weights": piece(data, desc["weights"], "the weights"),
            "i12": bytes.fromhex(desc["image"]),
            "hudless": desc["hudless"],
            "sizes": sizes}


def check_files(folder, desc, chosen, spirv_as):
    """Every file written is the description's, generator word aside, and none is missing or extra."""
    per_size = {n for s in desc["sizes"] for n in mkpack.sized_names(describe.parse_size(s))}
    want = {n for n in desc["pack"] if n not in per_size} | {n for s in chosen for n in mkpack.sized_names(s)}
    got = set(os.listdir(folder))
    if got != want:
        raise Refused("the pack made has files the description does not, or lacks some: %s"
                      % ", ".join(sorted(got ^ want)[:6]))
    for name in sorted(got):
        with open(os.path.join(folder, name), "rb") as f:
            sha = describe.pack_hash(name, f.read())
        if sha != desc["pack"][name]:
            raise Refused("%s of the pack made has SHA-256 %s (generator word zeroed); the description says %s "
                          "(spirv-as here: %s)" % (name, sha, desc["pack"][name], tool_version(spirv_as)))


def swap(tmp, out):
    """Puts the folder tmp at out, the old out (if any) moved aside first and removed after."""
    old = out + ".old"
    if os.path.lexists(old):
        shutil.rmtree(old)
    if os.path.lexists(out):
        os.rename(out, old)
    try:
        os.rename(tmp, out)
    except OSError:
        if os.path.lexists(old) and not os.path.lexists(out):
            os.rename(old, out)
        raise
    shutil.rmtree(old, ignore_errors=True)


# What reading a description that is not one raises (a key missing, a number where a list goes): static.py reads the
# description as describe.py writes it and checks no field's type on its own.
MALFORMED = (KeyError, IndexError, TypeError, ValueError, AttributeError)


def make(dll_path, desc, out, sizes=None, tools=None, before_place=None):
    """Makes the pack of `sizes` ((w, h) or "WxH"; every size of the description when None) at the folder out from
    the DLL file at dll_path and the description desc (a dict, describe.describe's or load()'s). tools: the folder
    to look for spirv-as and spirv-dis in before PATH. Raises Refused (ToolsMissing for the tools) with the old pack
    left as it was; any other exception, an interruption included, also leaves it so, and no .tmp folder.

    before_place(folder): called with the folder the pack was written and checked in, just before that folder is put
    at out, for a caller that keeps a file of its own in the pack (installer/fsr4fi.py: the record of who made it), so
    the pack and that file appear together or not at all. What it raises is treated as any failure here: an OSError
    is Refused, and the old pack stays.

    A description that is not one (a key missing, a value of another kind) is refused too: whatever reading it
    raises becomes Refused, so setup warns and goes on. A description that reads well but is wrong cannot give a wrong
    pack: every file made is compared with the description's own hashes, and the slices with theirs."""
    try:
        return _make(dll_path, desc, out, sizes, tools, before_place)
    except describe.DescribeError as x:
        raise Refused("the description: %s" % x) from x
    except MALFORMED as x:
        raise Refused("the description is not one static.py can read (%s: %s)" % (type(x).__name__, x)) from x


def _make(dll_path, desc, out, sizes, tools, before_place=None):
    out = os.path.abspath(str(out))
    if desc.get("version") != describe.VERSION:
        raise Refused("description version %s; this static.py reads version %d" % (desc.get("version"),
                                                                                    describe.VERSION))
    if sizes is None:
        chosen = sorted(describe.parse_size(n) for n in desc["sizes"])
    else:
        chosen = [describe.parse_size(s) if isinstance(s, str) else tuple(s) for s in sizes]
    for s in chosen:
        if describe.size_name(s) not in desc["sizes"]:
            raise Refused("output size %s is not in the description (it has %s)" % (
                describe.size_name(s), " ".join(sorted(desc["sizes"], key=describe.parse_size))))
    found = find_tools(tools)
    mat = material(pinned(dll_path, desc), desc)
    tmp = out + ".tmp"
    try:
        if os.path.lexists(tmp):        # left by a run that was killed
            shutil.rmtree(tmp)
        with tools_first(tools):
            report = mkpack.write_pack(mat, tmp, chosen)
        check_files(tmp, desc, chosen, found["spirv-as"])
        if before_place is not None:    # after the check: the caller's file is not one of the description's
            before_place(tmp)
        swap(tmp, out)
    except BaseException as x:
        shutil.rmtree(tmp, ignore_errors=True)
        if isinstance(x, describe.REWRITE_ERRORS + (OSError, subprocess.CalledProcessError)):
            raise Refused("the pack could not be written: %s" % x) from x
        raise
    report["sizes"] = [describe.size_name(s) for s in chosen]
    return report


if __name__ == "__main__":
    a, sizes, tools = sys.argv[1:], [], None
    while "--size" in a:
        i = a.index("--size")
        sizes.append(a[i + 1])
        del a[i:i + 2]
    if "--tools" in a:
        i = a.index("--tools")
        tools = a[i + 1]
        del a[i:i + 2]
    if len(a) != 3:
        sys.exit(__doc__)
    try:
        r = make(a[0], load(a[1]), a[2], sizes or None, tools)
    except (Refused, describe.DescribeError, OSError, ValueError) as x:
        sys.exit("static: " + str(x))
    print("static: %(pipelines)d pipelines (%(copying)d loading the decoded weights), sizes %(sizes)s" % r)
