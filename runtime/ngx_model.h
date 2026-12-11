// SPDX-License-Identifier: GPL-3.0-or-later
// Where NVIDIA NGX finds a feature's model on Linux: in the executable's folder, under a name that begins with
// libnvidia-ngx-<feature>.so (NVIDIA ships libnvidia-ngx-dlss.so.310.9.16 for DLSS Super Resolution). Shared by
// vk_dlss.c init, which names the path in its log line when the model is missing, and the performance presets (cfg.c
// cfg_preset_resolve), which offer DLSS only where its model is. Windows names the model without a version
// (nvngx_dlss.dll); its callers look for that name themselves.
#pragma once
#ifndef _WIN32
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "platform/platform.h"

// The model of feature stem ("dlss") next to the executable: 1 with its path in out; 0 when there is none, with the
// pattern looked for in out ("" when the executable's folder is unknown).
// The rule is the one NGX showed, so that "found" here means NGX makes the feature too. NGX (driver 595.112.07, its log
// with DKB_DLSS_LOG=2) loads "the most recent 'libnvidia-ngx-dlss.so' snippet" from the folder and reads the version
// from inside the file. With one copy of the 310.9.16 model beside dkb, alone, under each of these names:
//   libnvidia-ngx-dlss.so.310.9.16, .so.310.9.16.aside, .so.x310, .so., .so, .sox: listed, version 310.9.16, made;
//   libnvidia-ngx-dldenoiser.so.1: listed (NGX lists more than the feature's own names) but DLSS not made;
//   libnvidia-ngx-x, nvngx-dlss.so.310.9.16: not listed, not made.
// So a renamed copy (.bak) counts, and the first such file in readdir order is as good as any other. A stem that is
// the start of another ("dlss" and "dlssg") cannot mix up: ".so" follows the stem in the prefix.
static inline int ngx_model_path(const char *stem, char *out, size_t cap) {
    if (!cap) return 0;
    *out = 0;
    char dir[PLAT_PATH_MAX];
    if (!plat_exe_path(dir, sizeof dir)) return 0;
    char *sep = plat_last_sep(dir);
    if (!sep) return 0;
    *sep = 0;
    char prefix[64];
    int k = snprintf(prefix, sizeof prefix, "libnvidia-ngx-%s.so", stem);
    if (k <= 0 || (size_t)k >= sizeof prefix) return 0;
    int found = 0;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && !found && (e = readdir(d));) {
        if (strncmp(e->d_name, prefix, (size_t)k)) continue;
        int n = snprintf(out, cap, "%s/%s", dir, e->d_name);
        // plat_file_exists is false for a folder, so a folder named like the model does not count (and neither does a
        // dangling link). A name that does not fit in out is skipped, not cut.
        found = n > 0 && (size_t)n < cap && plat_file_exists(out);
    }
    if (d) closedir(d);
    if (!found) snprintf(out, cap, "%s/%s*", dir, prefix);
    return found;
}

// NGX's data path is a wchar_t string. On Linux (glibc) wchar_t is 32 bits and holds a Unicode code point, so the
// UTF-8 of a folder name converts to it one code point per element. mbstowcs would follow the C locale, in which a
// name outside ASCII fails, so the decoding is done here.
_Static_assert(sizeof(wchar_t) == 4, "NGX's data path is wchar_t, UTF-32 with glibc; ngx_utf8_wide writes code points");

// Decodes the UTF-8 string s into out (cap elements) and returns 1; 0 when s is not valid UTF-8 or when the result and
// its terminating 0 do not fit. Strict, as RFC 3629 and Python's bytes.decode("utf-8"): lead bytes C2-DF, E0-EF and
// F0-F4 only; the second byte after E0 is A0-BF (no overlong form), after ED 80-9F (no surrogate), after F0 90-BF and
// after F4 80-8F (nothing above U+10FFFF); a stray continuation byte or a cut-off sequence fails. Assumption: a folder
// name that is not valid UTF-8 should fail DLSS init with a clear line, not reach NGX garbled.
static inline int ngx_utf8_wide(const char *s, wchar_t *out, size_t cap) {
    if (!cap) return 0;
    size_t k = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p;) {
        unsigned lead = *p++;
        uint32_t ch = lead;
        int more = 0;
        unsigned lo = 0x80, hi = 0xBF;   // the range of the next continuation byte
        if (lead >= 0xC2 && lead <= 0xDF) { more = 1; ch &= 0x1Fu; }
        else if (lead >= 0xE0 && lead <= 0xEF) {
            more = 2; ch &= 0x0Fu;
            if (lead == 0xE0) lo = 0xA0;
            else if (lead == 0xED) hi = 0x9F;
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            more = 3; ch &= 0x07u;
            if (lead == 0xF0) lo = 0x90;
            else if (lead == 0xF4) hi = 0x8F;
        } else if (lead >= 0x80) return 0;   // a continuation byte alone, C0, C1, F5-FF
        for (; more; more--, p++) {
            if (*p < lo || *p > hi) return 0;   // also the end of the string, which is 0
            ch = ch << 6 | (*p & 0x3Fu);
            lo = 0x80; hi = 0xBF;
        }
        if (k + 1 >= cap) return 0;
        out[k++] = (wchar_t)ch;
    }
    out[k] = 0;
    return 1;
}
#endif
