"""Makes the pack runtime/vk_fsr4fi.c loads (frame_gen_by = fsr4) from one recording of AMD's frame generation library.

    python3 tools/fsr4fi/mkpack.py <recording> <pack folder> [--hudless <recording with a HUD-less picture>] [--sized]

--sized names the plan and the tensor block by the output size (plan-<W>x<H>.txt, tensor-<W>x<H>.bin), as a pack
with per-size plans has them (tools/fsr4fi/static.py); the files are otherwise the same.

A recording is the folder a tracing host writes while the user's own copy of AMD's library runs a few frames at one
output size (tools/fsr4fi/README.md): trace.log, the shaders as the library handed them to the driver
(pipe-NNN-<entry>.spv), and the dumps of its constants, weights and 1x1 image (buf-0.raw, buf-2.raw, buf-4.raw). The
pack holds nothing but what that library produced and is never committed: it belongs under build/, and a pack folder
inside the repository but outside build/ is refused before anything is written (pack_folder_allowed).

What the pack maker does to the recording, and what it refuses:
  - Shaders go through the three rewrites a driver without 8-bit float needs (fp8rewrite, i64tex_rewrite,
    halfimage_rewrite). When the recording also has the shaders its own run compiled (final-NNN.spv), each must be
    byte-identical to ours, or the pack is refused: a recording made before a change to the rewrites must be made
    again. After that comparison, the 8-bit float declarations AMD's library leaves in shaders without an 8-bit float
    type are dropped from the pack's copy (fp8rewrite.drop_unused_float8, drop_float8_declaration), so a recording
    made before this step still compares.
  - plan.txt lists what the pack's shaders need, each once: every SPIR-V capability, cooperative matrix type and
    multiply (module_needs). vk_fsr4fi.c refuses a pack the device does not cover (runtime/fsr4fi_plan.h
    fsr4fi_device_covers).
  - weights.bin is the recorded weights followed by a 16-bit copy of them, the 8-bit float each byte holds as a 16-bit
    float (fp8soft.reference_decode; 0x7F and 0xFF are +-480 there), and the plan sizes the buffer for both. The pack's
    shaders are rewritten so that a pass loads its 8-bit float weight matrices from that copy, already decoded
    (fp8rewrite.py), at the binding its dispatches bind `weights` to; the check against the recorded run uses the
    rewrite without the copy, because AMD's library uploads its own weights. Weights that are not a whole number of
    32-bit words, and a pipeline bound to them at two bindings, are refused: the copy is addressed by word.
  - The library's frames alternate between two operation lists (two pairs of images swap). Every recorded frame of the
    same parity must run the same list, the first frame's weights upload aside, or the pack is refused: the runtime
    replays the two lists for ever on that assumption.
  - A constants binding is written by kind, not by the bytes recorded: `tensor` (one block, which must be identical at
    every use, or the pack is refused), and `frame`, `dilate`, `splat0..2`, `fwdmv`, which the runtime computes
    (runtime/fsr4fi_consts.h).
  - With --hudless, a binding that holds the HUD-less picture in that recording and the shown picture in the main one
    is written as `Hscene` (the runtime binds the HUD-less picture there on frames that have one, else the shown one),
    and a binding that holds the shown picture in that recording and the library's 1x1 stand-in (I13) in the main one
    as `Hui` (the shown picture on frames with a HUD-less picture, else the stand-in). Any other difference between
    the two recordings refuses the pack.
  - AMD-LICENSE.txt is AMD's copyright and MIT notice (AMD_NOTICE), after two lines saying what in the folder it is
    for: the licence file of AMD's FidelityFX SDK (docs/license.md) lists the signed frame generation libraries under
    that notice. It is the first file written into the folder, before any shader, so a recording refused part-way
    leaves the shaders it had written with the notice beside them. A folder refused for where it is gets nothing.
"""
import os
import re
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fp8rewrite            # noqa: E402
import fp8soft               # noqa: E402
import halfimage_rewrite     # noqa: E402
import i64tex_rewrite        # noqa: E402

