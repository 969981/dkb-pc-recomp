// The pack reader and the frame rule of frame_gen_by = fsr4 (runtime/fsr4fi_plan.h) on the CPU: no Vulkan, no pack.
//
// The reader: a small plan written here is read back field by field; then one line at a time is spoiled in every way
// the reader must refuse (the plan comes from a folder the user points at, and what it says is replayed on the GPU).
// The frame rule: every row of its case table, then random runs of frames against a reference that keeps the whole
// history and decides each frame by looking back at it. What the shaders need against a device (fsr4fi_device_covers):
// its case table, against RADV's entries on an RX 7900 XTX written out by hand, then random plans and devices against
// a reference that loops over every entry and role, written plainly; each both strict (matrix types by use and
// conversions refused, as on every driver but RADV) and loose (as on RADV).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fsr4fi_plan.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
#define NAMED(c, name) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, name); } } while (0)

static const char *const GOOD[] = {
    "fsr4fi-pack 2",
    "size 24 12",
    "sampler S0 0 0 2",
    "image I2 83 8 4",
    "image I5 101 8 4",
    "image I6 101 8 4",
    "image I10 37 24 12",
    "image I12 16 1 1",
    "image I13 37 1 1",
    "buffer scratch 640",
    "buffer weights 16 weights.bin",
    "imagedata I12 i12.bin",
    "const tensor tensor.bin",
    "standin Hui I13",
    "pipeline 0 p000.spv pass0 32 320:0:S0 0:7 1:2 2:2 7:2 128:7 129:3 256:6 257:6",
    "pipeline 191 p191.spv main 0 320:0:S0 0:2 1:2 128:3 256:6",
    "list 0",
    "dispatch 191 1 1 1 0=Hmotion 1=Hdepth 128=I2 256=dilate",
    "clear I5",
    "copy I5 I6 8 4",
    "dispatch 0 3 2 1 0=weights 1=I10 2=Hscene 7=Hui 128=scratch 129=Hout 256=frame 257=tensor",
    "copy Hscene I10 24 12",
    "list 1",
    "dispatch 191 1 1 1 0=Hmotion 1=Hdepth 128=I2 256=dilate",
    "clear I6",
    "dispatch 0 3 2 1 0=weights 1=I10 2=Hpresent 7=I13 128=scratch 129=Hout 256=frame 257=tensor",
    "copy Hpresent I10 24 12",
    // what the shaders need: tools/fsr4fi/mkpack.py writes these before list 0, the reader takes them on any line, and
    // here they come last so that the refusals below can name them as the last five lines
    "capability Shader",
    "capability CooperativeMatrixKHR",
    "matrix f16 3 16 16 a",
    "matrix u32 3 16 16 b",
    "muladd u8 s8 s32 s32 16 16 16 3 14",
};
enum { NGOOD = sizeof GOOD / sizeof GOOD[0] };

static char text[8192];
// The good plan with line `at` replaced by `with` (NULL: left out); at < 0 for the plan as it is.
static size_t plan(int at, const char *with) {
    size_t n = 0;
    for (int i = 0; i < NGOOD; i++) {
        const char *l = i == at ? with : GOOD[i];
        if (l) n += (size_t)snprintf(text + n, sizeof text - n, "%s\n", l);
    }
    return n;
}

static int refused(int at, const char *with, const char *words) {
    static Fsr4fiPlan p;
    char err[160];
    size_t n = plan(at, with);
    if (fsr4fi_plan_parse(text, n, &p, err)) {
        fsr4fi_plan_free(&p);
        printf("  accepted: line %d as \"%s\"\n", at + 1, with ? with : "(left out)");
        return 0;
    }
    if (!strstr(err, words))
        printf("  refused line %d as \"%s\" with \"%s\", expected \"%s\"\n", at + 1, with ? with : "", err, words);
    return strstr(err, words) != NULL && p.list[0] == NULL && p.list[1] == NULL;
}

// The frame rule's reference: the whole history is kept, and a frame is decided by looking back at it.
typedef struct { int ready, size_ok, upscaler_reset, hudless; uint64_t sequence; uint32_t format; } Event;
static Fsr4fiStep reference(const Event *e, int n) {   // the step of event n - 1
    Fsr4fiStep r = {0, 0, 0, 0, 0, FSR4FI_WHY_MADE};
    const Event *now = &e[n - 1], *before = n > 1 ? &e[n - 2] : NULL;
    int recorded_before = 0;
    for (int i = 0; i < n - 1; i++) recorded_before += e[i].ready && e[i].size_ok;
    if (!now->ready) { r.why = FSR4FI_WHY_UNREADY; return r; }
    if (!now->size_ok) { r.why = FSR4FI_WHY_SIZE; return r; }
    r.record = 1, r.list = recorded_before % 2, r.count = (uint64_t)recorded_before;
    int before_recorded = before && before->ready && before->size_ok;
    r.reset = !before_recorded || now->upscaler_reset || now->sequence != before->sequence + 1 ||
              (now->hudless != 0) != (before->hudless != 0) || now->format != before->format;
    r.generated = !r.reset;
    // the reason is the first that holds, in the enum's order; a generated frame has none
    if (!before_recorded) r.why = FSR4FI_WHY_FIRST;
    else if (now->sequence != before->sequence + 1) r.why = FSR4FI_WHY_GAP;
    else if (now->upscaler_reset) r.why = FSR4FI_WHY_UPSCALER;
    else if ((now->hudless != 0) != (before->hudless != 0)) r.why = FSR4FI_WHY_HUD;
    else if (now->format != before->format) r.why = FSR4FI_WHY_FORMAT;
    return r;
}

static int same(Fsr4fiStep a, Fsr4fiStep b) {
    return a.record == b.record && a.reset == b.reset && a.list == b.list && a.generated == b.generated &&
           a.count == b.count && a.why == b.why && (a.why == FSR4FI_WHY_MADE) == (a.generated != 0);
}

// ---- what the shaders need, against a device (fsr4fi_device_covers)
enum { F16 = 0, F32 = 1, S8 = 3, S16 = 4, S32 = 5, U8 = 7, U32 = 9, SUB = 3, WG = 2 };

// RADV on an RX 7900 XTX (GFX11), as Mesa 26.3's radv_physical_device.c fill_array_sizes_structs lists its entries:
// every 8-bit integer A and B with a 32-bit integer accumulator (the saturating ones only with a signed accumulator),
// then f16 x f16 + f16 and f16 x f16 + f32, all 16x16x16 at subgroup scope. nv: started with
// radv_cooperative_matrix2_nv=true, which adds VK_NV_cooperative_matrix2: its conversions, and the same types as
// flexible entries of granularity 16 up to 1024. No 8-bit float matrices on GFX11. loose is 1, as
// runtime/vk_fsr4fi.c device_needs sets it on RADV; a strict row sets it to 0 after this.
static void radv(Fsr4fiDevice *d, int nv) {
    memset(d, 0, sizeof *d);
    d->loose = 1;
    for (int f = 0; f < FSR4FI_FEATURES; f++) d->feature[f] = f != FSR4FI_F_FLOAT8_COOP;
    d->feature[FSR4FI_F_COOP_CONVERSIONS] = (uint8_t)nv;
    for (int as = 0; as < 2; as++)
        for (int bs = 0; bs < 2; bs++)
            for (int cs = 0; cs < 2; cs++)
                for (int sat = 0; sat < 2; sat++)
                    if (cs || !sat)
                        d->entry[d->nentries++] = (Fsr4fiEntry){16, 16, 16, as ? S8 : U8, bs ? S8 : U8, cs ? S32 : U32,
                                                                cs ? S32 : U32, SUB, (uint32_t)sat};
    d->entry[d->nentries++] = (Fsr4fiEntry){16, 16, 16, F16, F16, F16, F16, SUB, 0};
    d->entry[d->nentries++] = (Fsr4fiEntry){16, 16, 16, F16, F16, F32, F32, SUB, 0};
    if (nv) {
        d->flexible = 1, d->max_dimension = 1024, d->nflex = d->nentries;
        memcpy(d->flex, d->entry, sizeof d->entry);
    }
}

static Fsr4fiPlan need;   // a plan of needs only, built by the case table
static void need_reset(const char *cap) {
    memset(&need, 0, sizeof need);
    if (cap) strcpy(need.cap[need.ncaps++], cap);
}
static void need_matrix(uint32_t comp, uint32_t scope, uint32_t rows, uint32_t cols, uint32_t use) {
    need.matrix[need.nmatrices++] = (Fsr4fiMatrix){comp, scope, rows, cols, use};
}
static void need_muladd(uint32_t a, uint32_t b, uint32_t c, uint32_t r, uint32_t m, uint32_t n, uint32_t k,
                        uint32_t scope, uint32_t operands) {
    need.muladd[need.nmuladds++] = (Fsr4fiMulAdd){a, b, c, r, m, n, k, scope, operands};
}
// The plan against the device: covered when refusal is NULL, else refused with those words in the message.
static int verdict(const Fsr4fiPlan *p, const Fsr4fiDevice *d, const char *refusal) {
    char err[160];
    const int covered = fsr4fi_device_covers(p, d, err);
    const int ok = refusal ? !covered && strstr(err, refusal) != NULL : covered;
    if (!ok) printf("  %s, expected %s%s\n", covered ? "covered" : err, refusal ? "a refusal with: " : "covered",
                    refusal ? refusal : "");
    return ok;
}

// The reference: the Vulkan specification's capability table (vk.xml spirvcapability) written out again, and every
// entry tried in every role, plainly. Strict (loose 0), a role counts only for the use VUID 10163 gives it: AType and
// MSize x KSize for the A use (0), BType and KSize x NSize for the B use (1), CType or ResultType and MSize x NSize for
// the accumulator use (2); and a plan that lists CooperativeMatrixConversionsNV is refused whatever else it holds.
static int ref_cap(const char *name, const Fsr4fiDevice *d) {
    static const struct { const char *name; int f[3]; } t[] = {
        {"Shader", {-2, -1, -1}}, {"ImageQuery", {-2, -1, -1}}, {"StorageImageExtendedFormats", {-2, -1, -1}},
        {"VulkanMemoryModel", {FSR4FI_F_MEMORY_MODEL, -1, -1}}, {"Float16", {FSR4FI_F_FLOAT16, -1, -1}},
        {"Int8", {FSR4FI_F_INT8, -1, -1}}, {"Int64", {FSR4FI_F_INT64, -1, -1}},
        {"VariablePointersStorageBuffer", {FSR4FI_F_VARIABLE_POINTERS_SB, -1, -1}},
        {"VariablePointers", {FSR4FI_F_VARIABLE_POINTERS, -1, -1}},
        {"StorageImageWriteWithoutFormat", {FSR4FI_F_WRITE_WITHOUT_FORMAT, -1, -1}},
        {"Int64Atomics",
         {FSR4FI_F_BUFFER_INT64_ATOMICS, FSR4FI_F_SHARED_INT64_ATOMICS, FSR4FI_F_IMAGE_INT64_ATOMICS}},
        {"Int64ImageEXT", {FSR4FI_F_IMAGE_INT64_ATOMICS, -1, -1}},
        {"CooperativeMatrixKHR", {FSR4FI_F_COOPERATIVE_MATRIX, -1, -1}},
        {"CooperativeMatrixConversionsNV", {FSR4FI_F_COOP_CONVERSIONS, -1, -1}},
        {"Float8CooperativeMatrixEXT", {FSR4FI_F_FLOAT8_COOP, -1, -1}},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        if (strcmp(name, t[i].name)) continue;
        if (t[i].f[0] == -2) return 1;
        for (int j = 0; j < 3; j++)
            if (t[i].f[j] >= 0 && d->feature[t[i].f[j]]) return 1;
        return 0;
    }
    return 0;
}
static int ref_fits(uint32_t rows, uint32_t cols, uint32_t entry_rows, uint32_t entry_cols, int flexible) {
    if (!flexible) return rows == entry_rows && cols == entry_cols;
    return entry_rows != 0 && entry_cols != 0 && rows % entry_rows == 0 && cols % entry_cols == 0;
}
static int ref_signed(uint32_t t) { return t == S8 || t == S16 || t == S32 || t == 6; }
static int ref_covers(const Fsr4fiPlan *p, const Fsr4fiDevice *d, int loose) {
    for (int i = 0; i < p->ncaps; i++)
        if (!ref_cap(p->cap[i], d)) return 0;
    for (int i = 0; i < p->ncaps; i++)
        if (!loose && !strcmp(p->cap[i], "CooperativeMatrixConversionsNV")) return 0;
    for (int i = 0; i < p->nmatrices; i++) {
        const Fsr4fiMatrix *x = &p->matrix[i];
        int found = 0;
        if (d->flexible && (x->rows > d->max_dimension || x->cols > d->max_dimension)) return 0;
        for (int list = 0; list < (d->flexible ? 2 : 1); list++)
            for (int k = 0; k < (list ? d->nflex : d->nentries); k++) {
                const Fsr4fiEntry *e = list ? &d->flex[k] : &d->entry[k];
                if (e->scope != x->scope || (list && x->scope == WG)) continue;
                const int as_a = loose || x->use == 0, as_b = loose || x->use == 1, as_acc = loose || x->use == 2;
                if (as_a && x->comp == e->a && ref_fits(x->rows, x->cols, e->m, e->k, list)) found = 1;     // A
                if (as_b && x->comp == e->b && ref_fits(x->rows, x->cols, e->k, e->n, list)) found = 1;     // B
                if (as_acc && x->comp == e->c && ref_fits(x->rows, x->cols, e->m, e->n, list)) found = 1;   // C
                if (as_acc && x->comp == e->r && ref_fits(x->rows, x->cols, e->m, e->n, list)) found = 1;   // result
            }
        if (!found) return 0;
    }
    for (int i = 0; i < p->nmuladds; i++) {
        const Fsr4fiMulAdd *x = &p->muladd[i];
        int found = 0;
        if (d->flexible && (x->m > d->max_dimension || x->n > d->max_dimension || x->k > d->max_dimension)) return 0;
        for (int list = 0; list < (d->flexible ? 2 : 1); list++)
            for (int k = 0; k < (list ? d->nflex : d->nentries); k++) {
                const Fsr4fiEntry *e = list ? &d->flex[k] : &d->entry[k];
                const uint32_t o = x->operands;
                if (x->a != e->a || x->b != e->b || x->c != e->c || x->r != e->r) continue;
                if (e->scope != x->scope || (list && x->scope == WG)) continue;
                if (!ref_fits(x->m, x->k, e->m, e->k, list) || !ref_fits(x->k, x->n, e->k, e->n, list) ||
                    !ref_fits(x->m, x->n, e->m, e->n, list))
                    continue;
                if (((o & 1) != 0) != ref_signed(e->a) || ((o & 2) != 0) != ref_signed(e->b)) continue;
                if (((o & 4) != 0) != ref_signed(e->c) || ((o & 8) != 0) != ref_signed(e->r)) continue;
                if (((o & 16) != 0) != (e->saturating != 0) || (o & ~31u)) continue;
                found = 1;
            }
        if (!found) return 0;
    }
    return 1;
}

