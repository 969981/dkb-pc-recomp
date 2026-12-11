// The frame without the game's HUD (shaders/fg_hudless.comp, vk_framegen.c record): the parts decided on the CPU.
// Tested by tests/fg_hudless_test.c.
#ifndef FG_HUDLESS_H
#define FG_HUDLESS_H

#include <math.h>
#include <stdint.h>

// The matrix of Bananza's final pass in its HDR mode, as three rows of four floats for the shader's push constants
// (the fourth of each is padding, 0). The pass multiplies the picture by a matrix from its uniform block, divides by
// 10000 and PQ-encodes (docs/hdr-native-plan.md). Measured on a frame of 3.2.0 (2026-12-09, a fit of the window
// texture against the picture copied before the HUD), that matrix is Display P3 to Rec. 2020 times the paper white:
// the game takes its picture's primaries for P3's. With Rec. 709 to Rec. 2020 in its place no pixel of the scene came
// within 2 codes of the shown frame; with this one 98.4 % did. white: the paper white in nits the game was told
// (vk_hdr_game_nits). The rows take the picture's linear colour, whose 1.0 is paper white, to Rec. 2020 light as a
// fraction of 10000 nits.
static inline void fg_hudless_pq_rows(float white, float rows[3][4]) {
    static const double to2020[3][3] = {{0.7538330, 0.1985974, 0.0475696},   // Display P3 (D65) to Rec. 2020
                                        {0.0457438, 0.9417772, 0.0124789},
                                        {-0.0012103, 0.0176017, 0.9836086}};
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) rows[r][c] = (float)(to2020[r][c] * (double)white / 10000.0);
        rows[r][3] = 0.0f;
    }
}

// How far the shader's own encoding of the picture may be from the frame as shown for a pixel to count as scene, as
// a fraction of the code range. SDR: 3 codes of 255 (the last draw's rounding against the shader's). The game's own
// HDR picture: 2.5 codes of 1023; on a gameplay frame of 3.2.0 all but 45 of 1.38 million scene pixels were within 1
// code, and the HUD's pixels are further off than that.
static inline float fg_hudless_tol(int pq) { return pq ? 2.5f / 1023.0f : 3.0f / 255.0f; }

// Whether the frame without its HUD is made for a frame. The game's last draw scales the picture copied before the
// HUD (picture_w x picture_h) over the whole window texture (w x h), so the copy stands for the frame only when the
// frame is not cropped (the crop cx, cy, cw, ch is all of it) and has the picture's shape, within 1 %: a letterboxed
// or cropped frame holds the picture somewhere else, and the shader would compare the wrong pixels.
static inline int fg_hudless_wanted(int have_picture, int cx, int cy, int cw, int ch, int w, int h,
                                    uint32_t picture_w, uint32_t picture_h) {
    if (!have_picture || !picture_w || !picture_h || cw <= 0 || ch <= 0) return 0;
    if (cx != 0 || cy != 0 || cw != w || ch != h) return 0;
    return fabs((double)picture_w * ch - (double)picture_h * cw) <= 0.01 * (double)picture_w * ch;
}

#endif
