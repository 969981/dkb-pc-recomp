// The pack of frame_gen_by = fsr4 (vk_fsr4fi.c) as text, and the rule for which frames its passes run on. No Vulkan
// here, so tests/fsr4fi_plan_test.c runs both on the CPU.
//
// A pack is made by tools/fsr4fi/mkpack.py from a recording of the user's own copy of AMD's frame generation library.
// plan.txt lists the library's images, buffers and pipelines, and the two operation lists its frames alternate between
// (clears, copies, dispatches with what each binds; tools/fsr4fi/README.md lists the lines), and what the pipelines'
// shaders need from the device: their SPIR-V capabilities, cooperative matrix types and multiplies. fsr4fi_plan_parse
// reads it and refuses anything vk_fsr4fi.c could not replay safely: a file from another version, a resource or a
// pipeline a line names that the plan does not have, a dispatch that leaves one of its pipeline's descriptors unbound
// or binds one as another kind. The file comes from a folder the user points at, so every count and name in it is
// checked before it is used. fsr4fi_device_covers then holds those needs against the device.
#ifndef FSR4FI_PLAN_H
#define FSR4FI_PLAN_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    FSR4FI_PACK_VERSION = 2,   // 2: the plan lists what its shaders need (capability, matrix and muladd lines)
    FSR4FI_MAX_IMAGES = 32,
    FSR4FI_MAX_PIPES = 256,
    FSR4FI_MAX_BINDS = 12,     // descriptors of one pipeline
    FSR4FI_MAX_OPS = 1024,     // operations of one frame
    FSR4FI_NAME = 48,
    FSR4FI_TENSOR_BYTES = 1472,
    FSR4FI_MAX_CAPS = 32,      // capability lines
    FSR4FI_MAX_MATRICES = 64,  // matrix lines
    FSR4FI_MAX_MULADDS = 32,   // muladd lines
};

// What a binding or a copy names. The H ones are the caller's: the shown picture, the scene's depth and motion, the
// image the frame is made into, and two that depend on whether the frame has a picture without the HUD: HSCENE is that
// picture, else the shown one; HUI is the shown picture when there is one without the HUD, else the plan's stand-in.
typedef enum {
    FSR4FI_IMAGE, FSR4FI_SCRATCH, FSR4FI_WEIGHTS, FSR4FI_TENSOR, FSR4FI_FRAME, FSR4FI_DILATE, FSR4FI_SPLAT0,
    FSR4FI_SPLAT1, FSR4FI_SPLAT2, FSR4FI_FWDMV, FSR4FI_HPRESENT, FSR4FI_HDEPTH, FSR4FI_HMOTION, FSR4FI_HOUT,
    FSR4FI_HSCENE, FSR4FI_HUI, FSR4FI_KINDS
} Fsr4fiKind;

// The bytes of a pixel in the image formats a pack may name, by their Vulkan numbers (VkFormat): R8G8_UNORM,
// R8G8B8A8_UNORM, R16G16_SFLOAT, R32_SFLOAT and R32G32_UINT, which are the ones AMD's passes use. 0: not one of them.
// The caller's pictures: R8G8B8A8_UNORM, which the pack was recorded with, or A2B10G10R10_UNORM_PACK32 holding PQ code
// values (the game's own HDR picture). AMD's library recorded the same operations for both; the one difference was the
// format of the image the picture is copied into, which followed the picture's (fsr4fi_image_format).
enum { FSR4FI_PICTURE_FORMAT = 37, FSR4FI_PICTURE_FORMAT_PQ = 64 };
static inline int fsr4fi_picture_format_ok(uint32_t format) {
    return format == (uint32_t)FSR4FI_PICTURE_FORMAT || format == (uint32_t)FSR4FI_PICTURE_FORMAT_PQ;
}
static inline uint32_t fsr4fi_format_bytes(uint32_t format) {
    return format == 16 ? 2 : format == 37 || format == 83 || format == 100 ? 4 : format == 101 ? 8 : 0;
}

// The descriptor types a pipeline's slot can have, by their Vulkan numbers (VkDescriptorType).
enum { FSR4FI_T_SAMPLER = 0, FSR4FI_T_SAMPLED = 2, FSR4FI_T_STORAGE = 3, FSR4FI_T_UNIFORM = 6, FSR4FI_T_BUFFER = 7 };

typedef struct { uint8_t kind, image; } Fsr4fiRes;        // image: the index for FSR4FI_IMAGE
typedef struct { uint32_t binding; uint8_t type; } Fsr4fiSlot;
typedef struct {
    int present;
    char file[FSR4FI_NAME], entry[FSR4FI_NAME];
    uint32_t subgroup;                                    // the required subgroup size, 0 for none
    int nslots;
    Fsr4fiSlot slot[FSR4FI_MAX_BINDS];
} Fsr4fiPipe;
typedef enum { FSR4FI_OP_CLEAR, FSR4FI_OP_COPY, FSR4FI_OP_DISPATCH } Fsr4fiOpKind;
typedef struct {
    uint8_t op;
    Fsr4fiRes a, b;                                       // clear: a. copy: a to b, w x h
    uint32_t w, h;
    uint16_t pipe;                                        // dispatch
    uint32_t grid[3];
    int nbinds;
    struct { uint32_t binding; Fsr4fiRes res; uint8_t type; } bind[FSR4FI_MAX_BINDS];
} Fsr4fiOp;
// A cooperative matrix type and a multiply the pack's shaders declare (the matrix and muladd lines). comp and the four
// types of a multiply are VkComponentTypeKHR numbers (fsr4fi_component); scope is the SPIR-V Scope number, which
// VkScopeKHR shares (3 subgroup, 2 workgroup); use is the SPIR-V CooperativeMatrixUse (0 A, 1 B, 2 accumulator);
// operands is the Cooperative Matrix Operands mask (1, 2, 4, 8: A, B, C, result signed; 16: saturating accumulation).
typedef struct { uint32_t comp, scope, rows, cols, use; } Fsr4fiMatrix;
typedef struct { uint32_t a, b, c, r, m, n, k, scope, operands; } Fsr4fiMulAdd;

typedef struct {
    uint32_t out_w, out_h;
    uint32_t sampler_mag, sampler_min, sampler_address;   // VkFilter, VkFilter, VkSamplerAddressMode
    // picture: the image holds a byte copy of one of the caller's pictures (a copy from one puts it there, and so
    // does a copy from an image that holds one), so its format is the picture's on the frame, not the recorded one
    struct { int present, picture; uint32_t format, w, h; } image[FSR4FI_MAX_IMAGES];
    uint64_t scratch_bytes, weights_bytes;
    char weights_file[FSR4FI_NAME], tensor_file[FSR4FI_NAME], data_file[FSR4FI_NAME];
    int data_image;                                       // the image data_file fills, -1 for none
    int max_image;                                        // the highest image index present, -1 for none
    int ui_image;                                         // the image bound as HUI on a frame without a picture
                                                          // before the HUD (the "standin" line), -1 for none
    Fsr4fiPipe pipe[FSR4FI_MAX_PIPES];
    Fsr4fiOp *list[2];
    int nops[2];
    // what the shaders need from the device (fsr4fi_device_covers), each once: capabilities by SPIR-V name
    int ncaps, nmatrices, nmuladds;
    char cap[FSR4FI_MAX_CAPS][FSR4FI_NAME];
    Fsr4fiMatrix matrix[FSR4FI_MAX_MATRICES];
    Fsr4fiMulAdd muladd[FSR4FI_MAX_MULADDS];
} Fsr4fiPlan;

static inline void fsr4fi_plan_free(Fsr4fiPlan *p) {
    free(p->list[0]), free(p->list[1]);
    p->list[0] = p->list[1] = NULL, p->nops[0] = p->nops[1] = 0;
}

// A decimal number that is the whole token and fits; 0 for anything else (a sign, a letter, an empty token, too long).
static inline int fsr4fi_num(const char *s, uint64_t max, uint64_t *out) {
    uint64_t v = 0;
    if (!*s) return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
        v = v * 10 + (uint64_t)(*s - '0');
        if (v > max) return 0;
    }
    *out = v;
    return 1;
}

