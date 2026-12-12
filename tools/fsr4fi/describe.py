"""Describes AMD's frame generation DLL file from recordings of it at several output sizes, for tools/fsr4fi/static.py.

    python3 tools/fsr4fi/describe.py <dll> <description.json> <recording>[:<HUD-less recording>] ...

A recording (tools/fsr4fi/README.md) shows what the library does at one output size. The description says where in
the DLL file each pipeline's shader and the weights are (offset, length, SHA-256), and everything else a pack needs
that the file does not hold in that form: each pipeline's entry point, subgroup size and descriptors, the sampler, the
content of the library's 1x1 image, the two operation lists as one template whose numbered slots ($n) are the dispatch
grids and the copy extents, per output size the slots' values, the images, the scratch buffer's size and the
tensor-size block, and the SHA-256 of every file of the pack with per-size plans (pack_hash). It holds no shader code
and no weights: static.py slices those out of the user's own copy of the file, and makes the pack with mkpack.py's
writer, which is also what gives the hashes here. A change to the rewrites (fp8rewrite.py and the others) changes the
pack, so the description must then be made again from recordings.

It refuses, because static.py would otherwise write a pack unlike the one a recording gives:
  - a shader or the weights not in the DLL file exactly once: a slice is found by its bytes here and taken by its
    offset there;
  - recordings whose shaders, compiled shaders, weights, 1x1 image, sampler or pipelines differ: a pack holds them once
    for every size;
  - recordings whose lists differ in more than their grids and copy extents (the one template), or whose images differ
    in more than their sizes;
  - an output size given twice.
"""
import hashlib
import json
import os
import re
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fp8rewrite            # noqa: E402
import halfimage_rewrite     # noqa: E402
import i64tex_rewrite        # noqa: E402
import mkpack                # noqa: E402

# 2: the pack has AMD-LICENSE.txt, plans of version 2 (mkpack.VERSION) and shaders without the unused 8-bit float
# declaration, so a description's pack hashes from before do not fit. Raise it with every change to what mkpack's
# writer puts in a pack: static.py then refuses an older description by its version, not by a file's hash.
VERSION = 2
# The words of a list line that may differ between output sizes, by its first word: a dispatch's grid, a copy's extent.
SLOTS = {"dispatch": (2, 3, 4), "copy": (3, 4)}
REWRITE_ERRORS = (mkpack.PackError, fp8rewrite.RewriteError, i64tex_rewrite.RewriteError,
                  halfimage_rewrite.RewriteError)


class DescribeError(Exception):
    pass


def size_name(size):
    return "%dx%d" % tuple(size)


def parse_size(text):
    m = re.fullmatch(r"([1-9]\d{0,4})x([1-9]\d{0,4})", text)
    if not m:
        raise DescribeError("not an output size: %r" % text)
    return int(m.group(1)), int(m.group(2))


def pack_hash(name, data):
    """SHA-256 of a pack file. A SPIR-V module's header word 2, the generator, is zeroed first: it names the
    assembler's version, and a spirv-as of another release gives the same module with another generator word. Every
    other word, and every other file, is hashed as it is."""
    if name.endswith(".spv") and len(data) >= 20:
        data = data[:8] + bytes(4) + data[12:]
    return hashlib.sha256(data).hexdigest()


def template(lists):
    """The two lists as one template, the words at SLOTS replaced by $0, $1, ... in order, and those words' values."""
    out, values = [[], []], []
    for i in (0, 1):
        for line in lists[i]:
            w = line.split(" ")
            for pos in SLOTS.get(w[0], ()):
                if pos >= len(w) or not re.fullmatch(r"0|[1-9]\d*", w[pos]):
                    raise DescribeError("a list line without a plain number where a slot goes: " + line)
                values.append(int(w[pos]))
                w[pos] = "$%d" % (len(values) - 1)
            out[i].append(" ".join(w))
    return out, values


def fill(tmpl, slots):
    """The lines of a template with its slots filled from `slots`, which must have one value for each."""
    used = set()

    def word(x):
        if not x.startswith("$"):
            return x
        if not re.fullmatch(r"\$(0|[1-9]\d*)", x) or int(x[1:]) >= len(slots):
            raise DescribeError("a template slot without a value: " + x)
        used.add(int(x[1:]))
        return str(slots[int(x[1:])])
    lists = [[" ".join(word(x) for x in line.split(" ")) for line in lst] for lst in tmpl]
    if len(used) != len(slots):
        raise DescribeError("the template has %d slots, the size %d values" % (len(used), len(slots)))
    return lists


def lists_for(desc, size):
    """The two lists of one output size of a description."""
    return fill(desc["lists"], desc["sizes"][size_name(size)]["slots"])


def pipeline_key(p):
    """A pipeline as a pack writes it: the descriptors' sampler names all become S0 (the runtime makes one sampler)."""
    entry, subgroup, specs = p
    return entry, subgroup, [re.sub(r":S\d+$", ":S0", s) for s in specs]


def where(data, blob, what):
    """The offset of blob in data, which must hold it exactly once. what: the subject and its verb, for the message."""
    found, i = [], data.find(blob)
    while i >= 0:
        found.append(i)
        i = data.find(blob, i + 1)
    if len(found) != 1:
        raise DescribeError("%s in the DLL file %d times; it must be there once" % (what, len(found)))
    return found[0]


