"""Unit tests for runtime/vk_texture.c stage-scoped sampler LOD bias and live toggle invalidation.

Extracts SampSlot, SampKey, ParRef, vk_sampler_bias_sync, vk_sampler_gen, make_sampler, sampler_for_biased,
sampler_for, vk_sampler_for, vk_sampler_by_id_stage_locked, vk_sampler_by_id_locked, and
vk_sampler_point_by_id_locked verbatim from runtime/vk_texture.c and compiles with a mock Vulkan device
at -O0 and -O2 with -Wall -Wextra -Werror (no Vulkan loader or game data).
"""
import argparse
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]


def extract_function(text, signature):
    i = text.index(signature)
    depth, k = 0, text.index('{', i)
    while True:
        depth += text[k] == '{'
        depth -= text[k] == '}'
        if text[k] == '}' and not depth:
            return text[i:k + 1]
        k += 1


def extract_between(text, start, end):
    i = text.index(start)
    j = text.index(end, i)
    return text[i:j]


def build_source():
    tex_src = (ROOT / 'runtime' / 'vk_texture.c').read_text(encoding='utf-8')
    parts = [r'''#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "nvn_api.h"
#include "nvn_hmap.h"
#include "nvn_obj.h"
#include "sampler_book.h"

enum {
    VK_UPSCALE_STAGE_PRE = 0,
    VK_UPSCALE_STAGE_POST = 1,
    VK_UPSCALE_STAGE_UI = 2,
};

typedef struct {
    struct {
        struct {
            float maxSamplerLodBias;
            float maxSamplerAnisotropy;
            uint32_t maxSamplerAllocationCount;
        } limits;
    } props;
    VkDevice device;
} VkCtx;

static VkCtx g_ctx = {.props = {.limits = {.maxSamplerLodBias = 15.0f, .maxSamplerAnisotropy = 16.0f, .maxSamplerAllocationCount = 4000}},
                      .device = (VkDevice)(uintptr_t)0x1};
static VkCtx *vk_ctx(void) { return &g_ctx; }

const int rt_game_version = 0;
static unsigned g_cfg_ver = 0;
static int g_pre_tonemap = 0;
static int g_temporal = 1;
static const char *g_scene_res = "auto";
static const char *g_lod_bias = "off";
static const char *g_dlss_mode = "quality";

static unsigned cfg_version(void) { return g_cfg_ver; }
static int vk_pre_tonemap_active(void) { return g_pre_tonemap; }
static int vk_temporal_wanted(void) { return g_temporal; }
static const char *cfg_value(const char *k) {
    if (!strcmp(k, "DKB_SCENE_RES")) return g_scene_res;
    if (!strcmp(k, "DKB_LOD_BIAS")) return g_lod_bias;
    if (!strcmp(k, "DKB_DLSS_MODE")) return g_dlss_mode;
    return "";
}
float dkb_dlss_mode_ratio(const char *mode) {
    if (!strcmp(mode, "dlaa")) return 1.0f;
    if (!strcmp(mode, "quality")) return 1.5f;
    if (!strcmp(mode, "balanced")) return 1.724f;
    if (!strcmp(mode, "performance")) return 2.0f;
    if (!strcmp(mode, "ultra_performance")) return 3.0f;
    return 0.0f;
}

void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_fatal(const char *fmt, ...) { (void)fmt; abort(); }
static void log_limited(volatile int32_t *n, const char *fmt, ...) { (void)n; (void)fmt; }
static uint64_t vk_sync_fence_done(void) { return 0; }
static uint64_t vk_sync_issued(void) { return 0; }

typedef struct { int mirror_clamp_edge, border_no_format, minmax; } SamplerFeat;
static SamplerFeat sf = {1, 1, 1};
static void sampler_features(VkCtx *c) { (void)c; }
static VkCompareOp compare_op(uint32_t f) { (void)f; return VK_COMPARE_OP_LESS_OR_EQUAL; }

static int g_lock_depth;
static void lock(void) { g_lock_depth++; }
static void unlock(void) { g_lock_depth--; }

typedef struct { float lod_bias; uint8_t alive; } MockSampler;
static MockSampler g_mock_samplers[512];
static uint32_t g_next_sampler = 1;

static VkResult mock_vkCreateSampler(VkDevice dev, const VkSamplerCreateInfo *si, const void *alloc, VkSampler *out) {
    (void)dev; (void)alloc;
    if (g_next_sampler >= 512) return VK_ERROR_OUT_OF_HOST_MEMORY;
    uint32_t id = g_next_sampler++;
    g_mock_samplers[id].lod_bias = si->mipLodBias;
    g_mock_samplers[id].alive = 1;
    *out = (VkSampler)(uintptr_t)id;
    return VK_SUCCESS;
}
static void mock_vkDestroySampler(VkDevice dev, VkSampler s, const void *alloc) {
    (void)dev; (void)alloc;
    uintptr_t id = (uintptr_t)s;
    if (id < 512) g_mock_samplers[id].alive = 0;
}
#define vkCreateSampler mock_vkCreateSampler
#define vkDestroySampler mock_vkDestroySampler

typedef struct { uint64_t a; } TexSlot;
typedef struct { uint64_t storage, offset; } VkDescKey;
''']

    # SampSlot, DescSlot, SampKey, ParRef, samplers, book, samp_gen, bias_gen
    parts.append(extract_between(tex_src, 'typedef struct { samp_par p;', 'static PlatRMutex tex_lock;'))
    parts.append(extract_between(tex_src, '// SampKey -> its ParRef', 'static int nreleased;'))
    parts.append(extract_between(
        tex_src,
        '// Bumped whenever a sampler slot is registered or replaced',
        'static uint64_t n_checks;',
    ))
    parts.append(r'''
static DescSlot g_slots[16];
static DescSlot *descriptor_slot(const dpool_ref *pool, int id, uint32_t max_n, int create) {
    (void)pool; (void)max_n; (void)create;
    if (id < 0 || id >= 16 || !g_slots[id].kind) return NULL;
    return &g_slots[id];
}
''')
    parts.append(extract_function(tex_src, 'void vk_sampler_bias_sync('))
    parts.append(extract_function(tex_src, 'uint32_t vk_sampler_gen('))
    parts.append(extract_between(
        tex_src,
        '// The book\'s calls into Vulkan:',
        'static int sampler_stood_in;',
    ))
    parts.append('static int sampler_stood_in;\n')
    parts.append(extract_function(tex_src, 'static VkSampler sampler_admit('))
    parts.append(extract_function(tex_src, 'static VkSampler make_sampler('))
    parts.append(extract_function(tex_src, 'static VkSampler sampler_for_biased('))
    parts.append(extract_function(tex_src, 'static VkSampler sampler_for('))
    parts.append(extract_function(tex_src, 'VkSampler vk_sampler_for('))
    parts.append(extract_function(tex_src, 'VkSampler vk_sampler_by_id_stage_locked('))
    parts.append(extract_function(tex_src, 'VkSampler vk_sampler_by_id_locked('))
    parts.append(extract_function(tex_src, 'VkSampler vk_sampler_point_by_id_locked('))

    parts.append(r'''
static int g_fails;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (!(c)) { g_fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); }                \
    } while (0)

static float bias_of(VkSampler s) {
    uintptr_t id = (uintptr_t)s;
    if (!id || id >= 512 || !g_mock_samplers[id].alive) return 9999.0f;
    return g_mock_samplers[id].lod_bias;
}

static int near_f(float a, float b) { return fabsf(a - b) < 1e-4f; }

static void setup_slot(int id, float game_bias, uint8_t minf, uint8_t cmp_mode) {
    memset(&g_slots[id], 0, sizeof g_slots[id]);
    g_slots[id].kind = DESC_SAMPLER;
    g_slots[id].u.sampler.used = 1;
    g_slots[id].u.sampler.p = (samp_par){
        .minf = minf,
        .magf = NVN_MAG_FILTER_LINEAR,
        .ws = NVN_WRAP_MODE_REPEAT,
        .wt = NVN_WRAP_MODE_REPEAT,
        .wr = NVN_WRAP_MODE_REPEAT,
        .cmp_mode = cmp_mode,
        .lod_min = 0.0f,
        .lod_max = 1000.0f,
        .lod_bias = game_bias,
        .aniso = 4.0f,
    };
}

int main(void) {
    dpool_ref pool = {.addr = 0x1000, .count = 16};
    const float auto_bias = -log2f(1.5f);
    const float amd_bias = -log2f(1.5f) - 1.0f;

    // 1. Start with dlss_pre_tonemap = 1 and DKB_LOD_BIAS = off:
    //    both pre-stage and post-stage preserve the game's d->lod_bias without adding upscale bias.
    g_pre_tonemap = 1;
    g_lod_bias = "off";
    g_dlss_mode = "quality";
    g_temporal = 1;
    setup_slot(0, -0.35f, NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR, 0);
    setup_slot(1, -0.50f, NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR, 1);  // compare sampler
    setup_slot(2, 0.25f, NVN_MIN_FILTER_LINEAR, 0);                 // non-mipmapped
    setup_slot(3, 20.0f, NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR, 0);   // clamped to +15.0

    lock();
    VkSampler pre0 = vk_sampler_by_id_stage_locked(&pool, 0, VK_UPSCALE_STAGE_PRE);
    VkSampler post0 = vk_sampler_by_id_stage_locked(&pool, 0, VK_UPSCALE_STAGE_POST);
    VkSampler ui0 = vk_sampler_by_id_stage_locked(&pool, 0, VK_UPSCALE_STAGE_UI);
    VkSampler post3 = vk_sampler_by_id_stage_locked(&pool, 3, VK_UPSCALE_STAGE_POST);
    unlock();
    CHECK(near_f(bias_of(pre0), -0.35f), "off pre0 got %.4f", bias_of(pre0));
    CHECK(near_f(bias_of(post0), -0.35f), "off post0 got %.4f (expected game bias -0.35)", bias_of(post0));
    CHECK(near_f(bias_of(ui0), -0.35f), "off ui0 got %.4f", bias_of(ui0));
    CHECK(near_f(bias_of(post3), 15.0f), "clamped post3 got %.4f", bias_of(post3));

    // 2. Switch DKB_LOD_BIAS = auto live: bumps samp_gen and bias_gen; pre-stage gets auto_bias,
    //    post-stage keeps -0.35, compare/non-mipmapped keep their own game bias.
    uint32_t sg = (vk_sampler_bias_sync(), vk_sampler_gen());
    uint32_t bg = bias_gen;
    g_lod_bias = "auto";
    g_cfg_ver++;
    uint32_t sg2 = (vk_sampler_bias_sync(), vk_sampler_gen());
    CHECK(sg2 != sg && bias_gen == bg + 1, "auto change bumped samp_gen (%u->%u) and bias_gen", sg, sg2);

    lock();
    pre0 = vk_sampler_by_id_stage_locked(&pool, 0, VK_UPSCALE_STAGE_PRE);
    post0 = vk_sampler_by_id_stage_locked(&pool, 0, VK_UPSCALE_STAGE_POST);
    VkSampler cmp1 = vk_sampler_by_id_stage_locked(&pool, 1, VK_UPSCALE_STAGE_PRE);
    VkSampler nomip2 = vk_sampler_by_id_stage_locked(&pool, 2, VK_UPSCALE_STAGE_PRE);
    VkSampler pt0 = vk_sampler_point_by_id_locked(&pool, 0);
    unlock();
    CHECK(near_f(bias_of(pre0), -0.35f + auto_bias), "auto pre0 got %.4f", bias_of(pre0));
    CHECK(near_f(bias_of(post0), -0.35f), "auto post0 kept game bias, got %.4f", bias_of(post0));
    CHECK(pre0 != post0, "pre and post samplers are distinct handles");
    CHECK(near_f(bias_of(cmp1), -0.50f), "compare sampler untouched, got %.4f", bias_of(cmp1));
    CHECK(near_f(bias_of(nomip2), 0.25f), "non-mipmapped sampler untouched, got %.4f", bias_of(nomip2));
    CHECK(near_f(bias_of(pt0), -0.35f), "point sampler untouched, got %.4f", bias_of(pt0));

    // 3. Switch DKB_LOD_BIAS = amd live: pre-stage gets amd_bias, post-stage keeps -0.35.
    sg = sg2;
    bg = bias_gen;
    g_lod_bias = "amd";
    g_cfg_ver++;
    sg2 = (vk_sampler_bias_sync(), vk_sampler_gen());
    CHECK(sg2 != sg && bias_gen == bg + 1, "amd change bumped samp_gen and bias_gen");
    lock();
    pre0 = vk_sampler_by_id_stage_locked(&pool, 0, VK_UPSCALE_STAGE_PRE);
    post0 = vk_sampler_by_id_stage_locked(&pool, 0, VK_UPSCALE_STAGE_POST);
    unlock();
    CHECK(near_f(bias_of(pre0), -0.35f + amd_bias), "amd pre0 got %.4f", bias_of(pre0));
    CHECK(near_f(bias_of(post0), -0.35f), "amd post0 got %.4f", bias_of(post0));

    // 4. Toggle dlss_pre_tonemap on -> off -> on while DKB_LOD_BIAS = amd:
    //    samp_gen must bump on every toggle, and cached handles stay uncorrupted.
    sg = sg2;
    g_pre_tonemap = 0;
    g_cfg_ver++;
    sg2 = (vk_sampler_bias_sync(), vk_sampler_gen());
    CHECK(sg2 != sg, "pre_tonemap 1->0 bumped samp_gen (%u->%u)", sg, sg2);
    lock();
    VkSampler off_pre = vk_sampler_by_id_stage_locked(&pool, 0, VK_UPSCALE_STAGE_PRE);
    VkSampler off_post = vk_sampler_by_id_stage_locked(&pool, 0, VK_UPSCALE_STAGE_POST);
    unlock();
    CHECK(near_f(bias_of(off_pre), -0.35f + amd_bias), "off_pre got %.4f", bias_of(off_pre));
    CHECK(near_f(bias_of(off_post), -0.35f + amd_bias), "when pre_tonemap=0, all stages use amd bias (got %.4f)",
          bias_of(off_post));

    sg = sg2;
    g_pre_tonemap = 1;
    g_cfg_ver++;
    sg2 = (vk_sampler_bias_sync(), vk_sampler_gen());
    CHECK(sg2 != sg, "pre_tonemap 0->1 bumped samp_gen (%u->%u)", sg, sg2);
    lock();
    VkSampler on_pre = vk_sampler_by_id_stage_locked(&pool, 0, VK_UPSCALE_STAGE_PRE);
    VkSampler on_post = vk_sampler_by_id_stage_locked(&pool, 0, VK_UPSCALE_STAGE_POST);
    unlock();
    CHECK(on_pre == pre0 && near_f(bias_of(on_pre), -0.35f + amd_bias), "on_pre reused biased handle %.4f",
          bias_of(on_pre));
    CHECK(on_post == post0 && near_f(bias_of(on_post), -0.35f), "on_post reused unbiased handle %.4f",
          bias_of(on_post));

    // 5. Temporal upscaler failure drops upscale bias cleanly even without cfg_version changing.
    sg = sg2;
    bg = bias_gen;
    g_temporal = 0;
    g_pre_tonemap = 0;
    sg2 = (vk_sampler_bias_sync(), vk_sampler_gen());
    CHECK(sg2 != sg && bias_gen == bg + 1, "temporal=0 bumped samp_gen and bias_gen");
    lock();
    VkSampler fallback_s = vk_sampler_by_id_stage_locked(&pool, 0, VK_UPSCALE_STAGE_PRE);
    unlock();
    CHECK(near_f(bias_of(fallback_s), -0.35f), "temporal=0 dropped upscale bias, got %.4f", bias_of(fallback_s));

    // 6. vk_sampler_for matches vk_sampler_by_id_locked (PRE stage), as tex_probe checks.
    g_temporal = 1;
    g_lod_bias = "auto";
    g_cfg_ver++;
    lock();
    VkSampler by_id = vk_sampler_by_id_locked(&pool, 0);
    unlock();
    VkSampler by_par = vk_sampler_for(&g_slots[0].u.sampler.p);
    CHECK(by_id == by_par && near_f(bias_of(by_par), -0.35f + auto_bias),
          "vk_sampler_for matches vk_sampler_by_id_locked");
    CHECK(g_lock_depth == 0, "lock depth balanced (%d)", g_lock_depth);

    if (g_fails) {
        printf("FAILED: %d checks\n", g_fails);
        return 1;
    }
    printf("PASS: sampler_stage_bias_test\n");
    return 0;
}
''')
    return '\n'.join(parts)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--cc', required=True)
    ap.add_argument('--deps', type=Path, default=ROOT / 'toolchain/deps-mingw')
    ap.add_argument('--out', type=Path, default=ROOT / 'build/test/sampler-stage-bias')
    args = ap.parse_args()
    inc = args.deps / 'include' if (args.deps / 'include').is_dir() else args.deps
    args.out.mkdir(parents=True, exist_ok=True)
    c_path = args.out / 'fixture.c'
    c_path.write_text(build_source(), encoding='utf-8')
    for opt in ('-O0', '-O2'):
        exe = args.out / f'fixture-{opt[1:]}.exe'
        cmd = [args.cc, '-std=gnu11', opt, '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
               '-I', str(ROOT / 'runtime'), '-I', str(inc), str(c_path), '-o', str(exe)]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    main()
