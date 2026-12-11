"""Rewrites a SPIR-V module that fetches from a sampled image whose sampled type is a 64-bit integer.

    python3 i64tex_rewrite.py in.spv out.spv        exit 0: rewritten, 3: nothing to do (copied)

AMD's frame generation 4.0.2 creates these images as R32G32_UINT (seen in a trace of its Vulkan calls) and declares
them to the shader as 64-bit, which is not valid Vulkan and crashes RADV 26.3.1 when it compiles the fetch. The
rewrite declares what the image really is, a 32-bit unsigned image, and builds the 64-bit value from its two
components: red is the low word and green the high word, the layout the provider's own 64-bit storage writes give
the same image (little-endian).
Only OpImageFetch followed by OpCompositeExtract of component 0 is handled; any other use of such an image stops
the rewrite with an error.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile


class RewriteError(Exception):
    pass


def rewrite_text(text):
    lines = text.splitlines()
    t64 = {m.group(1) for l in lines for m in [re.match(r"\s*(%[\w.]+) = OpTypeInt 64 [01]\s*$", l)] if m}
    imgs = {m.group(1): m.group(2) for l in lines
            for m in [re.match(r"\s*(%[\w.]+) = OpTypeImage (%[\w.]+) \w+ \d+ \d+ \d+ 1 ", l)]
            if m and m.group(2) in t64}
    if not imgs:
        return None
    find = lambda pat: next((m.group(1) for l in lines for m in [re.match(pat, l)] if m), None)
    u32 = find(r"\s*(%[\w.]+) = OpTypeInt 32 0\s*$")
    if not u32:
        raise RewriteError("no 32-bit unsigned type")
    v4 = find(r"\s*(%[\w.]+) = OpTypeVector " + re.escape(u32) + r" 4\s*$")
    typeof, out, n, new_types = {}, [], 0, []
    if not v4:
        v4 = "%i64tex_v4uint"
        new_types.append("%s = OpTypeVector %s 4" % (v4, u32))
    pending = {}      # fetch result id -> (uint vector id, 64-bit type)
    for l in lines:
        m = re.match(r"(\s*)(?:(%[\w.]+) = )?(Op\w+)\s*(.*)$", l)
        if not m:
            out.append(l)
            continue
        ind, r, op, rest = m.groups()
        a = re.findall(r"%[\w.]+", rest)
        if r in imgs and op == "OpTypeImage":
            out.append(l.replace("OpTypeImage " + imgs[r], "OpTypeImage " + u32, 1))
            if new_types:
                out[-1:-1] = [ind + t for t in new_types]
                new_types = []
            continue
        if r and a and not op.startswith("OpType"):
            typeof[r] = a[0]
        if op == "OpImageFetch" and typeof.get(a[1]) in imgs:
            out.append("%s%s_u = OpImageFetch %s %s" % (ind, r, v4, rest.split(None, 1)[1]))
            pending[r] = imgs[typeof[a[1]]]
            continue
        if op == "OpCompositeExtract" and len(a) > 1 and a[1] in pending:
            if rest.split()[2:] != ["0"]:
                raise RewriteError("a component other than 0 of a 64-bit fetch: " + l.strip())
            src, t = a[1], pending[a[1]]
            out += ["%s%s_lo = OpCompositeExtract %s %s_u 0" % (ind, r, u32, src),
                    "%s%s_hi = OpCompositeExtract %s %s_u 1" % (ind, r, u32, src),
                    "%s%s_lo64 = OpUConvert %s %s_lo" % (ind, r, t, r),
                    "%s%s_hi64 = OpUConvert %s %s_hi" % (ind, r, t, r),
                    "%s%s_sh = OpShiftLeftLogical %s %s_hi64 %%i64tex_32" % (ind, r, t, r),
                    "%s%s = OpBitwiseOr %s %s_sh %s_lo64" % (ind, r, t, r, r)]
            n += 1
            continue
        known = ("OpTypeSampledImage", "OpTypePointer", "OpLoad", "OpVariable", "OpImageFetch", "OpImageQuerySizeLod",
                 "OpImageQuerySize", "OpImage", "OpName", "OpDecorate")
        if any(x in pending for x in a) or (op not in known and any(typeof.get(x) in imgs for x in a)):
            raise RewriteError("a use of a 64-bit sampled image the rewrite does not know: " + l.strip())
        out.append(l)
    # the shift amount constant, after the first use site's types exist: right before the first function
    first_fn = next(i for i, l in enumerate(out) if re.match(r"\s*%[\w.]+ = OpFunction ", l))
    out.insert(first_fn, " %%i64tex_32 = OpConstant %s 32" % u32)
    return "\n".join(out) + "\n", n


def rewrite_file(src, dst):
    text = subprocess.run(["spirv-dis", src], capture_output=True, text=True, check=True).stdout
    res = rewrite_text(text)
    if res is None:
        shutil.copyfile(src, dst)
        return None
    with tempfile.NamedTemporaryFile("w", suffix=".spvasm", delete=False) as f:
        f.write(res[0])
    r = subprocess.run(["spirv-as", "--target-env", "vulkan1.3", "-o", dst, f.name], capture_output=True, text=True)
    if r.returncode:   # the text stays for a look, and the error names it
        raise RewriteError("spirv-as: %s (text kept in %s)" % (r.stderr.strip()[:300], f.name))
    os.unlink(f.name)
    return res[1]


if __name__ == "__main__":
    try:
        n = rewrite_file(sys.argv[1], sys.argv[2])
    except RewriteError as x:
        print("i64tex_rewrite: %s" % x, file=sys.stderr)
        sys.exit(1)
    if n is None:
        sys.exit(3)
    print("i64tex_rewrite: fetches=%d" % n)
