// The trivial-function inliner (spirv_inline.h), after Super Odyssey PC Recomp's post-pass of the same idea: the
// translator emits small helpers (a pack, a clamp, a select) as functions, and a call costs the driver's compiler an
// inlining decision per call site. Word-level, no SPIR-V library. Only instructions whose id operands are known are
// copied (the rest make a function non-trivial), so a literal never gets renumbered as if it were an id.
#include "spirv_inline.h"

#include <stdlib.h>
#include <string.h>

enum {
    OpLine = 8, OpExtInstImport = 11, OpExtInst = 12, OpTypeImage = 25, OpTypeSampler = 26, OpTypeSampledImage = 27,
    OpTypePointer = 32, OpFunction = 54, OpFunctionParameter = 55, OpFunctionEnd = 56,
    OpFunctionCall = 57, OpVariable = 59, OpLoad = 61, OpStore = 62, OpAccessChain = 65, OpInBoundsAccessChain = 66,
    OpDecorate = 71, OpMemberDecorate = 72, OpDecorationGroup = 73, OpGroupDecorate = 74, OpGroupMemberDecorate = 75,
    OpVectorExtractDynamic = 77,
    OpVectorInsertDynamic = 78, OpVectorShuffle = 79, OpCompositeConstruct = 80, OpCompositeExtract = 81,
    OpCompositeInsert = 82, OpCopyObject = 83, OpTranspose = 84, OpLabel = 248, OpReturn = 253, OpReturnValue = 254,
    OpNoLine = 317, OpDecorateId = 332, OpDecorateString = 5632, OpMemberDecorateString = 5633,
    MAX_BODY = 64,
};

// How many leading operand words (after the opcode word) are ids for op, given its length n (words with the opcode);
// -1 for an instruction a trivial function may not hold. ExtInst is special-cased by the caller (a literal at word 4).
static int id_words(const uint32_t *in, uint32_t n) {
    uint32_t op = in[0] & 0xffff;
    if ((op >= 126 && op <= 205) || (op >= 109 && op <= 116) || op == 124 || op == OpCopyObject || op == OpTranspose ||
        op == OpVectorExtractDynamic || op == OpVectorInsertDynamic || op == OpCompositeConstruct || op == OpAccessChain ||
        op == OpInBoundsAccessChain)
        return (int)n - 1;
    if (op == OpCompositeExtract) return n >= 4 ? 3 : -1;
    if (op == OpCompositeInsert || op == OpVectorShuffle) return n >= 5 ? 4 : -1;
    if (op == OpExtInst) return n >= 5 ? (int)n - 1 : -1;   // words 1..3 and 5.. are ids, 4 is the instruction number
    // memory operands: only Volatile, Aligned (a literal) and Nontemporal, whose operands are no ids
    if (op == OpLoad) return n == 4 || (n >= 5 && !(in[4] & ~7u)) ? 3 : -1;
    if (op == OpStore) return n == 3 || (n >= 4 && !(in[3] & ~7u)) ? 2 : -1;
    return -1;
}

typedef struct {
    uint32_t id, type;
    uint64_t body, end;   // the first instruction after OpLabel, and the terminator's offset
    uint32_t ret;         // the returned id, 0 for OpReturn
    uint32_t nparam, param0;   // the offset of the first OpFunctionParameter
    int trivial;
} Fn;

typedef struct {
    uint32_t *w;
    uint64_t n, cap;
} Buf;

static int put(Buf *b, const uint32_t *src, uint64_t k) {
    if (b->n + k > b->cap) {
        uint64_t cap = b->cap ? b->cap * 2 : 1024;
        while (cap < b->n + k) cap *= 2;
        uint32_t *nw = realloc(b->w, cap * 4);
        if (!nw) return 0;
        b->w = nw, b->cap = cap;
    }
    memcpy(b->w + b->n, src, k * 4);
    b->n += k;
    return 1;
}