static uint32_t rnd(uint32_t n) {   // a fixed sequence, so a failure repeats
    static uint64_t seed = 12345;
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(seed >> 33) % n;
}

// A pack folder in memory for fsr4fi_plan_open: file names and their text (NULL text: there, but unreadable).
typedef struct { const char *name, *text; } MemFile;
typedef struct { const MemFile *files; int n; } MemFolder;
static int mem_exists(void *ctx, const char *name) {
    const MemFolder *f = ctx;
    for (int i = 0; i < f->n; i++)
        if (!strcmp(f->files[i].name, name)) return 1;
    return 0;
}
static char *mem_read(void *ctx, const char *name, size_t *len) {
    const MemFolder *f = ctx;
    for (int i = 0; i < f->n; i++)
        if (!strcmp(f->files[i].name, name) && f->files[i].text) {
            *len = strlen(f->files[i].text);
            char *t = malloc(*len + 1);
            memcpy(t, f->files[i].text, *len + 1);
            return t;
        }
    return NULL;
}
// A pack folder on disk (a pack tools/fsr4fi/static.py made, which tests/fsr4fi_plan_test.py passes).
static FILE *disk_open(const char *folder, const char *name) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    return fopen(path, "rb");
}
static int disk_exists(void *ctx, const char *name) {
    FILE *f = disk_open(ctx, name);
    if (f) fclose(f);
    return f != NULL;
}
static char *disk_read(void *ctx, const char *name, size_t *len) {
    FILE *f = disk_open(ctx, name);
    char *t = f ? malloc(1 << 16) : NULL;
    *len = t ? fread(t, 1, 1 << 16, f) : 0;
    if (f) fclose(f);
    return t;
}
static long disk_size(const char *folder, const char *name) {
    FILE *f = disk_open(folder, name);
    long n = -1;
    if (f && !fseek(f, 0, SEEK_END)) n = ftell(f);
    if (f) fclose(f);
    return n;
}

// One row of the case table "which plan the game takes" (fsr4fi_plan.h): the folder's files, the output size, and
// what fsr4fi_plan_open must give: its result, the file read, and the read plan's size.
// fsr4fi_dll_hint's exists: ctx is a NULL-ended list of the paths that are there.
static int path_in(void *ctx, const char *path) {
    for (const char *const *p = ctx; *p; p++)
        if (!strcmp(*p, path)) return 1;
    return 0;
}

static int plan_row(const MemFile *files, int n, unsigned w, unsigned h, int want, const char *want_name,
                    unsigned want_w, unsigned want_h) {
    MemFolder mf = {files, n};
    const Fsr4fiFolder f = {mem_exists, mem_read, &mf};
    static Fsr4fiPlan p;
    char name[FSR4FI_NAME] = "x", err[160];
    const int got = fsr4fi_plan_open(&f, w, h, &p, name, err);
    int ok = got == want;
    if (want == FSR4FI_PLAN_READ) ok = ok && !strcmp(name, want_name) && p.out_w == want_w && p.out_h == want_h;
    else ok = ok && p.list[0] == NULL && p.list[1] == NULL;
    if (!ok) printf("  plan row at %ux%u: %d (%s, %s), expected %d (%s)\n", w, h, got, name, err, want,
                    want_name ? want_name : "-");
    if (got == FSR4FI_PLAN_READ) fsr4fi_plan_free(&p);
    return ok;
}

