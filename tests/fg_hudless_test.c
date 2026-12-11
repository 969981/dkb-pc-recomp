// The CPU side of the frame without the game's HUD (runtime/fg_hudless.h): the HDR final pass's matrix and the rule
// for which frames get the picture. No Vulkan, no game files.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "fg_hudless.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// RGB to XYZ for a set of primaries and the D65 white, from the chromaticities (the textbook construction).
static void to_xyz(const double xy[3][2], double m[3][3]) {
    const double wx = 0.3127, wy = 0.3290;
    double p[3][3];
    for (int c = 0; c < 3; c++)
        p[0][c] = xy[c][0] / xy[c][1], p[1][c] = 1.0, p[2][c] = (1 - xy[c][0] - xy[c][1]) / xy[c][1];
    const double w[3] = {wx / wy, 1.0, (1 - wx - wy) / wy};
    const double det = p[0][0] * (p[1][1] * p[2][2] - p[1][2] * p[2][1]) -
                       p[0][1] * (p[1][0] * p[2][2] - p[1][2] * p[2][0]) +
                       p[0][2] * (p[1][0] * p[2][1] - p[1][1] * p[2][0]);
    double s[3];
    for (int c = 0; c < 3; c++) {   // Cramer's rule for p x s = w
        double q[3][3];
        for (int r = 0; r < 3; r++)
            for (int k = 0; k < 3; k++) q[r][k] = k == c ? w[r] : p[r][k];
        s[c] = (q[0][0] * (q[1][1] * q[2][2] - q[1][2] * q[2][1]) - q[0][1] * (q[1][0] * q[2][2] - q[1][2] * q[2][0]) +
                q[0][2] * (q[1][0] * q[2][1] - q[1][1] * q[2][0])) / det;
    }
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) m[r][c] = p[r][c] * s[c];
}

static void inv3(const double a[3][3], double o[3][3]) {
    const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
                       a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                       a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) {
            const int r1 = (c + 1) % 3, r2 = (c + 2) % 3, c1 = (r + 1) % 3, c2 = (r + 2) % 3;
            o[r][c] = (a[r1][c1] * a[r2][c2] - a[r1][c2] * a[r2][c1]) / det;
        }
}

// The plain rule for fg_hudless_wanted, in whole numbers: no crop, and the shapes within one part in a hundred.
static int wanted_ref(int have, int cx, int cy, int cw, int ch, int w, int h, uint32_t pw, uint32_t ph) {
    if (!have || pw == 0 || ph == 0 || cw <= 0 || ch <= 0) return 0;
    if (cx || cy || cw != w || ch != h) return 0;
    long long a = (long long)pw * ch, b = (long long)ph * cw, d = a > b ? a - b : b - a;
    return d * 100 <= a;
}