uint32_t *spirv_inline(const uint32_t *w, uint64_t n, uint64_t *out_n, unsigned *n_calls) {
    if (n_calls) *n_calls = 0;
    if (n < 5 || w[0] != 0x07230203) return NULL;
    uint32_t bound = w[3];
    uint64_t fstart = 0, aend = 0;   // the first OpFunction; the end of the last annotation
    uint8_t *ptr = calloc(bound, 1);   // a pointer, image or sampler type: no OpCopyObject of it
    uint32_t glsl = 0;                 // the GLSL.std.450 import, the one instruction set whose operands are all ids
    int32_t *fidx = malloc((size_t)bound * 4);
    int32_t *deco = malloc((size_t)bound * 4);   // the first OpDecorate (an index into dofs) of an id, -1 none
    uint64_t *dofs = NULL;
    int32_t *dnext = NULL;
    uint32_t nd = 0, dcap = 0;
    Fn *fn = NULL;
    uint32_t nfn = 0, fcap = 0;
    uint32_t *map = calloc(bound, 4);
    uint32_t *out = NULL;
    Buf body = {0}, dec = {0};
    unsigned calls = 0;
    if (!ptr || !fidx || !deco || !map) goto done;
    memset(fidx, 0xff, (size_t)bound * 4), memset(deco, 0xff, (size_t)bound * 4);

    // one pass: the pointer types, the decorations, the functions and whether each is trivial
    Fn *cur = NULL;
    int labels = 0, count = 0;
    for (uint64_t i = 5; i < n;) {
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (!len || i + len > n) goto done;
        if ((op == OpTypePointer || op == OpTypeImage || op == OpTypeSampler || op == OpTypeSampledImage) && len >= 2 &&
            w[i + 1] < bound)
            ptr[w[i + 1]] = 1;
        else if (op == OpExtInstImport && len >= 6 && !memcmp(w + i + 2, "GLSL.std.450", 12)) glsl = w[i + 1];
        else if (op == OpGroupDecorate || op == OpGroupMemberDecorate) goto done;   // decorations under a group id: not tracked
        else if (op == OpDecorate || op == OpMemberDecorate || op == OpDecorationGroup || op == OpGroupDecorate ||
                 op == OpDecorateId || op == OpDecorateString || op == OpMemberDecorateString) {
            aend = i + len;
            if (len >= 2 && w[i + 1] < bound) {
                if (nd == dcap) {
                    dcap = dcap ? dcap * 2 : 256;
                    uint64_t *a = realloc(dofs, dcap * 8);
                    int32_t *b = a ? realloc(dnext, dcap * 4) : NULL;
                    if (a) dofs = a;
                    if (!b) goto done;
                    dnext = b;
                }
                dofs[nd] = i, dnext[nd] = deco[w[i + 1]], deco[w[i + 1]] = (int32_t)nd, nd++;
            }
        } else if (op == OpFunction && len == 5) {
            if (!fstart) fstart = i;
            if (nfn == fcap) {
                fcap = fcap ? fcap * 2 : 16;
                Fn *a = realloc(fn, fcap * sizeof *fn);
                if (!a) goto done;
                fn = a;
            }
            cur = &fn[nfn];
            *cur = (Fn){.id = w[i + 2], .type = w[i + 1],   // DontInline (function control bit 1) is kept as asked
                        .trivial = w[i + 1] < bound && !ptr[w[i + 1]] && !(w[i + 3] & 2)};
            if (cur->id < bound) fidx[cur->id] = (int32_t)nfn;
            nfn++;
            labels = count = 0;
        } else if (cur) {
            if (op == OpFunctionParameter) {   // the parameters are read back as a run of 3-word instructions
                if (len != 3 || (cur->nparam && i != cur->param0 + 3ull * cur->nparam)) cur->trivial = 0;
                if (!cur->nparam++) cur->param0 = (uint32_t)i;
            } else if (op == OpLabel) {
                if (++labels > 1) cur->trivial = 0;
                cur->body = i + len;
            } else if (op == OpReturn || op == OpReturnValue) {
                cur->end = i, cur->ret = op == OpReturnValue && len == 2 ? w[i + 1] : 0;
            } else if (op == OpFunctionEnd) {
                if (!cur->end) cur->trivial = 0;
                cur = NULL;
            } else if (op != OpLine && op != OpNoLine &&
                       (id_words(w + i, len) < 0 || ++count > MAX_BODY || (op != OpStore && (len < 3 || w[i + 2] >= bound)) ||
                        (op == OpExtInst && w[i + 3] != glsl))) {
                cur->trivial = 0;   // a call, a local variable, a branch, an image or anything else not known
            }
        }
        i += len;
    }
    if (!fstart || !nfn) goto done;
    // a decorated parameter, or an id decorated by anything but a plain OpDecorate, keeps its function as it is
    for (uint32_t f = 0; f < nfn; f++) {
        if (!fn[f].trivial) continue;
        for (uint64_t i = fn[f].param0, k = 0; k < fn[f].nparam; k++, i += 3)
            if (w[i + 2] >= bound || deco[w[i + 2]] >= 0) fn[f].trivial = 0;
        for (uint64_t i = fn[f].body; fn[f].trivial && i < fn[f].end; i += w[i] >> 16)
            if ((w[i] & 0xffff) != OpStore && (w[i] & 0xffff) != OpLine && (w[i] & 0xffff) != OpNoLine)
                for (int32_t d = w[i + 2] < bound ? deco[w[i + 2]] : -1; d >= 0; d = dnext[d])
                    if ((w[dofs[d]] & 0xffff) != OpDecorate) fn[f].trivial = 0;
    }

    // the functions again, with each call to a trivial one replaced by its body
    uint32_t next = bound;
    for (uint64_t i = fstart; i < n;) {
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        int32_t f = op == OpFunctionCall && len >= 4 && w[i + 3] < bound ? fidx[w[i + 3]] : -1;
        if (f < 0 || !fn[f].trivial || len - 4 != fn[f].nparam) {
            if (!put(&body, w + i, len)) goto done;
            i += len;
            continue;
        }
        const Fn *c = &fn[f];
        for (uint32_t k = 0; k < c->nparam; k++) map[w[c->param0 + 3 * k + 2]] = w[i + 4 + k];
        for (uint64_t j = c->body; j < c->end; j += w[j] >> 16) {
            uint32_t jl = w[j] >> 16, jop = w[j] & 0xffff;
            if (jop == OpLine || jop == OpNoLine) continue;
            uint32_t ins[MAX_BODY * 4 + 16];
            if (jl > sizeof ins / 4) goto done;
            memcpy(ins, w + j, jl * 4);
            int ids = id_words(ins, jl);
            int has_result = jop != OpStore;
            for (int k = 1; k <= ids; k++) {
                if (jop == OpExtInst && k == 4) continue;
                if (has_result && k == 2) continue;
                if (ins[k] < bound && map[ins[k]]) ins[k] = map[ins[k]];
            }
            if (has_result) {
                uint32_t old = w[j + 2];
                ins[2] = map[old] = next++;
                for (int32_t d = deco[old]; d >= 0; d = dnext[d]) {   // the callee's decorations, for the new id
                    uint32_t dl = w[dofs[d]] >> 16, dw[16];
                    if (dl > 16) goto done;
                    memcpy(dw, w + dofs[d], dl * 4);
                    dw[1] = ins[2];
                    if (!put(&dec, dw, dl)) goto done;
                }
            }
            if (!put(&body, ins, jl)) goto done;
        }
        if (c->ret) {
            uint32_t v = c->ret < bound && map[c->ret] ? map[c->ret] : c->ret;
            uint32_t cp[4] = {4u << 16 | OpCopyObject, w[i + 1], w[i + 2], v};
            if (!put(&body, cp, 4)) goto done;
        }
        for (uint32_t k = 0; k < c->nparam; k++) map[w[c->param0 + 3 * k + 2]] = 0;
        for (uint64_t j = c->body; j < c->end; j += w[j] >> 16)
            if ((w[j] & 0xffff) != OpStore && (w[j] & 0xffff) != OpLine && (w[j] & 0xffff) != OpNoLine) map[w[j + 2]] = 0;
        calls++;
        i += len;
    }
    if (!calls) goto done;

    // the module: everything before the functions (the new decorations after the last annotation), then the functions
    uint64_t pre = dec.n ? aend : fstart;
    uint64_t total = fstart + dec.n + body.n;
    out = malloc(total * 4);
    if (!out) goto done;
    memcpy(out, w, pre * 4);
    memcpy(out + pre, dec.w, dec.n * 4);
    memcpy(out + pre + dec.n, w + pre, (fstart - pre) * 4);
    memcpy(out + fstart + dec.n, body.w, body.n * 4);
    out[3] = next;
    *out_n = total;
    if (n_calls) *n_calls = calls;

done:
    free(ptr), free(fidx), free(deco), free(dofs), free(dnext), free(fn), free(map), free(body.w), free(dec.w);
    return out;
}
