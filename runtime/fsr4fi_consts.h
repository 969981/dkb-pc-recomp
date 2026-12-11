// The constant blocks AMD's ML frame generation passes read each frame (frame_gen_by = fsr4, vk_fsr4fi.c), built from
// DKB's own inputs. No Vulkan here, so tests/fsr4fi_consts_test.c runs it on the CPU.
//
// The layouts and field names are the shaders' own. What each field holds was found by rebuilding every block of
// recorded runs of AMD's 4.0.2 library (December 2026) from the inputs its host gave it and comparing the bytes. The
// values below are those the library writes for a host that, like DKB,
//   - hands over motion vectors in render pixels with the jitter already taken off (motion vector scale 1, no jitter
//     cancellation),
//   - uses a depth that grows with distance (depthInverted 0),
//   - generates for the whole picture (both rectangles 0 0 1 1);
//   - takes an SDR picture (transfer function 0, luminance 0 to 1) or one of PQ code values (transfer function 1,
//     luminance 0 to the display's peak in nits). AMD's library given an A2B10G10R10 PQ picture recorded the same
//     shaders and operations as for the SDR one, and only these two words of this block differed.
#ifndef FSR4FI_CONSTS_H
#define FSR4FI_CONSTS_H

#include <stdint.h>
#include <string.h>

enum { FSR4FI_FRAME_BYTES = 80, FSR4FI_DILATE_BYTES = 80, FSR4FI_SPLAT_BYTES = 64, FSR4FI_FWDMV_BYTES = 144 };

typedef struct {
    uint32_t render_w, render_h;   // the size of the depth and motion images
    uint32_t out_w, out_h;         // the size of the pictures
    int reset;                     // the passes' history is not to be used
    int has_hudless;               // a picture without the HUD is bound this frame
    uint32_t count;                // frames recorded so far: picks the debug bar's colour, as the library's count does
    float pq_peak_nits;            // 0: an SDR picture; above 0: the pictures hold PQ code values, and the peak in nits
} Fsr4fiFrame;

static inline void fsr4fi_put(uint8_t *out, size_t at, const void *v, size_t n) { memcpy(out + at, v, n); }
static inline void fsr4fi_u32(uint8_t *out, size_t at, uint32_t v) { fsr4fi_put(out, at, &v, 4); }
static inline void fsr4fi_f32(uint8_t *out, size_t at, float v) { fsr4fi_put(out, at, &v, 4); }

// The passes work on a grid a third of the output size, rounded down (2560x1440 gives 853x480). The pack's images were
// recorded at that size for the pack's output size, and a frame is replayed only when its picture has that output size
// (fsr4fi_plan.h fsr4fi_frame_fits compares it with the plan's size line), so the two agree; nothing compares the
// images' own sizes with this.
static inline uint32_t fsr4fi_third(uint32_t v) { return v / 3; }

// CsFrameInterpolation, read by the ML passes that take a picture: renderSize, displaySize, reset,
// backBufferTransferFunction, hudlessAttachedFactor (an integer), dispatchFlags, minMaxLuminance, generationRectMinUV,
// generationRectMaxUV, padding, debugBarColor, padding.
static inline void fsr4fi_frame_block(const Fsr4fiFrame *f, uint8_t out[FSR4FI_FRAME_BYTES]) {
    // the library's seven bar colours, one per frame in turn; drawn only with a debug flag, which is never set here
    static const float bar[7][3] = {{0, 1, 1}, {1, 0.42f, 0}, {0, 0.16f, 1}, {0.74f, 1, 0}, {0.68f, 0, 1}, {0, 1, 0.1f},
                                    {1, 1, 0.48f}};
    memset(out, 0, FSR4FI_FRAME_BYTES);
    fsr4fi_u32(out, 0, f->render_w), fsr4fi_u32(out, 4, f->render_h);
    fsr4fi_u32(out, 8, f->out_w), fsr4fi_u32(out, 12, f->out_h);
    fsr4fi_u32(out, 16, f->reset ? 1 : 0);
    const int pq = f->pq_peak_nits > 0.0f;
    fsr4fi_u32(out, 20, pq ? 1 : 0);                     // backBufferTransferFunction: sRGB, or PQ
    fsr4fi_u32(out, 24, f->has_hudless ? 1 : 0);
    fsr4fi_f32(out, 36, pq ? f->pq_peak_nits : 1.0f);    // minMaxLuminance = 0, 1 or 0, the peak
    fsr4fi_f32(out, 48, 1.0f), fsr4fi_f32(out, 52, 1.0f);   // generationRectMaxUV
    for (int i = 0; i < 3; i++) fsr4fi_f32(out, 64 + 4 * (size_t)i, bar[f->count % 7][i]);
}

