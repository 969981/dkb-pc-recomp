"""Rewrites a SPIR-V module that uses 8-bit float (E4M3) cooperative matrices into one for a GPU without the 8-bit float
instructions, converting in software (fp8soft.py) where such a matrix meets memory.

    python3 fp8rewrite.py in.spv out.spv [<weights binding> <copy offset in 32-bit words>]
        exit 0: rewritten, 3: the module has no 8-bit float type (copied)

Inside the shader the 8-bit float matrices become 16-bit float matrices: every E4M3 value is exact in 16 bits, so the
multiplies see the values they saw before. What changes, and nothing else:
  - `OpTypeFloat 8 Float8E4M3EXT` becomes `OpTypeFloat 16`; when the module has a 16-bit float type already, the two
    are folded into one by `merge_types`, and so are the matrix and function types that become equal;
  - `OpCooperativeMatrixLoadKHR` of such a matrix loads the same bytes as an 8-bit unsigned integer matrix and decodes
    them (fp8soft.decode);
  - `OpCooperativeMatrixStoreKHR` of such a matrix stores the bytes its value was made from (shortcut 1 below);
  - `OpFConvert` from a 32-bit float matrix to such a matrix encodes (fp8soft.encode), then decodes the bytes again;
  - `OpFConvert` from such a matrix to a 32-bit float matrix stays, now a conversion from 16 bits;
  - `OpCooperativeMatrixMulAddKHR` stays, its 8-bit operands now 16-bit float matrices;
  - the Float8 capabilities and the SPV_EXT_float8 extension are dropped, Int8 and Float16 are declared.

With a weights binding and a copy offset K (mkpack.py does this for the pack's shaders), a load of such a matrix from
the variable with that binding reads the matrix already decoded, from the 16-bit copy of the buffer that mkpack.py
appends to weights.bin at 32-bit word K (one 16-bit float per byte), instead of reading the bytes and decoding them.
Decoding the weights at every load took 1.4 ms of the 5.5 ms a frame the passes took (docs/dkb-framegen.md).
Recordings use the rewrite without the copy, because AMD's library uploads its own weights.

Shortcuts and the assumptions they rest on; each is also checked where its code is, and stops the rewrite when it does
not hold:
  1. A store writes the bytes its value was made from instead of encoding the value again: right only when the value
     is the direct result of a load of bytes or of a conversion (a loaded 0x7F decodes to 480, which would encode
     back as 0x7E). Every store in the passes stores a conversion.
  2. A load from the weights buffer reads the copy at word 2i + K with the stride doubled: right only when the
     pointer is one OpAccessChain into the buffer's array of 32-bit words (index i), the array starts the buffer and
     the buffer is never written (NonWritable), so the copy mkpack.py wrote stays the decoded bytes. mkpack.py refuses
     a buffer that is not a whole number of words.
  3. The doubled stride: SPV_KHR_cooperative_matrix counts the Stride operand in elements of the array the pointer
     points into, not of the matrix ("RESOLVED: Stride is in elements of the pointee type (which can be different
     than the matrix component type)"), and takes row r (RowMajorKHR) or column c (ColumnMajorKHR) from contiguous
     locations starting at Pointer[r * Stride] or Pointer[c * Stride]. Byte j of a row of bytes at word i + r * S is
     byte 4i + 4rS + j of the buffer; its 16-bit value sits at byte 4K + 8i + 8rS + 2j, which is element j of a row of
     16-bit floats at word (2i + K) + r * 2S. The same holds for columns. Other layouts are refused.
Any other instruction that produces or consumes an 8-bit float matrix, apart from variables, copies and function
plumbing, stops the rewrite with an error naming it: the 16 passes of frame generation 4.0.2 use only the shapes
above, and a new shape must be looked at, not guessed.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

import fp8soft

PLUMBING = {"OpLoad", "OpStore", "OpVariable", "OpCopyObject", "OpFunctionParameter", "OpFunctionCall", "OpReturnValue",
            "OpCompositeConstruct", "OpCompositeExtract", "OpPhi", "OpCooperativeMatrixLoadKHR",
            "OpCooperativeMatrixStoreKHR", "OpName", "OpMemberName", "OpDecorate", "OpCooperativeMatrixLengthKHR",
            "OpAccessChain", "OpFunction", "OpSelect", "OpUndef", "OpConstantNull"}
# Types SPIR-V lets a module declare twice with the same operands; every other type must be declared once.
AGGREGATES = {"OpTypeStruct", "OpTypeArray", "OpTypeRuntimeArray", "OpTypePointer", "OpTypeForwardPointer"}
ID = re.compile(r"%[\w.]+")
STRING = re.compile(r'("(?:[^"\\]|\\.)*")')


class RewriteError(Exception):
    pass


FLOAT8_DECLARATION = re.compile(r'\s*(?:OpCapability (?:Float8EXT|Float8CooperativeMatrixEXT)|'
                                r'OpExtension "SPV_EXT_float8")\s*$')


def drop_unused_float8(text):
    """A module's text without its 8-bit float declarations (the Float8EXT and Float8CooperativeMatrixEXT capabilities
    and the SPV_EXT_float8 extension) when it has no 8-bit float type, else the text as it is. AMD's library declares
    them in shaders that use no such type, and a device without VK_EXT_shader_float8 cannot take the capability.
    Assumption: a capability or extension that no type or instruction of the module needs changes nothing the driver
    compiles. mkpack.py applies this to the shaders it writes into a pack; rewrite_text drops the same lines from a
    module whose 8-bit float type it replaces."""
    if re.search(r"^\s*%[\w.]+ = OpTypeFloat 8\b", text, re.M):
        return text
    return "".join(l for l in text.splitlines(keepends=True) if not FLOAT8_DECLARATION.match(l))


def merge_types(lines):
    """Folds every type declaration that equals an earlier one (other than the aggregates and pointers SPIR-V lets a
    module repeat) into that earlier one: its line goes, its id becomes the earlier id everywhere, and its OpName goes.

    The 8-bit float type becomes `OpTypeFloat 16`, so in a module with a 16-bit float type already (passes 156 and 186)
    the two are equal, and so are the matrix types built on them and the function types built on those. The earlier
    declaration is kept whichever of the two came first, so no id is used before its declaration. Only the text outside
    string literals is renamed.
    """
    ren, seen, kept = {}, {}, []
    sub = lambda s: ID.sub(lambda m: ren.get(m.group(0), m.group(0)), s)
    for l in lines:
        m = re.match(r"\s*(%[\w.]+) = (OpType\w+)(.*)$", l)
        if m and m.group(2) not in AGGREGATES:
            key = (m.group(2),) + tuple(sub(m.group(3)).split())
            if key in seen:
                ren[m.group(1)] = seen[key]
                continue
            seen[key] = m.group(1)
        kept.append(l)
    if not ren:
        return lines
    out = []
    for l in kept:
        m = re.match(r"\s*(Op\w+)\s+(%[\w.]+)", l)
        if m and m.group(2) in ren:
            if m.group(1) in ("OpName", "OpMemberName"):
                continue
            if m.group(1).startswith(("OpDecorate", "OpMemberDecorate")):
                raise RewriteError("a decoration on a type that is merged into another: " + l.strip())
        out.append("".join(p if i % 2 else sub(p) for i, p in enumerate(STRING.split(l))))
    return out


def weights_variable(defop, decos, binding):
    """The variable at `binding` of set 0, after checking that the copy's addressing holds for it (shortcut 2): a
    storage buffer whose block holds one array of 32-bit words, at offset 0 with a stride of 4 bytes, never written.
    Returns the variable and its word type."""
    def need(ok, what):
        if not ok:
            raise RewriteError("the weights buffer (binding %d) is not %s" % (binding, what))
    vs = [d[0] for d in decos if d[1:] == ["Binding", str(binding)]]
    need(len(vs) == 1, "one variable of the module (%d have its binding)" % len(vs))
    v = vs[0]
    need([v, "DescriptorSet", "0"] in decos, "in descriptor set 0")
    op, rest = defop.get(v, ("", ""))
    need(op == "OpVariable" and rest.split()[1:] == ["StorageBuffer"], "a storage buffer variable")
    ptr = defop.get(rest.split()[0], ("", ""))
    block = ptr[1].split()[-1] if ptr[0] == "OpTypePointer" else None
    sop, srest = defop.get(block, ("", ""))
    need(sop == "OpTypeStruct" and len(srest.split()) == 1, "a block of one member")
    arr = srest.split()[0]
    aop, arest = defop.get(arr, ("", ""))
    word = arest.split()[0] if aop == "OpTypeRuntimeArray" else None
    need(defop.get(word, ("", ""))[0] == "OpTypeInt" and defop[word][1].split()[0] == "32",
         "a block holding an array of 32-bit words")
    need([arr, "ArrayStride", "4"] in decos, "an array with a stride of 4 bytes")
    need([block, "0", "Offset", "0"] in decos, "a block whose array starts at offset 0")
    need([block, "0", "NonWritable"] in decos or [v, "NonWritable"] in decos,
         "read-only (NonWritable): the copy would not follow a write to it")
    return v, word


def rewrite_text(text, weights_binding=None, copy_at=None):
    if (weights_binding is None) != (copy_at is None):
        raise RewriteError("a weights binding and a copy offset go together")
    if copy_at is not None and not (0 < copy_at and 3 * copy_at < 1 << 31):
        raise RewriteError("a copy offset of %r words: the indices 2i + K must stay below 2^31" % copy_at)
    lines = text.splitlines()
    ids = ID.findall
    fp8 = [m.group(1) for l in lines for m in [re.match(r"\s*(%[\w.]+) = OpTypeFloat 8 ", l)] if m]
    if not fp8:
        return None
    if len(fp8) != 1:
        raise RewriteError("more than one 8-bit float type")
    fp8 = fp8[0]

    scalars, consts, mats, typeof, defop, decos = {}, {}, {}, {}, {}, []
    for l in lines:
        m = re.match(r"\s*(%[\w.]+) = (Op\w+)\s*(.*)$", l)
        if not m:
            d = re.match(r"\s*(?:OpDecorate|OpMemberDecorate)\s+(.*)$", l)
            if d:
                decos.append(d.group(1).split())
            continue
        r, op, rest = m.groups()
        defop[r] = (op, rest)
        if op == "OpTypeInt":
            w, sg = rest.split()
            scalars.setdefault({("8", "0"): "u8", ("32", "0"): "u32"}.get((w, sg), "i%s_%s" % (w, sg)), r)
        elif op == "OpTypeFloat" and r != fp8:
            scalars.setdefault("f" + rest.split()[0], r)
        elif op == "OpConstant":
            t, v = rest.split()[:2]
            consts[r] = (t, v)
        elif op == "OpTypeCooperativeMatrixKHR":
            comp, scope, rows, cols, use = rest.split()
            mats[r] = (comp, scope, rows, cols, use)
        elif not op.startswith("OpType") and ids(rest):
            typeof[r] = ids(rest)[0]
    f8mats = {k for k, v in mats.items() if v[0] == fp8}
    if not f8mats:
        raise RewriteError("an 8-bit float type but no matrix of it")
    shapes = {v[1:4] for k, v in mats.items() if k in f8mats}
    if len(shapes) != 1:
        raise RewriteError("8-bit float matrices of more than one shape")
    scope, rows, cols = shapes.pop()
    use_of = lambda t: int(consts[mats[t][4]][1])
    kind_of = {v: k for k, v in scalars.items()}
    # The 8-bit float type's id becomes the 16-bit float type, unless the module has one (merge_types folds the two).
    scalars.setdefault("f16", fp8)
    e = fp8soft.Emit(scope=scope, rows=rows, cols=cols,
                     scalars={k: v for k, v in scalars.items() if k in ("u8", "u32", "f32", "f16")})
    for cid, (t, v) in consts.items():
        if t == scalars.get("u32") and v.isdigit():
            e.use_ids.setdefault(int(v), cid)
    for t, (comp, sc, ro, co, use) in mats.items():
        if (sc, ro, co) == (scope, rows, cols):
            kind = "f16" if comp == fp8 else kind_of.get(comp)
            if kind in ("u8", "u32", "f32", "f16"):
                e.known.setdefault(("mat", kind, use_of(t)), t)
    weights = weights_variable(defop, decos, weights_binding) if weights_binding is not None else None

    def word_const(t, v):
        """A scalar constant of type t for the copy's address arithmetic."""
        key = ("copy", t, v)
        if key not in e.known:
            e.known[key] = e.fresh("sk")
            e.decls.append("%s = OpConstant %s %d" % (e.known[key], t, v))
        return e.known[key]

    def int32(x, what, line):
        t = typeof.get(x) or consts.get(x, (None,))[0]
        if defop.get(t, ("", ""))[0] != "OpTypeInt" or defop[t][1].split()[0] != "32":
            raise RewriteError("%s is not a 32-bit integer: %s" % (what, line.strip()))
        return t

    out, first_fn, first_type = [], None, None
    sites = {"encode": 0, "decode": 0, "muladd": 0, "load": 0, "copy": 0, "store": 0}
    raw = {}                    # id of an 8-bit matrix value -> id of the bytes it was made from (shortcut 1)
    caps_done = False
    for l in lines:
        m = re.match(r"(\s*)(?:(%[\w.]+) = )?(Op\w+)\s*(.*)$", l)
        if not m:
            out.append(l)
            continue
        ind, r, op, rest = m.groups()
        if op == "OpCapability" and rest.strip() in ("Float8EXT", "Float8CooperativeMatrixEXT"):
            continue
        if op == "OpExtension" and "SPV_EXT_float8" in rest:
            continue
        if op == "OpCapability" and not caps_done:
            caps_done = True
            for cap in ("Int8", "Float16"):     # the byte matrices, and the 16-bit matrices the 8-bit ones become
                if not any(re.match(r"\s*OpCapability %s\s*$" % cap, x) for x in lines):
                    out.append(ind + "OpCapability " + cap)
        if first_type is None and op.startswith("OpType"):
            first_type = len(out)
        if op == "OpFunction" and first_fn is None:
            first_fn = len(out)
        if r == fp8:
            out.append("%s%s = OpTypeFloat 16" % (ind, fp8))
            continue
        a = ids(rest)
        if fp8 in a and op not in ("OpTypeCooperativeMatrixKHR", "OpName"):
            # a scalar 8-bit float (a constant, a pointer to one) would keep its bits as a 16-bit float
            raise RewriteError("the 8-bit float type used other than in a matrix type: " + l.strip())
        e.body = []
        if op == "OpCooperativeMatrixLoadKHR" and a[0] in f8mats:
            use = use_of(a[0])
            toks = rest.split()         # type, pointer, layout, stride, memory operands
            if weights is not None:
                # Shortcut 2: only a pointer traced to its variable can be told to point into the weights buffer.
                chain = defop.get(toks[1], ("", ""))
                ca = ids(chain[1])
                if chain[0] != "OpAccessChain" or defop.get(ca[1], ("",))[0] != "OpVariable":
                    raise RewriteError("a load of an 8-bit float matrix through a pointer that is not one access "
                                       "chain on a variable: " + l.strip())
                if ca[1] == weights[0]:
                    ptr = defop.get(ca[0], ("", ""))[1].split()
                    if len(ca) != 4 or consts.get(ca[2], (None, None))[1] != "0" or ptr != ["StorageBuffer",
                                                                                             weights[1]]:
                        raise RewriteError("a load from the weights buffer that is not one index into its array of "
                                           "words: " + l.strip())
                    if len(toks) < 4 or consts.get(toks[2], (None, None))[1] not in ("0", "1"):
                        raise RewriteError("a load from the weights buffer in a layout other than row or column "
                                           "major, or without a stride: " + l.strip())
                    it = int32(ca[3], "the index of a load from the weights buffer", l)
                    stt = int32(toks[3], "the stride of a load from the weights buffer", l)
                    # Word 2i + K in the index's own type: i is below K (the words recorded), so 2i + K < 3K < 2^31
                    # even when the type is signed (checked above). Shortcut 3: the stride counts words, so 2S.
                    i2, i3, np, st = e.fresh("si"), e.fresh("si"), e.fresh("sp"), e.fresh("ss")
                    out.append("%s%s = OpIMul %s %s %s" % (ind, i2, it, ca[3], word_const(it, 2)))
                    out.append("%s%s = OpIAdd %s %s %s" % (ind, i3, it, i2, word_const(it, copy_at)))
                    out.append("%s%s = OpAccessChain %s %s %s %s" % (ind, np, ca[0], ca[1], ca[2], i3))
                    out.append("%s%s = OpIMul %s %s %s" % (ind, st, stt, toks[3], word_const(stt, 2)))
                    out.append("%s%s = OpCooperativeMatrixLoadKHR %s" % (ind, r, " ".join([a[0], np, toks[2], st]
                                                                                           + toks[4:])))
                    sites["copy"] += 1
                    continue
            b = e.fresh("ld")
            out.append("%s%s = OpCooperativeMatrixLoadKHR %s %s" % (ind, b, e.mat("u8", use), " ".join(toks[1:])))
            res = fp8soft.decode(e, b, use, "f16", use)
            out.extend(ind + x for x in e.body)
            out.append("%s%s = OpCopyObject %s %s" % (ind, r, a[0], res))
            raw[r] = b
            sites["load"] += 1
            continue
        if op == "OpCooperativeMatrixStoreKHR" and typeof.get(a[1]) in f8mats:
            # Shortcut 1: the bytes the value came from, which encoding the decoded value would not always give back.
            if a[1] not in raw:
                raise RewriteError("a store of an 8-bit float matrix that is not the result of a load of bytes or of "
                                   "a conversion: " + l.strip())
            toks = rest.split()         # pointer, object, layout, stride, memory operands
            out.append("%sOpCooperativeMatrixStoreKHR %s" % (ind, " ".join([toks[0], raw[a[1]]] + toks[2:])))
            sites["store"] += 1
            continue
        if op == "OpFConvert" and a[0] in f8mats:
            st = typeof[a[1]]
            if kind_of.get(mats[st][0]) != "f32":
                raise RewriteError("conversion to 8-bit float from a matrix that is not 32-bit float: " + l.strip())
            use = use_of(a[0])
            b = fp8soft.encode(e, a[1], use_of(st), use)
            res = fp8soft.decode(e, b, use, "f16", use)
            out.extend(ind + x for x in e.body)
            out.append("%s%s = OpCopyObject %s %s" % (ind, r, a[0], res))
            raw[r] = b
            sites["encode"] += 1
            continue
        if op == "OpFConvert" and typeof.get(a[1]) in f8mats:
            if kind_of.get(mats[a[0]][0]) != "f32":
                raise RewriteError("conversion from 8-bit float to an unexpected type: " + l.strip())
            out.append(l)               # now a conversion from 16 to 32 bits, exact
            sites["decode"] += 1
            continue
        if op == "OpCooperativeMatrixMulAddKHR":
            if typeof.get(a[3]) in f8mats or a[0] in f8mats:
                raise RewriteError("an 8-bit float accumulator: " + l.strip())
            sites["muladd"] += 1
            out.append(l)
            continue
        touches = any((x in f8mats) or (typeof.get(x) in f8mats) for x in a)
        if touches and not op.startswith("OpType") and op not in PLUMBING:
            raise RewriteError("an 8-bit float matrix in an instruction the rewrite does not know: " + l.strip())
        out.append(l)
    out[first_fn:first_fn] = ["         " + d for d in e.decls]
    out[first_type:first_type] = ["               " + d for d in e.decor]
    return "\n".join(merge_types(out)) + "\n", sites