int main(int argc, char **argv) {
    static Fsr4fiPlan p;
    char err[160];
    // ---- the plans the pack tool writes (tests/fsr4fi_plan_test.py passes them): each is read
    int nplans = argc - 1;
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--pack")) nplans = i - 1;
    for (int i = 1; i <= nplans; i++) {
        static char written[1 << 16];
        FILE *f = fopen(argv[i], "rb");
        const size_t n = f ? fread(written, 1, sizeof written, f) : 0;
        if (f) fclose(f);
        err[0] = 0;
        CHECK(n && fsr4fi_plan_parse(written, n, &p, err) && p.nops[0] == 9 && p.nops[1] == 9);
        if (err[0]) printf("  %s: %s\n", argv[i], err);
        CHECK((p.ui_image == 13) == (i == 2));   // the second one has the bindings for a picture before the HUD
        fsr4fi_plan_free(&p);
    }
    // ---- the good plan, read back
    size_t n = plan(-1, NULL);
    CHECK(fsr4fi_plan_parse(text, n, &p, err));
    CHECK(p.out_w == 24 && p.out_h == 12 && p.sampler_mag == 0 && p.sampler_min == 0 && p.sampler_address == 2);
    CHECK(p.image[2].present &&
          p.image[2].format == 83 && p.image[2].w == 8 && p.image[2].h == 4 && !p.image[3].present);
    CHECK(p.image[10].format == 37 && p.image[10].w == 24 && p.image[10].h == 12);
    CHECK(p.scratch_bytes == 640 && p.weights_bytes == 16 && !strcmp(p.weights_file, "weights.bin"));
    CHECK(p.ui_image == 13 && p.max_image == 13 && p.data_image == 12 && !strcmp(p.data_file, "i12.bin"));
    CHECK(!strcmp(p.tensor_file, "tensor.bin"));
    CHECK(p.ncaps == 2 && !strcmp(p.cap[0], "Shader") && !strcmp(p.cap[1], "CooperativeMatrixKHR"));
    CHECK(p.nmatrices == 2 && p.matrix[0].comp == 0 && p.matrix[0].scope == 3 && p.matrix[0].rows == 16 &&
          p.matrix[0].cols == 16 && p.matrix[0].use == 0 && p.matrix[1].comp == 9 && p.matrix[1].use == 1);
    CHECK(p.nmuladds == 1 && p.muladd[0].a == 7 && p.muladd[0].b == 3 && p.muladd[0].c == 5 && p.muladd[0].r == 5 &&
          p.muladd[0].m == 16 && p.muladd[0].n == 16 && p.muladd[0].k == 16 && p.muladd[0].scope == 3 &&
          p.muladd[0].operands == 14);
    CHECK(p.pipe[0].present &&
          p.pipe[191].present && !p.pipe[1].present && p.pipe[0].subgroup == 32 && !p.pipe[191].subgroup);
    CHECK(!strcmp(p.pipe[0].file, "p000.spv") && !strcmp(p.pipe[0].entry, "pass0") && p.pipe[0].nslots == 9);
    CHECK(p.pipe[0].slot[0].binding == 320 && p.pipe[0].slot[0].type == FSR4FI_T_SAMPLER);
    CHECK(p.pipe[0].slot[8].binding == 257 && p.pipe[0].slot[8].type == FSR4FI_T_UNIFORM);
    CHECK(p.nops[0] == 5 && p.nops[1] == 4);
    if (p.nops[0] == 5 && p.nops[1] == 4) {
        const Fsr4fiOp *o = p.list[0];
        CHECK(o[0].op == FSR4FI_OP_DISPATCH && o[0].pipe == 191 && o[0].grid[0] == 1 && o[0].nbinds == 4);
        CHECK(o[0].bind[0].binding == 0 &&
              o[0].bind[0].res.kind == FSR4FI_HMOTION && o[0].bind[0].type == FSR4FI_T_SAMPLED);
        CHECK(o[0].bind[2].binding == 128 && o[0].bind[2].res.kind == FSR4FI_IMAGE && o[0].bind[2].res.image == 2);
        CHECK(o[0].bind[2].type == FSR4FI_T_STORAGE && o[0].bind[3].res.kind == FSR4FI_DILATE);
        CHECK(o[1].op == FSR4FI_OP_CLEAR && o[1].a.kind == FSR4FI_IMAGE && o[1].a.image == 5);
        CHECK(o[2].op == FSR4FI_OP_COPY && o[2].a.image == 5 && o[2].b.image == 6 && o[2].w == 8 && o[2].h == 4);
        CHECK(o[3].grid[0] == 3 && o[3].grid[1] == 2 && o[3].grid[2] == 1 && o[3].nbinds == 8);
        CHECK(o[3].bind[0].res.kind == FSR4FI_WEIGHTS && o[3].bind[2].res.kind == FSR4FI_HSCENE);
        CHECK(o[3].bind[3].res.kind == FSR4FI_HUI && o[3].bind[4].res.kind == FSR4FI_SCRATCH);
        CHECK(o[3].bind[5].res.kind == FSR4FI_HOUT && o[3].bind[6].res.kind == FSR4FI_FRAME);
        CHECK(o[3].bind[7].res.kind == FSR4FI_TENSOR && o[3].bind[7].binding == 257);
        CHECK(o[4].op == FSR4FI_OP_COPY && o[4].a.kind == FSR4FI_HSCENE && o[4].b.image == 10 && o[4].w == 24);
        CHECK(p.list[1][2].bind[3].res.kind == FSR4FI_IMAGE && p.list[1][2].bind[3].res.image == 13);
        // the one image the pictures are copied into follows the picture's format; the others keep their own
        CHECK(p.image[10].picture && !p.image[2].picture && !p.image[5].picture && !p.image[6].picture &&
              !p.image[12].picture && !p.image[13].picture);
        CHECK(fsr4fi_image_format(&p, 10, 37) == 37 && fsr4fi_image_format(&p, 10, 64) == 64);
        CHECK(fsr4fi_image_format(&p, 5, 64) == 101 && fsr4fi_image_format(&p, 13, 64) == 37);
        CHECK(p.list[1][3].a.kind == FSR4FI_HPRESENT);
    }
    fsr4fi_plan_free(&p);
    CHECK(p.list[0] == NULL && p.nops[0] == 0);
    // Windows line ends and blank lines read the same
    {
        static char crlf[8192];
        size_t m = 0;
        for (int i = 0; i < NGOOD; i++) m += (size_t)snprintf(crlf + m, sizeof crlf - m, "%s\r\n\r\n", GOOD[i]);
        CHECK(fsr4fi_plan_parse(crlf, m, &p, err) && p.nops[0] == 5 && p.nops[1] == 4 && p.image[13].present);
        fsr4fi_plan_free(&p);
    }

    // ---- what the reader refuses
    CHECK(refused(0, "fsr4fi-pack 3", "version 3"));
    CHECK(refused(0, "fsr4fi-pack 1", "made before packs listed what they need: make it again"));
    // the lines of what the shaders need (the last five of the good plan)
    {   // one capability line is enough
        size_t m = plan(NGOOD - 5, NULL);
        CHECK(fsr4fi_plan_parse(text, m, &p, err) && p.ncaps == 1 && !strcmp(p.cap[0], "CooperativeMatrixKHR"));
        fsr4fi_plan_free(&p);
    }
    CHECK(refused(NGOOD - 5, "capability Int-8", "malformed or repeated capability"));
    CHECK(refused(NGOOD - 5, "capability Int8 Int16", "malformed or repeated capability"));
    CHECK(refused(NGOOD - 5, "capability CooperativeMatrixKHR", "malformed or repeated capability"));
    CHECK(refused(NGOOD - 3, "matrix f16 3 16 16", "malformed matrix"));
    CHECK(refused(NGOOD - 3, "matrix bf16 3 16 16 a", "malformed matrix"));
    CHECK(refused(NGOOD - 3, "matrix f16 3 0 16 a", "malformed matrix"));
    CHECK(refused(NGOOD - 3, "matrix f16 7 16 16 a", "malformed matrix"));
    CHECK(refused(NGOOD - 3, "matrix f16 3 16 65537 a", "malformed matrix"));
    CHECK(refused(NGOOD - 3, "matrix f16 3 16 16 c", "malformed matrix"));
    CHECK(refused(NGOOD - 2, "matrix f16 3 16 16 a", "repeated matrix"));
    CHECK(refused(NGOOD - 1, "muladd u8 s8 s32 s32 16 16 16 3", "malformed muladd"));
    CHECK(refused(NGOOD - 1, "muladd u8 s8 s32 x32 16 16 16 3 14", "malformed muladd"));
    CHECK(refused(NGOOD - 1, "muladd u8 s8 s32 s32 16 0 16 3 14", "malformed muladd"));
    CHECK(refused(NGOOD - 1, "muladd u8 s8 s32 s32 16 16 16 3 4294967296", "malformed muladd"));
    CHECK(refused(NGOOD - 1, "muladd u8 s8 s32 s32 16 16 16 3 14\nmuladd u8 s8 s32 s32 16 16 16 3 14",
                  "repeated muladd"));
    {   // a plan of version 2 with no capability line, and more lines of a kind than the plan holds
        static char needs[16384];
        size_t m = 0;
        for (int i = 0; i < NGOOD - 5; i++) m += (size_t)snprintf(needs + m, sizeof needs - m, "%s\n", GOOD[i]);
        CHECK(!fsr4fi_plan_parse(needs, m, &p, err) && strstr(err, "lists none of its shaders' capabilities"));
        const size_t base = m;
        for (int i = 0; i <= FSR4FI_MAX_CAPS; i++)
            m += (size_t)snprintf(needs + m, sizeof needs - m, "capability C%d\n", i);
        CHECK(!fsr4fi_plan_parse(needs, m, &p, err) && strstr(err, "too many capabilities"));
        m = base + (size_t)snprintf(needs + base, sizeof needs - base, "capability Shader\n");
        for (int i = 0; i <= FSR4FI_MAX_MATRICES; i++)
            m += (size_t)snprintf(needs + m, sizeof needs - m, "matrix f16 3 16 %d a\n", 16 + i);
        CHECK(!fsr4fi_plan_parse(needs, m, &p, err) && strstr(err, "too many matrices"));
        m = base + (size_t)snprintf(needs + base, sizeof needs - base, "capability Shader\n");
        for (int i = 0; i <= FSR4FI_MAX_MULADDS; i++)
            m += (size_t)snprintf(needs + m, sizeof needs - m, "muladd f16 f16 f32 f32 16 16 %d 3 0\n", 16 + i);
        CHECK(!fsr4fi_plan_parse(needs, m, &p, err) && strstr(err, "too many muladds"));
    }
    CHECK(refused(0, "plan 1", "not a pack's plan"));
    CHECK(refused(0, NULL, "not a pack's plan"));
    CHECK(refused(1, NULL, "does not fit its source"));         // no size: the picture copy cannot be checked
    CHECK(refused(1, "size 24 12\nsize 24 12", "second or malformed size"));
    CHECK(refused(1, "size 24", "malformed size") && refused(1, "size 0 12", "malformed size"));
    CHECK(refused(1, "size 24 99999", "malformed size") && refused(1, "size -24 12", "malformed size"));
    CHECK(refused(2, NULL, "lacks its size, sampler"));
    CHECK(refused(2, "sampler S1 0 0 2", "malformed sampler") && refused(2, "sampler S0 2 0 2", "malformed sampler"));
    CHECK(refused(3, "image I2 83 8", "malformed or repeated image") && refused(3, "image I99 83 8 4",
                  "repeated image"));
    CHECK(refused(3, "image I2 83 0 4", "repeated image") && refused(4, "image I2 83 8 4", "repeated image"));
    CHECK(refused(3, "image I2 83 8 4x", "repeated image") && refused(3, "image I2 84 8 4", "format 84 is not one"));
    CHECK(refused(2, "sampler S0 0 0 3", "malformed sampler"));   // a border has a colour the plan does not give
    CHECK(fsr4fi_format_bytes(16) == 2 && fsr4fi_format_bytes(37) == 4 && fsr4fi_format_bytes(83) == 4);
    CHECK(fsr4fi_format_bytes(100) == 4 && fsr4fi_format_bytes(101) == 8 && !fsr4fi_format_bytes(0));
    CHECK(refused(3, NULL, "a resource the plan does not have: I2"));
    CHECK(refused(9, NULL, "lacks its size") && refused(9, "buffer scratch 0", "repeated buffer"));
    CHECK(refused(10, NULL, "lacks its size") && refused(10, "buffer weights 16", "repeated buffer"));
    CHECK(refused(10, "buffer weights 16 ../weights.bin", "repeated buffer"));
    CHECK(refused(10, "buffer weights 16 /etc/passwd", "repeated buffer"));
    CHECK(refused(10, "buffer weights 16 .hidden", "repeated buffer") && refused(10, "buffer other 16",
                  "repeated buffer"));
    CHECK(refused(11, "imagedata I3 i12.bin", "an image the plan does not have"));
    CHECK(refused(11, "imagedata Hout i12.bin", "an image the plan does not have"));
    CHECK(refused(11, "imagedata I12 a/b.bin", "an image the plan does not have"));
    CHECK(refused(12, NULL, "lacks its size") && refused(12, "const other tensor.bin", "repeated const"));
    CHECK(refused(14, "pipeline 0 p000.spv pass0 32 320:0:S0 0:7 1:2 2:2 7:2 128:7 129:3 256:6",
                  "which pipeline 0 does not declare"));
    CHECK(refused(14, "pipeline 0 p000.spv pass0 32 320:0:S0 0:7 1:2 2:2 7:2 128:7 129:3 256:6 257:6 300:2",
                  "binds 8 of pipeline 0's 9"));
    CHECK(refused(14, "pipeline 0 ../p000.spv pass0 32 320:0:S0 0:7 1:2 2:2 7:2 128:7 129:3 256:6 257:6", "not plain"));
    CHECK(refused(14, "pipeline 0 p000.spv pass0 32 320:0:S0 0:7 1:2 2:2 7:2 128:7 129:1 256:6 257:6",
                  "does not make"));
    CHECK(refused(14, "pipeline 0 p000.spv pass0 32 320:0 0:7 1:2 2:2 7:2 128:7 129:3 256:6 257:6", "does not make"));
    CHECK(refused(14, "pipeline 0 p000.spv pass0 32 320:0:S0 0:7 1:2 2:2 7:2 128:7 129:3 256:6 256:6",
                  "binding 256 twice"));
    CHECK(refused(14, "pipeline 0 p000.spv pass0 32 320:0:S0 0:7 1:2 2:2 7:2 128:7 129:2 256:6 257:6",
                  "holds Hout, which is not"));
    CHECK(refused(14, "pipeline 0 p000.spv pass0 32 320:0:S0 0:6 1:2 2:2 7:2 128:7 129:3 256:6 257:6",
                  "holds weights, which is not"));
    CHECK(refused(14, "pipeline 0 p000.spv pass0 32 320:0:S0 0:7 1:2 2:2 7:2 128:7 129:3 256:7 257:6",
                  "holds frame, which is not"));
    CHECK(refused(14, "pipeline 0 p000.spv pass0 32 320:0:S0 0:7 1:2 2:3 7:2 128:7 129:3 256:6 257:6",
                  "holds Hscene, which is not"));
    CHECK(refused(14, "pipeline 999 p000.spv pass0 32 320:0:S0 0:7", "malformed or repeated pipeline"));
    CHECK(refused(14, NULL, "a pipeline the plan does not have"));
    CHECK(refused(13, NULL, "no standin line names its image") &&
          refused(13, "standin Hui I3", "malformed or repeated"));
    CHECK(refused(13, "standin Hui I13\nstandin Hui I13", "malformed or repeated standin"));
    CHECK(refused(13, "standin Hscene I13", "malformed or repeated standin"));
    CHECK(refused(15, "pipeline 0 p191.spv main 0 320:0:S0 0:2", "malformed or repeated pipeline"));
    CHECK(refused(16, NULL, "before the first list") && refused(16, "list 2", "malformed or repeated list"));
    CHECK(refused(22, "list 0", "malformed or repeated list") && refused(22, NULL, "lacks one of its two lists"));
    CHECK(refused(17, "dispatch 191 1 1 1 0=Hmotion 1=Hdepth 128=I2", "binds 3 of pipeline 191's 4"));
    CHECK(refused(17, "dispatch 191 1 1 1 0=Hmotion 1=Hdepth 128=I2 256=dilate 257=tensor",
                  "which pipeline 191 does not declare"));
    CHECK(refused(17, "dispatch 191 1 1 1 0=Hmotion 0=Hdepth 128=I2 256=dilate", "binding 0 twice"));
    CHECK(refused(17, "dispatch 191 0 1 1 0=Hmotion 1=Hdepth 128=I2 256=dilate", "malformed dispatch size"));
    CHECK(refused(17, "dispatch 191 1 1 0=Hmotion 1=Hdepth 128=I2 256=dilate", "malformed dispatch size"));
    CHECK(refused(17, "dispatch 191 1 1 1 0=Hmotion 1=Hdepth 128=I3 256=dilate", "does not have: I3"));
    CHECK(refused(17, "dispatch 191 1 1 1 0=Hmotion 1=Hdepth 128=I2 256=nothing", "does not have: nothing"));
    CHECK(refused(17, "dispatch 191 1 1 1 0=Hmotion 1=Hdepth 128 256=dilate", "malformed binding"));
    CHECK(refused(17, "dispatch 191 1 1 1 0=Hmotion 1=scratch 128=I2 256=dilate", "holds scratch, which is not"));
    CHECK(refused(17, "dispatch 190 1 1 1 0=Hmotion", "a pipeline the plan does not have"));
    CHECK(refused(18, "clear I3", "not one of the plan's images") && refused(18, "clear Hout",
                  "not one of the plan's images"));
    CHECK(refused(18, "clear I5 I6", "not one of the plan's images"));
    CHECK(refused(19, "copy I5 I6 9 4", "does not fit its destination") && refused(19, "copy I10 I5 8 4 1",
                  "malformed copy"));
    CHECK(refused(19, "copy I10 I2 8 5", "does not fit its destination") && refused(19, "copy I12 I5 2 1",
                  "does not fit its source"));
    CHECK(refused(19, "copy I2 Hout 8 4", "does not fit its destination"));
    CHECK(refused(19, "copy I2 I5 8 4", "two formats") && refused(19, "copy Hscene I5 8 4", "two formats"));
    CHECK(refused(19, "copy Hdepth I5 8 4", "does not fit its source") && refused(19, "copy I5 I6 0 4",
                  "malformed copy"));
    CHECK(refused(21, "copy Hscene I10 25 12", "does not fit its destination"));
    CHECK(refused(21, "teleport I3", "unknown line kind"));
    {   // cut short, empty, a zero byte, a very long line
        size_t full = plan(-1, NULL), cut = (size_t)(strstr(text, "list 1") - text);
        CHECK(!fsr4fi_plan_parse(text, cut, &p, err) && strstr(err, "lacks one of its two lists"));
        CHECK(!fsr4fi_plan_parse(text, 0, &p, err) && strstr(err, "an empty plan"));
        CHECK(!fsr4fi_plan_parse(text, 5, &p, err) && strstr(err, "not a pack's plan"));
        text[20] = 0;
        CHECK(!fsr4fi_plan_parse(text, full, &p, err) && strstr(err, "a zero byte"));
        static char many[8192];
        size_t m = (size_t)snprintf(many, sizeof many, "fsr4fi-pack 2\nsize 24 12\nclear");
        for (int i = 0; i < 100; i++) m += (size_t)snprintf(many + m, sizeof many - m, " I5");
        CHECK(!fsr4fi_plan_parse(many, m, &p, err) && strstr(err, "too many words"));
    }
    {   // more operations than a list may hold
        static char big[65536];
        size_t m = plan(-1, NULL);
        memcpy(big, text, m);
        for (int i = 0; i < FSR4FI_MAX_OPS; i++) m += (size_t)snprintf(big + m, sizeof big - m, "clear I6\n");
        CHECK(!fsr4fi_plan_parse(big, m, &p, err) && strstr(err, "too many operations"));
    }
    // every cut of the good plan is either refused or read: no crash, nothing left to free on a refusal
    {
        size_t full = plan(-1, NULL);
        int ok = 0;
        for (size_t cut = 0; cut < full; cut++) {
            if (fsr4fi_plan_parse(text, cut, &p, err)) ok++, fsr4fi_plan_free(&p);
            else CHECK(p.list[0] == NULL && err[0]);
        }
        CHECK(ok > 0 && ok < 40);   // only cuts inside the last line or two still make a whole plan
    }

    {   // a copy out of the picture's image makes its destination one too, wherever the line stands: here before the
        // copy that fills I10, and in the other list
        size_t m = plan(20, "copy I10 I13 1 1");
        CHECK(fsr4fi_plan_parse(text, m, &p, err));
        CHECK(p.image[10].picture && p.image[13].picture && !p.image[5].picture && !p.image[6].picture);
        fsr4fi_plan_free(&p);
        m = plan(25, "copy I10 I13 1 1");
        CHECK(fsr4fi_plan_parse(text, m, &p, err));
        CHECK(p.image[10].picture && p.image[13].picture && !p.image[6].picture);
        fsr4fi_plan_free(&p);
    }
    // ---- which frames fit the pack, and which image a name is
    {
        Fsr4fiPlan q = {.out_w = 2560, .out_h = 1440};
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 2560, 1440, 37) == FSR4FI_FITS);
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 1706, 960, 37) == FSR4FI_FITS);     // 16:9 rounded to whole pixels
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 1280, 720, 37) == FSR4FI_FITS);
        CHECK(fsr4fi_frame_fits(&q, 1920, 1080, 1920, 1080, 37) == FSR4FI_OTHER_SIZE);
        CHECK(fsr4fi_frame_fits(&q, 2560, 1441, 2560, 1440, 37) == FSR4FI_OTHER_SIZE);
        CHECK(fsr4fi_frame_fits(&q, 0, 0, 2560, 1440, 37) == FSR4FI_OTHER_SIZE);
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 1920, 1440, 37) == FSR4FI_OTHER_SHAPE);   // 4:3 in a 16:9 picture
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 1440, 2560, 37) == FSR4FI_OTHER_SHAPE);   // the sides swapped
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 0, 960, 37) == FSR4FI_OTHER_SHAPE);
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 1706, 0, 37) == FSR4FI_OTHER_SHAPE);
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 2560, 1440, 44) == FSR4FI_OTHER_FORMAT);  // BGRA: the copy would swap
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 2560, 1440, 64) == FSR4FI_FITS);          // the 10-bit HDR picture
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 2560, 1440, 58) == FSR4FI_OTHER_FORMAT);  // A2R10G10B10: swapped
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 2560, 1440, 0) == FSR4FI_OTHER_FORMAT);
        CHECK(fsr4fi_frame_fits(&q, 1920, 1080, 1920, 1080, 64) == FSR4FI_OTHER_SIZE);
        CHECK(fsr4fi_picture_format_ok(37) && fsr4fi_picture_format_ok(64) && !fsr4fi_picture_format_ok(44));
        // the fiftieth: 2560x1440 against a render height one step either side of the edge (1440 * 51 / 50 = 1468.8)
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 2560, 1468, 37) == FSR4FI_FITS);
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 2560, 1469, 37) == FSR4FI_OTHER_SHAPE);
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 2560, 1412, 37) == FSR4FI_FITS);
        CHECK(fsr4fi_frame_fits(&q, 2560, 1440, 2560, 1411, 37) == FSR4FI_OTHER_SHAPE);
        // sizes whose products pass 32 bits
        q.out_w = 16384, q.out_h = 16384;
        CHECK(fsr4fi_frame_fits(&q, 16384, 16384, 4000000000u, 4000000000u, 37) == FSR4FI_FITS);
        CHECK(fsr4fi_frame_fits(&q, 16384, 16384, 4000000000u, 2000000000u, 37) == FSR4FI_OTHER_SHAPE);
        q.out_w = 65536, q.out_h = 65536;   // 65536 * 65536 is 0 in 32 bits: a product kept short would refuse this
        CHECK(fsr4fi_frame_fits(&q, 65536, 65536, 65536, 65537, 37) == FSR4FI_FITS);
        // against the plain rule in floating point, over random sizes
        srand(5);
        for (int i = 0; i < 20000; i++) {
            const uint32_t w = 1 + (uint32_t)rand() % 4000, h = 1 + (uint32_t)rand() % 4000;
            const uint32_t rw = 1 + (uint32_t)rand() % 4000;
            // two in three near the picture's shape, where the fiftieth decides; the rest anything
            double near = (double)rw * h / w + rand() % 9 - 4;
            if (near < 0) near = 0;   // a height of 0 is one of the cases
            const uint32_t rh = rand() % 3 ? (uint32_t)near : 1 + (uint32_t)rand() % 4000;
            const double a = (double)rw * h, b = (double)rh * w;
            q.out_w = w, q.out_h = h;
            const int want = !rh || fabs(a - b) > floor(a / 50) ? FSR4FI_OTHER_SHAPE : FSR4FI_FITS;
            if (fsr4fi_frame_fits(&q, w, h, rw, rh, 37) != want) {
                CHECK(!"frame_fits differs from the plain rule");
                break;
            }
        }
        // the caller's images: each name, with and without a picture before the HUD
        CHECK(fsr4fi_caller_image(FSR4FI_HSCENE, 1) == FSR4FI_HSCENE);
        CHECK(fsr4fi_caller_image(FSR4FI_HSCENE, 0) == FSR4FI_HPRESENT);
        CHECK(fsr4fi_caller_image(FSR4FI_HUI, 1) == FSR4FI_HPRESENT);
        CHECK(fsr4fi_caller_image(FSR4FI_HUI, 0) == FSR4FI_IMAGE);
        for (int k = 0; k < FSR4FI_KINDS; k++)
            if (k != FSR4FI_HSCENE && k != FSR4FI_HUI)
                CHECK(fsr4fi_caller_image((uint8_t)k, 0) == k && fsr4fi_caller_image((uint8_t)k, 1) == k);
    }

    {   // fsr4fi_follows: only the number right after a recorded frame's
        Fsr4fiSeq q = {0};
        CHECK(!fsr4fi_follows(&q, 1) && !fsr4fi_follows(&q, 0));
        fsr4fi_step(&q, 1, 1, 0, 0, 7, 37);
        CHECK(fsr4fi_follows(&q, 8) && !fsr4fi_follows(&q, 7) && !fsr4fi_follows(&q, 9) && !fsr4fi_follows(&q, 6));
        fsr4fi_step(&q, 0, 1, 0, 0, 8, 37);   // not recorded
        CHECK(!fsr4fi_follows(&q, 9) && !fsr4fi_follows(&q, 8));
    }
    // ---- the frame rule: the case table, one row each (previous frame -> this frame)
    {
        Fsr4fiSeq s = {0};
        Fsr4fiStep r;
        // none (the first) -> good: recorded with reset, not shown, list 0
        r = fsr4fi_step(&s, 1, 1, 0, 0, 100, 37);
        CHECK(r.record && r.reset && !r.generated && r.list == 0 && r.count == 0);
        // recorded -> good: recorded, shown, the other list
        r = fsr4fi_step(&s, 1, 1, 0, 0, 101, 37);
        CHECK(r.record && !r.reset && r.generated && r.list == 1 && r.count == 1);
        // recorded -> the upscaler restarted: recorded with reset, not shown, the other list
        r = fsr4fi_step(&s, 1, 1, 1, 0, 102, 37);
        CHECK(r.record && r.reset && !r.generated && r.list == 0);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 103, 37);
        CHECK(r.record && r.generated && r.list == 1);
        // recorded -> another size: not recorded, and the lists stay where they were
        r = fsr4fi_step(&s, 1, 0, 0, 0, 104, 37);
        CHECK(!r.record && !r.generated && !r.reset);
        // not recorded -> good: recorded with reset, the other list than the last recorded one
        r = fsr4fi_step(&s, 1, 1, 0, 0, 105, 37);
        CHECK(r.record && r.reset && !r.generated && r.list == 0 && r.count == 4);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 106, 37);
        CHECK(r.generated && r.list == 1);
        // recorded -> the pipelines are not ready: not recorded; then a restart
        r = fsr4fi_step(&s, 0, 1, 0, 0, 107, 37);
        CHECK(!r.record && !r.generated);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 108, 37);
        CHECK(r.record && r.reset && r.list == 0);
        // recorded without a HUD-less picture -> with one, and back: a restart each time, then shown again
        r = fsr4fi_step(&s, 1, 1, 0, 1, 109, 37);
        CHECK(r.record && r.reset && !r.generated && r.list == 1);
        r = fsr4fi_step(&s, 1, 1, 0, 2, 110, 37);     // any non-zero value is "has one"
        CHECK(r.generated && r.list == 0);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 111, 37);
        CHECK(r.record && r.reset && !r.generated);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 112, 37);
        CHECK(r.generated);
        // recorded -> the sequence jumped (a frame was noted and never came here), or went back: a restart
        r = fsr4fi_step(&s, 1, 1, 0, 0, 114, 37);
        CHECK(r.record && r.reset && !r.generated);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 114, 37);
        CHECK(r.record && r.reset);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 113, 37);
        CHECK(r.record && r.reset);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 114, 37);
        CHECK(r.generated);
        // the pictures' format: SDR -> HDR and HDR -> SDR are restarts with their own reason, HDR -> HDR is not
        r = fsr4fi_step(&s, 1, 1, 0, 0, 115, 64);
        CHECK(r.record && r.reset && !r.generated && r.why == FSR4FI_WHY_FORMAT);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 116, 64);
        CHECK(r.generated && r.why == FSR4FI_WHY_MADE);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 117, 37);
        CHECK(r.record && r.reset && r.why == FSR4FI_WHY_FORMAT);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 118, 37);
        CHECK(r.generated);
        // a frame that was not recorded between two formats: the reason is the earlier one in the enum's order
        fsr4fi_step(&s, 0, 1, 0, 0, 119, 37);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 120, 64);
        CHECK(r.reset && r.why == FSR4FI_WHY_FIRST);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 121, 64);
        CHECK(r.generated);
        // the sequence wraps: the frame after the largest number is 0
        s = (Fsr4fiSeq){0};
        fsr4fi_step(&s, 1, 1, 0, 0, UINT64_MAX, 37);
        r = fsr4fi_step(&s, 1, 1, 0, 0, 0, 37);
        CHECK(r.generated);
    }
    // random runs against the reference that looks back over the whole history
    srand(11);
    for (int run = 0; run < 2000; run++) {
        Event e[50];
        Fsr4fiSeq s = {0};
        uint64_t seq = (uint64_t)rand();
        int hud = rand() & 1, bad = 0;
        uint32_t fmt = rand() & 1 ? 37 : 64;
        for (int i = 0; i < 50 && !bad; i++) {
            seq += rand() % 12 ? 1 : (uint64_t)(rand() % 4);   // mostly the next frame; sometimes the same or a jump
            if (rand() % 9 == 0) hud = !hud;
            if (rand() % 9 == 0) fmt = fmt == 37 ? 64 : 37;
            e[i] = (Event){rand() % 10 != 0, rand() % 10 != 0, rand() % 12 == 0, hud, seq, fmt};
            Fsr4fiStep got = fsr4fi_step(&s, e[i].ready, e[i].size_ok, e[i].upscaler_reset, e[i].hudless,
                                         e[i].sequence, e[i].format);
            bad = !same(got, reference(e, i + 1));
        }
        if (bad) { CHECK(!"the frame rule differs from the reference"); break; }
    }
    {   // a frame's operations in parts (fsr4fi_parts), against a walk: every operation is in exactly one part, in
        // order; the cuts are the even ones that fall after the last use of the scene's depth or motion; none of
        // those two is used after the first part. The cases: no such use, one at the start (the recorded plans), in
        // the middle, at the very end, an empty list, more parts wanted than operations, one part wanted.
        static Fsr4fiOp ops[64];
        static Fsr4fiPlan q;
        int start[FSR4FI_MAX_PARTS + 1];
        srand(11);
        for (int run = 0; run < 20000; run++) {
            const int nops = run < 8 ? run : rand() % 61, want = run % 97 == 0 ? 40 : 1 + rand() % 12;
            const int where = rand() % 5;   // 0: no use; 1: the first operation; 2: anywhere; 3: the last; 4: several
            int last = -1;
            memset(ops, 0, sizeof ops);
            for (int i = 0; i < nops; i++) {
                const int scene = where == 1 ? i == 0 : where == 2 ? i == nops / 2 : where == 3 ? i == nops - 1
                                : where == 4 ? rand() % 7 == 0 : 0;
                const uint8_t kind = rand() % 2 ? FSR4FI_HDEPTH : FSR4FI_HMOTION;
                ops[i].op = rand() % 5 == 0 ? FSR4FI_OP_COPY : rand() % 9 == 0 ? FSR4FI_OP_CLEAR : FSR4FI_OP_DISPATCH;
                ops[i].a.kind = ops[i].b.kind = FSR4FI_IMAGE;
                if (ops[i].op == FSR4FI_OP_DISPATCH) {
                    ops[i].nbinds = 1 + rand() % 4;
                    for (int b = 0; b < ops[i].nbinds; b++)
                        ops[i].bind[b].res.kind = b % 2 ? FSR4FI_SCRATCH : FSR4FI_HSCENE;
                    if (scene) ops[i].bind[rand() % ops[i].nbinds].res.kind = kind;
                } else if (scene) {
                    if (ops[i].op == FSR4FI_OP_COPY && rand() % 2) ops[i].b.kind = kind;
                    else ops[i].a.kind = kind;
                }
                if (scene) last = i;
            }
            q.list[0] = NULL, q.nops[0] = 0, q.list[1] = ops, q.nops[1] = nops;
            const int n = fsr4fi_parts(&q, 1, want, start);
            int ok = n >= 1 && n <= FSR4FI_MAX_PARTS && (n <= want || n == 1) && start[0] == 0 && start[n] == nops;
            for (int k = 0; ok && k < n; k++) ok = start[k] < start[k + 1] || nops == 0;
            if (ok && n > 1) ok = start[1] > last;   // the scene's images are read in the first part only
            // the walk: an even cut that leaves the scene's images to the first part is a cut, and nothing else is,
            // but the one cut that takes their place when even cuts fall before it
            const int parts = want > FSR4FI_MAX_PARTS ? FSR4FI_MAX_PARTS : want;
            for (int at = 1; ok && at < nops; at++) {
                int even = 0, moved = 0, is = 0;
                for (int k = 1; k < parts; k++) {
                    const int cut = (int)((long long)k * nops / parts);
                    even |= cut == at && at > last;
                    moved |= cut <= last && at == last + 1;
                }
                for (int k = 1; k < n; k++) is |= start[k] == at;
                ok = is == (even || moved);
            }
            if (!ok) {
                CHECK(!"the parts differ from the walk");
                printf("  run %d: %d operations, %d wanted\n", run, nops, want);
                break;
            }
        }
        // the written plan of this test: the scene's images are bound by one dispatch, and no part after the first
        // names them
        size_t m = plan(-1, NULL);
        CHECK(fsr4fi_plan_parse(text, m, &p, err));
        for (int l = 0; l < 2; l++) {
            const int n = fsr4fi_parts(&p, l, 4, start);
            CHECK(n >= 1 && start[0] == 0 && start[n] == p.nops[l]);
            for (int i = n > 1 ? start[1] : p.nops[l]; i < p.nops[l]; i++)
                for (int b = 0; b < p.list[l][i].nbinds; b++) CHECK(!fsr4fi_res_is_scene(p.list[l][i].bind[b].res));
        }
        fsr4fi_plan_free(&p);
    }
    {   // RADV's option (fsr4fi_sets_radv_option): set only for fsr4 at start, and never over the user's own value
        CHECK(fsr4fi_sets_radv_option(1, NULL) == 1);
        CHECK(fsr4fi_sets_radv_option(1, "") == 1);
        CHECK(fsr4fi_sets_radv_option(1, "false") == 0);
        CHECK(fsr4fi_sets_radv_option(1, "true") == 0);
        CHECK(fsr4fi_sets_radv_option(0, NULL) == 0);
        CHECK(fsr4fi_sets_radv_option(0, "") == 0);
        CHECK(fsr4fi_sets_radv_option(0, "true") == 0);
    }
    {   // the pack folder (fsr4fi_pack_path): want, home, executable's folder, cap -> the path, or NULL for 0
        static const struct { const char *want, *home, *exe; size_t cap; const char *path; } rows[] = {
            {"~", "/h", "/e", 64, "/h"},
            {"~/x", "/h", "/e", 64, "/h/x"},
            {"~\\x", "C:\\Users\\u", "/e", 64, "C:\\Users\\u\\x"},   // Windows' separator after ~ expands too
            {"~", NULL, "/e", 64, "~"},                               // no home: the text as written
            {"~", "", "/e", 64, "~"},
            {"~/x", NULL, NULL, 64, "~/x"},
            {"~user/x", "/h", "/e", 64, "~user/x"},                   // another user's folder is not looked up
            {"~x", "/h", "/e", 64, "~x"},
            {"/p/q", "/h", "/e", 64, "/p/q"},                         // a plain path
            {"p/~/q", "/h", "/e", 64, "p/~/q"},
            {"", "/h", "/e", 64, "/e/fsr4fi-pack"},                   // empty: beside the executable
            {NULL, "/h", "/e", 64, "/e/fsr4fi-pack"},
            {"", "/h", NULL, 64, NULL},                               // ... which is not known
            {"", "/h", "", 64, NULL},
            {"~/x", "/h", "/e", 5, "/h/x"},                           // exactly fits: 4 characters and the zero
            {"~/x", "/h", "/e", 4, NULL},                             // one byte too short
            {"", "/h", "/e", 15, "/e/fsr4fi-pack"},
            {"", "/h", "/e", 14, NULL},
            {"/p/q", "/h", "/e", 4, NULL},
            {"/p/q", "/h", "/e", 0, NULL},
        };
        for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
            char out[64] = "unchanged";
            const int ok = fsr4fi_pack_path(rows[i].want, rows[i].home, rows[i].exe, out, rows[i].cap);
            const int good = rows[i].path ? ok && !strcmp(out, rows[i].path) : !ok;
            CHECK(good);
            if (!good)
                printf("  pack path row %zu (\"%s\", cap %zu): %d \"%s\", expected %s\n", i,
                       rows[i].want ? rows[i].want : "(null)", rows[i].cap, ok, ok ? out : "",
                       rows[i].path ? rows[i].path : "0");
        }
    }
    {   // the staging buffers (fsr4fi_stage_next): every (state, recording, dropped), one row each
        enum { W = FSR4FI_STAGE_WAITING, F = FSR4FI_STAGE_IN_FLIGHT, X = FSR4FI_STAGE_FREED };
        static const int rows[][4] = {   // state, recording, dropped -> next
            {W, 0, 0, W}, {W, 0, 1, W},   // nothing recorded: the copy still waits; nothing in flight to drop
            {W, 1, 0, F}, {W, 1, 1, F},   // a frame recorded: the copy goes into it
            {F, 0, 0, F},                 // no frame: the copy may not be done, so the buffers stay
            {F, 0, 1, W},                 // the buffer with the copy was dropped: it waits for the next frame
            {F, 1, 0, X},                 // the next frame: the copy is done, the buffers go
            {F, 1, 1, F},                 // dropped, then a frame in the same step: the copy is recorded anew
            {X, 0, 0, X}, {X, 0, 1, X}, {X, 1, 0, X}, {X, 1, 1, X},   // freed for good
        };
        for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
            const int got = fsr4fi_stage_next(rows[i][0], rows[i][1], rows[i][2]);
            CHECK(got == rows[i][3]);
            if (got != rows[i][3])
                printf("  stage %d, recording %d, dropped %d: %d, expected %d\n", rows[i][0], rows[i][1], rows[i][2],
                       got, rows[i][3]);
        }
        // as vk_fsr4fi_generate runs it (recording, never dropped): the copy is recorded in the first frame only, and
        // the buffers are freed at the second and never touched again
        int state = W, copies = 0, frees = 0;
        for (int frame = 0; frame < 5; frame++) {
            const int next = fsr4fi_stage_next(state, 1, 0);
            copies += state == W, frees += next == X && state == F;
            CHECK(frame == 0 ? next == F : next == X);
            state = next;
        }
        CHECK(copies == 1 && frees == 1);
    }
    {   // ---- what the shaders need, against a device: the case table
        static Fsr4fiDevice d;
        // The tested pack's lines (its 195 shaders, as tools/fsr4fi/mkpack.py lists them), read by the parser
        static const char *const TESTED[] = {
            "capability CooperativeMatrixConversionsNV", "capability CooperativeMatrixKHR", "capability Float16",
            "capability ImageQuery", "capability Int64", "capability Int64Atomics", "capability Int64ImageEXT",
            "capability Int8", "capability Shader", "capability StorageImageExtendedFormats",
            "capability StorageImageWriteWithoutFormat", "capability VariablePointers",
            "capability VariablePointersStorageBuffer", "capability VulkanMemoryModel", "matrix f16 3 16 16 a",
            "matrix f16 3 16 16 b", "matrix f32 3 16 16 acc", "matrix f32 3 16 16 b", "matrix u32 3 16 16 acc",
            "matrix u32 3 16 16 b", "matrix u8 3 16 16 b", "muladd f16 f16 f32 f32 16 16 16 3 0",
        };
        static char tested[16384];
        size_t m = 0;
        for (int i = 0; i < NGOOD - 5; i++) m += (size_t)snprintf(tested + m, sizeof tested - m, "%s\n", GOOD[i]);
        for (size_t i = 0; i < sizeof TESTED / sizeof TESTED[0]; i++)
            m += (size_t)snprintf(tested + m, sizeof tested - m, "%s\n", TESTED[i]);
        CHECK(fsr4fi_plan_parse(tested, m, &p, err) && p.ncaps == 14 && p.nmatrices == 7 && p.nmuladds == 1);
        radv(&d, 1);
        NAMED(verdict(&p, &d, NULL), "row 14: the tested pack against RADV with radv_cooperative_matrix2_nv: covered");
        for (int loose = 0; loose < 2; loose++) {   // row 11: the capability line comes first, strict or loose
            radv(&d, 0), d.loose = loose;
            NAMED(verdict(&p, &d, "needs CooperativeMatrixConversionsNV, and the device was made without "
                                  "cooperativeMatrixConversions of VK_NV_cooperative_matrix2"),
                  "row 11: the tested pack against RADV without radv_cooperative_matrix2_nv: refused, naming it");
        }
        // row 13: the same pack and entries held to the specification's rules (every driver but RADV): refused for
        // its conversions; and without them still refused, for its f32 B matrix, which no RADV entry has as BType
        radv(&d, 1), d.loose = 0;
        NAMED(verdict(&p, &d, "converts between cooperative matrix types"), "row 13: the tested pack, strict: refused");
        for (int i = 0; i < p.ncaps; i++)
            if (!strcmp(p.cap[i], "CooperativeMatrixConversionsNV")) strcpy(p.cap[i], p.cap[--p.ncaps]);
        CHECK(p.ncaps == 13);
        NAMED(verdict(&p, &d, "of f32, 16x16, scope 3, as a B matrix"),
              "row 13: the tested pack without its conversions, strict: refused for its f32 B matrix");
        d.loose = 1;
        NAMED(verdict(&p, &d, NULL), "row 14: the tested pack without its conversions, loose: covered");
        strcpy(p.cap[p.ncaps++], "CooperativeMatrixConversionsNV");
        // each capability's features off in turn (Int64Atomics has three, and the image one is also Int64ImageEXT's)
        static const struct { int off[3]; const char *name; } caps_off[] = {
            {{FSR4FI_F_MEMORY_MODEL, -1, -1}, "needs VulkanMemoryModel, and the device was made without "
                                              "vulkanMemoryModel"},
            {{FSR4FI_F_FLOAT16, -1, -1}, "needs Float16, and the device was made without shaderFloat16"},
            {{FSR4FI_F_INT8, -1, -1}, "needs Int8, and the device was made without shaderInt8"},
            {{FSR4FI_F_INT64, -1, -1}, "needs Int64, and the device was made without shaderInt64"},
            {{FSR4FI_F_VARIABLE_POINTERS_SB, -1, -1}, "needs VariablePointersStorageBuffer,"},
            {{FSR4FI_F_VARIABLE_POINTERS, -1, -1}, "needs VariablePointers, and"},
            {{FSR4FI_F_WRITE_WITHOUT_FORMAT, -1, -1}, "needs StorageImageWriteWithoutFormat,"},
            {{FSR4FI_F_IMAGE_INT64_ATOMICS, -1, -1}, "needs Int64ImageEXT, and the device was made without "
                                                     "shaderImageInt64Atomics"},
            {{FSR4FI_F_BUFFER_INT64_ATOMICS, FSR4FI_F_SHARED_INT64_ATOMICS, FSR4FI_F_IMAGE_INT64_ATOMICS},
             "needs Int64Atomics, and the device was made without shaderBufferInt64Atomics, shaderSharedInt64Atomics "
             "or shaderImageInt64Atomics"},
            {{FSR4FI_F_BUFFER_INT64_ATOMICS, FSR4FI_F_SHARED_INT64_ATOMICS, -1}, NULL},   // the image one is enough
            {{FSR4FI_F_BUFFER_INT64_ATOMICS, -1, -1}, NULL},
            {{FSR4FI_F_COOPERATIVE_MATRIX, -1, -1}, "needs CooperativeMatrixKHR, and the device was made without "
                                                    "cooperativeMatrix"},
            {{FSR4FI_F_COOP_CONVERSIONS, -1, -1}, "needs CooperativeMatrixConversionsNV,"},
            {{FSR4FI_F_FLOAT8_COOP, -1, -1}, NULL},                                       // the pack does not need it
        };
        for (size_t i = 0; i < sizeof caps_off / sizeof caps_off[0]; i++) {
            radv(&d, 1);
            for (int j = 0; j < 3; j++)
                if (caps_off[i].off[j] >= 0) d.feature[caps_off[i].off[j]] = 0;
            NAMED(verdict(&p, &d, caps_off[i].name), caps_off[i].name ? caps_off[i].name : "a feature not needed");
        }
        fsr4fi_plan_free(&p);

        radv(&d, 1);
        need_reset("Float8CooperativeMatrixEXT");
        NAMED(verdict(&need, &d, "needs Float8CooperativeMatrixEXT, and the device was made without "
                                 "shaderFloat8CooperativeMatrix"), "an 8-bit float capability on GFX11: refused");
        need_reset("Float8EXT");
        NAMED(verdict(&need, &d, "needs Float8EXT, which this build does not know"), "an unknown capability: refused");
        need_reset("Shader");
        strcpy(need.cap[need.ncaps++], "SomethingNew");
        NAMED(verdict(&need, &d, "needs SomethingNew, which this build does not know"), "an unknown capability");

        // ---- matrix types and conversions, strict (loose 0: every driver but RADV) and loose (RADV): the case table
        // above fsr4fi_device_covers in fsr4fi_plan.h, each row one check or more, named by its number.
        static const char *const AS[] = {"as an A matrix", "as a B matrix", "as an accumulator matrix"};
        // Rows 1 to 4: an entry whose three roles differ in type and in size (A u8 16x64, B s8 64x32, accumulator s32
        // 16x32), then one with f16 in every role at those sizes, where the sizes alone tell the roles apart. A matrix
        // declared with each use, of the type and size of each role: loose, covered in any role; strict, only in its
        // own use's role, and the refusal names the use.
        static const uint32_t SHAPE[3][2] = {{16, 64}, {64, 32}, {16, 32}};   // A: M x K, B: K x N, acc: M x N
        static const uint32_t TYPE[3] = {U8, S8, S32};
        for (int same = 0; same < 2; same++)
            for (int loose = 0; loose < 2; loose++)
                for (uint32_t use = 0; use < 3; use++)
                    for (uint32_t role = 0; role < 3; role++) {
                        memset(&d, 0, sizeof d);
                        d.loose = loose;
                        d.entry[d.nentries++] = same ? (Fsr4fiEntry){16, 32, 64, F16, F16, F16, F16, SUB, 0}
                                                     : (Fsr4fiEntry){16, 32, 64, U8, S8, S32, S32, SUB, 0};
                        need_reset(NULL);
                        need_matrix(same ? F16 : TYPE[role], SUB, SHAPE[role][0], SHAPE[role][1], use);
                        char name[120];
                        snprintf(name, sizeof name, "row %d: %s, use %u, the %s and size of role %u",
                                 loose ? (role == use ? 1 : 2) : (role == use ? 3 : 4), loose ? "loose" : "strict",
                                 use, same ? "f16" : "type", role);
                        NAMED(verdict(&need, &d, loose || role == use ? NULL : AS[use]), name);
                    }
        // Rows 3 and 5: an accumulator through CType, its ResultType another type, and through ResultType, its CType
        // another type; a type in no role at all is refused either way
        for (int loose = 0; loose < 2; loose++) {
            memset(&d, 0, sizeof d);
            d.loose = loose;
            d.entry[d.nentries++] = (Fsr4fiEntry){16, 16, 16, U8, S8, S32, U32, SUB, 0};
            need_reset(NULL), need_matrix(S32, SUB, 16, 16, 2);
            NAMED(verdict(&need, &d, NULL), "row 5: an s32 accumulator through CType (ResultType u32): covered");
            need_reset(NULL), need_matrix(U32, SUB, 16, 16, 2);
            NAMED(verdict(&need, &d, NULL), "row 5: a u32 accumulator through ResultType (CType s32): covered");
            need_reset(NULL), need_matrix(S16, SUB, 16, 16, 2);
            NAMED(verdict(&need, &d, loose ? "of s16, 16x16, scope 3, in any role"
                                           : "of s16, 16x16, scope 3, as an accumulator matrix"),
                  "an s16 accumulator, in no role: refused, the message as strict or loose");
        }
        // Rows 6 and 7: a flexible entry only (granularities M 16, N 32, K 64; A u8, B s8, accumulator s32), a matrix
        // of each role's type at twice its granularities: strict, covered only in its own use's role
        for (int loose = 0; loose < 2; loose++)
            for (uint32_t use = 0; use < 3; use++)
                for (uint32_t role = 0; role < 3; role++) {
                    memset(&d, 0, sizeof d);
                    d.loose = loose, d.flexible = 1, d.max_dimension = 1024;
                    d.flex[d.nflex++] = (Fsr4fiEntry){16, 32, 64, U8, S8, S32, S32, SUB, 0};
                    need_reset(NULL), need_matrix(TYPE[role], SUB, 2 * SHAPE[role][0], 2 * SHAPE[role][1], use);
                    char name[120];
                    snprintf(name, sizeof name, "row %s: flexible, %s, use %u, the type and multiples of role %u",
                             loose ? "6/7 loose" : role == use ? "6" : "7", loose ? "loose" : "strict", use, role);
                    NAMED(verdict(&need, &d, loose || role == use ? NULL : AS[use]), name);
                }
        // and f16 in every role of the flexible entry: the multiples alone decide
        memset(&d, 0, sizeof d);
        d.flexible = 1, d.max_dimension = 1024;
        d.flex[d.nflex++] = (Fsr4fiEntry){16, 32, 64, F16, F16, F16, F16, SUB, 0};
        need_reset(NULL), need_matrix(F16, SUB, 32, 64, 0);
        NAMED(verdict(&need, &d, NULL), "row 6: an f16 A matrix at multiples of M and K: covered");
        need_reset(NULL), need_matrix(F16, SUB, 128, 32, 1);
        NAMED(verdict(&need, &d, NULL), "row 6: an f16 B matrix at multiples of K and N: covered");
        need_reset(NULL), need_matrix(F16, SUB, 16, 32, 0);
        NAMED(verdict(&need, &d, "of f16, 16x32, scope 3, as an A matrix"),
              "row 7: an f16 A matrix at multiples of the accumulator's granularities only: refused");
        need_reset(NULL), need_matrix(F16, SUB, 16, 64, 1);
        NAMED(verdict(&need, &d, "of f16, 16x64, scope 3, as a B matrix"),
              "row 7: an f16 B matrix at multiples of the A granularities only: refused");
        d.loose = 1;
        NAMED(verdict(&need, &d, NULL), "loose: an f16 B matrix at multiples of the A granularities: covered");

        // RADV's own entries (row 2 and row 4): our 8-bit float decode's u32 and f32 matrices of the B use are
        // covered loose because RADV lists u32 and f32 16x16 as accumulators, and refused strict
        for (int loose = 0; loose < 2; loose++) {
            radv(&d, 0), d.loose = loose;
            need_reset("Shader"), need_matrix(U32, SUB, 16, 16, 1);
            NAMED(verdict(&need, &d, loose ? NULL : "of u32, 16x16, scope 3, as a B matrix"),
                  "matrix u32 3 16 16 b against RADV: loose covered (u32 is an accumulator), strict refused");
            need_reset("Shader"), need_matrix(F32, SUB, 16, 16, 1);
            NAMED(verdict(&need, &d, loose ? NULL : "of f32, 16x16, scope 3, as a B matrix"),
                  "matrix f32 3 16 16 b against RADV: loose covered (f32 is an accumulator), strict refused");
        }
        // a component type in no role, and the right component at a size in no role
        radv(&d, 0);
        need_reset("Shader"), need_matrix(S16, SUB, 16, 16, 2);
        NAMED(verdict(&need, &d, "no cooperative matrix of s16, 16x16, scope 3, in any role"), "s16 in no role");
        need_reset("Shader"), need_matrix(F16, SUB, 16, 32, 0);
        NAMED(verdict(&need, &d, "of f16, 16x32"), "f16 16x32 in no role: refused");
        need_reset("Shader"), need_matrix(F16, SUB, 8, 8, 0);
        NAMED(verdict(&need, &d, "of f16, 8x8"), "8x8 against 16-only entries: refused");
        radv(&d, 1);
        NAMED(verdict(&need, &d, "of f16, 8x8"), "8x8 against granularity 16: refused");
        // f16 as an accumulator and f32 as an A matrix against only f16 x f16 + f32: loose, covered in another role
        // (row 2); strict, refused (row 4). Against only f16 x f16 + f16, f32 is in no role.
        for (int loose = 0; loose < 2; loose++) {
            memset(&d, 0, sizeof d);
            d.loose = loose;
            d.entry[d.nentries++] = (Fsr4fiEntry){16, 16, 16, F16, F16, F32, F32, SUB, 0};
            need_reset(NULL), need_matrix(F16, SUB, 16, 16, 2);
            NAMED(verdict(&need, &d, loose ? NULL : "of f16, 16x16, scope 3, as an accumulator matrix"),
                  "an f16 accumulator with only f16 x f16 + f32: covered loose (as A), refused strict");
            need_reset(NULL), need_matrix(F32, SUB, 16, 16, 0);
            NAMED(verdict(&need, &d, loose ? NULL : "of f32, 16x16, scope 3, as an A matrix"),
                  "an f32 A matrix with only f16 x f16 + f32: covered loose (as C), refused strict");
            d.entry[0] = (Fsr4fiEntry){16, 16, 16, F16, F16, F16, F16, SUB, 0};
            need_reset(NULL), need_matrix(F16, SUB, 16, 16, 2);
            CHECK(verdict(&need, &d, NULL));
            need_reset(NULL), need_matrix(F32, SUB, 16, 16, 0);
            NAMED(verdict(&need, &d, "of f32, 16x16"), "f32 with only f16 x f16 + f16: refused");
        }
        // scope: a subgroup-only device refuses workgroup; a fixed workgroup entry covers it, a flexible one never
        radv(&d, 1);
        need_reset(NULL), need_matrix(F16, WG, 16, 16, 0);
        NAMED(verdict(&need, &d, "scope 2"), "workgroup scope against subgroup entries: refused");
        for (int loose = 0; loose < 2; loose++) {
            radv(&d, 1), d.loose = loose;
            need_reset(NULL), need_muladd(F16, F16, F32, F32, 16, 16, 16, WG, 0);
            NAMED(verdict(&need, &d, "scope 2"), "a workgroup multiply against subgroup entries: refused");
            memset(&d, 0, sizeof d);
            d.loose = loose;
            d.entry[d.nentries++] = (Fsr4fiEntry){16, 16, 16, F16, F16, F32, F32, WG, 0};
            CHECK(verdict(&need, &d, NULL));
            need_reset(NULL), need_matrix(F16, WG, 16, 16, 0);
            CHECK(verdict(&need, &d, NULL));
            d.nentries = 0, d.flexible = 1, d.max_dimension = 1024;
            d.flex[d.nflex++] = (Fsr4fiEntry){16, 16, 16, F16, F16, F32, F32, WG, 0};
            NAMED(verdict(&need, &d, "scope 2"),
                  "row 8: a flexible workgroup entry only (its invocation count unknown): refused, strict or loose");
        }
        // Rows 9 to 12: conversions, and a plan that needs nothing
        for (int loose = 0; loose < 2; loose++) {
            radv(&d, 1), d.loose = loose;
            need_reset("CooperativeMatrixConversionsNV"), need_matrix(F16, SUB, 16, 16, 0);
            NAMED(verdict(&need, &d, loose ? NULL : "converts between cooperative matrix types"),
                  loose ? "row 10: conversions, loose, the feature on: covered"
                        : "row 9: conversions, strict, the feature on, every type there by use: refused");
            need_reset("CooperativeMatrixConversionsNV");   // the capability alone
            NAMED(verdict(&need, &d, loose ? NULL : "converts between cooperative matrix types"),
                  loose ? "row 10: the conversions capability alone, loose: covered"
                        : "row 9: the conversions capability alone, strict: refused");
            strcpy(need.cap[need.ncaps++], "Float8CooperativeMatrixEXT");   // GFX11 has no 8-bit float matrices
            NAMED(verdict(&need, &d, "needs Float8CooperativeMatrixEXT, and the device was made without"),
                  "every capability line comes before the conversions refusal");
            radv(&d, 0), d.loose = loose;
            need_reset("CooperativeMatrixConversionsNV"), need_matrix(F16, SUB, 16, 16, 0);
            NAMED(verdict(&need, &d, "needs CooperativeMatrixConversionsNV, and the device was made without"),
                  "row 11: conversions with the feature off: refused by the capability line, strict or loose");
            need_reset(NULL);
            NAMED(verdict(&need, &d, NULL), "row 12: a plan that needs nothing, against RADV: covered");
            memset(&d, 0, sizeof d);
            d.loose = loose;
            NAMED(verdict(&need, &d, NULL), "row 12: a plan that needs nothing, against a device without any: covered");
        }
        // the multiplies: types, signedness operands, saturation, scope
        radv(&d, 0);
        need_reset(NULL), need_muladd(U8, U8, S32, S32, 16, 16, 16, SUB, 4 | 8);
        NAMED(verdict(&need, &d, NULL), "u8 u8 s32 s32 with C and result signed: covered");
        need_reset(NULL), need_muladd(U8, U8, S32, S32, 16, 16, 16, SUB, 0);
        NAMED(verdict(&need, &d, "cannot multiply u8 x u8 + s32 -> s32"), "u8 u8 s32 s32 without its operands");
        need_reset(NULL), need_muladd(U8, U8, S32, S32, 16, 16, 16, SUB, 8);
        NAMED(verdict(&need, &d, "operands 8"), "u8 u8 s32 s32 with the result signed only: refused");
        need_reset(NULL), need_muladd(S8, U8, S32, S32, 16, 16, 16, SUB, 1 | 4 | 8);
        CHECK(verdict(&need, &d, NULL));
        need_reset(NULL), need_muladd(S8, U8, S32, S32, 16, 16, 16, SUB, 4 | 8);
        NAMED(verdict(&need, &d, "operands 12"), "s8 A without MatrixASignedComponents: refused");
        need_reset(NULL), need_muladd(U8, U8, S32, S32, 16, 16, 16, SUB, 4 | 8 | 16);
        NAMED(verdict(&need, &d, NULL), "saturating against RADV's saturating entry: covered");
        need_reset(NULL), need_muladd(U8, U8, U32, U32, 16, 16, 16, SUB, 16);
        NAMED(verdict(&need, &d, "operands 16"), "saturating with an unsigned accumulator (RADV has none): refused");
        need_reset(NULL), need_muladd(U8, U8, S32, S32, 16, 16, 16, SUB, 4 | 8 | 32);
        NAMED(verdict(&need, &d, "operands 44"), "an operand bit the rule does not know: refused");
        memset(&d, 0, sizeof d);
        d.entry[d.nentries++] = (Fsr4fiEntry){16, 16, 16, U8, U8, S32, S32, SUB, 0};
        need_reset(NULL), need_muladd(U8, U8, S32, S32, 16, 16, 16, SUB, 4 | 8 | 16);
        NAMED(verdict(&need, &d, "operands 28"), "the saturation operand against a non-saturating entry: refused");
        d.entry[0].saturating = 1;
        need_reset(NULL), need_muladd(U8, U8, S32, S32, 16, 16, 16, SUB, 4 | 8);
        NAMED(verdict(&need, &d, "operands 12"), "no saturation operand against a saturating entry: refused");
        radv(&d, 0);
        need_reset(NULL), need_muladd(F16, F16, F16, F32, 16, 16, 16, SUB, 0);
        NAMED(verdict(&need, &d, "cannot multiply f16 x f16 + f16 -> f32"), "f16 f16 f16 f32: refused");
        need_reset(NULL), need_muladd(F16, F16, F16, F16, 16, 16, 16, SUB, 0);
        CHECK(verdict(&need, &d, NULL));
        need_reset(NULL), need_muladd(F16, F16, F32, F32, 16, 16, 32, SUB, 0);
        NAMED(verdict(&need, &d, "at 16x16x32"), "a multiply of K 32 against 16-only entries: refused");
        // flexible dimensions (granularity 16, at most 1024)
        radv(&d, 1);
        need_reset(NULL), need_matrix(F16, SUB, 32, 16, 0);
        NAMED(verdict(&need, &d, NULL), "flexible: 32x16 covered");
        need_reset(NULL), need_matrix(F16, SUB, 1024, 16, 0);
        CHECK(verdict(&need, &d, NULL));
        need_reset(NULL), need_matrix(F16, SUB, 24, 16, 0);
        NAMED(verdict(&need, &d, "of f16, 24x16"), "flexible: 24x16 refused");
        need_reset(NULL), need_matrix(F16, SUB, 2048, 16, 0);
        NAMED(verdict(&need, &d, "or none that large"), "flexible: above the largest dimension, refused");
        need_reset(NULL), need_muladd(F16, F16, F32, F32, 32, 16, 48, SUB, 0);
        NAMED(verdict(&need, &d, NULL), "flexible: a 32x16x48 multiply covered");
        need_reset(NULL), need_muladd(F16, F16, F32, F32, 32, 16, 24, SUB, 0);
        NAMED(verdict(&need, &d, "at 32x16x24"), "flexible: K 24 refused");
        need_reset(NULL), need_muladd(F16, F16, F32, F32, 2048, 16, 16, SUB, 0);
        NAMED(verdict(&need, &d, "at 2048x16x16"), "flexible: a multiply above the largest dimension, refused");
        radv(&d, 0);
        need_reset(NULL), need_matrix(F16, SUB, 32, 16, 0);
        NAMED(verdict(&need, &d, "of f16, 32x16"), "32x16 with flexible dimensions off: refused");
        need_reset(NULL), need_muladd(F16, F16, F32, F32, 32, 16, 48, SUB, 0);
        CHECK(verdict(&need, &d, "at 32x16x48"));
        memset(&d, 0, sizeof d);
        d.flexible = 1, d.max_dimension = 1024;
        d.flex[d.nflex++] = (Fsr4fiEntry){0, 0, 0, F16, F16, F32, F32, SUB, 0};   // a granularity of 0 matches nothing
        need_reset(NULL), need_matrix(F16, SUB, 16, 16, 0);
        CHECK(verdict(&need, &d, "of f16, 16x16"));
        d.nflex = 0, d.flexible = 0;
        d.entry[d.nentries++] = (Fsr4fiEntry){16, 16, 16, F16, F16, F32, F32, SUB, 0};
        d.nflex = 5;   // flexible entries are not read while the feature is off
        CHECK(verdict(&need, &d, NULL));

        // ---- random plans and devices against the plain reference
        static const char *const NAMES[] = {
            "Shader", "ImageQuery", "StorageImageExtendedFormats", "VulkanMemoryModel", "Float16", "Int8", "Int64",
            "VariablePointersStorageBuffer", "VariablePointers", "StorageImageWriteWithoutFormat", "Int64Atomics",
            "Int64ImageEXT", "CooperativeMatrixKHR", "CooperativeMatrixConversionsNV", "Float8CooperativeMatrixEXT",
            "Float8EXT", "Unknown"};
        static const uint32_t COMPS[] = {F16, F32, S8, S16, S32, U8, U32};
        static const uint32_t SIZES[] = {8, 16, 24, 32, 64, 2048};
        int agree = 0, disagree = 0, covered[2] = {0, 0}, refused_n[2] = {0, 0};
        for (int run = 0; run < 5000; run++) {
            memset(&d, 0, sizeof d);
            for (int f = 0; f < FSR4FI_FEATURES; f++) d.feature[f] = rnd(10) < 9;
            d.nentries = (int)rnd(6);
            for (int k = 0; k < d.nentries; k++) {
                const uint32_t sz = rnd(4) ? 16 : SIZES[rnd(4)];
                d.entry[k] = (Fsr4fiEntry){sz, rnd(3) ? sz : SIZES[rnd(4)], sz, COMPS[rnd(7)], COMPS[rnd(7)],
                                           COMPS[rnd(7)], COMPS[rnd(7)], rnd(4) ? SUB : WG, rnd(3)};
            }
            d.flexible = rnd(2), d.max_dimension = (uint32_t[]){0, 32, 64, 1024}[rnd(4)];
            d.nflex = (int)rnd(4);
            for (int k = 0; k < d.nflex; k++) {
                const uint32_t g = (uint32_t[]){0, 8, 16, 16}[rnd(4)];
                d.flex[k] = (Fsr4fiEntry){g, g, g, COMPS[rnd(7)], COMPS[rnd(7)], COMPS[rnd(7)], COMPS[rnd(7)],
                                          rnd(4) ? SUB : WG, rnd(2)};
            }
            need_reset(NULL);
            for (int i = 0, n = 1 + (int)rnd(3); i < n; i++) {
                const char *name = NAMES[rnd(10) ? rnd(15) : rnd(sizeof NAMES / sizeof NAMES[0])];
                int dup = 0;
                for (int j = 0; j < need.ncaps; j++) dup |= !strcmp(need.cap[j], name);
                if (!dup) strcpy(need.cap[need.ncaps++], name);
            }
            for (int i = 0, n = (int)rnd(4); i < n; i++) {
                const int from = d.nentries + d.nflex > 0 && rnd(4);
                const Fsr4fiEntry *e = !from ? NULL : rnd(2) && d.nflex ? &d.flex[rnd((uint32_t)d.nflex)]
                                       : d.nentries ? &d.entry[rnd((uint32_t)d.nentries)] : &d.flex[0];
                if (e) {   // one of an entry's roles, its sizes now and then doubled, mostly declared with its own use
                    const uint32_t role = rnd(4), x = rnd(3) ? 1 : 2, own = role < 2 ? role : 2;
                    const uint32_t comp = role == 0 ? e->a : role == 1 ? e->b : role == 2 ? e->c : e->r;
                    const uint32_t rows = (role == 1 ? e->k : e->m) * x, cols = (role == 0 ? e->k : e->n) * x;
                    const uint32_t use = rnd(3) ? own : rnd(3);
                    need_matrix(comp, rnd(8) ? e->scope : SUB + WG - e->scope, rows ? rows : 16, cols ? cols : 16,
                                use);
                } else {
                    need_matrix(COMPS[rnd(7)], rnd(4) ? SUB : WG, SIZES[rnd(6)], SIZES[rnd(6)], rnd(3));
                }
            }
            for (int i = 0, n = (int)rnd(3); i < n; i++) {
                const int from = d.nentries + d.nflex > 0 && rnd(4);
                const Fsr4fiEntry *e = !from ? NULL : rnd(2) && d.nflex ? &d.flex[rnd((uint32_t)d.nflex)]
                                       : d.nentries ? &d.entry[rnd((uint32_t)d.nentries)] : &d.flex[0];
                if (e) {   // an entry's multiply with the operands it asks for, now and then spoiled
                    uint32_t o = (ref_signed(e->a) ? 1u : 0u) | (ref_signed(e->b) ? 2u : 0u) |
                                 (ref_signed(e->c) ? 4u : 0u) | (ref_signed(e->r) ? 8u : 0u) |
                                 (e->saturating ? 16u : 0u);
                    const uint32_t x = rnd(3) ? 1 : 2;
                    if (!rnd(5)) o ^= 1u << rnd(6);
                    need_muladd(e->a, e->b, e->c, e->r, (e->m ? e->m : 16) * x, e->n ? e->n : 16,
                                (e->k ? e->k : 16) * (rnd(2) ? 1 : x), rnd(6) ? e->scope : WG, o);
                } else {
                    need_muladd(COMPS[rnd(7)], COMPS[rnd(7)], COMPS[rnd(7)], COMPS[rnd(7)], SIZES[rnd(6)],
                                SIZES[rnd(6)], SIZES[rnd(6)], rnd(4) ? SUB : WG, rnd(32));
                }
            }
            for (int loose = 0; loose < 2; loose++) {   // the same plan and device, strict and loose
                char e2[160];
                d.loose = loose;
                const int got = fsr4fi_device_covers(&need, &d, e2), want = ref_covers(&need, &d, loose);
                agree += got == want, covered[loose] += want, refused_n[loose] += !want;
                if (got != want && disagree++ < 5)
                    printf("  random %d, loose %d: %d, the reference %d (%s)\n", run, loose, got, want, e2);
            }
        }
        CHECK(agree == 10000);
        for (int loose = 0; loose < 2; loose++)   // both answers come up often enough to test, strict and loose
            NAMED(covered[loose] > 500 && refused_n[loose] > 500,
                  loose ? "random, loose: both answers often" : "random, strict: both answers often");
        printf("  device covers: 5000 random plans, strict %d covered and %d refused, loose %d and %d\n", covered[0],
               refused_n[0], covered[1], refused_n[1]);
    }

    // ---- which plan the game takes: the case table of fsr4fi_plan.h, one check per row
    {
        static char p2560[8192], p1920[8192], p24[8192], broken[8192];
        plan(1, "size 2560 1440"), memcpy(p2560, text, sizeof text);
        plan(1, "size 1920 1080"), memcpy(p1920, text, sizeof text);
        plan(-1, NULL), memcpy(p24, text, sizeof text);
        plan(2, NULL), memcpy(broken, text, sizeof text);            // no sampler line
        const MemFile sized[] = {{"plan-2560x1440.txt", p2560}};
        const MemFile both[] = {{"plan.txt", p1920}, {"plan-2560x1440.txt", p2560}};
        const MemFile plain[] = {{"plan.txt", p24}};
        const MemFile misnamed[] = {{"plan-2560x1440.txt", p1920}};
        const MemFile unreadable[] = {{"plan-2560x1440.txt", NULL}, {"plan.txt", p1920}};
        const MemFile bad[] = {{"plan-2560x1440.txt", broken}};
        const MemFile other[] = {{"plan-2560x1440.txt.bak", p2560}, {"tensor-2560x1440.bin", "x"}};
        CHECK(plan_row(sized, 1, 2560, 1440, FSR4FI_PLAN_READ, "plan-2560x1440.txt", 2560, 1440));
        CHECK(plan_row(both, 2, 2560, 1440, FSR4FI_PLAN_READ, "plan-2560x1440.txt", 2560, 1440));
        CHECK(plan_row(both, 2, 1920, 1080, FSR4FI_PLAN_READ, "plan.txt", 1920, 1080));
        CHECK(plan_row(sized, 1, 1920, 1080, FSR4FI_PLAN_NONE, NULL, 0, 0));
        CHECK(plan_row(plain, 1, 24, 12, FSR4FI_PLAN_READ, "plan.txt", 24, 12));
        CHECK(plan_row(misnamed, 1, 2560, 1440, FSR4FI_PLAN_MISNAMED, NULL, 0, 0));
        CHECK(plan_row(NULL, 0, 2560, 1440, FSR4FI_PLAN_NONE, NULL, 0, 0));
        // beyond the table: plan.txt is read at any size (as before per-size plans) and fsr4fi_frame_fits then
        // says the frames do not fit it; a sized plan that cannot be read or is malformed is not passed over for
        // plan.txt; a file that only looks like a plan is not one
        CHECK(plan_row(plain, 1, 2560, 1440, FSR4FI_PLAN_READ, "plan.txt", 24, 12));
        CHECK(plan_row(unreadable, 2, 2560, 1440, FSR4FI_PLAN_UNREADABLE, NULL, 0, 0));
        CHECK(plan_row(bad, 1, 2560, 1440, FSR4FI_PLAN_BAD, NULL, 0, 0));
        CHECK(plan_row(other, 2, 2560, 1440, FSR4FI_PLAN_NONE, NULL, 0, 0));
        {
            MemFolder mf = {plain, 1};
            const Fsr4fiFolder f = {mem_exists, mem_read, &mf};
            char name[FSR4FI_NAME];
            CHECK(fsr4fi_plan_open(&f, 2560, 1440, &p, name, err) == FSR4FI_PLAN_READ &&
                  fsr4fi_frame_fits(&p, 2560, 1440, 1280, 720, 37) == FSR4FI_OTHER_SIZE &&
                  fsr4fi_frame_fits(&p, 24, 12, 12, 6, 37) == FSR4FI_FITS);
            fsr4fi_plan_free(&p);
            mf.files = misnamed;
            CHECK(fsr4fi_plan_open(&f, 2560, 1440, &p, name, err) == FSR4FI_PLAN_MISNAMED &&
                  strstr(err, "1920x1080") && !strcmp(name, "plan-2560x1440.txt"));
        }
        // the names: what fsr4fi_plan_name gives, and the sizes fsr4fi_plan_name_size reads back from a folder
        char name[FSR4FI_NAME];
        unsigned w = 0, h = 0;
        CHECK(fsr4fi_plan_name(name, sizeof name, 1, 1, 3840, 2160) && !strcmp(name, "plan-3840x2160.txt"));
        CHECK(fsr4fi_plan_name(name, sizeof name, 0, 1, 3840, 2160) && !strcmp(name, "plan.txt"));
        CHECK(!fsr4fi_plan_name(name, sizeof name, 0, 0, 3840, 2160) && !name[0]);
        CHECK(!fsr4fi_plan_name(name, 8, 1, 0, 3840, 2160));                     // does not fit
        CHECK(fsr4fi_plan_name_size("plan-2560x1440.txt", &w, &h) && w == 2560 && h == 1440);
        CHECK(fsr4fi_plan_name_size("plan-3x3.txt", &w, &h) && w == 3 && h == 3);
        static const char *const not_sizes[] = {"plan.txt", "plan-2560x1440.txt.bak", "plan-02560x1440.txt",
                                                "plan-2560x.txt", "plan-x1440.txt", "plan-0x1440.txt",
                                                "plan-99999x1440.txt", "plan-2560X1440.txt", "plan-2560x1440",
                                                "xplan-2560x1440.txt", "plan-2560x1440x1.txt", "plan--2560x1440.txt"};
        for (size_t i = 0; i < sizeof not_sizes / sizeof not_sizes[0]; i++)
            CHECK(!fsr4fi_plan_name_size(not_sizes[i], &w, &h));
        // every name fsr4fi_plan_name gives reads back as its size
        for (unsigned i = 0; i < 2000; i++) {
            const unsigned ww = 3 + (i * 7919u) % 16382, hh = 3 + (i * 104729u) % 16382;
            CHECK(fsr4fi_plan_name(name, sizeof name, 1, 0, ww, hh) && fsr4fi_plan_name_size(name, &w, &h) &&
                  w == ww && h == hh);
        }
    }

    {   // fsr4fi_dll_hint: the fsr_dir folder first, then the executable's; an unset folder is skipped
        char out[256];
        static const char *const both[] = {"/amd/" FSR4FI_DLL_NAME, "/game/" FSR4FI_DLL_NAME, NULL};
        static const char *const game[] = {"/game/" FSR4FI_DLL_NAME, NULL};
        static const char *const amd[] = {"/amd/" FSR4FI_DLL_NAME, NULL};
        static const char *const other[] = {"/amd/other.dll", "/game", "/amd", NULL};
        CHECK(fsr4fi_dll_hint(out, sizeof out, "/amd", "/game", path_in, (void *)both) && !strcmp(out, both[0]));
        CHECK(fsr4fi_dll_hint(out, sizeof out, "/amd", "/game", path_in, (void *)game) && !strcmp(out, game[0]));
        CHECK(fsr4fi_dll_hint(out, sizeof out, "/amd", "/game", path_in, (void *)amd) && !strcmp(out, amd[0]));
        CHECK(fsr4fi_dll_hint(out, sizeof out, NULL, "/game", path_in, (void *)both) && !strcmp(out, both[1]));
        CHECK(fsr4fi_dll_hint(out, sizeof out, "", "/game", path_in, (void *)both) && !strcmp(out, both[1]));
        CHECK(fsr4fi_dll_hint(out, sizeof out, "/amd", NULL, path_in, (void *)amd) && !strcmp(out, amd[0]));
        CHECK(!fsr4fi_dll_hint(out, sizeof out, "/amd", "/game", path_in, (void *)other) && !out[0]);
        CHECK(!fsr4fi_dll_hint(out, sizeof out, NULL, NULL, path_in, (void *)both) && !out[0]);
        CHECK(!fsr4fi_dll_hint(out, sizeof out, "/amd", NULL, path_in, (void *)game) && !out[0]);
        CHECK(!fsr4fi_dll_hint(out, 20, "/amd", "/game", path_in, (void *)both) && !out[0]);   // does not fit
        static const char *const cut[] = {"/amd/amd_fidelityfx", NULL};   // the path cut to 19 characters
        CHECK(!fsr4fi_dll_hint(out, 20, "/amd", NULL, path_in, (void *)cut) && !out[0]);
    }

    // ---- a pack tools/fsr4fi/static.py made (tests/fsr4fi_plan_test.py passes it): read at each of its sizes
    // argv: the written plans, then --pack <folder> <W>x<H> ...
    int sizes_read = 0;
    const char *folder = nplans + 2 < argc ? argv[nplans + 2] : NULL;
    for (int i = nplans + 3; folder && i < argc; i++) {
        unsigned w = 0, h = 0;
        char plan_name[FSR4FI_NAME], tensor[FSR4FI_NAME];
        CHECK(sscanf(argv[i], "%ux%u", &w, &h) == 2);
        const Fsr4fiFolder f = {disk_exists, disk_read, (void *)folder};
        err[0] = 0;
        const int got = fsr4fi_plan_open(&f, w, h, &p, plan_name, err);
        snprintf(tensor, sizeof tensor, "tensor-%ux%u.bin", w, h);
        CHECK(got == FSR4FI_PLAN_READ && p.out_w == w && p.out_h == h && p.nops[0] == 9 && p.nops[1] == 9);
        CHECK(got == FSR4FI_PLAN_READ && !strcmp(p.tensor_file, tensor) &&
              disk_size(folder, tensor) == FSR4FI_TENSOR_BYTES && p.ui_image == 13);
        if (got != FSR4FI_PLAN_READ) printf("  %s at %s: %d %s\n", folder, argv[i], got, err);
        else fsr4fi_plan_free(&p), sizes_read++;
    }
    CHECK(!folder || sizes_read == argc - nplans - 3);
    if (folder) {   // a size the pack has no plan for, and that it has no plan.txt for either
        const Fsr4fiFolder f = {disk_exists, disk_read, (void *)folder};
        char plan_name[FSR4FI_NAME];
        CHECK(fsr4fi_plan_open(&f, 1234, 567, &p, plan_name, err) == FSR4FI_PLAN_NONE);
    }
    printf("fsr4fi plan: %d checks, %d failures, %d written plans read, %d sizes of a static pack read\n", checks,
           fails, nplans, sizes_read);
    return fails != 0;
}
