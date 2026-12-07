// Geometry-stage fallback (vk_exec_draw.c gs_fallback): the two module rewrites it runs on.
//
// MoltenVK has no geometry stage. Bananza's terrain draws run a triangle stage that culls each triangle and appends the
// survivors' indices to a storage buffer, which later indirect draws read; nothing it rasterises is kept. The fallback
// splits such a draw in two. A points draw of the vertex stage, rasterisation off, stores each vertex's position and
// the outputs the triangle stage reads into a host buffer (spirv_gs_capture_vs). A compute dispatch of the triangle
// stage, one invocation a triangle, then reads them back (spirv_gs_compute). The rewrites know the module shape Ryu
// emits: per-vertex inputs read through access chains of the input variables, outputs written the same way.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "spirv_gs_fallback.h"

enum {
    OP_NAME = 5, OP_MEMBER_NAME = 6, OP_ENTRY_POINT = 15, OP_EXECUTION_MODE = 16, OP_CAPABILITY = 17,
    OP_TYPE_BOOL = 20, OP_TYPE_INT = 21, OP_TYPE_FLOAT = 22, OP_TYPE_VECTOR = 23, OP_TYPE_ARRAY = 28,
    OP_TYPE_RUNTIME_ARRAY = 29, OP_TYPE_STRUCT = 30, OP_TYPE_POINTER = 32, OP_CONSTANT = 43, OP_FUNCTION = 54,
    OP_FUNCTION_END = 56, OP_VARIABLE = 59, OP_LOAD = 61, OP_STORE = 62, OP_ACCESS_CHAIN = 65,
    OP_IN_BOUNDS_ACCESS_CHAIN = 66, OP_DECORATE = 71, OP_MEMBER_DECORATE = 72, OP_COMPOSITE_CONSTRUCT = 80,
    OP_COMPOSITE_EXTRACT = 81, OP_IADD = 128, OP_ISUB = 130, OP_IMUL = 132, OP_UDIV = 134, OP_UMOD = 137, OP_BITCAST = 124, OP_ULESS_THAN = 176, OP_SELECT = 169,
    OP_TYPE_VOID = 19, OP_TYPE_FUNCTION = 33, OP_MEMORY_MODEL = 14,
    OP_PHI = 245, OP_SELECTION_MERGE = 247, OP_LABEL = 248, OP_BRANCH = 249, OP_BRANCH_CONDITIONAL = 250,
    OP_RETURN = 253, OP_EMIT_VERTEX = 218, OP_END_PRIMITIVE = 219, OP_EMIT_STREAM_VERTEX = 220,
    OP_END_STREAM_PRIMITIVE = 221, OP_EXECUTION_MODE_ID = 331,
    DEC_BLOCK = 2, DEC_BUFFER_BLOCK = 3, DEC_ARRAY_STRIDE = 6, DEC_BUILTIN = 11, DEC_OFFSET = 35,
    DEC_LOCATION = 30, DEC_BINDING = 33, DEC_DESCRIPTOR_SET = 34,
    BI_POSITION = 0, BI_VERTEX_INDEX = 42, BI_GLOBAL_INVOCATION_ID = 28, BI_PRIMITIVE_ID = 7, BI_INVOCATION_ID = 8,
    SC_INPUT = 1, SC_UNIFORM = 2, SC_OUTPUT = 3, SC_PRIVATE = 6,
    MODEL_VERTEX = 0, MODEL_GEOMETRY = 3, MODEL_GLCOMPUTE = 5, MODE_LOCAL_SIZE = 17, MODE_OUTPUT_VERTICES = 26,
    MODE_OUTPUT_TRIANGLE_STRIP = 29, CAP_SHADER = 1,
    CAP_GEOMETRY = 2, CAP_GEOMETRY_POINT_SIZE = 24, CAP_GEOMETRY_STREAMS = 54,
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
#define OPW(op, len) ((uint32_t)(len) << 16 | (op))

// What the rewrites read of a module: where each id is defined and the decorations they test.
typedef struct {
    const uint32_t *w;
    uint64_t n;
    uint32_t bound, main, model, entry_at, first_fn, annot_end;
    uint32_t *def;        // word offset of the instruction that defines the id, 0 when none
    uint32_t *loc;        // Location + 1, 0 when undecorated
    uint32_t *builtin;    // BuiltIn + 1
    uint32_t *pos_member; // for a struct: member index + 1 of the member decorated BuiltIn Position
} Mod;

static void mod_free(Mod *m) { free(m->def), free(m->loc), free(m->builtin), free(m->pos_member); }

static int result_slot(uint32_t op) {
    if ((op >= 19 && op <= 39) || op == OP_LABEL || op == 11 || op == 7) return 0;
    switch (op) {
    case OP_CONSTANT: case 41: case 42: case 44: case 46: case OP_VARIABLE: case OP_LOAD: case OP_ACCESS_CHAIN:
    case OP_IN_BOUNDS_ACCESS_CHAIN: case OP_FUNCTION: return 1;
    default: return -1;
    }
}

static int mod_read(Mod *m, const uint32_t *w, uint64_t n) {
    memset(m, 0, sizeof *m);
    if (n < 5 || w[0] != 0x07230203 || w[3] > (1u << 22)) return 0;
    m->w = w, m->n = n, m->bound = w[3];
    m->def = calloc(m->bound, 4), m->loc = calloc(m->bound, 4), m->builtin = calloc(m->bound, 4);
    m->pos_member = calloc(m->bound, 4);
    if (!m->def || !m->loc || !m->builtin || !m->pos_member) return 0;
    for (uint64_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n) return 0;
        const uint32_t *a = w + i + 1;
        int rs = result_slot(op);
        if (rs >= 0 && (uint32_t)rs < len - 1 && a[rs] < m->bound) m->def[a[rs]] = (uint32_t)i;
        if (op == OP_ENTRY_POINT) {
            if (m->main) return 0;   // one entry point
            m->main = a[1], m->model = a[0], m->entry_at = (uint32_t)i;
        }
        if (op == OP_DECORATE && len >= 4 && a[0] < m->bound) {
            if (a[1] == DEC_LOCATION) m->loc[a[0]] = a[2] + 1;
            if (a[1] == DEC_BUILTIN) m->builtin[a[0]] = a[2] + 1;
        }
        if (op == OP_MEMBER_DECORATE && len >= 5 && a[0] < m->bound && a[2] == DEC_BUILTIN && a[3] == BI_POSITION)
            m->pos_member[a[0]] = a[1] + 1;
        if (op >= 71 && op <= 75) m->annot_end = (uint32_t)(i + len);
        if (op == OP_FUNCTION && !m->first_fn) m->first_fn = (uint32_t)i;
        i += len;
    }
    return m->main && m->first_fn && m->annot_end;
}

