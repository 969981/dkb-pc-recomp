// Precise float multiplies and adds written as fused multiply-adds, for MoltenVK (gfx_spirv.c gfx_spirv_final,
// DKB_PRECISE_FMA).
//
// The translator decorates every float multiply and add NoContraction, so a driver does not fuse a multiply with the
// add after it: Maxwell rounds the two separately, and a fused result differs in the last bit (depth passes that must
// match, positions computed by two stages). Metal fuses x * y + z in every math mode, fast math off and
// MTLMathModeSafe included, so SPIRV-Cross keeps the separate rounding by calling a helper for each decorated operation,
// spvFMul(l, r) = fma(l, r, 0) and spvFAdd(l, r) = fma(1, l, r), marked [[clang::optnone]]. The Metal compiler's
// handling of those calls is what makes a large stage slow to build: the NVN 2 compute stage 97b80484e9527d5e
// (340 KB of SPIR-V, 316 spvFMul and 114 spvFAdd calls) took 44.5 s to become a compute pipeline on an M-series GPU
// with the helpers and 16.3 s with the same fma calls inlined, and the game waited for it on first use
// (44 s with no frame).
//
// The rewrite writes the operations as those fma calls directly, which SPIRV-Cross emits inline: an fma is never fused
// further, and a test kernel of fma(1, fma(x, y, -0), z) kept the separate rounding in every Metal math mode for
// 65 536 inputs where the fused result differs. Both forms are exact: fma(a, b, -0.0) is round(a * b), the -0.0 addend
// keeping the sign of a zero product (SPIRV-Cross's +0 addend turns -0 into +0), and fma(1.0, a, b) is round(a + b).
// Only 32-bit float scalars are rewritten, the only decorated multiplies and adds in 1164 of the game's modules.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "spirv_precise_fma.h"

enum {
    OP_EXT_INST_IMPORT = 11, OP_EXT_INST = 12, OP_TYPE_FLOAT = 22, OP_CONSTANT = 43, OP_FUNCTION = 54,
    OP_DECORATE = 71, OP_FADD = 129, OP_FMUL = 133, DEC_NO_CONTRACTION = 42, GLSL_FMA = 50,
};

typedef struct {
    uint32_t *o;
    uint64_t n, cap;
    int bad;
} Buf;

static void put(Buf *b, const uint32_t *w, uint64_t n) {
    if (b->bad) return;
    if (b->n + n > b->cap) {
        uint64_t cap = (b->n + n) * 2 + 64;
        uint32_t *p = realloc(b->o, cap * 4);
        if (!p) { b->bad = 1; return; }
        b->o = p, b->cap = cap;
    }
    memcpy(b->o + b->n, w, n * 4);
    b->n += n;
}

#define PUT(b, ...) do { const uint32_t ins_[] = {__VA_ARGS__}; put(b, ins_, sizeof ins_ / 4); } while (0)

uint32_t *spirv_precise_fma(const uint32_t *w, uint64_t n, uint64_t *out_n, unsigned *n_mul, unsigned *n_add) {
    *n_mul = *n_add = 0;
    if (n < 5 || w[0] != 0x07230203) return NULL;
    uint32_t bound = w[3];
    if (bound > (1u << 22) || bound > UINT32_MAX - 2) return NULL;
    uint8_t *precise = calloc(bound, 1);
    if (!precise) return NULL;
    uint32_t *out = NULL, glsl = 0, f32 = 0;
    Buf b = {0};
    uint64_t fn_at = 0;
    unsigned found = 0;
    for (uint64_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n) goto done;
        const uint32_t *a = w + i + 1;
        if (op == OP_EXT_INST_IMPORT && len >= 3 && !strncmp((const char *)(a + 1), "GLSL.std.450", (len - 2) * 4))
            glsl = a[0];
        else if (op == OP_DECORATE && len == 3 && a[1] == DEC_NO_CONTRACTION && a[0] < bound) precise[a[0]] = 1;
        else if (op == OP_TYPE_FLOAT && len == 3 && a[1] == 32) {
            if (f32) goto done;   // two 32-bit float types: not a layout the translator writes
            f32 = a[0];
        } else if (op == OP_FUNCTION && !fn_at) fn_at = i;
        else if ((op == OP_FMUL || op == OP_FADD) && len == 5 && fn_at && a[0] == f32 && a[1] < bound && precise[a[1]])
            found++;
        i += len;
    }
    if (!found || !glsl || !f32 || !fn_at) goto done;

    uint32_t neg_zero = bound, one = bound + 1;
    put(&b, w, 5);
    for (uint64_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        const uint32_t *a = w + i + 1;
        if (i == fn_at) {   // the end of the declarations: the two addend and factor constants
            PUT(&b, 4u << 16 | OP_CONSTANT, f32, neg_zero, 0x80000000u);
            PUT(&b, 4u << 16 | OP_CONSTANT, f32, one, 0x3f800000u);
        }
        if ((op == OP_FMUL || op == OP_FADD) && len == 5 && i > fn_at && a[0] == f32 && a[1] < bound && precise[a[1]]) {
            if (op == OP_FMUL) {
                PUT(&b, 8u << 16 | OP_EXT_INST, f32, a[1], glsl, GLSL_FMA, a[2], a[3], neg_zero);
                (*n_mul)++;
            } else {
                PUT(&b, 8u << 16 | OP_EXT_INST, f32, a[1], glsl, GLSL_FMA, one, a[2], a[3]);
                (*n_add)++;
            }
        } else put(&b, w + i, len);
        i += len;
    }
    if (b.bad) goto done;
    b.o[3] = bound + 2;
    *out_n = b.n;
    out = b.o, b.o = NULL;
done:
    free(b.o);
    free(precise);
    return out;
}