VERSION = 2              # 2: plan.txt lists what the shaders need (runtime/fsr4fi_plan.h FSR4FI_PACK_VERSION)
# The repository this file is in: tools/fsr4fi/mkpack.py, two folders above the one holding it.
REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BLOCK = {(191, 80): "dilate", (193, 144): "fwdmv"}        # by pipeline and size; 192 is the three splatting blocks
UI_STAND_IN = "I13"     # the library's own 1x1 image, bound where the picture with the HUD goes when there is none
# AMD's copyright and MIT notice, byte for byte as the FidelityFX SDK's docs/license.md gives it after the list of files
# it covers, which includes the signed frame generation libraries (its quotation marks are U+201C and U+201D).
AMD_NOTICE = (
    "Copyright (C) Advanced Micro Devices, Inc.\n\n"
    "Permission is hereby granted, free of charge, to any person obtaining a copy of this software and "
    "associated documentation files (the \u201cSoftware\u201d), to deal in the Software without "
    "restriction, including without limitation the rights to use, copy, modify, merge, publish, "
    "distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the "
    "Software is furnished to do so, subject to the following conditions:\n\n"
    "The above copyright notice and this permission notice shall be included in all copies or substantial"
    " portions of the Software.\n\n"
    "THE SOFTWARE IS PROVIDED \u201cAS IS\u201d, WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, "
    "INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND"
    " NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, "
    "DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT "
    "OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.")
# The two lines AMD-LICENSE.txt starts with, ours: what in the pack folder the notice after them is for.
AMD_NOTICE_HEAD = ("The pass shaders, weights and constants in this folder come from your own copy of AMD's frame\n"
                   "generation library, which the licence of AMD's FidelityFX SDK (docs/license.md) lists under the "
                   "terms below.\n")
SPLAT = {(1.0, 0): "splat0", (0.5, 1): "splat1", (0.5, 0): "splat2"}   # by (projAmount, flowIsUv) in the block


class PackError(Exception):
    pass