static const uint32_t *at(const Mod *m, uint32_t id) { return id < m->bound && m->def[id] ? m->w + m->def[id] : NULL; }
static uint32_t opof(const Mod *m, uint32_t id) { const uint32_t *p = at(m, id); return p ? p[0] & 0xffff : 0; }

// Types and constants the rewrites add, emitted together before the first function.
typedef struct {
    Mod *m;
    Buf types;
    uint32_t next;
} Gen;

static uint32_t fresh(Gen *g) { return g->next++; }

static uint32_t find_type(Gen *g, uint32_t op, uint32_t a0, uint32_t a1, int na) {
    const uint32_t *w = g->m->w;
    for (uint64_t i = 5; i < g->m->first_fn; i += w[i] >> 16)
        if ((w[i] & 0xffff) == op && (w[i] >> 16) == (uint32_t)na + 2 && (na < 1 || w[i + 2] == a0) && (na < 2 || w[i + 3] == a1))
            return w[i + 1];
    for (uint64_t i = 0; i < g->types.n; i += g->types.o[i] >> 16)   // added earlier
        if ((g->types.o[i] & 0xffff) == op && (g->types.o[i] >> 16) == (uint32_t)na + 2 && (na < 1 || g->types.o[i + 2] == a0) &&
            (na < 2 || g->types.o[i + 3] == a1))
            return g->types.o[i + 1];
    uint32_t id = fresh(g);
    if (na == 0) PUT(&g->types, OPW(op, 2), id);
    else if (na == 1) PUT(&g->types, OPW(op, 3), id, a0);
    else PUT(&g->types, OPW(op, 4), id, a0, a1);
    return id;
}

static uint32_t t_uint(Gen *g) { return find_type(g, OP_TYPE_INT, 32, 0, 2); }
static uint32_t t_float(Gen *g) { return find_type(g, OP_TYPE_FLOAT, 32, 0, 1); }
static uint32_t t_vec(Gen *g, uint32_t c, uint32_t k) { return find_type(g, OP_TYPE_VECTOR, c, k, 2); }
static uint32_t t_ptr(Gen *g, uint32_t sc, uint32_t to) { return find_type(g, OP_TYPE_POINTER, sc, to, 2); }

static uint32_t c_uint(Gen *g, uint32_t v) {
    uint32_t u = t_uint(g);
    for (uint64_t i = 0; i < g->types.n; i += g->types.o[i] >> 16)
        if (g->types.o[i] == OPW(OP_CONSTANT, 4) && g->types.o[i + 1] == u && g->types.o[i + 3] == v) return g->types.o[i + 2];
    uint32_t id = fresh(g);
    PUT(&g->types, OPW(OP_CONSTANT, 4), u, id, v);
    return id;
}

// The host buffer: a BufferBlock struct of one uint runtime array at set 0, binding `binding`. Returns the variable;
// its decorations go to *dec.
static uint32_t host_buffer(Gen *g, Buf *dec, uint32_t binding) {
    uint32_t u = t_uint(g), arr = fresh(g), st = fresh(g), var = fresh(g);
    PUT(&g->types, OPW(OP_TYPE_RUNTIME_ARRAY, 3), arr, u);
    PUT(&g->types, OPW(OP_TYPE_STRUCT, 3), st, arr);
    uint32_t pt = fresh(g);   // a pointer of its own: find_type would match it against the struct id only
    PUT(&g->types, OPW(OP_TYPE_POINTER, 4), pt, SC_UNIFORM, st);
    PUT(&g->types, OPW(OP_VARIABLE, 4), pt, var, SC_UNIFORM);
    PUT(dec, OPW(OP_DECORATE, 4), arr, DEC_ARRAY_STRIDE, 4);
    PUT(dec, OPW(OP_DECORATE, 3), st, DEC_BUFFER_BLOCK);
    PUT(dec, OPW(OP_MEMBER_DECORATE, 5), st, 0, DEC_OFFSET, 0);
    PUT(dec, OPW(OP_DECORATE, 4), var, DEC_DESCRIPTOR_SET, 0);
    PUT(dec, OPW(OP_DECORATE, 4), var, DEC_BINDING, binding);
    return var;
}

