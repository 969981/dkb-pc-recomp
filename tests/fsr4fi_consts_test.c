// The constant blocks of frame_gen_by = fsr4 (runtime/fsr4fi_consts.h) on the CPU: no Vulkan, no game files.
//
// The three plain blocks are compared with the values AMD's library wrote in recorded runs for the same sizes
// (numbers, written out below). The forward-motion matrices are checked by what they must do: a world point seen by
// three cameras in a row, projected the way DKB's motion pass does (shaders/dlss_mv.comp: column vectors, y up, clip
// z = 2 * depth - 1), must be carried by the block's matrices, used the way AMD's pass uses them (row vector with the
// depth as z), from the middle frame to the newest one and to the oldest one.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "fsr4fi_consts.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

typedef long double ld;

static double rnd(double lo, double hi) { return lo + (hi - lo) * (rand() / (RAND_MAX + 1.0)); }

static void mul4(const ld a[16], const ld b[16], ld o[16]) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            ld v = 0;
            for (int i = 0; i < 4; i++) v += a[r * 4 + i] * b[i * 4 + c];
            o[r * 4 + c] = v;
        }
}

// The slow reference inverse: cofactors, in long double.
static ld det3(const ld m[16], int r, int c) {
    ld s[9];
    int n = 0;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            if (i != r && j != c) s[n++] = m[i * 4 + j];
    return s[0] * (s[4] * s[8] - s[5] * s[7]) - s[1] * (s[3] * s[8] - s[5] * s[6]) + s[2] * (s[3] * s[7] - s[4] * s[6]);
}
static int inv_ref(const ld m[16], ld o[16]) {
    ld det = 0;
    for (int c = 0; c < 4; c++) det += ((c & 1) ? -1 : 1) * m[c] * det3(m, 0, c);
    if (det == 0) return 0;
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) o[c * 4 + r] = (((r + c) & 1) ? -1 : 1) * det3(m, r, c) / det;
    return 1;
}

// A camera as the game has it: view-projection for column vectors, OpenGL-style clip z, near 1, far 5000.
static void camera(double yaw, double pitch, const double pos[3], double fov, double aspect, ld vp[16]) {
    ld cy = cosl(yaw), sy = sinl(yaw), cp = cosl(pitch), sp = sinl(pitch);
    ld right[3] = {cy, 0, -sy}, up[3] = {sy * sp, cp, cy * sp}, back[3] = {sy * cp, -sp, cy * cp};
    ld view[16] = {0}, proj[16] = {0};
    for (int i = 0; i < 3; i++) {
        view[0 * 4 + i] = right[i], view[1 * 4 + i] = up[i], view[2 * 4 + i] = back[i];
        view[0 * 4 + 3] -= right[i] * pos[i], view[1 * 4 + 3] -= up[i] * pos[i], view[2 * 4 + 3] -= back[i] * pos[i];
    }
    view[15] = 1;
    ld t = 1 / tanl(fov / 2), n = 1, f = 5000;
    proj[0] = t / aspect, proj[5] = t, proj[10] = -(f + n) / (f - n), proj[11] = -2 * f * n / (f - n), proj[14] = -1;
    mul4(proj, view, vp);
}

// A world point as AMD's pass sees it in a frame: (x, y up, depth, 1); 0 when it is not in front of the camera.
static int seen(const ld vp[16], const double p[3], ld q[4]) {
    ld c[4];
    for (int r = 0; r < 4; r++) c[r] = vp[r * 4] * p[0] + vp[r * 4 + 1] * p[1] + vp[r * 4 + 2] * p[2] + vp[r * 4 + 3];
    if (c[3] < 1.5) return 0;
    q[0] = c[0] / c[3], q[1] = c[1] / c[3], q[2] = (c[2] / c[3]) * 0.5 + 0.5, q[3] = 1;
    return 1;
}

// q x M for a matrix of the block (row-major floats), then the division by w, as the pass does.
static void through(const uint8_t *block, const ld q[4], ld o[3]) {
    float m[16];
    memcpy(m, block, sizeof m);
    ld v[4];
    for (int c = 0; c < 4; c++) v[c] = q[0] * m[c] + q[1] * m[4 + c] + q[2] * m[8 + c] + q[3] * m[12 + c];
    for (int i = 0; i < 3; i++) o[i] = v[i] / v[3];
}