// A file name inside the pack folder: letters, digits, dot, dash, underscore, not starting with a dot, and short.
static inline int fsr4fi_file_name(const char *s, char out[FSR4FI_NAME]) {
    size_t n = strlen(s);
    if (!n || n >= FSR4FI_NAME || s[0] == '.') return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        int plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!plain && c != '.' && c != '-' && c != '_') return 0;
    }
    memcpy(out, s, n + 1);
    return 1;
}

static inline int fsr4fi_res(const Fsr4fiPlan *p, const char *s, Fsr4fiRes *out) {
    static const char *const names[FSR4FI_KINDS] = {NULL,     "scratch", "weights",  "tensor", "frame",   "dilate",
                                                    "splat0", "splat1",  "splat2",   "fwdmv",  "Hpresent", "Hdepth",
                                                    "Hmotion", "Hout",   "Hscene",   "Hui"};
    uint64_t n;
    if (s[0] == 'I' && fsr4fi_num(s + 1, FSR4FI_MAX_IMAGES - 1, &n)) {
        if (!p->image[n].present) return 0;
        out->kind = FSR4FI_IMAGE, out->image = (uint8_t)n;
        return 1;
    }
    for (int k = 1; k < FSR4FI_KINDS; k++)
        if (!strcmp(s, names[k])) {
            out->kind = (uint8_t)k, out->image = 0;
            return 1;
        }
    return 0;
}

// The component types a plan names, in the order of their VkComponentTypeKHR numbers (FLOAT16 0 to UINT64 10), and
// the uses (a, b, acc: the SPIR-V CooperativeMatrixUse 0, 1, 2). fsr4fi_component and fsr4fi_use give -1 for another
// name.
static inline const char *fsr4fi_component_name(uint32_t comp) {
    static const char *const names[] = {"f16", "f32", "f64", "s8", "s16", "s32", "s64", "u8", "u16", "u32", "u64"};
    return comp < sizeof names / sizeof names[0] ? names[comp] : "another type";
}
static inline int fsr4fi_component(const char *s) {
    for (uint32_t i = 0; i <= 10; i++)
        if (!strcmp(s, fsr4fi_component_name(i))) return (int)i;
    return -1;
}
static inline int fsr4fi_use(const char *s) {
    return !strcmp(s, "a") ? 0 : !strcmp(s, "b") ? 1 : !strcmp(s, "acc") ? 2 : -1;
}

// The descriptor types a resource can be bound as.
static inline int fsr4fi_fits(uint8_t kind, uint8_t type) {
    switch (kind) {
    case FSR4FI_IMAGE: return type == FSR4FI_T_SAMPLED || type == FSR4FI_T_STORAGE;
    case FSR4FI_SCRATCH: case FSR4FI_WEIGHTS: return type == FSR4FI_T_BUFFER;
    case FSR4FI_HOUT: return type == FSR4FI_T_STORAGE;
    case FSR4FI_HPRESENT: case FSR4FI_HDEPTH: case FSR4FI_HMOTION: case FSR4FI_HSCENE: case FSR4FI_HUI:
        return type == FSR4FI_T_SAMPLED;
    default: return type == FSR4FI_T_UNIFORM;
    }
}

#define FSR4FI_FAIL(...) do { snprintf(err, 160, __VA_ARGS__); goto fail; } while (0)