// Function-body helpers on the host buffer. Every index is a uint id.
typedef struct {
    Gen *g;
    Buf *b;
    uint32_t var, u, pu, c0;
} Host;

static uint32_t h_ptr(Host *h, uint32_t idx) {
    uint32_t p = fresh(h->g);
    PUT(h->b, OPW(OP_ACCESS_CHAIN, 6), h->pu, p, h->var, h->c0, idx);
    return p;
}
static uint32_t h_load(Host *h, uint32_t idx) {
    uint32_t v = fresh(h->g);
    PUT(h->b, OPW(OP_LOAD, 4), h->u, v, h_ptr(h, idx));
    return v;
}
static void h_store(Host *h, uint32_t idx, uint32_t v) { PUT(h->b, OPW(OP_STORE, 3), h_ptr(h, idx), v); }
static uint32_t h_op(Host *h, uint32_t op, uint32_t x, uint32_t y) {
    uint32_t v = fresh(h->g);
    PUT(h->b, OPW(op, 5), h->u, v, x, y);
    return v;
}

static uint32_t *finish(Buf *o, uint32_t bound, uint64_t *out_n) {
    if (o->bad) { free(o->o); return NULL; }
    o->o[3] = bound;
    *out_n = o->n;
    return o->o;
}

// Output variable at Location l that holds a vec4 of floats; 0 when none, ~0u when one exists of another type.
static uint32_t output_at(const Mod *m, uint32_t sc, uint32_t l, uint32_t v4f) {
    for (uint32_t id = 1; id < m->bound; id++) {
        if (m->loc[id] != l + 1 || opof(m, id) != OP_VARIABLE) continue;
        const uint32_t *v = at(m, id);
        if (v[3] != sc) continue;
        const uint32_t *pt = at(m, v[1]);
        if (!pt || pt[3] != v4f) return ~0u;
        return id;
    }
    return 0;
}

uint32_t *spirv_gs_capture_vs(const uint32_t *w, uint64_t n, uint32_t binding, uint32_t locs, uint64_t *out_n) {
    Mod m;
    Buf o = {0}, dec = {0}, body = {0};
    Gen g = {&m, {0}, 0};
    uint32_t *res = NULL;
    if (!mod_read(&m, w, n) || m.model != MODEL_VERTEX) goto out;
    g.next = m.bound;
    uint32_t u = t_uint(&g), f = t_float(&g), v4f = t_vec(&g, f, 4), v4u = t_vec(&g, u, 4);
    uint32_t pout = t_ptr(&g, SC_OUTPUT, v4f);
    // The variables: gl_Position (a gl_PerVertex member or its own variable), gl_VertexIndex, the location outputs.
    uint32_t pos_var = 0, pos_member = ~0u, vindex = 0, vindex_type = 0;
    for (uint32_t id = 1; id < m.bound; id++) {
        if (opof(&m, id) != OP_VARIABLE) continue;
        const uint32_t *v = at(&m, id), *pt = at(&m, v[1]);
        if (!pt) continue;
        if (v[3] == SC_OUTPUT && m.builtin[id] == BI_POSITION + 1) pos_var = id;
        if (v[3] == SC_OUTPUT && pt[3] < m.bound && m.pos_member[pt[3]]) pos_var = id, pos_member = m.pos_member[pt[3]] - 1;
        if (v[3] == SC_INPUT && m.builtin[id] == BI_VERTEX_INDEX + 1) vindex = id, vindex_type = pt[3];
    }
    if (!pos_var || !vindex) goto out;
    uint32_t outv[32];
    for (uint32_t l = 0; l < 32; l++) {
        outv[l] = (locs >> l & 1) ? output_at(&m, SC_OUTPUT, l, v4f) : 0;
        if (outv[l] == ~0u) goto out;
    }
    uint32_t var = host_buffer(&g, &dec, binding);
    Host h = {&g, NULL, var, u, t_ptr(&g, SC_UNIFORM, u), c_uint(&g, 0)};
    uint32_t c_pos = c_uint(&g, pos_member), c_minv = c_uint(&g, GSFB_HDR_MINV), c_vb = c_uint(&g, GSFB_HDR_VERTEX);
    uint32_t c_stride = c_uint(&g, gsfb_stride(locs)), cz = c_uint(&g, 0), cj[4];
    for (int j = 0; j < 4; j++) cj[j] = c_uint(&g, (uint32_t)j);
    uint32_t c_off[33];
    for (uint32_t k = 0; k < 33; k++) c_off[k] = c_uint(&g, 4 * k);

    int in_main = 0;
    for (uint64_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (i == m.annot_end) put(&o, dec.o, dec.n);
        if (i == m.first_fn) put(&o, g.types.o, g.types.n);
        if (op == OP_FUNCTION) in_main = w[i + 2] == m.main;
        if (op == OP_FUNCTION_END) in_main = 0;
        if (op == OP_RETURN && in_main) {
            body.n = 0;
            h.b = &body;
            uint32_t vi = fresh(&g), vu = vi;
            PUT(&body, OPW(OP_LOAD, 4), vindex_type, vi, vindex);
            if (vindex_type != u) { vu = fresh(&g); PUT(&body, OPW(OP_BITCAST, 4), u, vu, vi); }
            uint32_t slot = h_op(&h, OP_ISUB, vu, h_load(&h, c_minv));
            uint32_t base = h_op(&h, OP_IADD, h_load(&h, c_vb), h_op(&h, OP_IMUL, slot, c_stride));
            uint32_t field = 0;
            for (int l = -1; l < 32; l++) {
                if (l >= 0 && !(locs >> l & 1)) continue;
                uint32_t src = l < 0 ? pos_var : outv[l], bits = 0;
                if (src) {
                    uint32_t p = src, vf = fresh(&g);
                    if (l < 0 && pos_member != ~0u) { p = fresh(&g); PUT(&body, OPW(OP_ACCESS_CHAIN, 5), pout, p, pos_var, c_pos); }
                    PUT(&body, OPW(OP_LOAD, 4), v4f, vf, p);
                    bits = fresh(&g);
                    PUT(&body, OPW(OP_BITCAST, 4), v4u, bits, vf);
                }
                uint32_t fb = h_op(&h, OP_IADD, base, c_off[field++]);
                for (int j = 0; j < 4; j++) {
                    uint32_t e = cz;
                    if (bits) { e = fresh(&g); PUT(&body, OPW(OP_COMPOSITE_EXTRACT, 5), u, e, bits, (uint32_t)j); }
                    h_store(&h, j ? h_op(&h, OP_IADD, fb, cj[j]) : fb, e);
                }
            }
            put(&o, body.o, body.n);
        }
        put(&o, w + i, len);
        i += len;
    }
    Buf hdr = {0};
    put(&hdr, w, 5);
    put(&hdr, o.o, o.n);
    free(o.o);
    res = finish(&hdr, g.next, out_n);
out:
    free(dec.o), free(body.o), free(g.types.o), mod_free(&m);
    return res;
}

