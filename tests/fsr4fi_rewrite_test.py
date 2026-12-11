"""The three shader rewrites of tools/fsr4fi (fp8rewrite, i64tex_rewrite, halfimage_rewrite) on small modules written
here, and the 8-bit float reference of fp8soft against the format's definition.

AMD's frame generation shaders use three things a driver may not take: 8-bit float matrices, a sampled image declared
with a 64-bit integer type, and images declared with a 16-bit float type. Each rewrite handles the shapes those
shaders use and must stop, naming the instruction, on any other use: a shape passed through unchanged would compile
and compute something else. Checked for each: the constructs are gone, a second run finds nothing to do, a module
without the construct is left alone, and an unknown use is an error. With spirv-as and spirv-val on PATH the results
are also assembled and validated; without them that part is skipped and said so.

The conversions themselves (fp8soft.decode and fp8soft.encode) are checked by running the instructions they emit, one
by one as SPIR-V defines them (run_emitted), over every byte and over floats chosen at the edges of rounding, against
the plain Python references. That runs the real emitted code, not a copy of its formula. What it cannot check is the
driver: that RADV computes each instruction as defined (the GPU lab test and the recordings check that).

Where the 8-bit float matrices meet memory (memory_tests), whole modules and their rewrites run on model storage
buffers (run_module): the weights loaded through the 16-bit copy equal the loaded bytes decoded, for random offsets,
strides, both layouts and both signs of index type, on buffers full of 0x7F, 0xFF and 0x80; a store after a load
writes the bytes loaded and one after a conversion the encoded ones; each shortcut whose assumption fails stops the
rewrite; and a module with a 16-bit float type of its own (declared before or after the 8-bit one) comes out with one
such type and no other type declared twice.

The temporary text file each rewrite_file hands spirv-as (temp_file_tests): removed after spirv-as succeeds, kept and
named in the error when it fails, never made for a module that needs no rewrite.

fp8rewrite.drop_unused_float8 (drop_tests), which tools/fsr4fi/mkpack.py runs on every shader of a pack: the 8-bit
float capabilities and extension go from a module with no 8-bit float type, and nothing else changes.

Usage: python tests/fsr4fi_rewrite_test.py
"""
import math
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools' / 'fsr4fi'))
import fp8rewrite          # noqa: E402
import fp8soft             # noqa: E402
import halfimage_rewrite   # noqa: E402
import i64tex_rewrite      # noqa: E402

HEAD = '''               OpCapability Shader
%s               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %%main "main"%s
               OpExecutionMode %%main LocalSize 1 1 1
%s       %%void = OpTypeVoid
         %%fn = OpTypeFunction %%void
'''

FP8 = HEAD % ('''               OpCapability Float16
               OpCapability Float8EXT
               OpCapability Float8CooperativeMatrixEXT
               OpCapability CooperativeMatrixKHR
               OpExtension "SPV_KHR_cooperative_matrix"
               OpExtension "SPV_EXT_float8"
''', '', '') + '''       %half = OpTypeFloat 16
      %float = OpTypeFloat 32
         %f8 = OpTypeFloat 8 Float8E4M3EXT
       %uint = OpTypeInt 32 0
     %uint_3 = OpConstant %uint 3
     %uint_8 = OpConstant %uint 8
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_2 = OpConstant %uint 2
        %m8a = OpTypeCooperativeMatrixKHR %f8 %uint_3 %uint_8 %uint_8 %uint_0
        %m8b = OpTypeCooperativeMatrixKHR %f8 %uint_3 %uint_8 %uint_8 %uint_1
       %m32a = OpTypeCooperativeMatrixKHR %float %uint_3 %uint_8 %uint_8 %uint_0
       %m16a = OpTypeCooperativeMatrixKHR %half %uint_3 %uint_8 %uint_8 %uint_0
       %m16c = OpTypeCooperativeMatrixKHR %half %uint_3 %uint_8 %uint_8 %uint_2
     %null32 = OpConstantNull %m32a
    %null16a = OpConstantNull %m16a
     %null16 = OpConstantNull %m16c
     %null8b = OpConstantNull %m8b
       %main = OpFunction %void None %fn
      %entry = OpLabel
          %a = OpFConvert %m8a %null32
          %b = OpFConvert %m32a %a
          %r = OpCooperativeMatrixMulAddKHR %m16c %a %null8b %null16
EXTRA               OpReturn
               OpFunctionEnd
'''

I64 = HEAD % ('''               OpCapability Int64
               OpCapability Int64ImageEXT
               OpExtension "SPV_EXT_shader_image_int64"
''', ' %tex', '''               OpDecorate %tex DescriptorSet 0
               OpDecorate %tex Binding 0
''') + '''       %uint = OpTypeInt 32 0
        %int = OpTypeInt 32 1
      %ulong = OpTypeInt 64 0
    %v4ulong = OpTypeVector %ulong 4
      %v2int = OpTypeVector %int 2
      %int_0 = OpConstant %int 0
      %coord = OpConstantComposite %v2int %int_0 %int_0
       %texT = OpTypeImage %ulong 2D 2 0 0 1 Unknown
        %ptr = OpTypePointer UniformConstant %texT
        %tex = OpVariable %ptr UniformConstant
       %main = OpFunction %void None %fn
      %entry = OpLabel
          %t = OpLoad %texT %tex
          %f = OpImageFetch %v4ulong %t %coord Lod %int_0
          %x = OpCompositeExtract %ulong %f 0
EXTRA               OpReturn
               OpFunctionEnd
'''

HALF = HEAD % ('''               OpCapability Float16
               OpCapability StorageImageExtendedFormats
''', ' %tex %img', '''               OpDecorate %tex DescriptorSet 0
               OpDecorate %tex Binding 0
               OpDecorate %img DescriptorSet 0
               OpDecorate %img Binding 1
''') + '''       %half = OpTypeFloat 16
     %v4half = OpTypeVector %half 4
        %int = OpTypeInt 32 1
      %v2int = OpTypeVector %int 2
      %int_0 = OpConstant %int 0
      %coord = OpConstantComposite %v2int %int_0 %int_0
       %texT = OpTypeImage %half 2D 2 0 0 1 Unknown
       %imgT = OpTypeImage %half 2D 2 0 0 2 Rgba16f
       %ptrT = OpTypePointer UniformConstant %texT
       %ptrI = OpTypePointer UniformConstant %imgT
        %tex = OpVariable %ptrT UniformConstant
        %img = OpVariable %ptrI UniformConstant
EXTRATYPES       %main = OpFunction %void None %fn
      %entry = OpLabel
          %t = OpLoad %texT %tex
          %v = OpImageFetch %v4half %t %coord Lod %int_0
          %i = OpLoad %imgT %img
               OpImageWrite %i %coord WRITTEN
               OpReturn
               OpFunctionEnd
'''

