// Storage buffer lengths for compute stages in push sets on MoltenVK (vk_pipeline.c push_fits, P.cs_ssbo_len).
//
// The Ampere lowering guards every storage buffer access with the buffer's length() (OpArrayLength). MSL reads that
// length from the stage's buffer size table, which MoltenVK fills from ordinary descriptor sets only: a push set leaves
// it unbound and length() reads 0 (tests/vk_push_sizes_test.py). So storage buffers go in ordinary sets on MoltenVK,
// which MoltenVK encodes as Metal argument buffers, and in that form Apple's compiler service runs out of memory on
// the big compute shaders ("malloc: Failed to allocate segment from range group - out of space"): five of the 28
// recorded compute pipelines never build, after up to 20 minutes of retries with the replay waiting (docs/maxwell.md).
// A compute stage holds few enough samplers for a push set, and the compiler builds the same shader with discrete
// bindings in under a minute. This rewrite lets a compute stage keep its storage buffers in a push set and still read
// right lengths: it takes them from a push constant block the runtime fills with the bound ranges.
//
// The block: struct { uint range[SPIRV_SSBO_LEN_SLOTS]; } in PushConstant storage, range[b] the byte range of the
// descriptor at binding b of set 0. Each OpArrayLength %uint %var m, with %var a storage buffer variable of set 0,
// becomes
//     r = range[binding of var]
//     len = (r >= offset ? r - offset : 0) / stride
// with offset the byte offset of member m (the runtime array) and stride its ArrayStride: what Vulkan defines the
// length of a runtime array to be for a descriptor of range r.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "spirv_ssbo_len.h"

enum {
    OP_ENTRY_POINT = 15, OP_TYPE_BOOL = 20, OP_TYPE_INT = 21, OP_TYPE_ARRAY = 28, OP_TYPE_RUNTIME_ARRAY = 29,
    OP_TYPE_STRUCT = 30, OP_TYPE_POINTER = 32, OP_CONSTANT = 43, OP_FUNCTION = 54, OP_VARIABLE = 59, OP_LOAD = 61,
    OP_ACCESS_CHAIN = 65, OP_ARRAY_LENGTH = 68, OP_DECORATE = 71, OP_MEMBER_DECORATE = 72, OP_ISUB = 130,
    OP_UDIV = 134, OP_SELECT = 169, OP_UGE = 174,
    DEC_BLOCK = 2, DEC_ARRAY_STRIDE = 6, DEC_BINDING = 33, DEC_SET = 34, DEC_OFFSET = 35,
    SC_UNIFORM = 2, SC_PUSH_CONSTANT = 9, SC_STORAGE_BUFFER = 12,
};

static int annotation(uint32_t op) {
    return op == OP_DECORATE || op == OP_MEMBER_DECORATE || (op >= 73 && op <= 75) || op == 332 || op == 5632 ||
           op == 5633;
}