// Built-in inputs a compute stage reads the same way as the triangle stage did (subgroup ids and masks, size).
static int compute_builtin(uint32_t b) {
    return b == 36 || b == 41 || (b >= 4416 && b <= 4420) || b == 38 || b == 40;
}

// Pointer operands an instruction other than Load, Store and an access chain base can take (as in
// spirv_instance_c4.c pointer_use).
static int pointer_use(uint32_t op, const uint32_t *a, uint32_t na, uint32_t p) {
    uint32_t from = 0, to = 0, step = 1;
    switch (op) {
    case 68: case 83: case 67: case 70: from = 2, to = 3; break;
    case 63: case 64: from = 0, to = 2; break;
    case 57: from = 3, to = na; break;
    case 169: from = 3, to = 5; break;
    case 245: from = 2, to = na, step = 2; break;
    case 401: case 402: case 403: from = 2, to = 4; break;
    default: return 0;
    }
    for (uint32_t k = from; k < to && k < na; k += step)
        if (a[k] == p) return 1;
    return 0;
}

uint32_t spirv_gs_input_locs(const uint32_t *w, uint64_t n) {
    Mod m;
    uint32_t locs = ~0u;
    if (mod_read(&m, w, n) && m.model == MODEL_GEOMETRY) {
        locs = 0;
        for (uint32_t id = 1; id < m.bound; id++)
            if (opof(&m, id) == OP_VARIABLE && at(&m, id)[3] == SC_INPUT && m.loc[id]) {
                if (m.loc[id] > 32) { locs = ~0u; break; }
                locs |= 1u << (m.loc[id] - 1);
            }
    }
    mod_free(&m);
    return locs;
}