// CsDilate: motionVectorJitterCancellation, renderSize, displaySize, dispatchSize, motionVectorScale,
// generationRectMinUV, generationRectMaxUV, depthInverted, padding, colorRectMinUV, colorRectMaxUV.
static inline void fsr4fi_dilate_block(const Fsr4fiFrame *f, uint8_t out[FSR4FI_DILATE_BYTES]) {
    memset(out, 0, FSR4FI_DILATE_BYTES);
    fsr4fi_u32(out, 8, f->render_w), fsr4fi_u32(out, 12, f->render_h);
    fsr4fi_u32(out, 16, f->out_w), fsr4fi_u32(out, 20, f->out_h);
    fsr4fi_u32(out, 24, fsr4fi_third(f->out_w)), fsr4fi_u32(out, 28, fsr4fi_third(f->out_h));
    fsr4fi_f32(out, 32, 1.0f), fsr4fi_f32(out, 36, 1.0f);   // motionVectorScale: the vectors are in render pixels
    fsr4fi_f32(out, 48, 1.0f), fsr4fi_f32(out, 52, 1.0f);   // generationRectMaxUV
    fsr4fi_f32(out, 72, 1.0f), fsr4fi_f32(out, 76, 1.0f);   // colorRectMaxUV
}

// CsAMDSplatting64Constants, one per use of the splatting pass in a frame (which: 0, 1, 2, in the order the frame runs
// them): dstSize, renderSize, projAmount, flowIsUv, generationRectMinUV, generationRectMaxUV, depthInverted, padding.
static inline void fsr4fi_splat_block(const Fsr4fiFrame *f, int which, uint8_t out[FSR4FI_SPLAT_BYTES]) {
    static const float amount[3] = {1.0f, 0.5f, 0.5f};
    static const uint32_t flow_is_uv[3] = {0, 1, 0};
    memset(out, 0, FSR4FI_SPLAT_BYTES);
    fsr4fi_u32(out, 0, fsr4fi_third(f->out_w)), fsr4fi_u32(out, 4, fsr4fi_third(f->out_h));
    fsr4fi_u32(out, 8, f->render_w), fsr4fi_u32(out, 12, f->render_h);
    fsr4fi_f32(out, 16, amount[which]);
    fsr4fi_u32(out, 20, flow_is_uv[which]);
    fsr4fi_f32(out, 32, 1.0f), fsr4fi_f32(out, 36, 1.0f);   // generationRectMaxUV
}

// Inverse of a row-major 4x4 matrix in double precision (Gauss-Jordan with partial pivoting); 0 when singular.
static inline int fsr4fi_inv4(const double m[16], double o[16]) {
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) a[r][c] = m[r * 4 + c], a[r][4 + c] = r == c;
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++)
            if ((a[r][c] < 0 ? -a[r][c] : a[r][c]) > (a[p][c] < 0 ? -a[p][c] : a[p][c])) p = r;
        double piv = a[p][c];
        if (!(piv > 1e-300 || piv < -1e-300)) return 0;   // also a NaN
        for (int k = 0; k < 8; k++) {   // the pivot row comes up to row c, scaled to a leading 1
            double t = a[p][k];
            a[p][k] = a[c][k], a[c][k] = t / piv;
        }
        for (int r = 0; r < 4; r++) {
            double f = a[r][c];
            if (r == c || f == 0) continue;
            for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k];
        }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) o[r * 4 + c] = a[r][4 + c];
    return 1;
}