def describe(dll_path, recordings):
    """The description of the DLL file at dll_path from recordings: each a recording folder, or (recording, HUD-less
    recording or None)."""
    if not recordings:
        raise DescribeError("no recording given")
    mats, seen = [], {}
    for rec in recordings:
        cap, hud = rec if isinstance(rec, (tuple, list)) else (rec, None)
        try:
            m = mkpack.material(cap, hud)
        except (mkpack.PackError, OSError) as x:   # OSError: a recording that lacks a file names it
            raise DescribeError("%s: %s" % (cap, x)) from x
        (size,) = m["sizes"]
        if size in seen:
            raise DescribeError("output size %s is given twice (%s and %s)" % (size_name(size), seen[size], cap))
        seen[size] = cap
        mats.append(m)
    # In order of size, so that the description does not depend on the order the recordings were given in.
    mats.sort(key=lambda m: next(iter(m["sizes"])))
    ref = mats[0]
    ref_size = next(iter(ref["sizes"]))
    ref_s = ref["sizes"][ref_size]
    tmpl, _ = template(ref_s["lists"])
    final = dict(ref["final"])
    for m in mats[1:]:
        size = next(iter(m["sizes"]))
        s = m["sizes"][size]
        pair = "%s and %s" % (size_name(ref_size), size_name(size))
        for key, what in (("shaders", "shaders differ"), ("weights", "weights differ"), ("i12", "1x1 image differs"),
                          ("sampler", "sampler differs")):
            if m[key] != ref[key]:
                raise DescribeError("the recordings' %s (%s): a pack holds one for every size" % (what, pair))
        if {n: pipeline_key(p) for n, p in m["pipelines"].items()} != \
                {n: pipeline_key(p) for n, p in ref["pipelines"].items()}:
            raise DescribeError("the recordings' pipelines differ (%s): a pack holds one set for every size" % pair)
        for n, code in m["final"].items():
            if final.setdefault(n, code) != code:
                raise DescribeError("the shaders the recorded runs compiled differ (pipeline %d, %s)" % (n, pair))
        if {k: v[0] for k, v in s["images"].items()} != {k: v[0] for k, v in ref_s["images"].items()}:
            raise DescribeError("the recordings' images differ in more than their sizes (%s)" % pair)
        t, _ = template(s["lists"])
        if t != tmpl:
            first = next(((i, k) for i in (0, 1) for k in range(max(len(t[i]), len(tmpl[i])))
                          if t[i][k:k + 1] != tmpl[i][k:k + 1]))
            raise DescribeError("the lists of %s differ in more than their grids and copy extents: list %d, "
                                "operation %d" % (pair, first[0], first[1]))
    data = open(dll_path, "rb").read()
    desc = {"version": VERSION,
            "dll": {"size": len(data), "sha256": hashlib.sha256(data).hexdigest()},
            "weights": {"offset": where(data, ref["weights"], "the weights are"), "length": len(ref["weights"]),
                        "sha256": hashlib.sha256(ref["weights"]).hexdigest()},
            "image": ref["i12"].hex(),
            "sampler": list(ref["sampler"]),
            "hudless": ref["hudless"],
            "pipelines": {}, "lists": tmpl, "sizes": {}, "pack": {}}
    for n in sorted(ref["pipelines"]):
        code = ref["shaders"][n]
        entry, subgroup, specs = pipeline_key(ref["pipelines"][n])
        desc["pipelines"][str(n)] = {"offset": where(data, code, "pipeline %d's shader is" % n), "length": len(code),
                                     "sha256": hashlib.sha256(code).hexdigest(), "entry": entry,
                                     "subgroup": subgroup, "bindings": specs}
    for m in mats:
        size = next(iter(m["sizes"]))
        s = m["sizes"][size]
        desc["sizes"][size_name(size)] = {
            "slots": template(s["lists"])[1],
            "images": {"I%d" % k: list(v) for k, v in sorted(s["images"].items())},
            "buffers": {"scratch": s["scratch"]},
            "tensor": s["tensor"].hex()}
    # The pack hashes: the pack of every size, written by mkpack.py's writer from the recordings themselves (and
    # checked against the shaders their runs compiled).
    merged = dict(ref, final=final, sizes={next(iter(m["sizes"])): next(iter(m["sizes"].values())) for m in mats})
    with tempfile.TemporaryDirectory() as t:
        try:
            mkpack.write_pack(merged, t, sorted(merged["sizes"]))
        except REWRITE_ERRORS as x:
            raise DescribeError("the pack of the recordings: %s" % x) from x
        for name in sorted(os.listdir(t)):
            desc["pack"][name] = pack_hash(name, open(os.path.join(t, name), "rb").read())
    return desc


def write(desc, path):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(json.dumps(desc, indent=1, sort_keys=True) + "\n")


def split_arg(arg):
    """recording[:HUD-less recording]: split at the colon whose two sides are both folders (a path may hold a colon)."""
    if os.path.isdir(arg):
        return arg, None
    for i, c in enumerate(arg):
        if c == ":" and os.path.isdir(arg[:i]) and os.path.isdir(arg[i + 1:]):
            return arg[:i], arg[i + 1:]
    raise DescribeError("not a recording, or a recording and its HUD-less recording: " + arg)


if __name__ == "__main__":
    a = sys.argv[1:]
    if len(a) < 3:
        sys.exit(__doc__)
    try:
        d = describe(a[0], [split_arg(x) for x in a[2:]])
    except DescribeError as x:
        sys.exit("describe: " + str(x))
    write(d, a[1])
    print("describe: %d pipelines, sizes %s, %d slots a size, %d pack files" % (
        len(d["pipelines"]), " ".join(sorted(d["sizes"], key=parse_size)),
        len(next(iter(d["sizes"].values()))["slots"]), len(d["pack"])))