# 8-bit float matrices loaded from and stored to two storage buffers, the way AMD's passes do: the weights (binding 0,
# read-only) and a scratch buffer (binding 128), each a block holding an array of 32-bit words. HALF1 and HALF2 are
# where a 16-bit float type and a matrix of it go when the module has them already (before or after the 8-bit ones).
BUFFERS = '''               OpCapability Shader
               OpCapability Float8EXT
               OpCapability Float8CooperativeMatrixEXT
               OpCapability CooperativeMatrixKHR
               OpCapability VulkanMemoryModel
CAPS               OpExtension "SPV_KHR_cooperative_matrix"
               OpExtension "SPV_EXT_float8"
               OpMemoryModel Logical Vulkan
               OpEntryPoint GLCompute %main "main" %wbuf %sbuf
               OpExecutionMode %main LocalSize 64 1 1
               OpDecorate %rt ArrayStride 4
               OpMemberDecorate %wT 0 Offset 0
               OpMemberDecorate %wT 0 NonWritable
               OpDecorate %wT Block
               OpMemberDecorate %sT 0 Offset 0
               OpDecorate %sT Block
               OpDecorate %wbuf DescriptorSet 0
               OpDecorate %wbuf Binding 0
               OpDecorate %sbuf DescriptorSet 0
               OpDecorate %sbuf Binding 128
       %void = OpTypeVoid
         %fn = OpTypeFunction %void
HALF1      %float = OpTypeFloat 32
         %f8 = OpTypeFloat 8 Float8E4M3EXT
       %uint = OpTypeInt 32 0
        %int = OpTypeInt 32 1
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_3 = OpConstant %uint 3
    %uint_16 = OpConstant %uint 16
         %rt = OpTypeRuntimeArray %uint
         %wT = OpTypeStruct %rt
         %sT = OpTypeStruct %rt
         %pw = OpTypePointer StorageBuffer %wT
         %ps = OpTypePointer StorageBuffer %sT
         %pu = OpTypePointer StorageBuffer %uint
       %wbuf = OpVariable %pw StorageBuffer
       %sbuf = OpVariable %ps StorageBuffer
HALF2        %m8a = OpTypeCooperativeMatrixKHR %f8 %uint_3 %uint_16 %uint_16 %uint_0
        %m8b = OpTypeCooperativeMatrixKHR %f8 %uint_3 %uint_16 %uint_16 %uint_1
       %fn8b = OpTypeFunction %m8b
       %m32a = OpTypeCooperativeMatrixKHR %float %uint_3 %uint_16 %uint_16 %uint_0
       %m32b = OpTypeCooperativeMatrixKHR %float %uint_3 %uint_16 %uint_16 %uint_1
HALF3CONSTS       %main = OpFunction %void None %fn
      %entry = OpLabel
BODY               OpReturn
               OpFunctionEnd
'''
HALF_FLOAT = '       %half = OpTypeFloat 16\n'
HALF_MATS = '''       %m16b = OpTypeCooperativeMatrixKHR %half %uint_3 %uint_16 %uint_16 %uint_1
      %fn16b = OpTypeFunction %m16b
'''


def buffers_module(consts, body, half=0):
    """BUFFERS with its constants and body. half: 0, no 16-bit float type of its own; 1, one declared before the 8-bit
    float type with its matrix before the 8-bit ones; 2, both declared after them."""
    return (BUFFERS.replace('CAPS', '               OpCapability Float16\n' if half else '')
            .replace('HALF1', HALF_FLOAT if half == 1 else '')
            .replace('HALF2', HALF_MATS if half == 1 else '')
            .replace('HALF3', HALF_FLOAT + HALF_MATS if half == 2 else '')
            .replace('CONSTS', consts).replace('BODY', body))


# Two weight loads, one of each use and layout given per case, each converted to 32 bits so the value is seen; the
# first index is computed in the function, as the passes do, the second a constant, as pass 176 does once.
LOADS = '''         %ia = OpIAdd IT %ia_hi %ia_lo
         %pa = OpAccessChain %pu %wbuf %uint_0 %ia
         %wa = OpCooperativeMatrixLoadKHR %m8a %pa LA %sa None
         %fa = OpFConvert %m32a %wa
         %pb = OpAccessChain %pu %wbuf %uint_0 %ib
         %wb = OpCooperativeMatrixLoadKHR %m8b %pb LB %sb None
         %fb = OpFConvert %m32b %wb
'''
# A store after a load (scratch words 0 to 63 to words 64 to 127) and a store after a conversion (the 32-bit floats
# at words 128 to 383 to the bytes at words 400 to 463).
STORES = '''         %p0 = OpAccessChain %pu %sbuf %uint_0 %uint_0
          %x = OpCooperativeMatrixLoadKHR %m8a %p0 %uint_0 %c4 None
         %p1 = OpAccessChain %pu %sbuf %uint_0 %c64
               OpCooperativeMatrixStoreKHR %p1 %x %uint_0 %c4 None
         %p2 = OpAccessChain %pu %sbuf %uint_0 %c128
          %v = OpCooperativeMatrixLoadKHR %m32a %p2 %uint_0 %uint_16 None
          %y = OpFConvert %m8a %v
         %p3 = OpAccessChain %pu %sbuf %uint_0 %c400
               OpCooperativeMatrixStoreKHR %p3 %y %uint_0 %c4 None
'''
STORE_CONSTS = '''         %c4 = OpConstant %uint 4
        %c64 = OpConstant %uint 64
       %c128 = OpConstant %uint 128
       %c400 = OpConstant %uint 400
'''

TOOLS = all(shutil.which(t) for t in ('spirv-as', 'spirv-val', 'spirv-dis'))


def assemble(text, validate):
    """The module's bytes; raises when spirv-as (or, if asked, spirv-val) rejects it."""
    with tempfile.TemporaryDirectory() as t:
        src, dst = Path(t) / 'm.spvasm', Path(t) / 'm.spv'
        src.write_text(text)
        subprocess.run(['spirv-as', '--target-env', 'vulkan1.3', '-o', str(dst), str(src)], check=True,
                       capture_output=True)
        if validate:
            subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', str(dst)], check=True, capture_output=True)
        return dst.read_bytes()


def e4m3(b):
    """The value of an E4M3 byte from the format's definition: sign, 4 exponent bits with bias 7, 3 mantissa bits."""
    s, ex, m = b >> 7, (b >> 3) & 15, b & 7
    v = (m / 8.0) * 2.0 ** -6 if ex == 0 else (1.0 + m / 8.0) * 2.0 ** (ex - 7)
    return -v if s else v


PACK = {32: (struct.Struct('<I'), struct.Struct('<f')), 16: (struct.Struct('<H'), struct.Struct('<e'))}


def fvalue(bits, w):
    """The value of a float of width w (32 or 16) given by its bits."""
    ints, floats = PACK[w]
    return floats.unpack(ints.pack(bits))[0]