uint32_t *spirv_ssbo_len(const uint32_t *w, uint64_t n, uint64_t *out_n, unsigned *n_lengths) {
    *n_lengths = 0;
    if (n < 5 || w[0] != 0x07230203u || !w[3] || w[3] > (1u << 22)) return NULL;
    uint32_t bound = w[3], boolt = 0;
    int listed = w[1] >= 0x00010400u;   // SPIR-V 1.4 lists every global variable an entry point uses
    // per id: the instruction that defines it (word index, 0 none), its Binding + 1, DescriptorSet + 1, ArrayStride
    uint64_t *def = calloc(bound, sizeof *def);
    uint32_t *bind = calloc(bound, sizeof *bind), *set = calloc(bound, sizeof *set), *stride = calloc(bound, sizeof *stride);
    uint32_t *res = NULL;
    uint64_t first_fn = 0, ann_end = 0;
    unsigned lengths = 0;
    if (!def || !bind || !set || !stride) goto done;
    for (uint64_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffffu, wc = w[i] >> 16;
        if (!wc || i + wc > n) goto done;
        const uint32_t *x = w + i;
        if (op == OP_FUNCTION && !first_fn) first_fn = i;
        if (!first_fn && annotation(op)) ann_end = i + wc;
        if (op == OP_DECORATE && wc >= 4 && x[1] < bound) {
            if (x[2] == DEC_BINDING) bind[x[1]] = x[3] + 1;
            else if (x[2] == DEC_SET) set[x[1]] = x[3] + 1;
            else if (x[2] == DEC_ARRAY_STRIDE) stride[x[1]] = x[3];
        }
        if (op == OP_TYPE_BOOL && wc == 2 && x[1] < bound) boolt = x[1];
        if (op == OP_VARIABLE && wc >= 4 && x[3] == SC_PUSH_CONSTANT) goto done;   // the block would be a second one
        if (!first_fn && wc >= 2 && x[1] < bound &&
            (op == OP_TYPE_INT || op == OP_TYPE_RUNTIME_ARRAY || op == OP_TYPE_STRUCT || op == OP_TYPE_POINTER))
            def[x[1]] = i;
        if (!first_fn && op == OP_VARIABLE && wc >= 4 && x[2] < bound) def[x[2]] = i;
        if (op == OP_ARRAY_LENGTH) lengths++;
        i += wc;
    }
    if (!lengths || !first_fn || !ann_end) goto done;
    lengths = 0;

    // Each length's binding, member offset and stride; every one must be of a shape the rewrite knows.
    typedef struct { uint32_t binding, offset, stride; } Len;
    Len *len = NULL;
    uint32_t uintt = 0, nl = 0, cap = 0;
    for (uint64_t i = first_fn; i < n; i += w[i] >> 16) {
        const uint32_t *x = w + i;
        if ((x[0] & 0xffffu) != OP_ARRAY_LENGTH) continue;
        if ((x[0] >> 16) != 5 || x[1] >= bound || x[3] >= bound) goto bad;
        const uint32_t *t = def[x[1]] ? w + def[x[1]] : NULL;   // the result type: 32-bit unsigned int
        if (!t || (t[0] & 0xffffu) != OP_TYPE_INT || t[2] != 32 || t[3] != 0 || (uintt && uintt != x[1])) goto bad;
        uintt = x[1];
        const uint32_t *v = def[x[3]] ? w + def[x[3]] : NULL;   // a variable of set 0, Uniform or StorageBuffer
        if (!v || (v[0] & 0xffffu) != OP_VARIABLE || (v[3] != SC_UNIFORM && v[3] != SC_STORAGE_BUFFER)) goto bad;
        if (set[x[3]] != 1 || !bind[x[3]] || bind[x[3]] > SPIRV_SSBO_LEN_SLOTS || v[1] >= bound) goto bad;
        const uint32_t *p = def[v[1]] ? w + def[v[1]] : NULL;
        if (!p || (p[0] & 0xffffu) != OP_TYPE_POINTER || p[3] >= bound) goto bad;
        const uint32_t *s = def[p[3]] ? w + def[p[3]] : NULL;
        if (!s || (s[0] & 0xffffu) != OP_TYPE_STRUCT || x[4] + 2 >= (s[0] >> 16) || s[2 + x[4]] >= bound) goto bad;
        uint32_t rt = s[2 + x[4]];
        const uint32_t *r = def[rt] ? w + def[rt] : NULL;
        if (!r || (r[0] & 0xffffu) != OP_TYPE_RUNTIME_ARRAY || !stride[rt]) goto bad;
        uint32_t off = UINT32_MAX;
        for (uint64_t k = 5; k < ann_end; k += w[k] >> 16)
            if ((w[k] & 0xffffu) == OP_MEMBER_DECORATE && (w[k] >> 16) == 5 && w[k + 1] == p[3] && w[k + 2] == x[4] &&
                w[k + 3] == DEC_OFFSET)
                off = w[k + 4];
        if (off == UINT32_MAX) goto bad;
        if (nl == cap) {
            Len *g = realloc(len, (cap = cap ? 2 * cap : 64) * sizeof *len);
            if (!g) goto bad;
            len = g;
        }
        len[nl++] = (Len){bind[x[3]] - 1, off, stride[rt]};
    }

    // The constants: 0, the slot count, and each binding, offset and stride, once per value.
    uint32_t cval[3 * 64 + 2], cid[3 * 64 + 2], nc = 0;
#define CONST_OF(value, out)                                                                                            \
    do {                                                                                                               \
        uint32_t v_ = (value), k_ = 0;                                                                                 \
        while (k_ < nc && cval[k_] != v_) k_++;                                                                        \
        if (k_ == nc) {                                                                                                \
            if (nc == sizeof cval / sizeof *cval) goto bad;                                                            \
            cval[nc] = v_, cid[nc] = bound++, nc++;                                                                    \
        }                                                                                                              \
        (out) = cid[k_];                                                                                               \
    } while (0)
    uint32_t c0, cslots, tmp;
    CONST_OF(0, c0);
    CONST_OF(SPIRV_SSBO_LEN_SLOTS, cslots);
    for (uint32_t k = 0; k < nl; k++) {
        CONST_OF(len[k].binding, tmp);
        CONST_OF(len[k].offset, tmp);
        CONST_OF(len[k].stride, tmp);
    }
    uint32_t newbool = !boolt;
    if (newbool) boolt = bound++;
    uint32_t arr = bound++, blk = bound++, pblk = bound++, pu = bound++, var = bound++;

    uint64_t on = n + 12 + 4ull * nc + 2 + 4 + 3 + 4 + 4 + 4 + 1 + 27ull * nl;
    res = malloc(on * sizeof *res);
    if (!res) goto bad;
    uint64_t o = 0;
    memcpy(res, w, 5 * sizeof *res);
    o = 5;
    for (uint64_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffffu, wc = w[i] >> 16;
        memcpy(res + o, w + i, wc * sizeof *res);
        if (op == OP_ENTRY_POINT && listed) res[o] += 1u << 16, res[o + wc] = var, o++;
        o += wc;
        i += wc;
        if (i == ann_end) {
            res[o++] = 4u << 16 | OP_DECORATE, res[o++] = arr, res[o++] = DEC_ARRAY_STRIDE, res[o++] = 4;
            res[o++] = 3u << 16 | OP_DECORATE, res[o++] = blk, res[o++] = DEC_BLOCK;
            res[o++] = 5u << 16 | OP_MEMBER_DECORATE, res[o++] = blk, res[o++] = 0, res[o++] = DEC_OFFSET, res[o++] = 0;
        }
    }
    if (newbool) res[o++] = 2u << 16 | OP_TYPE_BOOL, res[o++] = boolt;
    for (uint32_t k = 0; k < nc; k++)
        res[o++] = 4u << 16 | OP_CONSTANT, res[o++] = uintt, res[o++] = cid[k], res[o++] = cval[k];
    res[o++] = 4u << 16 | OP_TYPE_ARRAY, res[o++] = arr, res[o++] = uintt, res[o++] = cslots;
    res[o++] = 3u << 16 | OP_TYPE_STRUCT, res[o++] = blk, res[o++] = arr;
    res[o++] = 4u << 16 | OP_TYPE_POINTER, res[o++] = pblk, res[o++] = SC_PUSH_CONSTANT, res[o++] = blk;
    res[o++] = 4u << 16 | OP_TYPE_POINTER, res[o++] = pu, res[o++] = SC_PUSH_CONSTANT, res[o++] = uintt;
    res[o++] = 4u << 16 | OP_VARIABLE, res[o++] = pblk, res[o++] = var, res[o++] = SC_PUSH_CONSTANT;
    uint32_t li = 0;
    for (uint64_t i = first_fn; i < n;) {
        uint32_t op = w[i] & 0xffffu, wc = w[i] >> 16;
        const uint32_t *x = w + i;
        if (op != OP_ARRAY_LENGTH) {
            memcpy(res + o, x, wc * sizeof *res);
            o += wc;
            i += wc;
            continue;
        }
        const Len *L = &len[li++];
        uint32_t cb, coff, cstr, pid = bound++, r = bound++, v = r;
        CONST_OF(L->binding, cb);
        CONST_OF(L->offset, coff);
        CONST_OF(L->stride, cstr);
        res[o++] = 6u << 16 | OP_ACCESS_CHAIN, res[o++] = pu, res[o++] = pid, res[o++] = var, res[o++] = c0, res[o++] = cb;
        res[o++] = 4u << 16 | OP_LOAD, res[o++] = uintt, res[o++] = r, res[o++] = pid;
        if (L->offset) {
            uint32_t ge = bound++, d = bound++;
            v = bound++;
            res[o++] = 5u << 16 | OP_UGE, res[o++] = boolt, res[o++] = ge, res[o++] = r, res[o++] = coff;
            res[o++] = 5u << 16 | OP_ISUB, res[o++] = uintt, res[o++] = d, res[o++] = r, res[o++] = coff;
            res[o++] = 6u << 16 | OP_SELECT, res[o++] = uintt, res[o++] = v, res[o++] = ge, res[o++] = d, res[o++] = c0;
        }
        res[o++] = 5u << 16 | OP_UDIV, res[o++] = uintt, res[o++] = x[2], res[o++] = v, res[o++] = cstr;
        i += wc;
    }
#undef CONST_OF
    res[3] = bound;
    *out_n = o;
    *n_lengths = nl;
    free(len);
    goto done;
bad:
    free(len);
    free(res), res = NULL;
done:
    free(def), free(bind), free(set), free(stride);
    return res;
}