// ComputeForwardMVData: prevPstoPs, prevPsToPrev2Ps, displaySize, padding. The pass takes a pixel of the frame before
// as the row vector q = (x, y up, the depth image's value, 1) and multiplies it by each matrix from the right:
// q x prevPstoPs is where that point is in this frame, q x prevPsToPrev2Ps where it was in the frame before the last.
//
// DKB has the same motion the other way round and in its own clip space: to_prev (VkTemporalIn.to_prev, vk_dlss.c
// vk_temporal_inputs) takes a column vector c = (x, y up, 2 * depth - 1, 1) of a frame to the frame before it. With
// S the change from q to c (z doubled, minus 1), as column vectors:
//   this frame from the last one:      q_now   = S^-1 x inverse(to_prev of this frame) x S x q_last
//   the frame before from the last:    q_older = S^-1 x to_prev of the last frame x S x q_last
// and the block holds the transposes, since the pass multiplies rows.
// to_prev_now, to_prev_last: row-major; NULL for one that does not exist (no frame before, or a camera cut), which
// gives identity: no camera motion. 0 when to_prev_now cannot be inverted; the block is then not written.
static inline int fsr4fi_fwdmv_block(const double *to_prev_now, const double *to_prev_last, uint32_t out_w,
                                     uint32_t out_h, uint8_t out[FSR4FI_FWDMV_BYTES]) {
    static const double ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    double inv[16];
    const double *src[2] = {ident, to_prev_last ? to_prev_last : ident};
    if (to_prev_now) {
        if (!fsr4fi_inv4(to_prev_now, inv)) return 0;
        src[0] = inv;
    }
    memset(out, 0, FSR4FI_FWDMV_BYTES);
    for (int k = 0; k < 2; k++) {
        const double *m = src[k];
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++) {
                // S^-1 x m x S: column 2 of m x S is twice column 2 of m, column 3 is column 3 minus column 2; then
                // row 2 of S^-1 x (that) is half of (row 2 plus row 3).
                double v[2];
                for (int i = 0; i < 2; i++) {
                    int row = i ? 3 : r;
                    v[i] = c == 2 ? 2.0 * m[row * 4 + 2] : c == 3 ? m[row * 4 + 3] - m[row * 4 + 2] : m[row * 4 + c];
                }
                double e = r == 2 ? 0.5 * (v[0] + v[1]) : v[0];
                fsr4fi_f32(out, (size_t)k * 64 + ((size_t)c * 4 + (size_t)r) * 4, (float)e);   // transposed
            }
    }
    fsr4fi_u32(out, 128, out_w), fsr4fi_u32(out, 132, out_h);
    return 1;
}

// ---- the camera steps over the frames the passes are given
//
// The second matrix of a frame's block is the step of the frame recorded just before it; Fsr4fiCam holds that step
// from one frame to the next. The rules, each a check in tests/fsr4fi_consts_test.c:
//   - a frame without a step of its own (the upscaler's history restarted on it) is given no camera motion;
//   - a step that cannot be inverted has no forward form: the block is then the one of no camera motion at all, the
//     caller records the frame as a restart (the return value says so), and the step is not kept;
//   - the step kept for the next frame is this frame's when the frame was recorded and had a usable one. A frame that
//     was not recorded keeps none: the frame before the next recorded one is then not a frame the passes saw;
//   - a kept step is used only by the frame right after the one it belongs to (follows). The passes are not handed
//     every frame (a frame without inputs never reaches them), and the step kept then is of an older frame.
// AMD's library is handed the application's cameras on every frame, also across a restart. Here the frame after a
// restart or a gap gets "no motion" as its second matrix where the library would have had a real one.
typedef struct { int have; double last[16]; } Fsr4fiCam;

// The block of a frame about to be offered to fsr4fi_step (fsr4fi_plan.h). follows: the frame recorded before is the
// one just before this (fsr4fi_follows). to_prev: the frame's step, NULL for none. 1, or 0 when the step could not be
// inverted.
static inline int fsr4fi_cam_block(const Fsr4fiCam *c, int follows, const double *to_prev, uint32_t out_w,
                                   uint32_t out_h, uint8_t out[FSR4FI_FWDMV_BYTES]) {
    if (fsr4fi_fwdmv_block(to_prev, c->have && follows ? c->last : NULL, out_w, out_h, out)) return 1;
    fsr4fi_fwdmv_block(NULL, NULL, out_w, out_h, out);
    return 0;
}

// After that frame. recorded: the passes ran on it; to_prev and usable: what fsr4fi_cam_block was given and returned.
static inline void fsr4fi_cam_next(Fsr4fiCam *c, int recorded, const double *to_prev, int usable) {
    c->have = recorded && to_prev && usable;
    if (c->have) memcpy(c->last, to_prev, sizeof c->last);
}

#endif