int main(void) {
    // ---- the matrix: Display P3 to Rec. 2020, times white / 10000
    static const double p3[3][2] = {{0.680, 0.320}, {0.265, 0.690}, {0.150, 0.060}};
    static const double bt2020[3][2] = {{0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}};
    double a[3][3], b[3][3], bi[3][3], ref[3][3];
    to_xyz(p3, a), to_xyz(bt2020, b), inv3(b, bi);
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) ref[r][c] = bi[r][0] * a[0][c] + bi[r][1] * a[1][c] + bi[r][2] * a[2][c];
    srand(11);
    for (int n = 0; n < 2000; n++) {
        const float white = n == 0 ? 200.0f : n == 1 ? 203.0f : 40.0f + (float)(rand() % 96000) / 100.0f;
        float rows[3][4] = {{9, 9, 9, 9}, {9, 9, 9, 9}, {9, 9, 9, 9}};
        fg_hudless_pq_rows(white, rows);
        int ok = 1;
        for (int r = 0; r < 3; r++) {
            double sum = 0;
            for (int c = 0; c < 3; c++) {
                const double want = ref[r][c] * (double)white / 10000.0;
                if (fabs((double)rows[r][c] - want) > 2e-6 * (double)white / 10000.0 + 1e-9) ok = 0;
                sum += rows[r][c];
            }
            if (fabs(sum - (double)white / 10000.0) > 2e-6 * (double)white / 10000.0) ok = 0;   // white stays white
            if (rows[r][3] != 0.0f) ok = 0;                                                         // the padding
        }
        CHECK(ok);
        if (!ok) break;
    }
    {   // the picture's red is P3's red: less saturated in Rec. 2020 than Rec. 709's red would be taken to
        float rows[3][4];
        fg_hudless_pq_rows(10000.0f, rows);
        CHECK(fabs(rows[0][0] - 0.7538) < 1e-3 && fabs(rows[1][0] - 0.0457) < 1e-3 && fabs(rows[2][0] + 0.0012) < 1e-3);
        CHECK(fabs(rows[0][1] - 0.1986) < 1e-3 && fabs(rows[1][1] - 0.9418) < 1e-3 && fabs(rows[2][2] - 0.9836) < 1e-3);
        CHECK(rows[0][1] != rows[1][0]);   // not transposed
    }
    // ---- the tolerance: above one code of rounding, below three, in each encoding's own codes
    CHECK(fg_hudless_tol(1) > 1.0f / 1023.0f && fg_hudless_tol(1) < 3.0f / 1023.0f);
    CHECK(fg_hudless_tol(0) > 1.0f / 255.0f && fg_hudless_tol(0) <= 3.0f / 255.0f);
    // ---- which frames get the picture: the case table
    CHECK(fg_hudless_wanted(1, 0, 0, 2560, 1440, 2560, 1440, 2560, 1440));    // the usual frame
    CHECK(fg_hudless_wanted(1, 0, 0, 2560, 1440, 2560, 1440, 1707, 960));     // a smaller picture of the same shape
    CHECK(!fg_hudless_wanted(0, 0, 0, 2560, 1440, 2560, 1440, 2560, 1440));   // no picture copied
    CHECK(!fg_hudless_wanted(1, 0, 180, 2560, 1080, 2560, 1440, 2560, 1080)); // a cropped frame
    CHECK(!fg_hudless_wanted(1, 1, 0, 2559, 1440, 2560, 1440, 2560, 1440));
    CHECK(!fg_hudless_wanted(1, 0, 0, 2560, 1440, 2560, 1440, 1920, 1440));   // another shape
    CHECK(!fg_hudless_wanted(1, 0, 0, 2560, 1440, 2560, 1440, 0, 1440));      // an empty picture
    CHECK(!fg_hudless_wanted(1, 0, 0, 2560, 1440, 2560, 1440, 2560, 0));
    CHECK(!fg_hudless_wanted(1, 0, 0, 0, 0, 0, 0, 2560, 1440));               // an empty frame
    CHECK(fg_hudless_wanted(1, 0, 0, 2560, 1440, 2560, 1440, 2560, 1453));    // 0.9 % off: still the picture's shape
    CHECK(!fg_hudless_wanted(1, 0, 0, 2560, 1440, 2560, 1440, 2560, 1456));   // 1.1 % off
    // ---- and random frames against the plain rule, crowded around the 1 % limit
    for (int n = 0; n < 200000; n++) {
        const int w = 1 + rand() % 4000, h = 1 + rand() % 4000;
        const int crop = rand() % 4 == 0;
        const int cx = crop ? rand() % 3 : 0, cy = crop ? rand() % 3 : 0;
        const int cw = crop ? w - rand() % 3 : w, ch = crop ? h - rand() % 3 : h;
        const uint32_t pw = (uint32_t)(rand() % 4001);
        long long near = pw ? (long long)pw * ch / (cw > 0 ? cw : 1) : 0;
        near += near * (rand() % 41 - 20) / 1000;   // up to 2 % either way
        const uint32_t ph = rand() % 5 == 0 ? (uint32_t)(rand() % 4001) : (uint32_t)(near < 0 ? 0 : near);
        const int have = rand() % 8 != 0;
        const int got = fg_hudless_wanted(have, cx, cy, cw, ch, w, h, pw, ph);
        const int want = wanted_ref(have, cx, cy, cw, ch, w, h, pw, ph);
        // the two may differ only where the floating-point limit and the whole-number one round apart: exactly on it
        const long long aa = (long long)pw * ch, bb = (long long)ph * cw, dd = aa > bb ? aa - bb : bb - aa;
        if (got != want && dd * 100 != aa) { CHECK(!"the rule differs from the plain one"); break; }
    }
    checks++;
    printf("fg hudless: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