def rewrite_file(src, dst, weights_binding=None, copy_at=None):
    text = subprocess.run(["spirv-dis", src], capture_output=True, text=True, check=True).stdout
    res = rewrite_text(text, weights_binding, copy_at)
    if res is None:
        shutil.copyfile(src, dst)
        return None
    new, sites = res
    with tempfile.NamedTemporaryFile("w", suffix=".spvasm", delete=False) as f:
        f.write(new)
    r = subprocess.run(["spirv-as", "--target-env", "vulkan1.3", "-o", dst, f.name], capture_output=True, text=True)
    if r.returncode:   # the text stays for a look, and the error names it
        raise RewriteError("spirv-as: %s (text kept in %s)" % (r.stderr.strip()[:300], f.name))
    os.unlink(f.name)
    return sites


if __name__ == "__main__":
    if len(sys.argv) not in (3, 5):
        sys.exit(__doc__)
    copy = (int(sys.argv[3]), int(sys.argv[4])) if len(sys.argv) == 5 else (None, None)
    try:
        s = rewrite_file(sys.argv[1], sys.argv[2], *copy)
    except RewriteError as x:
        print("fp8rewrite: %s" % x, file=sys.stderr)
        sys.exit(1)
    if s is None:
        sys.exit(3)
    print("fp8rewrite: %s" % " ".join("%s=%d" % kv for kv in sorted(s.items())))