def fbits(x, w):
    """The bits of x rounded to the nearest float of width w, ties to even (struct rounds so); too large for the width
    gives the infinity of its sign, as IEEE 754 rounding does."""
    ints, floats = PACK[w]
    try:
        return ints.unpack(floats.pack(x))[0]
    except OverflowError:
        return ints.unpack(floats.pack(math.copysign(math.inf, x)))[0]


class EvalError(Exception):
    pass


def run_emitted(e, inputs, flush32=False):
    """Runs the declarations and instructions an fp8soft.Emit collected, element by element, as SPIR-V defines each one.

    inputs: matrix id -> (matrix type id from e.mat, list of element values); integers as numbers, floats as their bit
    patterns, so signed zeros and NaN signs are kept. Returns every id's (type, values). Every element-wise operation
    of a cooperative matrix acts on each element alone, so a list of elements stands for any number of matrices.

    Floats of 32 and 16 bits are computed in Python's double and rounded once to their width: for one add, subtract
    or multiply of two such floats that gives the correctly rounded result (a double has more than twice their
    precision plus two bits). flush32 flushes 32-bit denormal inputs and results of the float arithmetic to zero, the
    other mode a driver may run in, so a result that depends on the mode shows up. An instruction this function does
    not know, an operand of the wrong type, an integer division by zero and a float-to-integer conversion out of range
    (undefined in SPIR-V) raise EvalError.
    """
    scalar, mat, consts = {}, {}, {}
    env = dict(inputs)
    n = len(next(iter(inputs.values()))[1])
    split = lambda line: re.match(r'(%[\w.]+) = (Op\w+)\s*(.*)$', line).groups()
    for line in e.decls:
        r, op, rest = split(line)
        a = rest.split()
        if op == 'OpTypeInt' and a[1] == '0':
            scalar[r] = ('u', int(a[0]))
        elif op == 'OpTypeFloat' and len(a) == 1:
            scalar[r] = ('f', int(a[0]))
        elif op == 'OpTypeCooperativeMatrixKHR':
            mat[r] = scalar[a[0]]
        elif op == 'OpConstant' and scalar[a[0]][0] == 'u':
            consts[r] = int(a[1], 0)
        elif op == 'OpConstant':
            v = float.fromhex(a[1])
            consts[r] = fbits(v, scalar[a[0]][1])
            if fvalue(consts[r], scalar[a[0]][1]) != v:
                raise EvalError('a float constant that is not exact in its width: ' + line)
        elif op == 'OpConstantComposite' and len(a) == 2:
            env[r] = (a[0], [consts[a[1]]] * n)
        else:
            raise EvalError('a declaration the evaluator does not know: ' + line)
    for line in e.decor:
        if not re.match(r'OpDecorate %[\w.]+ NoContraction$', line):
            raise EvalError('a decoration the evaluator does not know: ' + line)
    for line in e.body:
        r, op, rest = split(line)
        t, *args = rest.split()
        env[r] = (t, matrix_op(op, t, args, env, mat, flush32, line))
    return env