def needs(data):
    """Which text rewrites a module needs, from its words: an 8-bit float type, a sampled image of 64-bit integers."""
    w = struct.unpack("<%dI" % (len(data) // 4), data)
    out, int64, i = set(), set(), 5
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        if n == 0:
            raise PackError("a zero-length instruction")
        if op == 22 and w[i + 2] == 8:
            out.add("fp8")
        if op == 21 and w[i + 2] == 64:
            int64.add(w[i + 1])
        if op == 25 and w[i + 2] in int64 and w[i + 7] == 1:      # sampled, not storage
            out.add("i64")
        i += n
    return out


def rewrite_shader(src, dst, weights_binding=None, copy_at=None):
    """Writes the module the runtime compiles. Returns the names of the rewrites applied. With a weights binding and
    the word the 16-bit copy of the weights starts at, its 8-bit float weight loads read that copy (fp8rewrite)."""
    data = open(src, "rb").read()
    applied = sorted(needs(data))
    with tempfile.TemporaryDirectory() as t:
        cur = src
        for name, mod in (("fp8", fp8rewrite), ("i64", i64tex_rewrite)):
            if name in applied:
                nxt = os.path.join(t, name + ".spv")
                res = (fp8rewrite.rewrite_file(cur, nxt, weights_binding, copy_at) if name == "fp8"
                       else mod.rewrite_file(cur, nxt))
                if res is None:
                    raise PackError("%s: the %s rewrite found nothing to do" % (src, name))
                cur = nxt
        data = open(cur, "rb").read()
    half = halfimage_rewrite.rewrite_bytes(data)
    if half is not None:
        data = half[0]
        applied.append("half")
    open(dst, "wb").write(data)
    return applied


def drop_float8_declaration(path):
    """Drops the stale 8-bit float declaration from the module at path (fp8rewrite.drop_unused_float8) and returns the
    module's text (spirv-dis --raw-id) as it is now. When something is dropped the text is assembled again with its own
    ids and SPIR-V version, and the header's generator and bound words are put back, so the dropped instructions are
    the only difference."""
    data = open(path, "rb").read()
    text = subprocess.run(["spirv-dis", "--raw-id", path], capture_output=True, text=True, check=True).stdout
    new = fp8rewrite.drop_unused_float8(text)
    if new == text:
        return text
    version = struct.unpack_from("<I", data, 4)[0]
    with tempfile.TemporaryDirectory() as t:
        src, dst = os.path.join(t, "m.spvasm"), os.path.join(t, "m.spv")
        open(src, "w").write(new)
        r = subprocess.run(["spirv-as", "--preserve-numeric-ids", "--target-env",
                            "spv%d.%d" % (version >> 16 & 0xff, version >> 8 & 0xff), "-o", dst, src],
                           capture_output=True, text=True)
        if r.returncode:
            raise PackError("%s: spirv-as after dropping the 8-bit float declaration: %s"
                            % (path, r.stderr.strip()[:300]))
        out = bytearray(open(dst, "rb").read())
    out[8:16] = data[8:16]
    open(path, "wb").write(bytes(out))
    return new


# The component types of cooperative matrices by their type instruction, named as runtime/fsr4fi_plan.h reads them.
COMPONENTS = {("OpTypeFloat", "16"): "f16", ("OpTypeFloat", "32"): "f32", ("OpTypeFloat", "64"): "f64",
              ("OpTypeInt", "8", "1"): "s8", ("OpTypeInt", "16", "1"): "s16", ("OpTypeInt", "32", "1"): "s32",
              ("OpTypeInt", "64", "1"): "s64", ("OpTypeInt", "8", "0"): "u8", ("OpTypeInt", "16", "0"): "u16",
              ("OpTypeInt", "32", "0"): "u32", ("OpTypeInt", "64", "0"): "u64"}
USES = {0: "a", 1: "b", 2: "acc"}
OPERANDS = {"NoneKHR": 0, "MatrixASignedComponentsKHR": 1, "MatrixBSignedComponentsKHR": 2,
            "MatrixCSignedComponentsKHR": 4, "MatrixResultSignedComponentsKHR": 8, "SaturatingAccumulationKHR": 16}


def module_needs(text):
    """The plan's lines for what one module (its spirv-dis --raw-id text) needs from the device: `capability <name>`
    for each OpCapability, `matrix <component> <scope> <rows> <columns> <use>` for each OpTypeCooperativeMatrixKHR,
    and `muladd <A> <B> <C> <result> <M> <N> <K> <scope> <operands>` for each OpCooperativeMatrixMulAddKHR. A matrix
    whose component type the plan cannot name, or whose scope, size or use is not a constant, refuses the pack."""
    out, comps, consts, mats, typeof, muladds = set(), {}, {}, {}, {}, []
    for l in text.splitlines():
        m = re.match(r"\s*OpCapability (\w+)\s*$", l)
        if m:
            out.add("capability " + m.group(1))
            continue
        m = re.match(r"\s*(%\d+) = (Op\w+)\s*(.*)$", l)
        if not m:
            continue
        r, op, a = m.group(1), m.group(2), m.group(3).split()
        if op in ("OpTypeFloat", "OpTypeInt"):
            comps[r] = COMPONENTS.get((op,) + tuple(a))
        elif op == "OpConstant" and len(a) == 2 and re.fullmatch(r"\d+", a[1]):
            consts[r] = int(a[1])
        elif op == "OpTypeCooperativeMatrixKHR":
            if comps.get(a[0]) is None:
                raise PackError("a cooperative matrix of a component type a plan cannot name: " + l.strip())
            if any(x not in consts for x in a[1:]) or consts[a[4]] not in USES:
                raise PackError("a cooperative matrix whose scope, size or use is not a constant: " + l.strip())
            mats[r] = (comps[a[0]], consts[a[1]], consts[a[2]], consts[a[3]], consts[a[4]])
            out.add("matrix %s %d %d %d %s" % (mats[r][:4] + (USES[mats[r][4]],)))
        elif op == "OpCooperativeMatrixMulAddKHR":
            muladds.append((l, a))
        if not op.startswith("OpType") and a:
            typeof[r] = a[0]
    for l, a in muladds:
        t = [mats.get(a[0])] + [mats.get(typeof.get(x)) for x in a[1:4]]
        ops = a[4].split("|") if len(a) > 4 else []
        if None in t or len({x[1] for x in t}) != 1 or any(o not in OPERANDS for o in ops):
            raise PackError("a cooperative matrix multiply whose operands, scope or operand flags this tool does not "
                            "read: " + l.strip())
        res, ma, mb, mc = t
        out.add("muladd %s %s %s %s %d %d %d %d %d" % (ma[0], mb[0], mc[0], res[0], ma[2], mb[3], ma[3], res[1],
                                                       sum(OPERANDS[o] for o in ops)))
    return out


# The two bytes of the 16-bit float each byte decodes to, low and high: E4M3 values are all exact in 16 bits.
_HALF = [struct.pack("<e", fp8soft.reference_decode(b)) for b in range(256)]
_LOW, _HIGH = bytes(h[0] for h in _HALF), bytes(h[1] for h in _HALF)


def decoded_copy(weights):
    """The 16-bit copy that follows the recorded weights in weights.bin: byte k of the weights becomes the 16-bit
    float at bytes 2k and 2k + 1 of the copy, which is where fp8rewrite's loads through the copy read it."""
    out = bytearray(2 * len(weights))
    out[0::2] = weights.translate(_LOW)
    out[1::2] = weights.translate(_HIGH)
    return bytes(out)


def weights_bindings(lists):
    """The binding each pipeline's dispatches bind the weights to. One per pipeline, or the pack is refused: the
    rewrite redirects the loads of one variable."""
    found = {}
    for lst in lists:
        for line in lst:
            w = line.split()
            if w[0] == "dispatch":
                for b in w[5:]:
                    if b.split("=")[1] == "weights":
                        found.setdefault(int(w[1]), set()).add(int(b.split("=")[0]))
    for n, b in found.items():
        if len(b) != 1:
            raise PackError("pipeline %d binds the weights at %d bindings (%s)" % (n, len(b), sorted(b)))
    return {n: b.pop() for n, b in found.items()}


def parse_trace(cap):
    """The recording's resources, pipelines and per-frame operations, with every binding resolved to a pack name."""
    path = os.path.join(cap, "trace.log")
    if not os.path.exists(path):
        raise PackError("no trace.log in " + cap)
    b0 = open(os.path.join(cap, "buf-0.raw"), "rb").read()
    images, buffers, samplers, dsl, playout, pipelines, frames = {}, {}, {}, {}, {}, {}, []
    tensors = set()
    for l in open(path).read().splitlines():
        w = l.split()
        if not w:
            continue
        if w[0] == "image":
            m = re.match(r"image I(\d+) format=(\d+) (\d+)x(\d+)x1 mips=1 layers=1", l)
            if not m:
                raise PackError("image line not understood: " + l)
            images[int(m.group(1))] = tuple(int(x) for x in m.groups()[1:])
        elif w[0] == "buffer":
            m = re.match(r"buffer B(\d+) size=(\d+)", l)
            buffers[int(m.group(1))] = int(m.group(2))
        elif w[0] == "sampler":
            kv = dict(x.split("=") for x in w[2:])
            if (kv["u"], kv["v"]) != (kv["v"], kv["u"]) or kv["mip"] != "0" or kv["cmp"] != "0" or kv["aniso"] != "0":
                raise PackError("a sampler the runtime does not make: " + l)
            samplers[w[1]] = (kv["mag"], kv["min"], kv["u"])
        elif w[0] == "dsl":
            dsl[w[1]] = w[3:]
        elif w[0] == "pipeline-layout":
            sets = w[3].split("=")[1].split(",")
            if w[2] != "push=0" or len(sets) != 1:
                raise PackError("a pipeline layout with push constants or several sets: " + l)
            playout[w[1]] = sets[0]
        elif w[0] == "pipeline":
            kv = dict(x.split("=", 1) for x in w[2:])
            if kv["flags"] != "0x0" or kv["stageflags"] != "0x0" or kv["spec"] != "0" or \
                    kv["chain"] not in ("[]", "[s1000225001,]"):
                raise PackError("a pipeline option the runtime does not pass on: " + l)
            specs = []
            for b in dsl[playout[kv["layout"]]]:
                f = b.split(":")
                if f[2] != "n1":
                    raise PackError("an arrayed binding: " + l)
                specs.append("%s:%s" % (f[0][1:], f[1][1:]) + ((":" + f[3]) if len(f) > 3 else ""))
            pipelines[int(w[1])] = (kv["entry"], int(kv["subgroup"]), specs)
        elif w[0] == "frame":
            frames.append([])
        elif w[0] == "clear":
            if not frames or w[3:5] != ["0x0", "0x0"]:
                raise PackError("a clear outside a frame or to a value other than zero: " + l)
            frames[-1].append("clear %s" % w[1])
        elif w[0] == "copy-image":
            if not frames or w[4] != "regions=1":
                raise PackError("an image copy the runtime does not replay: " + l)
            frames[-1].append("copy %s %s %s" % (w[1], w[3], w[5].replace("x", " ")))
        elif w[0] in ("copy-buffer", "copy-buffer-to-image"):
            if len(frames) > 1:
                raise PackError("an upload after the first frame: " + l)
        elif w[0] == "dispatch":
            if not frames:
                raise PackError("a dispatch outside a frame: " + l)
            n = int(re.match(r"pipe-(\d+)", w[1]).group(1))
            grid = w[2].split("=")[1].split(",")
            if len(grid) != 3 or w[3] != "dyn=[]":
                raise PackError("a dispatch with dynamic offsets: " + l)
            binds = []
            for b in w[4:]:
                m = re.match(r"s0\.b(\d+)=(\w+):(\w+?)(?:\+(\d+)/(\d+))?$", b)
                if not m:
                    raise PackError("binding not understood: %s in %s" % (b, l))
                bi, _, res, off, rng = m.groups()
                if off is not None:
                    off, rng = int(off), int(rng)
                    if res == "B1" and off == 0 and rng > 1 << 60:
                        res = "scratch"
                    elif res == "B2" and off == 0 and rng > 1 << 60:
                        res = "weights"
                    elif res == "B0" and rng == 1472:
                        tensors.add(b0[off:off + rng])
                        res = "tensor"
                    elif res == "B0" and n == 192 and rng == 64:
                        amount, uv = struct.unpack_from("<fi", b0, off + 16)
                        if (amount, uv) not in SPLAT:
                            raise PackError("a splatting block with projAmount %g, flowIsUv %d" % (amount, uv))
                        res = SPLAT[(amount, uv)]
                    elif res == "B0" and (n, rng) in BLOCK:
                        res = BLOCK[(n, rng)]
                    elif res == "B0" and n < 191 and rng == 80:
                        res = "frame"
                    else:
                        raise PackError("a buffer binding of no known kind: %s in %s" % (b, l))
                elif not re.match(r"I\d+$|H(present|depth|motion|out|hudless)$", res):
                    raise PackError("a resource of no known kind: %s in %s" % (b, l))
                binds.append((bi, res))
            frames[-1].append(("dispatch", n, grid, binds))
        elif w[0] not in ("barrier", "dump", "view"):
            raise PackError("unknown trace line: " + l)
    if len(tensors) > 1:
        raise PackError("the tensor-size block differs between passes or frames (%d versions)" % len(tensors))
    return images, buffers, samplers, pipelines, frames, tensors


def op_text(op):
    if isinstance(op, str):
        return op
    return "dispatch %d %s %s" % (op[1], " ".join(op[2]), " ".join("%s=%s" % b for b in op[3]))


def two_lists(frames, hudless_frames=None):
    """The even and the odd frame's operation list, after checking every frame of a parity runs the same one."""
    if len(frames) < 4:
        raise PackError("the recording has %d frames; 4 or more are needed to see both lists twice" % len(frames))
    if hudless_frames is not None:
        # Where the second recording differs, per parity: (operation, binding or None for a copy's source) -> name.
        # A frame of that recording without the picture shows no difference, so the marks of all frames are joined.
        if len(hudless_frames) != len(frames):
            raise PackError("the two recordings differ in their number of frames")
        marks = [{}, {}]
        for k, (fa, fb) in enumerate(zip(frames, hudless_frames)):
            if len(fa) != len(fb):
                raise PackError("the two recordings differ in their operations")
            for o, (a, b) in enumerate(zip(fa, fb)):
                differ = PackError("the two recordings differ: %s / %s" % (op_text(a), op_text(b)))
                if isinstance(a, str) or isinstance(b, str):
                    if a.split()[:2] == ["copy", "Hpresent"] and b == a.replace("Hpresent", "Hhudless", 1):
                        marks[k & 1][(o, None)] = "Hscene"
                    elif a != b:
                        raise differ
                    continue
                if a[1:3] != b[1:3] or len(a[3]) != len(b[3]):
                    raise differ
                for i, (x, y) in enumerate(zip(a[3], b[3])):
                    if y == (x[0], "Hhudless") and x[1] == "Hpresent":
                        marks[k & 1][(o, i)] = "Hscene"
                    elif y == (x[0], "Hpresent") and x[1] == UI_STAND_IN:
                        marks[k & 1][(o, i)] = "Hui"
                    elif x != y:
                        raise differ
        if not marks[0] or marks[0] != marks[1]:
            raise PackError("the second recording attaches no HUD-less picture, or not in the same places on odd and "
                            "even frames")
        for k, f in enumerate(frames):
            for (o, i), name in marks[k & 1].items():
                op = f[o]
                if i is None:
                    f[o] = op.replace("Hpresent", name, 1)
                else:
                    op[3][i] = (op[3][i][0], name)
    texts = [[op_text(o) for o in f] for f in frames]
    lists = [texts[2], texts[1]]
    for k, t in enumerate(texts):
        if k and t != lists[k & 1]:
            d = next((i for i, (a, b) in enumerate(zip(t, lists[k & 1])) if a != b), min(len(t), len(lists[k & 1])))
            raise PackError("frame %d does not run the list of frame %d (first difference at operation %d)"
                            % (k, 2 - (k & 1), d))
    if texts[0] != lists[0]:
        raise PackError("the first frame does not run the even list")
    if lists[0] == lists[1]:
        raise PackError("the two lists are identical: this is not the library the runtime was written for")
    return lists


def pack_folder_allowed(out, repo_root):
    """Whether a pack may be written to the folder out: anywhere outside the repository, and inside it only in build/
    (build itself or below), which git ignores. A pack is AMD's shaders and weights and must never be committed.
    Both paths are resolved first (os.path.realpath), so a symbolic link outside the repository that points into it,
    and a path that leaves build/ through "..", are judged by where they really lead."""
    out = os.path.normcase(os.path.realpath(out))
    root = os.path.normcase(os.path.realpath(repo_root))
    try:
        if os.path.commonpath([out, root]) != root:
            return True
    except ValueError:      # another drive on Windows: not inside the repository
        return True
    build = os.path.join(root, "build")
    return os.path.commonpath([out, build]) == build


def refuse_folder(out):
    """Refuses a pack folder inside the repository but outside build/ (pack_folder_allowed). make_pack and write_pack
    call it before anything is read or written, so a refused folder is left as it was."""
    if not pack_folder_allowed(out, REPO_ROOT):
        raise PackError("%s is inside the repository but not under its build/ folder: a pack is AMD's shaders and "
                        "weights and must never be committed, so write it under build/ or outside the repository"
                        % out)


def material(cap, hudless_cap=None):
    """What a recording gives the pack writer (write_pack), for its one output size:
      shaders    {pipeline: the module as the library handed it to the driver}
      final      {pipeline: the module the recorded run compiled}, for those the recording has
      pipelines  {pipeline: (entry point, subgroup size, descriptor specs)}
      sampler    (mag filter, min filter, address mode), as the trace's text
      weights    the recorded weights; i12: the content of the library's 1x1 image; hudless: whether marked
      sizes      {(width, height): {"images": {n: (format, w, h)}, "scratch": bytes, "lists": [even, odd],
                                    "tensor": the 1,472-byte block}}
    tools/fsr4fi/static.py builds the same from the DLL file and a description (tools/fsr4fi/describe.py)."""
    images, buffers, samplers, pipelines, frames, tensors = parse_trace(cap)
    hud = parse_trace(hudless_cap)[4] if hudless_cap else None
    lists = two_lists(frames, hud)
    if len(set(samplers.values())) != 1:
        raise PackError("the library made %d different samplers; the runtime makes one" % len(set(samplers.values())))
    used = {r for l in lists for line in l for r in re.findall(r"=(\w+)", line)}
    if not tensors or "Hout" not in used:
        raise PackError("the recording binds no tensor-size block or writes no output")
    # The output size is the size of the library's copy of the shown picture into its history image.
    sizes = {tuple(l.split()[3:5]) for l in lists[0] if l.startswith(("copy Hpresent ", "copy Hscene "))}
    if len(sizes) != 1:
        raise PackError("the output size cannot be read from the copy of the shown picture")
    weights = open(os.path.join(cap, "buf-2.raw"), "rb").read()
    if len(weights) != buffers[2]:
        raise PackError("the weights dump is not the size of the weights buffer")
    shaders, final = {}, {}
    for n in sorted(pipelines):
        src = [f for f in os.listdir(cap) if f.startswith("pipe-%03d-" % n) and f.endswith(".spv")]
        if len(src) != 1:
            raise PackError("pipeline %d: %d recorded shaders" % (n, len(src)))
        shaders[n] = open(os.path.join(cap, src[0]), "rb").read()
        path = os.path.join(cap, "final-%03d.spv" % n)
        if os.path.exists(path):
            final[n] = open(path, "rb").read()
    size = tuple(int(x) for x in sizes.pop())
    return {"shaders": shaders, "final": final, "pipelines": pipelines, "sampler": next(iter(samplers.values())),
            "weights": weights, "i12": open(os.path.join(cap, "buf-4.raw"), "rb").read(), "hudless": hud is not None,
            "sizes": {size: {"images": images, "scratch": buffers[1], "lists": lists, "tensor": next(iter(tensors))}}}


def sized_names(size):
    """The plan and tensor file of one size in a pack with per-size plans."""
    return "plan-%dx%d.txt" % size, "tensor-%dx%d.bin" % size


def write_pack(mat, out, sizes=None):
    """Writes the pack of `mat` (what material() returns, or static.py builds) into the folder out.

    sizes None: the pack of one output size, as runtime/vk_fsr4fi.c has always read it (plan.txt, tensor.bin); `mat`
    must have exactly one. Else the sizes, each of `mat`, to write a plan-<W>x<H>.txt and tensor-<W>x<H>.bin for; the
    shaders, weights.bin and i12.bin are written once for all of them. That rests on the shaders and the weights not
    depending on the output size, which `mat` holds once and describe.py checks over the recordings. The binding the
    weights copy is read through is taken over the lists of every size of `mat` (weights_bindings refuses a pipeline
    that binds the weights at two), so a pipeline's shader is the same whichever sizes are written."""
    refuse_folder(out)
    weights = mat["weights"]
    if len(weights) % 4:
        raise PackError("the weights are %d bytes, not a whole number of 32-bit words: the 16-bit copy after them is "
                        "addressed by word" % len(weights))
    if sizes is None:
        if len(mat["sizes"]) != 1:
            raise PackError("a pack without per-size plans is for one size; the material has %d" % len(mat["sizes"]))
        chosen = list(mat["sizes"])
    else:
        chosen = list(sizes)
        unknown = [s for s in chosen if s not in mat["sizes"]]
        if unknown or not chosen or len(set(chosen)) != len(chosen):
            raise PackError("sizes to write: %s; the material has %s" % (chosen, sorted(mat["sizes"])))
    copy_at = len(weights) // 4                     # the word the 16-bit copy starts at
    bound = weights_bindings([lst for s in mat["sizes"].values() for lst in s["lists"]])
    os.makedirs(out, exist_ok=True)
    # The notice first: from here on AMD's shaders are written into the folder, and material refused part-way leaves
    # those it had written, so no file of AMD's is ever there without it.
    open(os.path.join(out, "AMD-LICENSE.txt"), "wb").write((AMD_NOTICE_HEAD + "\n" + AMD_NOTICE + "\n").encode())
    verified = copying = 0
    pipe_lines = []
    needs = set()
    with tempfile.TemporaryDirectory() as t:
        for n in sorted(mat["pipelines"]):
            entry, subgroup, specs = mat["pipelines"][n]
            src = os.path.join(t, "pipe-%03d.spv" % n)
            open(src, "wb").write(mat["shaders"][n])
            dst = os.path.join(out, "p%03d.spv" % n)
            # The recorded run compiled the rewrite without the copy: AMD's library binds its own weights, without one.
            applied = rewrite_shader(src, dst)
            if n in mat["final"]:
                if mat["final"][n] != open(dst, "rb").read():
                    raise PackError("pipeline %d: our rewrite is not the shader the recorded run compiled; a recording "
                                    "made before a change to the rewrites must be made again (tools/fsr4fi/README.md)"
                                    % n)
                verified += 1
            if "fp8" in applied and n in bound:
                rewrite_shader(src, dst, bound[n], copy_at)
                copying += 1
            needs |= module_needs(drop_float8_declaration(dst))
            specs = " ".join(re.sub(r":S\d+$", ":S0", s) for s in specs)
            pipe_lines.append("pipeline %d p%03d.spv %s %d %s" % (n, n, entry, subgroup, specs))
    for kind in ("capability", "matrix", "muladd"):     # before the lists, which a cut-short file loses first
        pipe_lines.extend(sorted(l for l in needs if l.startswith(kind + " ")))
    for size in chosen:
        s = mat["sizes"][size]
        plan_name, tensor_name = sized_names(size) if sizes is not None else ("plan.txt", "tensor.bin")
        plan = ["fsr4fi-pack %d" % VERSION, "size %d %d" % size, "sampler S0 %s %s %s" % tuple(mat["sampler"])]
        for k in sorted(s["images"]):
            plan.append("image I%d %d %d %d" % ((k,) + tuple(s["images"][k])))
        plan.append("buffer scratch %d" % s["scratch"])
        plan.append("buffer weights %d weights.bin" % (3 * len(weights)))      # the bytes, then two bytes for each
        plan.append("imagedata I12 i12.bin")
        plan.append("const tensor " + tensor_name)
        if any(" Hui" in l or "=Hui" in l for lst in s["lists"] for l in lst):
            plan.append(f"standin Hui {UI_STAND_IN}")
        plan.extend(pipe_lines)
        for i in (0, 1):
            plan.append("list %d" % i)
            plan.extend(s["lists"][i])
        open(os.path.join(out, tensor_name), "wb").write(s["tensor"])
        # LF on every system: a description (describe.py) holds the SHA-256 of these bytes.
        open(os.path.join(out, plan_name), "w", newline="\n").write("\n".join(plan) + "\n")
    open(os.path.join(out, "weights.bin"), "wb").write(weights + decoded_copy(weights))
    open(os.path.join(out, "i12.bin"), "wb").write(mat["i12"])
    return {"pipelines": len(mat["pipelines"]), "verified": verified, "copying": copying,
            "operations": [len(l) for l in mat["sizes"][chosen[0]]["lists"]], "hudless": mat["hudless"]}


def make_pack(cap, out, hudless_cap=None, sized=False):
    """The pack of one recording (with its HUD-less recording). sized: name its plan and tensor files by the size, as
    in a pack with per-size plans (static.py writes those), instead of plan.txt and tensor.bin."""
    refuse_folder(out)
    mat = material(cap, hudless_cap)
    return write_pack(mat, out, list(mat["sizes"]) if sized else None)


if __name__ == "__main__":
    a = sys.argv[1:]
    hudless = None
    if "--hudless" in a:
        i = a.index("--hudless")
        hudless = a[i + 1]
        del a[i:i + 2]
    sized = "--sized" in a
    if sized:
        a.remove("--sized")
    if len(a) != 2:
        sys.exit(__doc__)
    try:
        r = make_pack(a[0], a[1], hudless, sized)
    except (PackError, fp8rewrite.RewriteError, i64tex_rewrite.RewriteError, halfimage_rewrite.RewriteError) as x:
        sys.exit("mkpack: " + str(x))
    print("mkpack: %(pipelines)d pipelines (%(verified)d checked against the recorded run, %(copying)d loading the "
          "decoded weights), lists of %(operations)s operations, HUD-less bindings marked: %(hudless)s" % r)