uint32_t *spirv_gs_compute(const uint32_t *w, uint64_t n, uint32_t binding, uint32_t locs, uint64_t *out_n, int *emits) {
    Mod m;
    Buf o = {0}, dec = {0}, fill = {0};
    Gen g = {&m, {0}, 0};
    uint32_t *res = NULL;
    uint8_t *conv = NULL;   // 1: variable moved to Private, 2: access chain into one
    uint32_t *priv_of = NULL;   // old pointer type -> Private pointer type
    if (!mod_read(&m, w, n) || m.model != MODEL_GEOMETRY) goto out;
    g.next = m.bound;
    conv = calloc(m.bound, 1), priv_of = calloc(m.bound, 4);
    if (!conv || !priv_of) goto out;
    uint32_t u = t_uint(&g), f = t_float(&g), v4f = t_vec(&g, f, 4), v4u = t_vec(&g, u, 4), v3u = t_vec(&g, u, 3);
    uint32_t bool_t = find_type(&g, OP_TYPE_BOOL, 0, 0, 0);
    // The variables: gl_in (an array of a struct with a Position member), the vec4 arrays at the Locations, outputs;
    // pos_var / pos_mem: the Position output (a vec4 variable, or member pos_mem of a struct, ~0u for the former).
    uint32_t gl_in = 0, gl_in_pos = 0, loc_var[32] = {0}, pos_var = 0, pos_mem = ~0u;
    for (uint32_t id = 1; id < m.bound; id++) {
        if (opof(&m, id) != OP_VARIABLE) continue;
        const uint32_t *v = at(&m, id), *pt = at(&m, v[1]);
        if (!pt || (v[3] != SC_INPUT && v[3] != SC_OUTPUT)) continue;
        if (v[3] == SC_OUTPUT) {
            conv[id] = 1;
            if (m.builtin[id] == BI_POSITION + 1 && pt[3] == v4f) pos_var = id, pos_mem = ~0u;
            else if (pt[3] < m.bound && m.pos_member[pt[3]]) pos_var = id, pos_mem = m.pos_member[pt[3]] - 1;
            continue;
        }
        const uint32_t *arr = at(&m, pt[3]);
        if (m.builtin[id]) {
            uint32_t b = m.builtin[id] - 1;
            if (!compute_builtin(b)) goto out;   // gl_PrimitiveIDIn, gl_InvocationID and the like
            continue;
        }
        if (!arr || (arr[0] & 0xffff) != OP_TYPE_ARRAY) goto out;
        if (m.loc[id]) {
            uint32_t l = m.loc[id] - 1;
            if (l >= 32 || !(locs >> l & 1) || arr[2] != v4f) goto out;
            loc_var[l] = id, conv[id] = 1;
            continue;
        }
        if (arr[2] < m.bound && m.pos_member[arr[2]]) { gl_in = id, gl_in_pos = m.pos_member[arr[2]] - 1, conv[id] = 1; continue; }
        goto out;
    }
    if (!gl_in) goto out;
    // Access chains rooted at the moved variables, and the uses the rewrite cannot retype.
    for (uint64_t i = m.first_fn; i < n; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        const uint32_t *a = w + i + 1;
        if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && conv[a[2]]) {
            if (a[2] == gl_in && (len < 6 || opof(&m, a[4]) != OP_CONSTANT || at(&m, a[4])[3] != gl_in_pos)) goto out;
            conv[a[1]] = 2;
        }
        for (uint32_t k = 0; k + 1 < len; k++)
            if (a[k] < m.bound && conv[a[k]] && pointer_use(op, a, len - 1, a[k])) goto out;
    }
    for (uint32_t id = 1; id < m.bound; id++) {
        if (!conv[id]) continue;
        uint32_t t = at(&m, id)[1];
        if (!priv_of[t]) priv_of[t] = fresh(&g);   // declared right after t, ahead of the variables that take it
    }
    uint32_t var = host_buffer(&g, &dec, binding);
    uint32_t gid = fresh(&g), p_v3u = t_ptr(&g, SC_INPUT, v3u);
    PUT(&g.types, OPW(OP_VARIABLE, 4), p_v3u, gid, SC_INPUT);
    PUT(&dec, OPW(OP_DECORATE, 4), gid, DEC_BUILTIN, BI_GLOBAL_INVOCATION_ID);
    Host h = {&g, &fill, var, u, t_ptr(&g, SC_UNIFORM, u), c_uint(&g, 0)};
    uint32_t p_v4 = t_ptr(&g, SC_PRIVATE, v4f), c_stride = c_uint(&g, gsfb_stride(locs)), c3 = c_uint(&g, 3);
    uint32_t c_pos = c_uint(&g, gl_in_pos), ck[3], cj[4], c_off[33];
    for (uint32_t k = 0; k < 3; k++) ck[k] = c_uint(&g, k);
    for (uint32_t j = 0; j < 4; j++) cj[j] = c_uint(&g, j);
    for (uint32_t k = 0; k < 33; k++) c_off[k] = c_uint(&g, 4 * k);
    uint32_t c_tris = c_uint(&g, GSFB_HDR_TRIS), c_minv = c_uint(&g, GSFB_HDR_MINV);
    uint32_t c_ib = c_uint(&g, GSFB_HDR_INDEX), c_vb = c_uint(&g, GSFB_HDR_VERTEX);
    // The emits: a triangle strip of at most three vertices (one triangle) is captured, each EmitVertex storing the
    // Position output to the triangle's slots of the emit region (GSFB_HDR_EMIT); any other output shape is not.
    uint32_t maxv = 0, strip = 0;
    for (uint64_t i = 5; i < m.first_fn; i += w[i] >> 16)
        if ((w[i] & 0xffff) == OP_EXECUTION_MODE && w[i + 1] == m.main) {
            if (w[i + 2] == MODE_OUTPUT_VERTICES && (w[i] >> 16) >= 4) maxv = w[i + 3];
            if (w[i + 2] == MODE_OUTPUT_TRIANGLE_STRIP) strip = 1;
        }
    int capture = pos_var && strip && maxv >= 1 && maxv <= 3;
    uint32_t cnt = 0, p_u_priv = 0, c_emit = 0, c4 = 0, c_pm = 0;
    if (capture) {
        p_u_priv = t_ptr(&g, SC_PRIVATE, u), cnt = fresh(&g);
        PUT(&g.types, OPW(OP_VARIABLE, 4), p_u_priv, cnt, SC_PRIVATE);
        c_emit = c_uint(&g, GSFB_HDR_EMIT), c4 = c_uint(&g, 4);
        if (pos_mem != ~0u) c_pm = c_uint(&g, pos_mem);
    }
    Buf *const body = &o;
    Host ho = {&g, body, var, u, h.pu, h.c0};

    // The fill: return past the last triangle, else copy the triangle's three records into gl_in and the arrays.
    uint32_t l_ret = fresh(&g), l_fill = fresh(&g), l_cont = fresh(&g);
    {
        uint32_t gv = fresh(&g), t = fresh(&g), ok = fresh(&g);
        PUT(&fill, OPW(OP_LOAD, 4), v3u, gv, gid);
        PUT(&fill, OPW(OP_COMPOSITE_EXTRACT, 5), u, t, gv, 0);
        PUT(&fill, OPW(OP_ULESS_THAN, 5), bool_t, ok, t, h_load(&h, c_tris));
        PUT(&fill, OPW(OP_SELECTION_MERGE, 3), l_cont, 0);
        PUT(&fill, OPW(OP_BRANCH_CONDITIONAL, 4), ok, l_fill, l_ret);
        PUT(&fill, OPW(OP_LABEL, 2), l_ret);
        PUT(&fill, OPW(OP_RETURN, 1));
        PUT(&fill, OPW(OP_LABEL, 2), l_fill);
        if (capture) PUT(&fill, OPW(OP_STORE, 3), cnt, ck[0]);
        uint32_t minv = h_load(&h, c_minv), vb = h_load(&h, c_vb);
        uint32_t first = h_op(&h, OP_IADD, h_load(&h, c_ib), h_op(&h, OP_IMUL, t, c3));
        for (uint32_t k = 0; k < 3; k++) {
            uint32_t idx = h_load(&h, k ? h_op(&h, OP_IADD, first, ck[k]) : first);
            uint32_t base = h_op(&h, OP_IADD, vb, h_op(&h, OP_IMUL, h_op(&h, OP_ISUB, idx, minv), c_stride));
            uint32_t field = 0;
            for (int l = -1; l < 32; l++) {
                if (l >= 0 && !(locs >> l & 1)) continue;
                uint32_t fb = h_op(&h, OP_IADD, base, c_off[field++]);
                if (l >= 0 && !loc_var[l]) continue;
                uint32_t e[4];
                for (int j = 0; j < 4; j++) e[j] = h_load(&h, j ? h_op(&h, OP_IADD, fb, cj[j]) : fb);
                uint32_t vu = fresh(&g), vf = fresh(&g), p = fresh(&g);
                PUT(&fill, OPW(OP_COMPOSITE_CONSTRUCT, 7), v4u, vu, e[0], e[1], e[2], e[3]);
                PUT(&fill, OPW(OP_BITCAST, 4), v4f, vf, vu);
                if (l < 0) PUT(&fill, OPW(OP_ACCESS_CHAIN, 6), p_v4, p, gl_in, ck[k], c_pos);
                else PUT(&fill, OPW(OP_ACCESS_CHAIN, 5), p_v4, p, loc_var[l], ck[k]);
                PUT(&fill, OPW(OP_STORE, 3), p, vf);
            }
        }
        PUT(&fill, OPW(OP_BRANCH, 2), l_cont);
        PUT(&fill, OPW(OP_LABEL, 2), l_cont);
    }

    // Struct types of the moved variables lose their Block and BuiltIn decorations: they are plain Private data now.
    uint8_t *undecorate = calloc(m.bound, 1);
    if (!undecorate) goto out;
    for (uint32_t id = 1; id < m.bound; id++) {
        if (conv[id] != 1) continue;
        undecorate[id] = 1;
        const uint32_t *pt = at(&m, at(&m, id)[1]), *t = at(&m, pt[3]);
        if (t && (t[0] & 0xffff) == OP_TYPE_ARRAY) t = at(&m, t[2]);
        if (t && (t[0] & 0xffff) == OP_TYPE_STRUCT) undecorate[t[1]] = 1;
    }

    int in_main = 0, mode_written = 0;
    uint32_t entry_label = 0;
    for (uint64_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        const uint32_t *a = w + i + 1;
        if (i == m.annot_end) put(&o, dec.o, dec.n);
        if (i == m.first_fn) put(&o, g.types.o, g.types.n);
        uint64_t next = i + len;
        if (op == OP_CAPABILITY && (a[0] == CAP_GEOMETRY || a[0] == CAP_GEOMETRY_POINT_SIZE || a[0] == CAP_GEOMETRY_STREAMS)) { i = next; continue; }
        if (op == OP_ENTRY_POINT) {
            // model, id, then the name: a nul-terminated string ending in the word that holds its nul
            uint32_t nw = 2;
            for (; nw < len - 1; nw++) {
                uint32_t x = a[nw];
                if (!(x & 0xff) || !(x & 0xff00) || !(x & 0xff0000) || !(x & 0xff000000u)) { nw++; break; }
            }
            Buf e = {0};
            PUT(&e, 0, MODEL_GLCOMPUTE);
            put(&e, a + 1, nw - 1);
            for (uint32_t k = nw; k < len - 1; k++)
                if (!conv[a[k]]) PUT(&e, a[k]);
            PUT(&e, gid);
            e.o[0] = OPW(OP_ENTRY_POINT, e.n);
            PUT(&o, e.o[0]);
            put(&o, e.o + 1, e.n - 1);
            free(e.o);
            i = next;
            continue;
        }
        if ((op == OP_EXECUTION_MODE || op == OP_EXECUTION_MODE_ID) && a[0] == m.main) {
            // the geometry modes go; LocalSize takes the place of the first
            if (!mode_written) { PUT(&o, OPW(OP_EXECUTION_MODE, 6), m.main, MODE_LOCAL_SIZE, GSFB_LOCAL_SIZE, 1, 1); mode_written = 1; }
            i = next;
            continue;
        }
        if ((op == OP_DECORATE || op == OP_MEMBER_DECORATE) && a[0] < m.bound && undecorate[a[0]]) { i = next; continue; }
        if (op == OP_EMIT_VERTEX && capture) {
            // slot = min(count, 3), the fourth slot taking any emit past the third; count++
            uint32_t k = fresh(&g), lt = fresh(&g), kk = fresh(&g), k1 = fresh(&g), gv = fresh(&g), t = fresh(&g);
            PUT(body, OPW(OP_LOAD, 4), u, k, cnt);
            PUT(body, OPW(OP_ULESS_THAN, 5), bool_t, lt, k, c3);
            PUT(body, OPW(OP_SELECT, 6), u, kk, lt, k, c3);
            PUT(body, OPW(OP_IADD, 5), u, k1, k, ck[1]);
            PUT(body, OPW(OP_STORE, 3), cnt, k1);
            PUT(body, OPW(OP_LOAD, 4), v3u, gv, gid);
            PUT(body, OPW(OP_COMPOSITE_EXTRACT, 5), u, t, gv, 0);
            uint32_t slot = h_op(&ho, OP_IADD, h_op(&ho, OP_IMUL, t, c4), kk);
            uint32_t base = h_op(&ho, OP_IADD, h_load(&ho, c_emit), h_op(&ho, OP_IMUL, slot, c4));
            uint32_t pp = pos_var, pv = fresh(&g), pu = fresh(&g);
            if (pos_mem != ~0u) { pp = fresh(&g); PUT(body, OPW(OP_ACCESS_CHAIN, 5), p_v4, pp, pos_var, c_pm); }
            PUT(body, OPW(OP_LOAD, 4), v4f, pv, pp);
            PUT(body, OPW(OP_BITCAST, 4), v4u, pu, pv);
            for (uint32_t j = 0; j < 4; j++) {
                uint32_t x = fresh(&g);
                PUT(body, OPW(OP_COMPOSITE_EXTRACT, 5), u, x, pu, j);
                h_store(&ho, j ? h_op(&ho, OP_IADD, base, cj[j]) : base, x);
            }
            i = next;
            continue;
        }
        if (op == OP_EMIT_VERTEX || op == OP_END_PRIMITIVE || op == OP_EMIT_STREAM_VERTEX || op == OP_END_STREAM_PRIMITIVE) { i = next; continue; }
        if (op == OP_VARIABLE && a[1] < m.bound && conv[a[1]]) { PUT(&o, OPW(OP_VARIABLE, 4), priv_of[a[0]], a[1], SC_PRIVATE); i = next; continue; }
        if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && conv[a[1]] == 2) {
            PUT(&o, w[i], priv_of[a[0]]);
            put(&o, a + 1, len - 2);
            i = next;
            continue;
        }
        if (op == OP_FUNCTION) in_main = a[1] == m.main;
        if (op == OP_FUNCTION_END) in_main = 0;
        if (in_main && op == OP_LABEL && !entry_label) {
            entry_label = a[0];
            put(&o, w + i, len);
            // past the block's OpVariables
            uint64_t j = next;
            while (j < n && (w[j] & 0xffff) == OP_VARIABLE) j += w[j] >> 16;
            put(&o, w + next, j - next);
            put(&o, fill.o, fill.n);
            i = j;
            continue;
        }
        if (in_main && op == OP_PHI) {   // the entry block's tail now ends l_cont
            uint32_t ins[len];
            memcpy(ins, w + i, len * 4);
            for (uint32_t k = 4; k < len; k += 2)
                if (ins[k] == entry_label) ins[k] = l_cont;
            put(&o, ins, len);
            i = next;
            continue;
        }
        put(&o, w + i, len);
        if (op == OP_TYPE_POINTER && priv_of[a[0]]) PUT(&o, OPW(OP_TYPE_POINTER, 4), priv_of[a[0]], SC_PRIVATE, a[2]);
        i = next;
    }
    free(undecorate);
    if (!mode_written || !entry_label) { free(o.o); o.o = NULL; goto out; }
    Buf hdr = {0};
    put(&hdr, w, 5);
    put(&hdr, o.o, o.n);
    free(o.o);
    o.o = NULL;
    res = finish(&hdr, g.next, out_n);
    if (res && emits) *emits = capture;
