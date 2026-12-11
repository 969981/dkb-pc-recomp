"""Rewrites a SPIR-V module whose images have a 16-bit float sampled type so that a conformant Vulkan driver accepts it.

    python3 halfimage_rewrite.py in.spv out.spv      exit 0: rewritten, 3: the module has no such image (copied)

AMD's frame generation 4.0.2 ships such shaders (`OpTypeImage %half 2D ... Unknown`). Vulkan requires the sampled type
to be a 32-bit int, 64-bit int or 32-bit float (VUID-StandaloneSpirv-OpTypeImage-04656); RADV crashes on the module.

The rewrite keeps the meaning: the image's sampled type becomes 32-bit float, a value written to it is converted from
half to float just before the write, and a value read from it is read as float and converted back to half under the
original result id. A storage image's texel conversion to its format happens in the driver either way.

Assumption, checked here: the image operand of every access to such an image is a value whose type is the image type
(or a sampled image of it), found through the instruction that produced it. An access whose operand type cannot be
found stops the rewrite with an error.
"""
import struct
import sys

OP_TYPE_FLOAT, OP_TYPE_VECTOR, OP_TYPE_IMAGE, OP_TYPE_SAMPLED_IMAGE, OP_FUNCTION = 22, 23, 25, 27, 54
OP_IMAGE_WRITE, OP_FCONVERT = 99, 115
READS = (87, 88, 95, 96, 98)     # sample implicit and explicit lod, fetch, gather, read


class RewriteError(Exception):
    pass


def rewrite_words(w):
    """w: the module's words. Returns (new words, counts) or None when the module has no half-float image."""
    w = list(w)
    if len(w) < 5 or w[0] != 0x07230203:
        raise RewriteError("not a SPIR-V module")
    half = flt = 0
    vec, vec_of, types, sampled_of = {}, {}, set(), {}
    first_function = after_half = 0
    i = 5
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        if n == 0 or i + n > len(w):
            raise RewriteError("truncated instruction at word %d" % i)
        if 19 <= op <= 33:
            types.add(w[i + 1])
        if op == OP_TYPE_FLOAT and n == 3 and w[i + 2] == 16:
            half, after_half = w[i + 1], i + n
        if op == OP_TYPE_FLOAT and n == 3 and w[i + 2] == 32:
            flt = w[i + 1]
        if op == OP_TYPE_VECTOR:
            vec[(w[i + 2], w[i + 3])] = w[i + 1]
            vec_of[w[i + 1]] = (w[i + 2], w[i + 3])
        if op == OP_TYPE_SAMPLED_IMAGE:
            sampled_of[w[i + 1]] = w[i + 2]
        if op == OP_FUNCTION and not first_function:
            first_function = i
        i += n
    if not half or not first_function:
        return None
    half_images = set()
    i = 5
    while i < first_function:
        if (w[i] & 0xffff) == OP_TYPE_IMAGE and w[i + 2] == half:
            half_images.add(w[i + 1])
        i += w[i] >> 16
    if not half_images:
        return None

    # The type of every value: an instruction with a result type has it in word 1 and its result id in word 2.
    type_of = {}
    i = first_function
    while i < len(w):
        if (w[i] >> 16) >= 3 and w[i + 1] in types:
            type_of[w[i + 2]] = w[i + 1]
        i += w[i] >> 16

    def on_half_image(value):
        ty = type_of.get(value)
        if ty is None:
            raise RewriteError("an image access whose image operand %%%d has no known type" % value)
        return sampled_of.get(ty, ty) in half_images

    bound = [w[3]]

    def new_id():
        bound[0] += 1
        return bound[0] - 1

    # A module without a 32-bit float type gets one right after its half type, so that it precedes the image types.
    new_types = []
    add_float = not flt
    if add_float:
        flt = new_id()

    def as_float(ty):   # the 32-bit float counterpart of a half or half-vector type
        if ty == half:
            return flt
        if ty not in vec_of or vec_of[ty][0] != half:
            raise RewriteError("a half-float image accessed with type %%%d, which is not half or a half vector" % ty)
        count = vec_of[ty][1]
        if (flt, count) not in vec:
            vec[(flt, count)] = new_id()
            new_types.extend([(4 << 16) | OP_TYPE_VECTOR, vec[(flt, count)], flt, count])
        return vec[(flt, count)]

    counts = {"images": 0, "writes": 0, "reads": 0}
    out = w[:first_function]
    i = first_function
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        ins = w[i:i + n]
        if op == OP_IMAGE_WRITE and on_half_image(w[i + 1]):
            if w[i + 3] not in type_of:
                raise RewriteError("a write of %%%d, whose type is not known" % w[i + 3])
            to, conv = as_float(type_of[w[i + 3]]), new_id()
            out.extend([(4 << 16) | OP_FCONVERT, to, conv, w[i + 3]])
            ins[3] = conv
            out.extend(ins)
            counts["writes"] += 1
        elif op in READS and on_half_image(w[i + 3]):
            to, raw = as_float(w[i + 1]), new_id()
            ins[1], ins[2] = to, raw
            out.extend(ins)
            out.extend([(4 << 16) | OP_FCONVERT, w[i + 1], w[i + 2], raw])
            counts["reads"] += 1
        else:
            out.extend(ins)
        i += n
    # The image types now name 32-bit float; the new types go just before the first function.
    i = 5
    while i < first_function:
        if (out[i] & 0xffff) == OP_TYPE_IMAGE and out[i + 2] == half:
            out[i + 2] = flt
            counts["images"] += 1
        i += out[i] >> 16
    out[first_function:first_function] = new_types
    if add_float:
        out[after_half:after_half] = [(3 << 16) | OP_TYPE_FLOAT, flt, 32]
    out[3] = bound[0]
    return out, counts


def rewrite_bytes(data):
    if len(data) % 4:
        raise RewriteError("not a whole number of words")
    res = rewrite_words(struct.unpack("<%dI" % (len(data) // 4), data))
    if res is None:
        return None
    return struct.pack("<%dI" % len(res[0]), *res[0]), res[1]


if __name__ == "__main__":
    data = open(sys.argv[1], "rb").read()
    try:
        r = rewrite_bytes(data)
    except RewriteError as x:
        print("halfimage_rewrite: %s" % x, file=sys.stderr)
        sys.exit(1)
    open(sys.argv[2], "wb").write(data if r is None else r[0])
    if r is None:
        sys.exit(3)
    print("halfimage_rewrite: %s" % " ".join("%s=%d" % kv for kv in sorted(r[1].items())))