def matrix_op(op, t, args, env, mat, flush32, line):
    """The elements of one element-wise matrix instruction of result type t (see run_emitted)."""
    if t not in mat or not all(x in env for x in args):
        raise EvalError('an unknown type or operand: ' + line)

    def flush(bits, w):
        return bits & 0x80000000 if flush32 and w == 32 and bits & 0x7F800000 == 0 else bits

    cls, w = mat[t]
    ops = [env[x] for x in args]
    if not all(o[0] in mat for o in ops):
        raise EvalError('an operand that is not a matrix: ' + line)
    kinds = [mat[o[0]] for o in ops]
    mask = (1 << w) - 1
    if op in ('OpIAdd', 'OpISub', 'OpIMul', 'OpUDiv', 'OpFAdd', 'OpFSub', 'OpFMul'):
        if len(ops) != 2 or any(o[0] != t for o in ops) or cls != ('f' if op[2] == 'F' else 'u'):
            raise EvalError('operands not of the result type: ' + line)
        x, y = ops[0][1], ops[1][1]
        if op == 'OpIAdd':
            return [(a + b) & mask for a, b in zip(x, y)]
        if op == 'OpISub':
            return [(a - b) & mask for a, b in zip(x, y)]
        if op == 'OpIMul':
            return [(a * b) & mask for a, b in zip(x, y)]
        if op == 'OpUDiv':
            if 0 in y:
                raise EvalError('a division by zero: ' + line)
            return [a // b for a, b in zip(x, y)]
        f = {'OpFAdd': lambda a, b: a + b, 'OpFSub': lambda a, b: a - b, 'OpFMul': lambda a, b: a * b}[op]
        return [flush(fbits(f(fvalue(flush(a, w), w), fvalue(flush(b, w), w)), w), w) for a, b in zip(x, y)]
    if len(ops) != 1:
        raise EvalError('an instruction the evaluator does not know: ' + line)
    if op == 'OpUConvert' and cls == 'u' and kinds[0][0] == 'u':
        return [a & mask for a in ops[0][1]]
    if op == 'OpConvertUToF' and cls == 'f' and kinds[0][0] == 'u':
        return [fbits(float(a), w) for a in ops[0][1]]
    if op == 'OpConvertFToU' and cls == 'u' and kinds[0][0] == 'f':
        v = []
        for a in ops[0][1]:
            x = fvalue(flush(a, kinds[0][1]), kinds[0][1])
            if not -1.0 < x < 2.0 ** w:      # NaN fails this too
                raise EvalError('a conversion of %r out of range: %s' % (x, line))
            v.append(int(x))
        return v
    if op == 'OpFConvert' and cls == 'f' and kinds[0][0] == 'f':
        return [flush(fbits(fvalue(flush(a, kinds[0][1]), kinds[0][1]), w), w) for a in ops[0][1]]
    if op == 'OpBitcast' and kinds[0][1] == w:
        return list(ops[0][1])
    raise EvalError('an instruction the evaluator does not know: ' + line)


def run_module(text, buffers, flush32=False):
    """Runs the one function of a small module this test writes (or that module rewritten), instruction by instruction,
    on model storage buffers. buffers: binding -> bytearray, which the stores change. Returns every id's (type, value).

    Matrices are lists of their rows * cols elements, row after row, held as run_emitted holds them; scalars are one
    such number. Loads and stores follow SPV_KHR_cooperative_matrix: the pointer is one OpAccessChain to element i of a
    buffer's array of 32-bit words, and row r (RowMajorKHR) or column c (ColumnMajorKHR) is taken from contiguous
    memory starting at word i + r * Stride (i + c * Stride), the stride counted in words, not in matrix elements.
    Before the rewrite, 8-bit float matrices hold their bytes, and their conversions are fp8soft's references.
    """
    scalar, mat, shape, binding, env = {}, {}, {}, {}, {}
    lines = text.splitlines()
    for l in lines:
        m = re.match(r'\s*OpDecorate (%[\w.]+) Binding (\d+)$', l)
        if m:
            binding[m.group(1)] = int(m.group(2))
    body = False

    def number(x, line):
        """The value of a scalar integer operand, signed when its type is."""
        t, v = env[x]
        if t not in scalar or scalar[t][0] not in 'us':
            raise EvalError('an operand that is not a scalar integer: ' + line)
        kind, w = scalar[t]
        return v - (1 << w) if kind == 's' and v >> (w - 1) else v

    def address(x, k, t, layout, stride, line):
        """Buffer and byte offset of element k (in row order) of a matrix of type t loaded or stored through x."""
        if env[x][0] != 'pointer':
            raise EvalError('not a pointer: ' + line)
        _, buf, word = env[x]
        rows, cols = shape[t]
        r, c = divmod(k, cols)
        size = mat[t][1] // 8
        off = 4 * (word + (r if layout == 0 else c) * stride) + size * (c if layout == 0 else r)
        if layout not in (0, 1) or off < 0 or off + size > len(buf):
            raise EvalError('a load or store outside its buffer, or in an unknown layout: ' + line)
        return buf, off, size

    for line in lines:
        m = re.match(r'\s*(?:(%[\w.]+) = )?(Op\w+)\s*(.*)$', line)
        if not m:
            continue
        r, op, rest = m.groups()
        a = rest.split()
        if op == 'OpFunction':
            body = True
        elif not body:
            if op == 'OpTypeInt':
                scalar[r] = ('u' if a[1] == '0' else 's', int(a[0]))
            elif op == 'OpTypeFloat':
                scalar[r] = ('f8', 8) if len(a) > 1 else ('f', int(a[0]))
            elif op == 'OpTypeCooperativeMatrixKHR':
                mat[r] = scalar[a[0]]
                shape[r] = (env[a[2]][1], env[a[3]][1])
            elif op == 'OpConstant':
                kind, w = scalar[a[0]]
                if kind == 'f':
                    x = float.fromhex(a[1]) if 'x' in a[1] else float(a[1])
                    env[r] = (a[0], fbits(x, w))
                    if fvalue(env[r][1], w) != x:
                        raise EvalError('a float constant that is not exact in its width: ' + line)
                else:
                    env[r] = (a[0], int(a[1], 0) & ((1 << w) - 1))
            elif op in ('OpConstantComposite', 'OpConstantNull') and a[0] in mat:
                n = shape[a[0]][0] * shape[a[0]][1]
                env[r] = (a[0], [env[a[1]][1] if a[1:] else 0] * n)
            elif op == 'OpVariable' and a[1] == 'StorageBuffer':
                env[r] = ('buffer', buffers[binding[r]])
        elif op in ('OpLabel', 'OpReturn', 'OpFunctionEnd'):
            continue
        elif op == 'OpAccessChain':
            if len(a) != 4 or env[a[1]][0] != 'buffer' or number(a[2], line) != 0:
                raise EvalError('an access chain the evaluator does not know: ' + line)
            env[r] = ('pointer', env[a[1]][1], number(a[3], line))
        elif op == 'OpCopyObject':
            env[r] = env[a[1]]
        elif op in ('OpIAdd', 'OpIMul') and a[0] in scalar:
            x, y = number(a[1], line), number(a[2], line)
            env[r] = (a[0], (x + y if op == 'OpIAdd' else x * y) & ((1 << scalar[a[0]][1]) - 1))
        elif op == 'OpCooperativeMatrixLoadKHR':
            t = a[0]
            v = []
            for k in range(shape[t][0] * shape[t][1]):
                buf, off, size = address(a[1], k, t, number(a[2], line), number(a[3], line), line)
                v.append(int.from_bytes(buf[off:off + size], 'little'))
            env[r] = (t, v)
        elif op == 'OpCooperativeMatrixStoreKHR':
            t, v = env[a[1]]
            for k, x in enumerate(v):
                buf, off, size = address(a[0], k, t, number(a[2], line), number(a[3], line), line)
                buf[off:off + size] = x.to_bytes(size, 'little')
        elif op == 'OpFConvert' and mat.get(a[0]) == ('f8', 8):
            t, v = env[a[1]]
            env[r] = (a[0], [fp8soft.reference_encode(fvalue(x, mat[t][1])) for x in v])
        elif op == 'OpFConvert' and mat.get(env[a[1]][0]) == ('f8', 8):
            env[r] = (a[0], [fbits(fp8soft.reference_decode(x), mat[a[0]][1]) for x in env[a[1]][1]])
        else:
            env[r] = (a[0], matrix_op(op, a[0], a[1:], env, mat, flush32, line))
    return env


def duplicate_types(text):
    """The declarations of types SPIR-V requires to be unique (all but aggregates and pointers) that repeat an earlier
    one."""
    seen, dup = set(), []
    for l in text.splitlines():
        m = re.match(r'\s*%[\w.]+ = (OpType\w+)(.*)$', l)
        if m and m.group(1) not in ('OpTypeStruct', 'OpTypeArray', 'OpTypeRuntimeArray', 'OpTypePointer'):
            k = (m.group(1),) + tuple(m.group(2).split())
            if k in seen:
                dup.append(l.strip())
            seen.add(k)
    return dup


def model_weights(rng, words):
    """Recorded weights of `words` 32-bit words, a quarter of their bytes 0x7F, 0xFF, 0x80 or 0x00 (the bytes whose
    decode is special: +-480 and -0), and the whole buffer as the pack holds it: those bytes followed by the 16-bit
    copy, one 16-bit float per byte."""
    rec = bytes(rng.choice((0x7F, 0xFF, 0x80, 0x00)) if rng.random() < 0.25 else rng.randrange(256)
                for _ in range(4 * words))
    return rec, rec + b''.join(struct.pack('<e', fp8soft.reference_decode(b)) for b in rec)


def memory_tests(check, stops):
    """The 8-bit float matrices where they meet memory: loads (from the bytes and from the 16-bit copy), stores, the
    errors of each shortcut, and the modules with a 16-bit float type of their own."""
    K = 256                              # words recorded; the copy starts at word K
    rng = random.Random(10)
    rewrite_copy = lambda t: fp8rewrite.rewrite_text(t, 0, K)
    specials, wrong = set(), {}
    for case in range(96):
        lay_a, lay_b, half = case % 2, (case // 2) % 2, case % 3
        itype, stype = ('%uint', '%int')[(case // 4) % 2], ('%uint', '%int')[(case // 8) % 2]
        sa, sb = rng.randrange(13), rng.randrange(13)                   # strides in words, 0 (one row for all) to 12
        ia, ib = rng.randrange(K - 15 * sa - 3), rng.randrange(K - 15 * sb - 3)
        lo = rng.randrange(ia + 1)
        consts = ('      %ia_hi = OpConstant {it} {}\n      %ia_lo = OpConstant {it} {}\n'
                  '         %ib = OpConstant %uint {}\n         %sa = OpConstant {st} {}\n'
                  '         %sb = OpConstant {st} {}\n').format(ia - lo, lo, ib, sa, sb, it=itype, st=stype)
        body = LOADS.replace('IT', itype).replace('LA', '%%uint_%d' % lay_a).replace('LB', '%%uint_%d' % lay_b)
        text = buffers_module(consts, body, half)
        rec, full = model_weights(rng, K)
        want = {}
        for name, i, s, lay in (('a', ia, sa, lay_a), ('b', ib, sb, lay_b)):
            # the bytes of element (r, c), from the extension's layout rules, in words of 4 bytes
            want[name] = [rec[4 * (i + (r if lay == 0 else c) * s) + (c if lay == 0 else r)]
                          for r in range(16) for c in range(16)]
            specials |= set(want[name]) & {0x7F, 0xFF, 0x80}
        new, sites = fp8rewrite.rewrite_text(text)
        newc, sitesc = rewrite_copy(text)
        check('loads: sites', (sites['load'], sites['copy'], sitesc['load'], sitesc['copy']) == (2, 0, 0, 2),
              '%s %s' % (sites, sitesc))
        for what, t in (('before the rewrite', text), ('the rewrite', new), ('the rewrite with the copy', newc)):
            try:
                env = run_module(t, {0: bytearray(full), 128: bytearray(64)})
            except EvalError as x:
                wrong.setdefault(what, []).append('case %d: %s' % (case, x))
                continue
            for name in ('a', 'b'):
                ok = env['%f' + name][1] == [fbits(fp8soft.reference_decode(b), 32) for b in want[name]]
                if t is not text:        # the loaded matrix itself, now 16-bit floats
                    ok &= env['%w' + name][1] == [fbits(fp8soft.reference_decode(b), 16) for b in want[name]]
                if not ok:
                    wrong.setdefault(what, []).append('case %d matrix %s (stride %d, layout %d, index %s)'
                                                      % (case, name, sa if name == 'a' else sb,
                                                         lay_a if name == 'a' else lay_b, itype))
        for what, t in (('the rewrite', new), ('the rewrite with the copy', newc)):
            check('one 16-bit float type, no type declared twice (%s, 16-bit type %d)' % (what, half),
                  t.count('OpTypeFloat 16') == 1 and not duplicate_types(t), str(duplicate_types(t)[:3]))
            if TOOLS and case < 12:
                try:
                    assemble(t, True)
                except subprocess.CalledProcessError as x:
                    check('loads assemble and validate (%s, case %d)' % (what, case), False,
                          (x.stderr + x.stdout).decode()[:300])
    for what in ('before the rewrite', 'the rewrite', 'the rewrite with the copy'):
        check('loads %s equal the decoded bytes' % what, what not in wrong,
              '%d wrong, first %s' % (len(wrong.get(what, [])), wrong.get(what, [])[:2]))
    check('loads saw 0x7F, 0xFF and 0x80', specials == {0x7F, 0xFF, 0x80}, str(specials))

    # Stores: every byte stored after a load comes back as it was (0x7F too, which decodes to 480 and would encode
    # to 0x7E); a conversion stores fp8soft.reference_encode of each float.
    order = list(range(256))
    rng.shuffle(order)
    floats = [rng.getrandbits(32) if i % 2 else (rng.getrandbits(1) << 31) | (rng.randint(110, 136) << 23)
              | rng.getrandbits(23) for i in range(240)]
    floats += [fbits(x, 32) for x in (480.0, 448.0, 464.0, -0.0, 0.0, math.inf, 2.0 ** -10, 1.0625, 0.5 + 2 ** -5)]
    floats += [0x7FC00000, 0x7F800001, 0xFFC00000, 0x00000001, 0x80400000, 0x43E00001, 0x3C800000]
    scratch = bytearray(4 * 464)
    scratch[0:256] = bytes(order)
    struct.pack_into('<256I', scratch, 512, *floats)
    want = bytes(fp8soft.reference_encode(fvalue(b, 32)) for b in floats)
    stores = buffers_module(STORE_CONSTS, STORES)
    for what, t in (('before the rewrite', stores), ('the rewrite', fp8rewrite.rewrite_text(stores)[0]),
                    ('the rewrite with the copy', rewrite_copy(stores)[0])):
        buf = bytearray(scratch)
        try:
            run_module(t, {0: bytearray(model_weights(rng, K)[1]), 128: buf})
        except EvalError as x:
            check('stores %s run' % what, False, str(x))
            continue
        check('a store after a load writes the loaded bytes (%s)' % what, buf[256:512] == bytes(order),
              str([(hex(a), hex(b)) for a, b in zip(buf[256:512], order) if a != b][:4]))
        check('a store after a conversion writes the encoded bytes (%s)' % what, buf[1600:1856] == want,
              '%d wrong' % sum(a != b for a, b in zip(buf[1600:1856], want)))
    s = fp8rewrite.rewrite_text(stores)[1]
    check('stores: sites', (s['load'], s['encode'], s['store']) == (1, 1, 2), str(s))

    # The errors, one for each assumption that does not hold.
    load_consts = ('      %ia_hi = OpConstant %uint 3\n      %ia_lo = OpConstant %uint 4\n'
                   '         %ib = OpConstant %uint 9\n         %sa = OpConstant %uint 4\n'
                   '         %sb = OpConstant %uint 5\n     %uint_2 = OpConstant %uint 2\n')
    load_body = LOADS.replace('IT', '%uint').replace('LA', '%uint_0').replace('LB', '%uint_1')
    loads = buffers_module(load_consts, load_body)
    copied = '          %z = OpCopyObject %m8a %x\n'
    stops('a store of a copy of a loaded value', fp8rewrite.rewrite_text,
          stores.replace('OpCooperativeMatrixStoreKHR %p1 %x', copied + 'OpCooperativeMatrixStoreKHR %p1 %z'),
          'not the result of a load of bytes or of a conversion')
    from_copy = loads.replace('         %fa = OpFConvert %m32a %wa\n',
                              '         %ps1 = OpAccessChain %pu %sbuf %uint_0 %uint_0\n'
                              '               OpCooperativeMatrixStoreKHR %ps1 %wa %uint_0 %sa None\n')
    check('a store of loaded weights, without the copy', fp8rewrite.rewrite_text(from_copy) is not None)
    stops('a store of weights loaded through the copy', rewrite_copy, from_copy,
          'not the result of a load of bytes or of a conversion')
    via_copy = loads.replace('%wa = OpCooperativeMatrixLoadKHR %m8a %pa',
                             '%pc = OpCopyObject %pu %pa\n         %wa = OpCooperativeMatrixLoadKHR %m8a %pc')
    check('a load through a copied pointer, without the copy', fp8rewrite.rewrite_text(via_copy) is not None)
    stops('a load through a copied pointer', rewrite_copy, via_copy, 'not one access chain on a variable')
    stops('a load through an in-bounds access chain', rewrite_copy,
          loads.replace('%pa = OpAccessChain', '%pa = OpInBoundsAccessChain'), 'not one access chain on a variable')
    stops('a load whose first index is not 0', rewrite_copy,
          loads.replace('%pa = OpAccessChain %pu %wbuf %uint_0', '%pa = OpAccessChain %pu %wbuf %uint_1'),
          'not one index into its array of words')
    stops('a load in another layout', rewrite_copy, loads.replace('%m8a %pa %uint_0', '%m8a %pa %uint_2'),
          'layout other than row or column major')
    stops('a 64-bit index', rewrite_copy, loads.replace('         %ib = OpConstant %uint 9\n',
                                                        '      %ulong = OpTypeInt 64 0\n         %ib = OpConstant '
                                                        '%ulong 9\n'), 'is not a 32-bit integer')
    stops('a second 8-bit float type', fp8rewrite.rewrite_text,
          loads.replace('       %uint = OpTypeInt', '        %f8b = OpTypeFloat 8 Float8E4M3EXT\n       %uint = '
                        'OpTypeInt'), 'more than one 8-bit float type')
    stops('an 8-bit float scalar', fp8rewrite.rewrite_text,
          loads.replace('       %uint = OpTypeInt', '        %pf8 = OpTypePointer Function %f8\n       %uint = '
                        'OpTypeInt'), 'used other than in a matrix type')
    stops('weights that may be written', rewrite_copy,
          loads.replace('               OpMemberDecorate %wT 0 NonWritable\n', ''), 'read-only')
    stops('weights in words of 8 bytes', rewrite_copy, loads.replace('ArrayStride 4', 'ArrayStride 8'),
          'stride of 4 bytes')
    stops('no variable at the weights binding', lambda t: fp8rewrite.rewrite_text(t, 5, K), loads,
          'one variable of the module')
    stops('a weights binding without a copy offset', lambda t: fp8rewrite.rewrite_text(t, 0, None), loads,
          'go together')
    stops('a copy offset past 2^31 / 3 words', lambda t: fp8rewrite.rewrite_text(t, 0, 1 << 30), loads,
          'must stay below 2^31')
    merged = buffers_module(load_consts, load_body, 1)
    stops('a decoration on a type that is merged away', fp8rewrite.rewrite_text,
          merged.replace('               OpDecorate %rt', '               OpDecorate %m8b RelaxedPrecision\n'
                         '               OpDecorate %rt'), 'a decoration on a type that is merged')


def temp_file_tests(check):
    """fp8rewrite.rewrite_file and i64tex_rewrite.rewrite_file hand spirv-as their text in a temporary .spvasm file:
    it is removed once spirv-as succeeds, kept and named in the error when spirv-as fails (forced here by text that
    does not assemble), and never made for a module that needs no rewrite. While they run, tempfile.tempdir points at
    an empty folder of this test's own, so whatever they leave is seen; each case starts with that folder empty."""
    none = assemble(HALF.replace('EXTRATYPES', '').replace('WRITTEN', '%v'), False)   # neither rewrite applies
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        watched = work / 'tmp'
        watched.mkdir()
        saved = tempfile.tempdir
        tempfile.tempdir = str(watched)
        try:
            for name, mod, text in (('fp8', fp8rewrite, FP8), ('i64', i64tex_rewrite, I64)):
                src, plain, dst = work / (name + '.spv'), work / (name + '-none.spv'), work / (name + '-out.spv')
                src.write_bytes(assemble(text.replace('EXTRA', ''), False))
                plain.write_bytes(none)
                done = mod.rewrite_file(str(src), str(dst))
                left = sorted(p.name for p in watched.iterdir())
                check('%s: a rewrite leaves no temporary file' % name, done is not None and not left,
                      '(rewritten: %s, left: %s)' % (done is not None, left))
                for p in watched.iterdir():
                    p.unlink()
                skipped = mod.rewrite_file(str(plain), str(dst))
                left = sorted(p.name for p in watched.iterdir())
                check('%s: a module that needs no rewrite leaves nothing' % name, skipped is None and not left,
                      '(rewritten: %s, left: %s)' % (skipped is not None, left))
                for p in watched.iterdir():
                    p.unlink()
                real = mod.rewrite_text
                mod.rewrite_text = lambda *a: ('this is not SPIR-V assembly\n', {})
                try:
                    mod.rewrite_file(str(src), str(dst))
                except mod.RewriteError as x:
                    left = list(watched.iterdir())
                    check('%s: a failed spirv-as keeps one .spvasm and names it' % name, len(left) == 1
                          and left[0].suffix == '.spvasm' and str(left[0]) in str(x),
                          '(left: %s, error: %s)' % ([p.name for p in left], x))
                else:
                    check('%s: a failed spirv-as keeps one .spvasm and names it' % name, False, '(no error)')
                finally:
                    mod.rewrite_text = real
                    for p in watched.iterdir():
                        p.unlink()
        finally:
            tempfile.tempdir = saved


# A module that declares the 8-bit float capabilities and extension but has no 8-bit float type, as 62 of AMD's frame
# generation shaders do. FLOAT8_LINES are the lines fp8rewrite.drop_unused_float8 must remove, and only those.
FLOAT8_LINES = ('               OpCapability Float8EXT\n', '               OpCapability Float8CooperativeMatrixEXT\n',
                '               OpExtension "SPV_EXT_float8"\n')
STALE = HEAD % ('''               OpCapability Float16
''' + FLOAT8_LINES[0] + FLOAT8_LINES[1] + FLOAT8_LINES[2], '', '') + '''       %half = OpTypeFloat 16
       %main = OpFunction %void None %fn
      %entry = OpLabel
               OpReturn
               OpFunctionEnd
'''


def drop_tests(check):
    """fp8rewrite.drop_unused_float8: the stale declaration goes and nothing else changes; a module with an 8-bit
    float type, in either spelling of its id, keeps it; a module without the declaration and an extension whose name
    only starts the same are left alone."""
    plain = STALE
    for line in FLOAT8_LINES:
        plain = plain.replace(line, '')
    got = fp8rewrite.drop_unused_float8(STALE)
    check('drop: the stale declaration goes', got == plain and plain != STALE and 'Float8' not in got
          and 'float8' not in got, got)
    check('drop: a second run changes nothing', fp8rewrite.drop_unused_float8(got) == got)
    typed = FP8.replace('EXTRA', '')
    check('drop: a module with an 8-bit float type keeps it', fp8rewrite.drop_unused_float8(typed) == typed)
    raw = STALE.replace('       %half = OpTypeFloat 16\n',
                        '       %half = OpTypeFloat 16\n         %12 = OpTypeFloat 8\n')
    check('drop: an 8-bit float type under a number', fp8rewrite.drop_unused_float8(raw) == raw)
    other = STALE.replace('"SPV_EXT_float8"', '"SPV_EXT_float8_more"')
    check('drop: an extension that only starts the same', 'SPV_EXT_float8_more' in fp8rewrite.drop_unused_float8(other))
    half = HALF.replace('EXTRATYPES', '').replace('WRITTEN', '%v')
    check('drop: a module without the declaration', fp8rewrite.drop_unused_float8(half) == half)
    if TOOLS:
        try:
            assemble(STALE, True)
            assemble(got, True)
        except subprocess.CalledProcessError as x:
            check('drop: before and after pass spirv-val', False, x.stderr.decode()[:300])
    else:
        print('fsr4fi rewrite: spirv-as or spirv-val is not on PATH; the dropped module was not validated')


def main():
    bad = 0

    def check(name, ok, detail=''):
        nonlocal bad
        if not ok:
            bad += 1
            print('FAIL: %s %s' % (name, detail))

    def stops(name, fn, text, word):
        try:
            fn(text)
        except Exception as x:   # each module has its own RewriteError
            check(name, type(x).__name__ == 'RewriteError' and word in str(x), '(stopped with: %s)' % x)
        else:
            check(name, False, '(rewritten, expected an error)')

    # ---- 8-bit float matrices
    new, sites = fp8rewrite.rewrite_text(FP8.replace('EXTRA', ''))
    check('fp8 sites', sites == {'encode': 1, 'decode': 1, 'muladd': 1, 'load': 0, 'copy': 0, 'store': 0}, str(sites))
    check('fp8 gone', 'OpTypeFloat 8' not in new and 'Float8' not in new and 'SPV_EXT_float8' not in new)
    # FP8 declares a 16-bit float type before the 8-bit one: the two become one, under the first id, and so do the
    # matrices of use 0 (%m16a into %m8a)
    check('fp8 now the 16-bit float type', new.count('OpTypeFloat 16') == 1 and '%f8' not in new
          and '%m16a' not in new and 'OpCapability Int8' in new and not duplicate_types(new))
    check('fp8 muladd left alone', '%r = OpCooperativeMatrixMulAddKHR %m16c %a %null8b %null16' in new)
    check('fp8 second run', fp8rewrite.rewrite_text(new) is None)
    check('fp8 none', fp8rewrite.rewrite_text(I64.replace('EXTRA', '')) is None)
    stops('fp8 unknown use', fp8rewrite.rewrite_text, FP8.replace('EXTRA', '          %n = OpFNegate %m8a %a\n'),
          'OpFNegate')
    stops('fp8 encode from 16-bit', fp8rewrite.rewrite_text,
          FP8.replace('EXTRA', '          %n = OpFConvert %m8a %null16a\n'), 'not 32-bit float')
    stops('fp8 accumulator', fp8rewrite.rewrite_text,
          FP8.replace('EXTRA', '          %n = OpCooperativeMatrixMulAddKHR %m8a %null16a %null16a %a\n'),
          'accumulator')
    if TOOLS:
        try:
            assemble(new, False)
        except subprocess.CalledProcessError as x:
            check('fp8 assembles', False, x.stderr.decode()[:300])
    memory_tests(check, stops)
    drop_tests(check)

    # ---- a sampled image declared with a 64-bit integer type
    new, n = i64tex_rewrite.rewrite_text(I64.replace('EXTRA', ''))
    check('i64 fetches', n == 1, str(n))
    check('i64 image is 32-bit', '%texT = OpTypeImage %uint 2D' in new and 'OpTypeImage %ulong' not in new)
    check('i64 value rebuilt', '%x = OpBitwiseOr %ulong %x_sh %x_lo64' in new
          and '%x_hi = OpCompositeExtract %uint %f_u 1' in new)
    check('i64 second run', i64tex_rewrite.rewrite_text(new) is None)
    check('i64 none', i64tex_rewrite.rewrite_text(HALF.replace('EXTRATYPES', '').replace('WRITTEN', '%v')) is None)
    check('i64 storage image left alone', i64tex_rewrite.rewrite_text(
        I64.replace('2D 2 0 0 1 Unknown', '2D 2 0 0 2 R64ui').replace('EXTRA', '')) is None)
    stops('i64 other component', i64tex_rewrite.rewrite_text,
          I64.replace('EXTRA', '          %y = OpCompositeExtract %ulong %f 1\n'), 'component other than 0')
    stops('i64 unknown use', i64tex_rewrite.rewrite_text,
          I64.replace('EXTRA', '          %q = OpImageQueryLevels %int %t\n'), 'OpImageQueryLevels')
    stops('i64 fetch used whole', i64tex_rewrite.rewrite_text,
          I64.replace('EXTRA', '          %q = OpCopyObject %v4ulong %f\n'), 'OpCopyObject')
    if TOOLS:
        try:
            assemble(new, True)
        except subprocess.CalledProcessError as x:
            check('i64 assembles and validates', False, (x.stderr + x.stdout).decode()[:300])

    # ---- images declared with a 16-bit float type (this rewrite works on the module's words)
    if TOOLS:
        half = HALF.replace('EXTRATYPES', '').replace('WRITTEN', '%v')
        data = assemble(half, False)
        try:
            assemble(half, True)
            check('half: the module is invalid before', False)
        except subprocess.CalledProcessError:
            pass
        out, counts = halfimage_rewrite.rewrite_bytes(data)
        check('half counts', counts == {'images': 2, 'writes': 1, 'reads': 1}, str(counts))
        with tempfile.TemporaryDirectory() as t:
            f = Path(t) / 'o.spv'
            f.write_bytes(out)
            r = subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', str(f)], capture_output=True)
            check('half validates after', r.returncode == 0, (r.stderr + r.stdout).decode()[:300])
        check('half second run', halfimage_rewrite.rewrite_bytes(out) is None)
        check('half none', halfimage_rewrite.rewrite_bytes(assemble(I64.replace('EXTRA', ''), False)) is None)
        floats = ('      %float = OpTypeFloat 32\n    %v4float = OpTypeVector %float 4\n'
                  '      %zero = OpConstantNull %v4float\n')
        wrong = assemble(HALF.replace('EXTRATYPES', floats).replace('WRITTEN', '%zero'), False)
        stops('half: a write of another type', halfimage_rewrite.rewrite_bytes, wrong, 'type is not known')
    else:
        print('fsr4fi rewrite: spirv-as, spirv-val or spirv-dis is not on PATH; the assembled checks and the whole '
              'half-image rewrite were SKIPPED')
    stops('half: not a module', halfimage_rewrite.rewrite_bytes, bytes(20), 'not a SPIR-V module')
    stops('half: truncated', halfimage_rewrite.rewrite_bytes,
          struct.pack('<7I', 0x07230203, 0x00010600, 0, 9, 0, (5 << 16) | 22, 1), 'truncated')

    # ---- the 8-bit float reference against the format's definition
    check('decode table', all(fp8soft.reference_decode(b) == e4m3(b) for b in range(256) if b & 0x7F != 0x7F))
    finite = sorted((e4m3(b), b) for b in range(0x7F))
    check('encode of every value', all(fp8soft.reference_encode(s * v) == (b | (0x80 if s < 0 else 0))
                                       for v, b in finite for s in (1.0, -1.0) if v or s > 0))
    check('encode of -0', fp8soft.reference_encode(-0.0) == 0x80)
    check('encode of infinity and NaN', [fp8soft.reference_encode(x) for x in (float('inf'), float('-inf'), float('nan'))]
          [:2] == [0x7E, 0xFE] and fp8soft.reference_encode(float('nan')) & 0x7F == 0x7E)
    f32 = lambda x: struct.unpack('<f', struct.pack('<f', x))[0]
    ties = 0
    for (v0, b0), (v1, b1) in zip(finite, finite[1:]):
        mid = (v0 + v1) / 2.0
        if f32(mid) != mid:
            continue
        ties += 1
        even = b0 if b0 % 2 == 0 else b1
        bits = struct.unpack('<I', struct.pack('<f', mid))[0]
        up, down = (struct.unpack('<f', struct.pack('<I', bits + d))[0] for d in (1, -1))   # the floats next to it
        got = (fp8soft.reference_encode(mid), fp8soft.reference_encode(up), fp8soft.reference_encode(down))
        if got != (even, b1, b0):
            check('tie at %g' % mid, False)
    check('ties seen', ties == 126, str(ties))
    rng = random.Random(8)
    worst = 0
    for _ in range(100000):
        x = f32(rng.choice((1.0, -1.0)) * 2.0 ** rng.uniform(-12.0, 8.8))
        got = fp8soft.reference_encode(x)
        d = abs(e4m3(got & 0x7F) - abs(x))
        if abs(x) < 448.0:
            worst += (got >> 7) != (x < 0) or any(abs(v - abs(x)) < d for v, _ in finite)
        else:
            worst += got != (0x7E | (0x80 if x < 0 else 0))
    check('random values nearest, 448 and above clamped', worst == 0, '%d wrong' % worst)

    # ---- the emitted conversions, run instruction by instruction, against the references
    def emitted(name, fn, kind, use, values, expect, flush32):
        """Runs fn (which emits into a fresh Emit and returns the result id) on `values` in a matrix of `kind` and
        `use`; reports the inputs whose result bits differ from `expect`."""
        e = fp8soft.Emit()
        try:
            res = fn(e, '%in')
            env = run_emitted(e, {'%in': (e.mat(kind, use), values)}, flush32)
        except EvalError as x:
            check(name, False, '(%s)' % x)
            return None
        t, got = env[res]
        wrong = ['%#x: %#x not %#x' % (a, g, w) for a, g, w in zip(values, got, expect) if g != w]
        check(name, not wrong, '%d wrong, first %s' % (len(wrong), wrong[:4]))
        return t, e

    check('decode of 0x7F and 0xFF is +-480, of 0x80 -0.0', [fp8soft.reference_decode(b) for b in (0x7F, 0xFF)]
          == [480.0, -480.0] and math.copysign(1.0, fp8soft.reference_decode(0x80)) == -1.0)
    for src in (0, 1, 2):
        for out_kind, w in (('f32', 32), ('f16', 16)):
            for out in (0, 1, 2):
                expect = [fbits(fp8soft.reference_decode(b), w) for b in range(256)]
                for flush32 in (False, True):
                    name = 'decode use %d to %s use %d%s' % (src, out_kind, out, ' flushing' if flush32 else '')
                    r = emitted(name, lambda e, x: fp8soft.decode(e, x, src, out_kind, out), 'u8', src,
                                list(range(256)), expect, flush32)
                    if r:
                        check(name + ': result type', r[0] == r[1].mat(out_kind, out))

    # encode: every E4M3 value, the midpoints between neighbours (ties), the floats next to both, 448 and above,
    # infinities, NaN, zeros, 2^-10 (half the smallest step, a tie that goes to 0) and below, 32-bit denormals
    f32bits = lambda x: fbits(x, 32)
    edges = set()
    for v, _ in finite:
        edges.add(f32bits(v))
    for (v0, _), (v1, _) in zip(finite, finite[1:]):
        edges.add(f32bits((v0 + v1) / 2.0))
    edges |= {b + d for b in list(edges) for d in (-1, 1) if b + d >= 0}
    edges |= {f32bits(x) for x in (448.0, 464.0, 480.0, 512.0, 1e30, 3.4028234663852886e38, math.inf)}
    edges |= {0x43E00000 + d for d in (-1, 1, 2)}
    edges |= {0x7F800001, 0x7FC00000, 0x7FFFFFFF, 0x7FA00000}                           # NaN, quiet and signalling
    edges |= {f32bits(2.0 ** k) + d for k in range(-149, -9) for d in (-1, 0, 1)}       # 2^-10 and below
    edges |= {1, 2, 0x007FFFFF, 0x00400000, 0x00800000}                                 # 32-bit denormals
    edges = sorted(edges | {b | 0x80000000 for b in edges})
    expect = [fp8soft.reference_encode(fvalue(b, 32)) for b in edges]
    check('encode edges cover the ties', sum(1 for v0, v1 in zip(finite, finite[1:])
                                             if f32bits((v0[0] + v1[0]) / 2.0) in edges) == 126)
    for use in (0, 1, 2):
        for flush32 in (False, True):
            r = emitted('encode edges use %d%s' % (use, ' flushing' if flush32 else ''),
                        lambda e, x: fp8soft.encode(e, x, use, use), 'f32', use, edges, expect, flush32)
            if r:
                check('encode use %d: result type' % use, r[0] == r[1].mat('u8', use))
    rng = random.Random(9)
    pats = [rng.getrandbits(32) if i % 2 else (rng.getrandbits(1) << 31) | (rng.randint(100, 140) << 23)
            | rng.getrandbits(23) for i in range(100000)]       # half anywhere, half near E4M3's exponents
    emitted('encode of random bit patterns', lambda e, x: fp8soft.encode(e, x, 2, 1), 'f32', 2, pats,
            [fp8soft.reference_encode(fvalue(b, 32)) for b in pats], False)

    # the evaluator itself stops on an instruction it does not know, rather than passing it by
    e = fp8soft.Emit()
    e.op('OpBitwiseAnd', 'u32', 0, '%in', '%in')
    try:
        run_emitted(e, {'%in': (e.mat('u32', 0), [1])})
        check('evaluator stops on an unknown instruction', False)
    except EvalError:
        pass
    if TOOLS:
        temp_file_tests(check)
    print('fsr4fi rewrite: %d failures%s' % (bad, '' if TOOLS else ' (assembled checks skipped)'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