static void to_prev(const ld vp_prev[16], const ld vp_now[16], double out[16]) {   // as vk_temporal_inputs builds it
    ld inv[16], m[16];
    CHECK(inv_ref(vp_now, inv));
    mul4(vp_prev, inv, m);
    for (int i = 0; i < 16; i++) out[i] = (double)m[i];
}

static uint32_t u32_at(const uint8_t *b, size_t at) { uint32_t v; memcpy(&v, b + at, 4); return v; }
static float f32_at(const uint8_t *b, size_t at) { float v; memcpy(&v, b + at, 4); return v; }

int main(void) {
    // ---- the plain blocks, against the library's values for 1706x960 rendered, 2560x1440 shown
    Fsr4fiFrame f = {.render_w = 1706, .render_h = 960, .out_w = 2560, .out_h = 1440, .count = 1};
    uint8_t b[FSR4FI_FWDMV_BYTES];
    {
        const uint32_t ints[6] = {1706, 960, 2560, 1440, 0, 0};
        const float tail[11] = {0, 1, 0, 0, 1, 1, 0, 0, 1, 0.42f, 0};
        uint8_t want[80] = {0};
        memcpy(want, ints, 24), memcpy(want + 32, tail, 44);
        fsr4fi_frame_block(&f, b);
        CHECK(!memcmp(b, want, 80));
        f.reset = 1, f.has_hudless = 1, f.count = 7;          // count 7 is the first colour again
        fsr4fi_frame_block(&f, b);
        CHECK(u32_at(b, 16) == 1 && u32_at(b, 24) == 1 && u32_at(b, 20) == 0 && u32_at(b, 28) == 0);
        CHECK(f32_at(b, 64) == 0 && f32_at(b, 68) == 1 && f32_at(b, 72) == 1 && u32_at(b, 76) == 0);
        f.reset = 5, f.has_hudless = -1;                      // any non-zero value is 1 in the block
        fsr4fi_frame_block(&f, b);
        CHECK(u32_at(b, 16) == 1 && u32_at(b, 24) == 1);
        f.reset = 0, f.has_hudless = 0;
        {   // a PQ picture: the two words AMD's library changed for one with a 900-nit peak, and nothing else
            uint8_t sdr[80], pq[80];
            f.count = 1, f.pq_peak_nits = 0.0f, fsr4fi_frame_block(&f, sdr);
            f.pq_peak_nits = 900.0f, fsr4fi_frame_block(&f, pq);
            CHECK(u32_at(pq, 20) == 1 && f32_at(pq, 32) == 0.0f && f32_at(pq, 36) == 900.0f);
            CHECK(u32_at(sdr, 20) == 0 && f32_at(sdr, 36) == 1.0f);
            for (size_t at = 0; at < 80; at += 4)
                if (at != 20 && at != 36) CHECK(u32_at(pq, at) == u32_at(sdr, at));
            f.pq_peak_nits = -5.0f, fsr4fi_frame_block(&f, pq);   // not above 0: an SDR picture
            CHECK(!memcmp(pq, sdr, 80));
            f.pq_peak_nits = 0.0f;
        }
        for (uint32_t n = 0; n < 14; n++) {                   // seven colours in turn
            uint8_t c[80];
            f.count = n, fsr4fi_frame_block(&f, b);
            f.count = n + 7, fsr4fi_frame_block(&f, c);
            CHECK(!memcmp(b, c, 80));
            f.count = n + 1, fsr4fi_frame_block(&f, c);
            CHECK(memcmp(b + 64, c + 64, 12) && !memcmp(b, c, 64));
        }
    }
    {
        const float fl[2] = {0, 0};
        const uint32_t ints[6] = {1706, 960, 2560, 1440, 853, 480};
        const float tail[6] = {1, 1, 0, 0, 1, 1};
        const float rect[4] = {0, 0, 1, 1};
        uint8_t want[80] = {0};
        memcpy(want, fl, 8), memcpy(want + 8, ints, 24), memcpy(want + 32, tail, 24), memcpy(want + 64, rect, 16);
        fsr4fi_dilate_block(&f, b);
        CHECK(!memcmp(b, want, 80));
    }
    for (int which = 0; which < 3; which++) {
        const uint32_t ints[4] = {853, 480, 1706, 960};
        const float amount[3] = {1, 0.5f, 0.5f};
        const uint32_t uv[3] = {0, 1, 0};
        const float rect[4] = {0, 0, 1, 1};
        uint8_t want[64] = {0};
        memcpy(want, ints, 16), memcpy(want + 16, &amount[which], 4), memcpy(want + 20, &uv[which], 4);
        memcpy(want + 24, rect, 16);
        fsr4fi_splat_block(&f, which, b);
        CHECK(!memcmp(b, want, 64));
    }
    // the working grid is a third of the output, rounded down
    CHECK(fsr4fi_third(2560) == 853 && fsr4fi_third(1440) == 480 && fsr4fi_third(1920) == 640 && fsr4fi_third(2) == 0);

    // ---- the forward-motion block
    // no camera history at all: both matrices identity, the size behind them
    CHECK(fsr4fi_fwdmv_block(NULL, NULL, 2560, 1440, b));
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < 16; i++) CHECK(f32_at(b, (size_t)k * 64 + (size_t)i * 4) == (i % 5 == 0 ? 1.0f : 0.0f));
    CHECK(u32_at(b, 128) == 2560 && u32_at(b, 132) == 1440 && u32_at(b, 136) == 0 && u32_at(b, 140) == 0);
    // a camera that did not move: identity too
    {
        const double pos[3] = {30, 4, -12};
        ld vp[16];
        double t[16];
        camera(0.4, -0.1, pos, 0.9, 16.0 / 9.0, vp);
        to_prev(vp, vp, t);
        CHECK(fsr4fi_fwdmv_block(t, t, 64, 32, b));
        for (int k = 0; k < 2; k++)
            for (int i = 0; i < 16; i++)
                CHECK(fabsf(f32_at(b, (size_t)k * 64 + (size_t)i * 4) - (i % 5 == 0 ? 1.0f : 0.0f)) < 1e-5f);
    }
    // a matrix that cannot be inverted: refused, and the block is left alone
    {
        double sing[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0}, nan16[16];
        for (int i = 0; i < 16; i++) nan16[i] = NAN;
        memset(b, 0xAB, sizeof b);
        CHECK(!fsr4fi_fwdmv_block(sing, NULL, 8, 8, b) && !fsr4fi_fwdmv_block(nan16, NULL, 8, 8, b));
        for (size_t i = 0; i < sizeof b; i++) CHECK(b[i] == 0xAB);
    }
    // ---- the camera step kept from one frame to the next (Fsr4fiCam), against a reference that looks back
    {
        // steps of a turning camera, one per frame; for each frame at random: has it a step, can it be inverted, was
        // the frame recorded. The reference finds the second matrix by looking at the frame before alone.
        double sing[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0};
        const double pos[3] = {5, 2, -40};
        srand(9);
        for (int run = 0; run < 300; run++) {
            Fsr4fiCam cam = {0};
            double steps[40][16];
            int has[40], good[40], rec[40], offered[40];
            for (int k = 0; k < 40; k++) {
                ld v0[16], v1[16];
                camera(0.01 * k, 0.0, pos, 0.9, 16.0 / 9.0, v0);
                camera(0.01 * k + rnd(0.004, 0.02), 0.0, pos, 0.9, 16.0 / 9.0, v1);
                to_prev(v0, v1, steps[k]);
                has[k] = rand() % 6 != 0, good[k] = rand() % 9 != 0, rec[k] = rand() % 7 != 0;
                // a frame the passes are not handed at all (it had no inputs): neither function is called for it
                offered[k] = rand() % 8 != 0;
                if (!offered[k]) continue;
                const double *given = !has[k] ? NULL : good[k] ? steps[k] : sing;
                uint8_t got[FSR4FI_FWDMV_BYTES], want[FSR4FI_FWDMV_BYTES];
                const int follows = k && offered[k - 1] && rec[k - 1];   // what fsr4fi_follows says in vk_fsr4fi.c
                const int usable = fsr4fi_cam_block(&cam, follows, given, 640, 360, got);
                // the frame before gives the second matrix only if it was handed over, recorded, and had a step that
                // inverts
                const double *second = follows && has[k - 1] && good[k - 1] ? steps[k - 1] : NULL;
                CHECK(usable == (!has[k] || good[k]));
                if (usable) CHECK(fsr4fi_fwdmv_block(given, second, 640, 360, want) && !memcmp(got, want, sizeof got));
                else CHECK(fsr4fi_fwdmv_block(NULL, NULL, 640, 360, want) && !memcmp(got, want, sizeof got));
                fsr4fi_cam_next(&cam, rec[k], given, usable);
                CHECK(cam.have == (rec[k] && has[k] && good[k]));
            }
        }
    }
    // the inverse against the slow one, over random well-conditioned matrices
    srand(4);
    for (int n = 0; n < 10000; n++) {
        double m[16], o[16];
        ld ml[16], ol[16];
        for (int i = 0; i < 16; i++) m[i] = rnd(-2, 2) + (i % 5 == 0 ? 6 : 0), ml[i] = m[i];
        int ok = fsr4fi_inv4(m, o) && inv_ref(ml, ol);
        double worst = 0;
        for (int i = 0; ok && i < 16; i++) worst = fmax(worst, fabs(o[i] - (double)ol[i]));
        if (!ok || worst > 1e-12) { CHECK(!"inverse differs from the reference"); break; }
    }
    // three cameras in a row, random points: the matrices carry the middle frame's view of a point to the newest
    // frame's (prevPstoPs) and to the oldest frame's (prevPsToPrev2Ps). Also with the oldest frame missing.
    int tested = 0;
    double worst_xy = 0, worst_z = 0;
    for (int n = 0; n < 2000; n++) {
        double pos[3][3], yaw = rnd(-3, 3), pitch = rnd(-0.6, 0.6), fov = rnd(0.5, 1.4);
        double aspect = n % 2 ? 16.0 / 9.0 : rnd(1.0, 2.4);
        ld vp[3][16];
        for (int k = 0; k < 3; k++) {   // 0 the oldest, 2 the newest; a walk plus a turn between frames
            for (int i = 0; i < 3; i++) pos[k][i] = k ? pos[k - 1][i] + rnd(-0.6, 0.6) : rnd(-300, 300);
            camera(yaw + k * rnd(-0.03, 0.03), pitch + k * rnd(-0.02, 0.02), pos[k], fov, aspect, vp[k]);
        }
        double t_now[16], t_last[16];
        to_prev(vp[1], vp[2], t_now), to_prev(vp[0], vp[1], t_last);
        uint8_t with[FSR4FI_FWDMV_BYTES], without[FSR4FI_FWDMV_BYTES];
        CHECK(fsr4fi_fwdmv_block(t_now, t_last, 2560, 1440, with));
        CHECK(fsr4fi_fwdmv_block(t_now, NULL, 2560, 1440, without));
        CHECK(!memcmp(with, without, 64) && memcmp(with + 64, without + 64, 64));
        for (int j = 0; j < 20; j++) {
            double p[3];
            ld q[3][4], got[3];
            // a point 3 to 400 units in front of the middle camera, anywhere near its view
            ld cy = cosl(yaw), sy = sinl(yaw);
            double dist = rnd(3, 400), side = rnd(-0.5, 0.5) * dist, rise = rnd(-0.3, 0.3) * dist;
            p[0] = pos[1][0] - (double)sy * dist + (double)cy * side, p[1] = pos[1][1] + rise;
            p[2] = pos[1][2] - (double)cy * dist - (double)sy * side;
            if (!seen(vp[0], p, q[0]) || !seen(vp[1], p, q[1]) || !seen(vp[2], p, q[2])) continue;
            tested++;
            for (int k = 0; k < 2; k++) {
                const ld *want = q[k ? 0 : 2];
                through(with + k * 64, q[1], got);
                worst_xy = fmax(worst_xy, fmax(fabs((double)(got[0] - want[0])), fabs((double)(got[1] - want[1]))));
                worst_z = fmax(worst_z, fabs((double)(got[2] - want[2])));
            }
            through(without + 64, q[1], got);     // identity: the point stays where the middle frame saw it
            CHECK(fabsl(got[0] - q[1][0]) < 1e-6 && fabsl(got[1] - q[1][1]) < 1e-6 && fabsl(got[2] - q[1][2]) < 1e-6);
        }
    }
    // in clip units (2 across the picture): 1e-5 is an eightieth of a pixel at 2560; the matrices are 32-bit floats
    CHECK(tested > 20000);
    CHECK(worst_xy < 1e-5);
    CHECK(worst_z < 1e-5);
    printf("fsr4fi consts: %d checks, %d failures; %d points, worst position error %.2g, worst depth error %.2g\n",
           checks, fails, tested, worst_xy, worst_z);
    return fails != 0;
}