out:
    free(o.o), free(dec.o), free(fill.o), free(g.types.o), free(conv), free(priv_of), mod_free(&m);
    return res;
}

// The vertex stage of the depth pass: vertex v of the draw is emit slot v % 3 of triangle v / 3.
uint32_t *spirv_gs_depth_vs(uint32_t binding, uint64_t *out_n) {
    Buf o = {0};
    enum { VOID = 1, FN, U, I, F, V4F, V4U, P_IN_I, P_OUT_V4, ARR, ST, P_ST, P_U, VID, POS, HOST, C0, C3, C4, C_EMIT, C1, C2,
           MAIN, LABEL, FIRST };
    PUT(&o, 0x07230203, 0x00010000, 0, 0, 0);
    PUT(&o, OPW(OP_CAPABILITY, 2), CAP_SHADER);
    PUT(&o, OPW(OP_MEMORY_MODEL, 3), 0, 1);   // Logical GLSL450
    PUT(&o, OPW(OP_ENTRY_POINT, 7), MODEL_VERTEX, MAIN, 0x6e69616d, 0, VID, POS);   // "main", its nul word
    PUT(&o, OPW(OP_DECORATE, 4), VID, DEC_BUILTIN, BI_VERTEX_INDEX);
    PUT(&o, OPW(OP_DECORATE, 4), POS, DEC_BUILTIN, BI_POSITION);
    PUT(&o, OPW(OP_DECORATE, 4), ARR, DEC_ARRAY_STRIDE, 4);
    PUT(&o, OPW(OP_DECORATE, 3), ST, DEC_BUFFER_BLOCK);
    PUT(&o, OPW(OP_MEMBER_DECORATE, 5), ST, 0, DEC_OFFSET, 0);
    PUT(&o, OPW(OP_DECORATE, 4), HOST, DEC_DESCRIPTOR_SET, 0);
    PUT(&o, OPW(OP_DECORATE, 4), HOST, DEC_BINDING, binding);
    PUT(&o, OPW(OP_TYPE_VOID, 2), VOID);
    PUT(&o, OPW(OP_TYPE_FUNCTION, 3), FN, VOID);
    PUT(&o, OPW(OP_TYPE_INT, 4), U, 32, 0);
    PUT(&o, OPW(OP_TYPE_INT, 4), I, 32, 1);
    PUT(&o, OPW(OP_TYPE_FLOAT, 3), F, 32);
    PUT(&o, OPW(OP_TYPE_VECTOR, 4), V4F, F, 4);
    PUT(&o, OPW(OP_TYPE_VECTOR, 4), V4U, U, 4);
    PUT(&o, OPW(OP_TYPE_POINTER, 4), P_IN_I, SC_INPUT, I);
    PUT(&o, OPW(OP_TYPE_POINTER, 4), P_OUT_V4, SC_OUTPUT, V4F);
    PUT(&o, OPW(OP_TYPE_RUNTIME_ARRAY, 3), ARR, U);
    PUT(&o, OPW(OP_TYPE_STRUCT, 3), ST, ARR);
    PUT(&o, OPW(OP_TYPE_POINTER, 4), P_ST, SC_UNIFORM, ST);
    PUT(&o, OPW(OP_TYPE_POINTER, 4), P_U, SC_UNIFORM, U);
    PUT(&o, OPW(OP_VARIABLE, 4), P_IN_I, VID, SC_INPUT);
    PUT(&o, OPW(OP_VARIABLE, 4), P_OUT_V4, POS, SC_OUTPUT);
    PUT(&o, OPW(OP_VARIABLE, 4), P_ST, HOST, SC_UNIFORM);
    PUT(&o, OPW(OP_CONSTANT, 4), U, C0, 0);
    PUT(&o, OPW(OP_CONSTANT, 4), U, C3, 3);
    PUT(&o, OPW(OP_CONSTANT, 4), U, C4, 4);
    PUT(&o, OPW(OP_CONSTANT, 4), U, C_EMIT, GSFB_HDR_EMIT);
    PUT(&o, OPW(OP_CONSTANT, 4), U, C1, 1);
    PUT(&o, OPW(OP_CONSTANT, 4), U, C2, 2);
    PUT(&o, OPW(OP_FUNCTION, 5), VOID, MAIN, 0, FN);
    PUT(&o, OPW(OP_LABEL, 2), LABEL);
    uint32_t id = FIRST;
#define NEW (id++)
    uint32_t vi = NEW, vu = NEW, t = NEW, k = NEW, pe = NEW, e = NEW, ts = NEW, ks = NEW, s1 = NEW, base = NEW;
    PUT(&o, OPW(OP_LOAD, 4), I, vi, VID);
    PUT(&o, OPW(OP_BITCAST, 4), U, vu, vi);
    PUT(&o, OPW(OP_UDIV, 5), U, t, vu, C3);
    PUT(&o, OPW(OP_UMOD, 5), U, k, vu, C3);
    PUT(&o, OPW(OP_ACCESS_CHAIN, 6), P_U, pe, HOST, C0, C_EMIT);
    PUT(&o, OPW(OP_LOAD, 4), U, e, pe);
    PUT(&o, OPW(OP_IMUL, 5), U, ts, t, C4);
    PUT(&o, OPW(OP_IADD, 5), U, ks, ts, k);
    PUT(&o, OPW(OP_IMUL, 5), U, s1, ks, C4);
    PUT(&o, OPW(OP_IADD, 5), U, base, e, s1);
    const uint32_t cj[4] = {C0, C1, C2, C3};
    uint32_t x[4];
    for (int j = 0; j < 4; j++) {
        uint32_t a = j ? NEW : base, p = NEW;
        if (j) PUT(&o, OPW(OP_IADD, 5), U, a, base, cj[j]);
        x[j] = NEW;
        PUT(&o, OPW(OP_ACCESS_CHAIN, 6), P_U, p, HOST, C0, a);
        PUT(&o, OPW(OP_LOAD, 4), U, x[j], p);
    }
    uint32_t v4u = NEW, v4f = NEW;
    PUT(&o, OPW(OP_COMPOSITE_CONSTRUCT, 7), V4U, v4u, x[0], x[1], x[2], x[3]);
    PUT(&o, OPW(OP_BITCAST, 4), V4F, v4f, v4u);
    PUT(&o, OPW(OP_STORE, 3), POS, v4f);
    PUT(&o, OPW(OP_RETURN, 1));
    PUT(&o, OPW(OP_FUNCTION_END, 1));
#undef NEW
    return finish(&o, id, out_n);
}