// Reads plan.txt (text, len bytes) into *out. 1 on success; 0 with a message in err, and *out holds nothing to free.
static inline int fsr4fi_plan_parse(const char *text, size_t len, Fsr4fiPlan *out, char err[160]) {
    Fsr4fiPlan *p = out;
    int line_no = 0, cur = -1, have_size = 0, have_sampler = 0, have_tensor = 0, have_scratch = 0, have_weights = 0;
    int seen_list[2] = {0, 0};
    char *buf = malloc(len + 1);
    memset(p, 0, sizeof *p);
    p->data_image = p->ui_image = -1;
    err[0] = 0;
    if (!buf) FSR4FI_FAIL("out of memory");
    memcpy(buf, text, len), buf[len] = 0;
    if (strlen(buf) != len) FSR4FI_FAIL("a zero byte in the plan");
    for (int i = 0; i < 2; i++)
        if (!(p->list[i] = calloc(FSR4FI_MAX_OPS, sizeof(Fsr4fiOp)))) FSR4FI_FAIL("out of memory");
    for (char *line = buf, *next; line && *line; line = next) {
        char *tok[4 + 2 * FSR4FI_MAX_BINDS + 4];
        int nt = 0;
        const int max_tok = (int)(sizeof tok / sizeof tok[0]);
        uint64_t v[4];
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        line_no++;
        for (char *s = line; *s;) {
            while (*s == ' ' || *s == '\r') *s++ = 0;
            if (!*s) break;
            if (nt == max_tok) FSR4FI_FAIL("line %d: too many words", line_no);
            tok[nt++] = s;
            while (*s && *s != ' ' && *s != '\r') s++;
        }
        if (!nt) continue;
        if (line_no == 1) {
            if (nt != 2 || strcmp(tok[0], "fsr4fi-pack") || !fsr4fi_num(tok[1], 1u << 30, &v[0]))
                FSR4FI_FAIL("line 1: not a pack's plan");
            if (v[0] == 1) FSR4FI_FAIL("the pack was made before packs listed what they need: make it again");
            if (v[0] != FSR4FI_PACK_VERSION)
                FSR4FI_FAIL("the pack is version %u, this build reads version %d: make the pack again", (unsigned)v[0],
                            FSR4FI_PACK_VERSION);
            continue;
        }
        if (!strcmp(tok[0], "size")) {
            if (have_size || nt != 3 || !fsr4fi_num(tok[1], 16384, &v[0]) || !fsr4fi_num(tok[2], 16384, &v[1]) ||
                v[0] < 3 || v[1] < 3)
                FSR4FI_FAIL("line %d: a second or malformed size", line_no);
            have_size = 1, p->out_w = (uint32_t)v[0], p->out_h = (uint32_t)v[1];
        } else if (!strcmp(tok[0], "sampler")) {
            if (have_sampler || nt != 5 || strcmp(tok[1], "S0") || !fsr4fi_num(tok[2], 1, &v[0]) ||
                !fsr4fi_num(tok[3], 1, &v[1]) || !fsr4fi_num(tok[4], 2, &v[2]))
                FSR4FI_FAIL("line %d: a second or malformed sampler", line_no);
            have_sampler = 1, p->sampler_mag = (uint32_t)v[0], p->sampler_min = (uint32_t)v[1];
            p->sampler_address = (uint32_t)v[2];
        } else if (!strcmp(tok[0], "image")) {
            if (nt != 5 || tok[1][0] != 'I' || !fsr4fi_num(tok[1] + 1, FSR4FI_MAX_IMAGES - 1, &v[0]) ||
                !fsr4fi_num(tok[2], 1u << 30, &v[1]) || !fsr4fi_num(tok[3], 16384, &v[2]) ||
                !fsr4fi_num(tok[4], 16384, &v[3]) || !v[2] || !v[3] || p->image[v[0]].present)
                FSR4FI_FAIL("line %d: a malformed or repeated image", line_no);
            if (!fsr4fi_format_bytes((uint32_t)v[1]))
                FSR4FI_FAIL("line %d: image format %u is not one this build makes", line_no, (unsigned)v[1]);
            p->image[v[0]].present = 1, p->image[v[0]].format = (uint32_t)v[1];
            p->image[v[0]].w = (uint32_t)v[2], p->image[v[0]].h = (uint32_t)v[3];
        } else if (!strcmp(tok[0], "buffer")) {
            int sized = nt >= 3 && fsr4fi_num(tok[2], 1ull << 32, &v[0]) && v[0];
            if (sized && nt == 3 && !strcmp(tok[1], "scratch") && !have_scratch)
                have_scratch = 1, p->scratch_bytes = v[0];
            else if (sized && nt == 4 && !strcmp(tok[1], "weights") && !have_weights &&
                     fsr4fi_file_name(tok[3], p->weights_file))
                have_weights = 1, p->weights_bytes = v[0];
            else
                FSR4FI_FAIL("line %d: a malformed or repeated buffer", line_no);
        } else if (!strcmp(tok[0], "imagedata")) {
            Fsr4fiRes r;
            if (nt != 3 || p->data_image >= 0 || !fsr4fi_res(p, tok[1], &r) || r.kind != FSR4FI_IMAGE ||
                !fsr4fi_file_name(tok[2], p->data_file))
                FSR4FI_FAIL("line %d: a malformed or repeated imagedata, or an image the plan does not have", line_no);
            p->data_image = r.image;
        } else if (!strcmp(tok[0], "const")) {
            if (nt != 3 || have_tensor || strcmp(tok[1], "tensor") || !fsr4fi_file_name(tok[2], p->tensor_file))
                FSR4FI_FAIL("line %d: a malformed or repeated const", line_no);
            have_tensor = 1;
        } else if (!strcmp(tok[0], "standin")) {
            Fsr4fiRes r;
            if (nt != 3 || p->ui_image >= 0 || strcmp(tok[1], "Hui") || !fsr4fi_res(p, tok[2], &r) ||
                r.kind != FSR4FI_IMAGE)
                FSR4FI_FAIL("line %d: a malformed or repeated standin, or an image the plan does not have", line_no);
            p->ui_image = r.image;
        } else if (!strcmp(tok[0], "pipeline")) {
            Fsr4fiPipe *q;
            if (nt < 6 || nt > 5 + FSR4FI_MAX_BINDS || !fsr4fi_num(tok[1], FSR4FI_MAX_PIPES - 1, &v[0]) ||
                p->pipe[v[0]].present || !fsr4fi_num(tok[4], 128, &v[1]) || strlen(tok[3]) >= FSR4FI_NAME)
                FSR4FI_FAIL("line %d: a malformed or repeated pipeline", line_no);
            q = &p->pipe[v[0]];
            if (!fsr4fi_file_name(tok[2], q->file))
                FSR4FI_FAIL("line %d: a shader file name that is not plain", line_no);
            strcpy(q->entry, tok[3]);
            q->subgroup = (uint32_t)v[1];
            for (int i = 5; i < nt; i++) {
                char *colon = strchr(tok[i], ':'), *rest = colon ? strchr(colon + 1, ':') : NULL;
                if (!colon) FSR4FI_FAIL("line %d: a malformed descriptor %s", line_no, tok[i]);
                *colon = 0;
                if (rest) *rest = 0;
                if (!fsr4fi_num(tok[i], 1u << 20, &v[2]) || !fsr4fi_num(colon + 1, 7, &v[3]) ||
                    (v[3] != FSR4FI_T_SAMPLER && v[3] != FSR4FI_T_SAMPLED && v[3] != FSR4FI_T_STORAGE &&
                     v[3] != FSR4FI_T_UNIFORM && v[3] != FSR4FI_T_BUFFER) ||
                    (v[3] == FSR4FI_T_SAMPLER) != (rest && !strcmp(rest + 1, "S0")))
                    FSR4FI_FAIL("line %d: a descriptor of a kind this build does not make", line_no);
                for (int k = 0; k < q->nslots; k++)
                    if (q->slot[k].binding == v[2]) FSR4FI_FAIL("line %d: binding %u twice", line_no, (unsigned)v[2]);
                q->slot[q->nslots].binding = (uint32_t)v[2], q->slot[q->nslots++].type = (uint8_t)v[3];
            }
            q->present = 1;
        } else if (!strcmp(tok[0], "capability")) {
            int plain = nt == 2 && strlen(tok[1]) < FSR4FI_NAME;   // a SPIR-V name: letters and digits
            for (const char *s = plain ? tok[1] : ""; *s; s++)
                plain &= (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9');
            for (int i = 0; plain && i < p->ncaps; i++) plain = strcmp(p->cap[i], tok[1]) != 0;
            if (!plain) FSR4FI_FAIL("line %d: a malformed or repeated capability", line_no);
            if (p->ncaps == FSR4FI_MAX_CAPS) FSR4FI_FAIL("line %d: too many capabilities", line_no);
            strcpy(p->cap[p->ncaps++], tok[1]);
        } else if (!strcmp(tok[0], "matrix")) {
            const int comp = nt == 6 ? fsr4fi_component(tok[1]) : -1, use = nt == 6 ? fsr4fi_use(tok[5]) : -1;
            if (comp < 0 || use < 0 || !fsr4fi_num(tok[2], 6, &v[0]) || !fsr4fi_num(tok[3], 65536, &v[1]) ||
                !fsr4fi_num(tok[4], 65536, &v[2]) || !v[1] || !v[2])
                FSR4FI_FAIL("line %d: a malformed matrix", line_no);
            const Fsr4fiMatrix x = {(uint32_t)comp, (uint32_t)v[0], (uint32_t)v[1], (uint32_t)v[2], (uint32_t)use};
            for (int i = 0; i < p->nmatrices; i++)
                if (!memcmp(&p->matrix[i], &x, sizeof x)) FSR4FI_FAIL("line %d: a repeated matrix", line_no);
            if (p->nmatrices == FSR4FI_MAX_MATRICES) FSR4FI_FAIL("line %d: too many matrices", line_no);
            p->matrix[p->nmatrices++] = x;
        } else if (!strcmp(tok[0], "muladd")) {
            uint64_t d[5];
            int comp[4], ok = nt == 10;
            for (int i = 0; i < 4; i++) comp[i] = ok ? fsr4fi_component(tok[1 + i]) : -1, ok &= comp[i] >= 0;
            for (int i = 0; ok && i < 3; i++) ok = fsr4fi_num(tok[5 + i], 65536, &d[i]) && d[i];
            if (!ok || !fsr4fi_num(tok[8], 6, &d[3]) || !fsr4fi_num(tok[9], 0xFFFFFFFFu, &d[4]))
                FSR4FI_FAIL("line %d: a malformed muladd", line_no);
            const Fsr4fiMulAdd x = {(uint32_t)comp[0], (uint32_t)comp[1], (uint32_t)comp[2], (uint32_t)comp[3],
                                    (uint32_t)d[0], (uint32_t)d[1], (uint32_t)d[2], (uint32_t)d[3], (uint32_t)d[4]};
            for (int i = 0; i < p->nmuladds; i++)
                if (!memcmp(&p->muladd[i], &x, sizeof x)) FSR4FI_FAIL("line %d: a repeated muladd", line_no);
            if (p->nmuladds == FSR4FI_MAX_MULADDS) FSR4FI_FAIL("line %d: too many muladds", line_no);
            p->muladd[p->nmuladds++] = x;
        } else if (!strcmp(tok[0], "list")) {
            if (nt != 2 || !fsr4fi_num(tok[1], 1, &v[0]) || seen_list[v[0]])
                FSR4FI_FAIL("line %d: a malformed or repeated list", line_no);
            cur = (int)v[0], seen_list[cur] = 1;
        } else if (!strcmp(tok[0], "clear") || !strcmp(tok[0], "copy") || !strcmp(tok[0], "dispatch")) {
            Fsr4fiOp *o;
            if (cur < 0) FSR4FI_FAIL("line %d: an operation before the first list", line_no);
            if (p->nops[cur] == FSR4FI_MAX_OPS) FSR4FI_FAIL("line %d: too many operations in a list", line_no);
            o = &p->list[cur][p->nops[cur]];
            if (tok[0][1] == 'l') {
                if (nt != 2 || !fsr4fi_res(p, tok[1], &o->a) || o->a.kind != FSR4FI_IMAGE)
                    FSR4FI_FAIL("line %d: a clear of something that is not one of the plan's images", line_no);
                o->op = FSR4FI_OP_CLEAR;
            } else if (tok[0][1] == 'o') {
                if (nt != 5 || !fsr4fi_res(p, tok[1], &o->a) || !fsr4fi_res(p, tok[2], &o->b) ||
                    !fsr4fi_num(tok[3], 16384, &v[0]) || !fsr4fi_num(tok[4], 16384, &v[1]) || !v[0] || !v[1])
                    FSR4FI_FAIL("line %d: a malformed copy, or a resource the plan does not have", line_no);
                // from one of the plan's images or the caller's picture, into one of the plan's images, inside both
                if (o->b.kind != FSR4FI_IMAGE || v[0] > p->image[o->b.image].w || v[1] > p->image[o->b.image].h)
                    FSR4FI_FAIL("line %d: a copy that does not fit its destination image", line_no);
                int picture = (o->a.kind == FSR4FI_HPRESENT || o->a.kind == FSR4FI_HSCENE) && have_size;
                uint32_t sw = o->a.kind == FSR4FI_IMAGE ? p->image[o->a.image].w : picture ? p->out_w : 0;
                uint32_t sh = o->a.kind == FSR4FI_IMAGE ? p->image[o->a.image].h : picture ? p->out_h : 0;
                if (v[0] > sw || v[1] > sh) FSR4FI_FAIL("line %d: a copy that does not fit its source", line_no);
                // a copy moves bytes: both ends hold the same format (the caller's pictures are R8G8B8A8_UNORM)
                if (p->image[o->b.image].format !=
                    (o->a.kind == FSR4FI_IMAGE ? p->image[o->a.image].format : (uint32_t)FSR4FI_PICTURE_FORMAT))
                    FSR4FI_FAIL("line %d: a copy between images of two formats", line_no);
                o->op = FSR4FI_OP_COPY, o->w = (uint32_t)v[0], o->h = (uint32_t)v[1];
            } else {
                const Fsr4fiPipe *q;
                int need = 0;
                if (nt < 5 || nt > 5 + FSR4FI_MAX_BINDS || !fsr4fi_num(tok[1], FSR4FI_MAX_PIPES - 1, &v[0]) ||
                    !p->pipe[v[0]].present)
                    FSR4FI_FAIL("line %d: a dispatch of a pipeline the plan does not have", line_no);
                q = &p->pipe[v[0]];
                o->op = FSR4FI_OP_DISPATCH, o->pipe = (uint16_t)v[0];
                for (int i = 0; i < 3; i++) {
                    if (!fsr4fi_num(tok[2 + i], 65535, &v[1]) || !v[1])
                        FSR4FI_FAIL("line %d: a malformed dispatch size", line_no);
                    o->grid[i] = (uint32_t)v[1];
                }
                for (int i = 5; i < nt; i++) {
                    char *eq = strchr(tok[i], '=');
                    int slot = -1;
                    Fsr4fiRes r;
                    if (!eq) FSR4FI_FAIL("line %d: a malformed binding %s", line_no, tok[i]);
                    *eq = 0;
                    if (!fsr4fi_num(tok[i], 1u << 20, &v[1]) || !fsr4fi_res(p, eq + 1, &r))
                        FSR4FI_FAIL("line %d: a binding of a resource the plan does not have: %s", line_no, eq + 1);
                    if (r.kind == FSR4FI_HUI && p->ui_image < 0)
                        FSR4FI_FAIL("line %d: Hui is bound and no standin line names its image", line_no);
                    for (int k = 0; k < q->nslots; k++)
                        if (q->slot[k].binding == v[1]) slot = k;
                    if (slot < 0)
                        FSR4FI_FAIL("line %d: binding %u, which pipeline %u does not declare", line_no, (unsigned)v[1],
                                    o->pipe);
                    if (!fsr4fi_fits(r.kind, q->slot[slot].type))
                        FSR4FI_FAIL("line %d: binding %u holds %s, which is not what pipeline %u declares there",
                                    line_no, (unsigned)v[1], eq + 1, o->pipe);
                    for (int k = 0; k < o->nbinds; k++)
                        if (o->bind[k].binding == v[1])
                            FSR4FI_FAIL("line %d: binding %u twice", line_no, (unsigned)v[1]);
                    o->bind[o->nbinds].binding = (uint32_t)v[1], o->bind[o->nbinds].res = r;
                    o->bind[o->nbinds++].type = q->slot[slot].type;
                }
                // Push descriptors: a descriptor the pipeline declares and the dispatch leaves out would be read unset.
                for (int k = 0; k < q->nslots; k++) need += q->slot[k].type != FSR4FI_T_SAMPLER;
                if (need != o->nbinds)
                    FSR4FI_FAIL("line %d: the dispatch binds %d of pipeline %u's %d descriptors", line_no, o->nbinds,
                                o->pipe, need);
            }
            p->nops[cur]++;
        } else {
            FSR4FI_FAIL("line %d: unknown line kind %.24s", line_no, tok[0]);
        }
    }
    if (!line_no) FSR4FI_FAIL("an empty plan");
    if (!have_size || !have_sampler || !have_tensor || !have_scratch || !have_weights)
        FSR4FI_FAIL("the plan lacks its size, sampler, tensor block, scratch buffer or weights");
    if (!p->nops[0] || !p->nops[1]) FSR4FI_FAIL("the plan lacks one of its two lists (cut short?)");
    if (!p->ncaps) FSR4FI_FAIL("the plan lists none of its shaders' capabilities (cut short?)");
    // The images that hold a copy of a picture: the destinations of copies from the pictures, then of copies from
    // those, until nothing changes (the lists run in turn for ever, so the order of the lines says nothing).
    for (int changed = 1; changed;) {
        changed = 0;
        for (int l = 0; l < 2; l++)
            for (int k = 0; k < p->nops[l]; k++) {
                const Fsr4fiOp *o = &p->list[l][k];
                if (o->op != FSR4FI_OP_COPY || p->image[o->b.image].picture) continue;
                if (o->a.kind == FSR4FI_HPRESENT || o->a.kind == FSR4FI_HSCENE ||
                    (o->a.kind == FSR4FI_IMAGE && p->image[o->a.image].picture))
                    p->image[o->b.image].picture = 1, changed = 1;
            }
    }
    p->max_image = -1;
    for (int i = 0; i < FSR4FI_MAX_IMAGES; i++)
        if (p->image[i].present) p->max_image = i;
    free(buf);
    return 1;
fail:
    free(buf);
    fsr4fi_plan_free(p);
    memset(p, 0, sizeof *p);
    return 0;
}

// ---- whether the device covers what the pack's shaders need
//
// Capabilities: each must be one this build knows, with one of the features it needs enabled when the device was made
// (fsr4fi_cap_rule, from the Vulkan specification's table of SPIR-V capabilities, vk.xml spirvcapability). A name this
// build does not know is refused.
//
// Multiplies follow the specification's rule: VUID-RuntimeSpirv-OpCooperativeMatrixMulAddKHR-10060 says "the
// operands must match a supported VkCooperativeMatrixPropertiesKHR": A of MSize x KSize and AType in the A use, B of
// KSize x NSize and BType in the B use, C and the result of MSize x NSize and CType and ResultType in the accumulator
// use; "if and only if" a type is a signed integer type, its Matrix{A,B,C,Result}SignedComponents operand is used;
// "if and only if" saturatingAccumulation is VK_TRUE, SaturatingAccumulationKHR is used; and "the scope of all
// cooperative matrix operands must match" the entry's scope. With cooperativeMatrixFlexibleDimensions enabled
// (-10166), the operands may instead match "one of the supported VkCooperativeMatrixFlexibleDimensionsPropertiesNV" in
// the same way, with each size a multiple of the entry's granularity for it.
//
// Matrix types follow the specification's rule on every driver but RADV (strict: Fsr4fiDevice.loose 0).
// VUID-RuntimeSpirv-OpTypeCooperativeMatrixKHR-10163 matches a type by its use: an A matrix against AType and MSize x
// KSize, a B matrix against BType and KSize x NSize, an accumulator against CType or ResultType and MSize x NSize, all
// at the entry's scope. With cooperativeMatrixFlexibleDimensions enabled a type may also match a flexible entry in the
// same way, its rows and columns multiples of its use's granularities (-10165), and every dimension must be at most
// cooperativeMatrixFlexibleDimensionsMaxDimension (-10167). A flexible entry of workgroup scope is never used: it
// also needs the workgroup's invocation count, which the plan does not carry, so what only it would cover is refused.
//
// Conversions between matrix types (CooperativeMatrixConversionsNV) are not recorded in the plan, so this check cannot
// judge them: strict, a plan that lists the capability is refused outright, after every capability line has passed.
// Refusing is always safe: the built-in interpolation makes the frames instead, and the log says why.
//
// On RADV (loose 1) the check departs from 10163 on purpose: a type is covered when some entry has a matrix of its
// component type, scope, rows and columns in any of the three roles, whatever use the plan records, and conversions
// are not judged at all. Our 8-bit float decode (tools/fsr4fi/fp8soft.py) declares u32 and f32 matrices in the B use,
// which no RADV entry lists as BType, and AMD's own shaders convert B-use matrices to accumulator ones under
// CooperativeMatrixConversionsNV, which the text of SPV_NV_cooperative_matrix2 does not allow (spirv-val refuses 45 of
// the 195 shaders AMD's library recorded for it). What makes this right: RADV compiles and runs these modules
// correctly although they break those rules. That rests on one driver build, RADV on an RX 7900 XTX (NAVI31) with Mesa
// 26.3.1, which compiled and ran the passes, their frames compared with AMD's library's (docs/dkb-framegen.md); other
// AMD chips and Mesa versions have not been checked. loose comes from the driver's id (runtime/vk_fsr4fi.c
// device_needs), never from the pack, so nothing a pack says can turn it on.
//
// The case table for matrix types and conversions (tests/fsr4fi_plan_test.c checks each row, strict and loose):
//   a type in the role of its own use, fixed or flexible     covered
//   a type only in another role, fixed or flexible           strict: refused, naming the use; loose: covered
//   an accumulator through CType or through ResultType       covered
//   only a flexible entry of workgroup scope has it          refused
//   CooperativeMatrixConversionsNV, its feature enabled      strict: refused; loose: covered
//   CooperativeMatrixConversionsNV, its feature not enabled  refused by the capability line, which comes first
//   nothing needed                                           covered

// The device's features a capability can need (Fsr4fiDevice.feature).
enum {
    FSR4FI_F_MEMORY_MODEL, FSR4FI_F_FLOAT16, FSR4FI_F_INT8, FSR4FI_F_INT64, FSR4FI_F_VARIABLE_POINTERS_SB,
    FSR4FI_F_VARIABLE_POINTERS, FSR4FI_F_WRITE_WITHOUT_FORMAT, FSR4FI_F_BUFFER_INT64_ATOMICS,
    FSR4FI_F_SHARED_INT64_ATOMICS, FSR4FI_F_IMAGE_INT64_ATOMICS, FSR4FI_F_COOPERATIVE_MATRIX,
    FSR4FI_F_COOP_CONVERSIONS, FSR4FI_F_FLOAT8_COOP, FSR4FI_FEATURES
};
enum { FSR4FI_MAX_ENTRIES = 128, FSR4FI_SCOPE_WORKGROUP = 2 };
typedef struct {
    uint32_t m, n, k;          // MSize, NSize, KSize; for a flexible entry MGranularity, NGranularity, KGranularity
    uint32_t a, b, c, r;       // AType, BType, CType, ResultType (VkComponentTypeKHR)
    uint32_t scope;            // VkScopeKHR
    uint32_t saturating;       // saturatingAccumulation
} Fsr4fiEntry;
typedef struct {
    uint8_t feature[FSR4FI_FEATURES];   // 1: enabled when the device was made
    int flexible;                       // cooperativeMatrixFlexibleDimensions enabled
    uint32_t max_dimension;             // cooperativeMatrixFlexibleDimensionsMaxDimension, read with flexible
    int loose;                          // 1 on RADV only, from the driver's id: matrix types in any role, conversions
                                        // not judged (the comment above says why)
    int nentries, nflex;                // vkGetPhysicalDeviceCooperativeMatrix{Properties,FlexibleDimensions...}
    Fsr4fiEntry entry[FSR4FI_MAX_ENTRIES], flex[FSR4FI_MAX_ENTRIES];
} Fsr4fiDevice;

// A SPIR-V capability's rule: *any is the features one of which lets a shader declare it (0: none needed, Vulkan 1.0
// has it), *needs names them for the log. 0 for a name this build does not know.
static inline int fsr4fi_cap_rule(const char *name, uint32_t *any, const char **needs) {
    static const struct { const char *name; uint32_t any; const char *needs; } t[] = {
        {"Shader", 0, ""},
        {"ImageQuery", 0, ""},
        {"StorageImageExtendedFormats", 0, ""},
        {"VulkanMemoryModel", 1u << FSR4FI_F_MEMORY_MODEL, "vulkanMemoryModel"},
        {"Float16", 1u << FSR4FI_F_FLOAT16, "shaderFloat16"},
        {"Int8", 1u << FSR4FI_F_INT8, "shaderInt8"},
        {"Int64", 1u << FSR4FI_F_INT64, "shaderInt64"},
        {"VariablePointersStorageBuffer", 1u << FSR4FI_F_VARIABLE_POINTERS_SB, "variablePointersStorageBuffer"},
        {"VariablePointers", 1u << FSR4FI_F_VARIABLE_POINTERS, "variablePointers"},
        {"StorageImageWriteWithoutFormat", 1u << FSR4FI_F_WRITE_WITHOUT_FORMAT, "shaderStorageImageWriteWithoutFormat"},
        {"Int64Atomics", (1u << FSR4FI_F_BUFFER_INT64_ATOMICS) | (1u << FSR4FI_F_SHARED_INT64_ATOMICS) |
                             (1u << FSR4FI_F_IMAGE_INT64_ATOMICS),
         "shaderBufferInt64Atomics, shaderSharedInt64Atomics or shaderImageInt64Atomics"},
        {"Int64ImageEXT", 1u << FSR4FI_F_IMAGE_INT64_ATOMICS, "shaderImageInt64Atomics"},
        {"CooperativeMatrixKHR", 1u << FSR4FI_F_COOPERATIVE_MATRIX, "cooperativeMatrix"},
        {"CooperativeMatrixConversionsNV", 1u << FSR4FI_F_COOP_CONVERSIONS,
         "cooperativeMatrixConversions of VK_NV_cooperative_matrix2"},
        {"Float8CooperativeMatrixEXT", 1u << FSR4FI_F_FLOAT8_COOP, "shaderFloat8CooperativeMatrix"},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(name, t[i].name)) return *any = t[i].any, *needs = t[i].needs, 1;
    return 0;
}

static inline int fsr4fi_signed(uint32_t comp) { return comp >= 3 && comp <= 6; }   // SINT8 to SINT64
// A size of the plan against an entry's: the same for a fixed entry, a multiple of the granularity for a flexible one.
static inline int fsr4fi_dim(uint32_t want, uint32_t have, int flexible) {
    return flexible ? have && want % have == 0 : want == have;
}
// Whether an entry has the plan's matrix type: strict, in the role of the use the plan records (A: AType, M x K; B:
// BType, K x N; accumulator: CType or ResultType, M x N), and loose (RADV) in any of the three, whatever the use (the
// comment above says why). A use the SPIR-V rule does not know has no role, so strict it is never covered.
static inline int fsr4fi_entry_has_matrix(const Fsr4fiEntry *e, int flexible, const Fsr4fiMatrix *x, int loose) {
    if (e->scope != x->scope || (flexible && x->scope == FSR4FI_SCOPE_WORKGROUP)) return 0;
    const int a = e->a == x->comp && fsr4fi_dim(x->rows, e->m, flexible) && fsr4fi_dim(x->cols, e->k, flexible);
    const int b = e->b == x->comp && fsr4fi_dim(x->rows, e->k, flexible) && fsr4fi_dim(x->cols, e->n, flexible);
    const int acc = (e->c == x->comp || e->r == x->comp) && fsr4fi_dim(x->rows, e->m, flexible) &&
                    fsr4fi_dim(x->cols, e->n, flexible);
    if (loose) return a || b || acc;
    return x->use == 0 ? a : x->use == 1 ? b : x->use == 2 && acc;
}
// Whether an entry has the plan's multiply: the four types, the sizes, the scope, and exactly the operands the entry
// asks for (a signedness bit for each signed type, the saturation bit when it saturates, nothing else).
static inline int fsr4fi_entry_has_muladd(const Fsr4fiEntry *e, int flexible, const Fsr4fiMulAdd *x) {
    const uint32_t operands = (fsr4fi_signed(e->a) ? 1u : 0u) | (fsr4fi_signed(e->b) ? 2u : 0u) |
                              (fsr4fi_signed(e->c) ? 4u : 0u) | (fsr4fi_signed(e->r) ? 8u : 0u) |
                              (e->saturating ? 16u : 0u);
    return e->a == x->a && e->b == x->b && e->c == x->c && e->r == x->r && e->scope == x->scope &&
           !(flexible && x->scope == FSR4FI_SCOPE_WORKGROUP) && fsr4fi_dim(x->m, e->m, flexible) &&
           fsr4fi_dim(x->n, e->n, flexible) && fsr4fi_dim(x->k, e->k, flexible) && x->operands == operands;
}

// 1 when the device covers everything the plan lists; 0 with the first thing it does not cover in err.
static inline int fsr4fi_device_covers(const Fsr4fiPlan *p, const Fsr4fiDevice *d, char err[160]) {
    const int nk = d->nentries < FSR4FI_MAX_ENTRIES ? d->nentries : FSR4FI_MAX_ENTRIES;
    const int nf = d->flexible ? (d->nflex < FSR4FI_MAX_ENTRIES ? d->nflex : FSR4FI_MAX_ENTRIES) : 0;
    err[0] = 0;
    for (int i = 0; i < p->ncaps; i++) {
        uint32_t any = 0, have = 0;
        const char *needs = "";
        if (!fsr4fi_cap_rule(p->cap[i], &any, &needs))
            return snprintf(err, 160, "the pack needs %s, which this build does not know", p->cap[i]), 0;
        for (int f = 0; f < FSR4FI_FEATURES; f++) have |= d->feature[f] ? 1u << f : 0u;
        if (any && !(any & have))
            return snprintf(err, 160, "the pack needs %s, and the device was made without %s", p->cap[i], needs), 0;
    }
    // strict: the plan does not record its conversions, so a pack that converts cannot be judged and is refused (the
    // comment above); after the loop, so a capability the device lacks is named first
    for (int i = 0; !d->loose && i < p->ncaps; i++)
        if (!strcmp(p->cap[i], "CooperativeMatrixConversionsNV"))
            return snprintf(err, 160, "the pack converts between cooperative matrix types, which this build does not "
                                      "judge and accepts on RADV only"), 0;
    static const char *const as_use[] = {"as an A matrix", "as a B matrix", "as an accumulator matrix"};
    for (int i = 0; i < p->nmatrices; i++) {
        const Fsr4fiMatrix *x = &p->matrix[i];
        int ok = !d->flexible || (x->rows <= d->max_dimension && x->cols <= d->max_dimension);
        int found = 0;
        for (int k = 0; ok && !found && k < nk; k++) found = fsr4fi_entry_has_matrix(&d->entry[k], 0, x, d->loose);
        for (int k = 0; ok && !found && k < nf; k++) found = fsr4fi_entry_has_matrix(&d->flex[k], 1, x, d->loose);
        if (!found)
            return snprintf(err, 160, "the device has no cooperative matrix of %s, %ux%u, scope %u, %s%s",
                            fsr4fi_component_name(x->comp), x->rows, x->cols, x->scope,
                            d->loose ? "in any role" : x->use <= 2 ? as_use[x->use] : "of an unknown use",
                            ok ? "" : ", or none that large"), 0;
    }
    for (int i = 0; i < p->nmuladds; i++) {
        const Fsr4fiMulAdd *x = &p->muladd[i];
        int ok = !d->flexible || (x->m <= d->max_dimension && x->n <= d->max_dimension && x->k <= d->max_dimension);
        int found = 0;
        for (int k = 0; ok && !found && k < nk; k++) found = fsr4fi_entry_has_muladd(&d->entry[k], 0, x);
        for (int k = 0; ok && !found && k < nf; k++) found = fsr4fi_entry_has_muladd(&d->flex[k], 1, x);
        if (!found)
            return snprintf(err, 160,
                            "the device cannot multiply %s x %s + %s -> %s at %ux%ux%u, scope %u, operands %u",
                            fsr4fi_component_name(x->a), fsr4fi_component_name(x->b), fsr4fi_component_name(x->c),
                            fsr4fi_component_name(x->r), x->m, x->n, x->k, x->scope, x->operands), 0;
    }
    return 1;
}

// ---- which plan of a pack folder is read, for an output size
//
// A pack made by tools/fsr4fi/static.py has a plan for each output size it was made for, plan-<W>x<H>.txt (whose
// `const tensor` line names tensor-<W>x<H>.bin); a pack made by tools/fsr4fi/mkpack.py from one recording has
// plan.txt. The case table (tests/fsr4fi_plan_test.c checks each row):
//   plan-<w>x<h>.txt there                 that plan. Its size line must say w x h, or the pack is refused
//                                          (FSR4FI_PLAN_MISNAMED): the choice rests on a plan's name giving its size.
//   no plan-<w>x<h>.txt, plan.txt there    plan.txt, whatever its size, as before per-size plans: fsr4fi_frame_fits
//                                          then says whether the frames fit it
//   neither                                none (FSR4FI_PLAN_NONE)
// A plan-<w>x<h>.txt that is there but cannot be read or is malformed refuses the pack; plan.txt is not read instead.
enum { FSR4FI_PLAN_READ = 0, FSR4FI_PLAN_NONE, FSR4FI_PLAN_UNREADABLE, FSR4FI_PLAN_BAD, FSR4FI_PLAN_MISNAMED };

// The pack folder as fsr4fi_plan_open sees it: exists(ctx, name) whether it has the file, read(ctx, name, &len) the
// file's bytes (malloc'd, freed by the caller; NULL when it cannot be read).
typedef struct {
    int (*exists)(void *ctx, const char *name);
    char *(*read)(void *ctx, const char *name, size_t *len);
    void *ctx;
} Fsr4fiFolder;

// The plan file to read: plan-<w>x<h>.txt when the folder has it (has_sized), else plan.txt when it has that
// (has_plain). 1 with the name in out; 0, out empty, when neither, or when the name does not fit cap.
static inline int fsr4fi_plan_name(char *out, size_t cap, int has_sized, int has_plain, unsigned w, unsigned h) {
    int n = -1;
    if (has_sized) n = snprintf(out, cap, "plan-%ux%u.txt", w, h);
    else if (has_plain) n = snprintf(out, cap, "plan.txt");
    if (n > 0 && (size_t)n < cap) return 1;
    if (cap) out[0] = 0;
    return 0;
}

// The size a per-size plan's name gives: 1 for plan-<W>x<H>.txt with W and H plain decimal numbers from 1 to 16384
// (no sign, no leading zero), as fsr4fi_plan_name writes them.
static inline int fsr4fi_plan_name_size(const char *name, unsigned *w, unsigned *h) {
    uint64_t v[2];
    char num[2][8];
    const char *s = name;
    if (strncmp(s, "plan-", 5)) return 0;
    s += 5;
    for (int k = 0; k < 2; k++) {
        size_t n = 0;
        while (s[n] >= '0' && s[n] <= '9' && n < sizeof num[k] - 1) num[k][n] = s[n], n++;
        num[k][n] = 0;
        if (!n || num[k][0] == '0' || !fsr4fi_num(num[k], 16384, &v[k])) return 0;
        s += n;
        if (*s++ != (k ? '.' : 'x')) return 0;
    }
    if (strcmp(s, "txt")) return 0;
    *w = (unsigned)v[0], *h = (unsigned)v[1];
    return 1;
}

// Reads the plan the case table above gives for an output size w x h into *p. name: the file read (empty for none);
// err: why the plan was refused. FSR4FI_PLAN_READ, *p to be freed; else *p holds nothing to free.
static inline int fsr4fi_plan_open(const Fsr4fiFolder *f, unsigned w, unsigned h, Fsr4fiPlan *p,
                                   char name[FSR4FI_NAME], char err[160]) {
    char sized[FSR4FI_NAME];
    size_t len = 0;
    memset(p, 0, sizeof *p);
    err[0] = 0;
    snprintf(sized, sizeof sized, "plan-%ux%u.txt", w, h);
    const int has_sized = f->exists(f->ctx, sized);
    if (!fsr4fi_plan_name(name, FSR4FI_NAME, has_sized, !has_sized && f->exists(f->ctx, "plan.txt"), w, h))
        return FSR4FI_PLAN_NONE;
    char *text = f->read(f->ctx, name, &len);
    if (!text) return FSR4FI_PLAN_UNREADABLE;
    const int parsed = fsr4fi_plan_parse(text, len, p, err);
    free(text);
    if (!parsed) return FSR4FI_PLAN_BAD;
    if (has_sized && (p->out_w != w || p->out_h != h)) {
        snprintf(err, 160, "its size line says %ux%u", p->out_w, p->out_h);
        fsr4fi_plan_free(p);
        memset(p, 0, sizeof *p);
        return FSR4FI_PLAN_MISNAMED;
    }
    return FSR4FI_PLAN_READ;
}

// AMD's frame generation DLL file, where a player may put it for setup to make the pack from (installer/fsr4fi.py):
// the fsr_dir folder, then the executable's, the folders runtime/vk_fsr4.c library_dir looks in for the upscaler's
// library. When no plan fits, the game names the file found in its log, with how setup makes the pack; it only asks
// whether the path is there and never opens it. fsr_dir: the setting (NULL or "" when unset); exe_dir: the executable's
// folder (NULL when unknown); exists(ctx, path): whether something is at path. 1 with the path in out for the first
// folder that has it; 0 with out empty when neither has it or a path does not fit in cap.
#define FSR4FI_DLL_NAME "amd_fidelityfx_framegeneration_vk.dll"
static inline int fsr4fi_dll_hint(char *out, size_t cap, const char *fsr_dir, const char *exe_dir,
                                  int (*exists)(void *ctx, const char *path), void *ctx) {
    const char *dirs[2] = {fsr_dir, exe_dir};
    for (int i = 0; i < 2; i++) {
        if (!dirs[i] || !dirs[i][0]) continue;
        const int n = snprintf(out, cap, "%s/%s", dirs[i], FSR4FI_DLL_NAME);
        if (n > 0 && (size_t)n < cap && exists(ctx, out)) return 1;
    }
    if (cap) out[0] = 0;
    return 0;
}

// Whether a frame is one the pack's passes can be given. The pack is for one output size (w x h here against the
// plan's). The passes scale the depth and the motion between the render size and the picture's, each axis by its own
// ratio, so the 3D (rw x rh) must have the picture's shape: the two cross products, both in pixels squared, may differ
// by a fiftieth (a render size is rounded to whole pixels). And the plan copies the picture into an image of its own
// byte for byte, which is made in either of the two picture formats (fsr4fi_image_format) and in no other.
enum { FSR4FI_FITS = 0, FSR4FI_OTHER_SIZE, FSR4FI_OTHER_SHAPE, FSR4FI_OTHER_FORMAT };
static inline int fsr4fi_frame_fits(const Fsr4fiPlan *p, uint32_t w, uint32_t h, uint32_t rw, uint32_t rh,
                                    uint32_t format) {
    const uint64_t a = (uint64_t)rw * h, b = (uint64_t)rh * w;
    if (!w || !h || w != p->out_w || h != p->out_h) return FSR4FI_OTHER_SIZE;
    if (!rw || !rh || (a > b ? a - b : b - a) > a / 50) return FSR4FI_OTHER_SHAPE;
    return fsr4fi_picture_format_ok(format) ? FSR4FI_FITS : FSR4FI_OTHER_FORMAT;
}

// The format of one of the plan's images on a frame whose pictures have picture_format: the picture's for an image
// that holds a copy of a picture, else the recorded one.
static inline uint32_t fsr4fi_image_format(const Fsr4fiPlan *p, int image, uint32_t picture_format) {
    return p->image[image].picture ? picture_format : p->image[image].format;
}

// Which of the caller's images a resource is on a frame with (has_hudless) or without a picture before the HUD:
// FSR4FI_HPRESENT for the shown picture, FSR4FI_HSCENE for the picture before the HUD, FSR4FI_IMAGE for one of the
// plan's own (for HUI, the one the standin line names); any other kind as it is.
//   HSCENE, the picture the passes work on:     before the HUD when there is one, else the shown one
//   HUI, the picture the HUD is taken from:     the shown one when the passes work on the other, else the stand-in
static inline uint8_t fsr4fi_caller_image(uint8_t kind, int has_hudless) {
    if (kind == FSR4FI_HSCENE) return has_hudless ? FSR4FI_HSCENE : FSR4FI_HPRESENT;
    if (kind == FSR4FI_HUI) return has_hudless ? FSR4FI_HPRESENT : FSR4FI_IMAGE;
    return kind;
}

// ---- a frame's operations in parts
//
// The passes take about 11 ms of GPU time (a 2560x1440 picture on an RX 7900 XTX), and a queue runs its submissions
// in order: as one submission they hold back everything the game submits for the next frame behind them, and the game
// waits for some of that (vk_texture.c wb_land, the read-back of small textures at its nvnSyncWait). So the caller may
// submit a frame's operations as several parts, each one once the part before is done, which lets the game's
// submissions in between (vk_framegen.c finish_parts).
//
// fsr4fi_parts cuts list `list` into at most `want` runs of operations in order: start[k] is the first operation of
// part k, start[n] the number of operations, n the result (1 when the list is empty or want < 2). The cuts are the
// even ones, k * nops / want, moved up to `own`: the first operation after the last one that uses the scene's depth
// or motion. Those two images are the upscaler's, which writes them again for the next game frame, and the first part
// is submitted before the game may go on (vk_backend.c present_main lowers `busy` after it), so they are read as this
// frame's. The assumption this rests on: every other resource an operation names is the passes' own or one of the
// caller's pictures (FSR4FI_HPRESENT, FSR4FI_HSCENE, FSR4FI_HOUT), and the caller keeps those as they are until the
// last part is done. tests/fsr4fi_plan_test.c compares it with a walk over the operations.
enum { FSR4FI_MAX_PARTS = 16 };
static inline int fsr4fi_res_is_scene(Fsr4fiRes r) { return r.kind == FSR4FI_HDEPTH || r.kind == FSR4FI_HMOTION; }
static inline int fsr4fi_parts(const Fsr4fiPlan *p, int list, int want, int start[FSR4FI_MAX_PARTS + 1]) {
    const int nops = p->nops[list];
    const Fsr4fiOp *ops = p->list[list];
    int own = 0, n = 0;
    for (int i = 0; i < nops; i++) {
        int scene = 0;
        if (ops[i].op == FSR4FI_OP_DISPATCH)
            for (int b = 0; b < ops[i].nbinds; b++) scene |= fsr4fi_res_is_scene(ops[i].bind[b].res);
        else
            scene = fsr4fi_res_is_scene(ops[i].a) || (ops[i].op == FSR4FI_OP_COPY && fsr4fi_res_is_scene(ops[i].b));
        if (scene) own = i + 1;
    }
    if (want > FSR4FI_MAX_PARTS) want = FSR4FI_MAX_PARTS;
    start[n] = 0;
    for (int k = 1; k < want; k++) {
        int cut = (int)((int64_t)k * nops / want);
        if (cut < own) cut = own;
        if (cut > start[n] && cut < nops) start[++n] = cut;
    }
    start[++n] = nops;
    return nops > 0 ? n : 1;
}

// ---- which frames the passes run on
//
// The passes keep their own history (the last picture, depth and motion), so they must see every frame in a row, and
// a frame after a gap can only restart them. The rule, one row of the case table each (tests/fsr4fi_plan_test.c):
//   - not ready (the pipelines are still being built) or the sizes are not the pack's: nothing is recorded, and the
//     history is then one frame short, so the next recorded frame restarts.
//   - otherwise the frame's passes are recorded. It restarts (`reset` in the frame block, and the caller shows its own
//     frame instead of ours) when nothing was recorded for the frame just before (the first frame, a gap, a jump in
//     the sequence of noted frames), when the upscaler's own history restarted, when a picture without the HUD is
//     there now and was not before, or the reverse: the history picture would differ from this one by the HUD, or
//     when the pictures' format is not the last recorded frame's (SDR to HDR or back): the history is in the other
//     encoding, and in the other copy of the picture image.
//   - the two lists alternate over the recorded frames, whatever happened between them: each list writes its own
//     pair of work images and reads nothing of the other's.
typedef struct {
    uint64_t count;           // frames recorded so far
    int have_last;            // the frame just before was recorded
    int last_hudless;
    uint64_t last_sequence;
    uint32_t last_format;
} Fsr4fiSeq;
typedef struct {
    int record;       // run the passes this frame
    int reset;        // with reset set in the frame block
    int list;         // which of the plan's two lists
    int generated;    // the passes' output is a frame to show
    uint64_t count;   // the frame's number among the recorded ones (the frame block's count)
    int why;          // FSR4FI_WHY_*: why this frame is not a generated one (the first that holds, in the enum's order)
} Fsr4fiStep;
enum {
    FSR4FI_WHY_MADE,       // it is generated
    FSR4FI_WHY_UNREADY,    // the pipelines are not built
    FSR4FI_WHY_SIZE,       // the frame does not fit the pack
    FSR4FI_WHY_FIRST,      // nothing was recorded before, or the last recorded frame was not recorded (first, unfit)
    FSR4FI_WHY_GAP,        // the frame's number does not follow the last recorded one's
    FSR4FI_WHY_UPSCALER,   // the caller asked for a restart (the upscaler's history restarted, no usable camera step)
    FSR4FI_WHY_HUD,        // a picture without the HUD is there now and was not before, or the reverse
    FSR4FI_WHY_FORMAT,     // the pictures' format is not the last recorded frame's
    FSR4FI_WHY_COUNT
};

// Whether the frame with this sequence number comes right after the last recorded one: that one was the frame just
// before, by the numbers the frames' inputs carry (fi_sequence.h).
static inline int fsr4fi_follows(const Fsr4fiSeq *s, uint64_t sequence) {
    return s->have_last && sequence == s->last_sequence + 1;
}

static inline Fsr4fiStep fsr4fi_step(Fsr4fiSeq *s, int ready, int size_ok, int upscaler_reset, int has_hudless,
                                     uint64_t sequence, uint32_t format) {
    Fsr4fiStep r = {0, 0, 0, 0, 0, FSR4FI_WHY_MADE};
    if (!ready || !size_ok) {
        s->have_last = 0;
        r.why = !ready ? FSR4FI_WHY_UNREADY : FSR4FI_WHY_SIZE;
        return r;
    }
    r.record = 1;
    r.list = (int)(s->count & 1);
    r.count = s->count;
    r.reset = !fsr4fi_follows(s, sequence) || upscaler_reset || !has_hudless != !s->last_hudless ||
              format != s->last_format;
    r.generated = !r.reset;
    r.why = !s->have_last ? FSR4FI_WHY_FIRST : sequence != s->last_sequence + 1 ? FSR4FI_WHY_GAP
            : upscaler_reset ? FSR4FI_WHY_UPSCALER : !has_hudless != !s->last_hudless ? FSR4FI_WHY_HUD
            : r.reset ? FSR4FI_WHY_FORMAT : FSR4FI_WHY_MADE;
    s->count++, s->have_last = 1, s->last_hudless = !!has_hudless, s->last_sequence = sequence;
    s->last_format = format;
    return r;
}

// ---- the pack folder
//
// Where vk_fsr4fi.c pack_folder looks for the pack: want is the fsr4fi_pack setting, home the user's home folder
// (USERPROFILE on Windows, HOME elsewhere, as runtime/report.c picks it; NULL or empty when unknown) and exe_dir the
// executable's folder (NULL or empty when unknown). "~" alone or followed by / or \ is the home folder; with no home
// it is taken as written, and so is "~user/..." (no other user's folder is looked up). Empty: fsr4fi-pack in exe_dir.
// 0 when no path can be formed or the path does not fit in cap bytes with its terminating zero.
// RADV lists VK_NV_cooperative_matrix2, whose cooperativeMatrixConversions the passes' shaders declare
// (CooperativeMatrixConversionsNV), only when radv_cooperative_matrix2_nv is true in the process environment as the
// Vulkan instance is made. Whether the game sets it there itself (vk_device.c, before vkCreateInstance): when fsr4 is
// the setting as the game starts and the variable is not set or empty. A value the user set, "false" included, is
// kept. Other drivers do not read the variable.
static inline int fsr4fi_sets_radv_option(int fsr4_at_start, const char *env) {
    return fsr4_at_start && (!env || !env[0]);
}

static inline int fsr4fi_pack_path(const char *want, const char *home, const char *exe_dir, char *out, size_t cap) {
    int n;
    if (!want) want = "";
    if (want[0] == '~' && (!want[1] || want[1] == '/' || want[1] == '\\') && home && home[0])
        n = snprintf(out, cap, "%s%s", home, want + 1);
    else if (want[0])
        n = snprintf(out, cap, "%s", want);
    else if (exe_dir && exe_dir[0])
        n = snprintf(out, cap, "%s/fsr4fi-pack", exe_dir);
    else
        return 0;
    return n > 0 && (size_t)n < cap;
}

// ---- the staging buffers of the weights and the image data
//
// The weights and the one image with content wait in two mapped buffers until the first recorded frame copies them in
// (vk_fsr4fi.c upload). They are freed when the next frame is recorded, the copy being done by then: the assumption is
// that vk_framegen.c record waits for the fence of everything it submitted (finish_parts, then the wait on S.fence)
// before it records a frame again, and that the command buffer holding the copy is never dropped unsubmitted (it is
// part 0, record's own S.cb, submitted at once; free_images drops only the later parts, and a failed submit turns
// frame generation off for the run). `dropped` is for a caller that can drop that command buffer: the copy did not
// happen, so it waits again, and a frame recorded in the same step records the copy anew (the drop is taken first).
// Waiting: the copy is to be recorded; in flight: recorded, maybe not done; freed: done and the buffers gone, for good.
// tests/fsr4fi_plan_test.c runs every (state, recording, dropped).
enum { FSR4FI_STAGE_WAITING, FSR4FI_STAGE_IN_FLIGHT, FSR4FI_STAGE_FREED };
static inline int fsr4fi_stage_next(int state, int recording, int dropped) {
    if (dropped && state == FSR4FI_STAGE_IN_FLIGHT) state = FSR4FI_STAGE_WAITING;
    if (recording && state != FSR4FI_STAGE_FREED)
        state = state == FSR4FI_STAGE_WAITING ? FSR4FI_STAGE_IN_FLIGHT : FSR4FI_STAGE_FREED;
    return state;
}

#endif
