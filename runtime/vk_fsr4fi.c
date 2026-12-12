// AMD's machine-learning frame generation (FSR 4, Frame Generation 4.0.2) for the 2x made frame: frame_gen_by = fsr4.
//
// Nothing of AMD's is in this file or this repository. The passes, their weights and the order they run in come from
// a pack made on the user's machine from their own copy of AMD's library (docs/dkb-framegen.md): by DKB's setup from
// the library's file (tools/fsr4fi/static.py), with a plan-<W>x<H>.txt per output size, or from a recording of the
// library (tools/fsr4fi/mkpack.py), with one plan.txt; beside the plans, the pass shaders as SPIR-V, the network's
// weights and small constant files. This file reads the plan for the size of the first frame it is offered
// (fsr4fi_plan_open, in fsr4fi_plan.h), makes its images, buffers and pipelines, and each frame replays the plan's list
// of clears, copies and dispatches over the frame's inputs: the shown picture, the picture before the HUD when there is
// one, and the depth and motion a temporal upscaler was given (VkFiInputs, the same hand-over as vk_fsr3fi.c). The
// per-frame constant blocks are built in fsr4fi_consts.h, and which frames run, with or without a restart, is decided
// by fsr4fi_step (fsr4fi_plan.h); both are tested on the CPU (tests/fsr4fi_consts_test.c, tests/fsr4fi_plan_test.c).
//
// The passes keep the frame before themselves (the plan copies each picture into one of its images), so they must be
// recorded for every frame in a row, also for one whose made frame is not shown.
//
// A pack is code that runs on the GPU: only a pack the user made themselves belongs in the pack folder. What is
// checked here is what this file relies on (the plan's shape, the files' sizes) and that the device was made with what
// the plan says the shaders need (load, fsr4fi_device_covers, which says what it leaves out); the shaders themselves
// go to the driver as they are.
//
// Loading: about two hundred pipelines, some of them large, take the driver seconds to build. A worker thread reads
// the pack and builds them (with its own pipeline cache file in the pack folder) while the built-in interpolation makes
// the frames; the present thread starts using the result once the worker has stored it.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "fsr4fi_consts.h"
#include "fsr4fi_plan.h"
#include "host.h"
#include "platform/platform.h"
#include "vk.h"

#define PLAN_MAX_BYTES (4u << 20)
#define SPV_MAX_BYTES (16u << 20)
#define CACHE_NAME "pipelines.cache"

typedef struct { VkDescriptorSetLayout dsl; VkPipelineLayout layout; VkPipeline pipeline; } Pipe;
typedef struct { VkImage image; VmaAllocation alloc; VkImageView view; } Img;
typedef struct { VkBuffer buffer; VmaAllocation alloc; void *map; } Buf;

enum { ST_IDLE = 0, ST_LOADING, ST_READY, ST_FAILED };

// What the worker makes. The present thread reads it only after it has seen ST_READY, and the worker does not touch
// it again after storing that.
static struct {
    Fsr4fiPlan plan;
    char plan_name[FSR4FI_NAME];        // the plan file read (fsr4fi_plan_open)
    char sizes[256];                    // the sizes the pack has per-size plans for, for the log
    VkSampler sampler;
    Img image[FSR4FI_MAX_IMAGES];
    // The images that hold a copy of a picture (the plan's `picture`) once more in the HDR picture's format: a frame
    // uses the one of its pictures' format (fsr4fi_image_format), and fsr4fi_step restarts the passes when that
    // changes, so neither is read with the other's content. have_pq: they were made.
    Img image_pq[FSR4FI_MAX_IMAGES];
    int have_pq;
    Pipe pipe[FSR4FI_MAX_PIPES];
    Buf scratch, weights, weights_stage, data_stage, ubo;
    // the constant blocks' places in the one uniform buffer: the pack's tensor block, then this frame's six
    VkDeviceSize at_tensor, at_frame, at_dilate, at_splat[3], at_fwdmv;
} L;

static struct {
    int capable;                // 0 not asked, 1 yes, -1 no
    int state;                  // ST_*, atomic
    int cancel;                 // atomic: the device is going, the worker stops between pipelines
    PlatThread *worker;
    uint32_t load_w, load_h;    // the output size the worker reads the plan for: the first offered frame's
    PFN_vkCmdPushDescriptorSetKHR push;
    // FSR4FI_STAGE_*: whether the images are in GENERAL and cleared and the weights and the image data copied in from
    // their staging buffers (upload), and whether those buffers were freed (fsr4fi_plan.h fsr4fi_stage_next)
    int stage;
    Fsr4fiSeq seq;
    Fsr4fiCam cam;              // the camera step of the frame recorded before, for the passes' second matrix
    unsigned said;              // one log line per reason a frame was left to the built-in interpolation
    uint64_t made;
    // how long the passes take on the GPU: two timestamps around a frame's list, read when the next frame is recorded
    VkQueryPool timer;
    int timer_tried, timer_pending;
    double timer_ms, timer_longest;
    uint32_t timer_frames;
    uint32_t why[FSR4FI_WHY_COUNT], why_n;   // the frames offered since the last log line, by fsr4fi_step's reason
} G;

// The frame vk_fsr4fi_generate recorded last, for the parts of it that vk_fsr4fi_part records (fsr4fi_plan.h, "a
// frame's operations in parts"): which list, where each part starts, and the caller's images by the plan's names.
static struct {
    int n, list, has_hudless, start[FSR4FI_MAX_PARTS + 1];
    uint32_t picture_format;
    VkImage color_image, hudless_image;
    VkImageView color, hudless, out, depth, motion;
} R;

enum { SAY_LOADING = 1, SAY_SIZE = 2, SAY_SHAPE = 4, SAY_FORMAT = 8, SAY_CAMERA = 16, SAY_NOPQ = 32 };

static void say(unsigned what, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(unsigned what, const char *fmt, ...) {
    if (G.said & what) return;
    G.said |= what;
    char msg[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    rt_log("fsr4fi: %s: the built-in interpolation makes these frames", msg);
}

// What this device can do, asked once. The passes use cooperative matrices, which vk_device.c enables only when the
// setting says fsr4 as the game starts (vk_fsr4fi_wants_cooperative_matrix), push descriptors, and a subgroup size the
// plan names per pipeline (checked against the device's range when the pack is loaded).
static int capable_locked(void);
static int capable(void) {   // from the present thread and from the thread that notes a frame's inputs
    static PlatMutex lock = PLAT_MUTEX_INIT;
    plat_mutex_lock(&lock);
    const int r = capable_locked();
    plat_mutex_unlock(&lock);
    return r;
}
static int capable_locked(void) {
    if (G.capable) return G.capable > 0;
    VkCtx *c = vk_ctx();
    if (!c || !c->device) return 0;   // asked before the device is made: not an answer to keep
    G.capable = -1;
    if (!c->has_cooperative_matrix) {
        rt_log("fsr4fi: this device was made without cooperative matrices (the GPU or its driver has none, or "
               "frame_gen_by was not fsr4 when the game started: it takes effect after a restart): the built-in "
               "interpolation runs");
        return 0;
    }
    G.push = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(c->device, "vkCmdPushDescriptorSetKHR");
    VkPhysicalDevicePushDescriptorPropertiesKHR pd = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &pd};
    vkGetPhysicalDeviceProperties2(c->phys, &p2);
    if (!G.push || pd.maxPushDescriptors < FSR4FI_MAX_BINDS) {
        rt_log("fsr4fi: this GPU has no push descriptors, or fewer than %d in a set: the built-in interpolation runs",
               FSR4FI_MAX_BINDS);
        return 0;
    }
    G.capable = 1;
    return 1;
}

int vk_fsr4fi_wants_cooperative_matrix(void) {
    return !strcmp(cfg_value("DKB_FRAME_GEN_BY"), "fsr4");
}

int vk_fsr4fi_wanted(void) {
    // the setting first: a device is not asked anything, and nothing is logged, while it is not chosen
    return !strcmp(cfg_value("DKB_FRAME_GEN_BY"), "fsr4") && capable() &&
           __atomic_load_n(&G.state, __ATOMIC_ACQUIRE) != ST_FAILED;
}

// ---- loading (the worker thread)

// The pack folder: fsr4fi_pack ("~" expands), else fsr4fi-pack beside the executable (fsr4fi_plan.h fsr4fi_pack_path
// has the rule). 0 when neither can be formed.
static int pack_folder(char *out, size_t cap) {
#ifdef _WIN32
    const char *home_var = "USERPROFILE";   // the home folder as runtime/report.c picks it
#else
    const char *home_var = "HOME";
#endif
    char home[1024], exe[1024];
    if (!plat_getenv(home_var, home, sizeof home)) home[0] = 0;
    char *cut = plat_exe_path(exe, sizeof exe) ? plat_last_sep(exe) : NULL;
    if (cut) *cut = 0;
    return fsr4fi_pack_path(cfg_value("DKB_FSR4FI_PACK"), home, cut ? exe : NULL, out, cap);
}

// One of the pack's files, whole. want: the size it must have, 0 for any up to max. NULL with a log line otherwise.
static uint8_t *pack_file(const char *folder, const char *name, uint64_t want, uint64_t max, uint64_t *size) {
    char path[1400];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    const int64_t on_disk = plat_file_size(path);
    if (on_disk <= 0 || (want ? (uint64_t)on_disk != want : (uint64_t)on_disk > max)) {
        rt_log("fsr4fi: %s is missing or not the size the plan gives (%lld bytes, expected %s%llu)", path,
               (long long)on_disk, want ? "" : "up to ", (unsigned long long)(want ? want : max));
        return NULL;
    }
    uint8_t *data = plat_file_read(path, size);
    if (data && *size != (uint64_t)on_disk) free(data), data = NULL;   // it changed between the two reads
    if (!data) rt_log("fsr4fi: %s could not be read", path);
    return data;
}

static int make_buffer(Buf *b, VkDeviceSize size, VkBufferUsageFlags usage, int mapped) {
    VkCtx *c = vk_ctx();
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage};
    VmaAllocationCreateInfo ai = {.usage = mapped ? VMA_MEMORY_USAGE_AUTO : VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
                                  .flags = mapped ? VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                                    VMA_ALLOCATION_CREATE_MAPPED_BIT : 0};
    VmaAllocationInfo info;
    if (vmaCreateBuffer(c->vma, &bi, &ai, &b->buffer, &b->alloc, &info) != VK_SUCCESS) {
        b->buffer = VK_NULL_HANDLE;
        rt_log("fsr4fi: a buffer of %llu bytes was not made", (unsigned long long)size);
        return 0;
    }
    b->map = mapped ? info.pMappedData : NULL;
    return 1;
}

static int make_image(Img *t, VkFormat format, uint32_t w, uint32_t h) {
    VkCtx *c = vk_ctx();
    const VkFormatFeatureFlags want = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(c->phys, format, &props);
    if ((props.optimalTilingFeatures & want) != want) {
        rt_log("fsr4fi: format %d cannot be a storage and sampled image on this GPU", (int)format);
        return 0;
    }
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                            .format = format, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(c->vma, &ci, &ai, &t->image, &t->alloc, NULL) != VK_SUCCESS) {
        t->image = VK_NULL_HANDLE;
        rt_log("fsr4fi: a %ux%u image (format %d) was not made", w, h, (int)format);
        return 0;
    }
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = t->image,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(c->device, &vi, NULL, &t->view) != VK_SUCCESS) {
        t->view = VK_NULL_HANDLE;
        rt_log("fsr4fi: the view of a %ux%u image (format %d) was not made", w, h, (int)format);
        return 0;
    }
    return 1;
}

static int make_pipeline(Pipe *p, const Fsr4fiPipe *info, const char *folder, VkPipelineCache cache) {
    VkCtx *c = vk_ctx();
    VkDescriptorSetLayoutBinding bindings[FSR4FI_MAX_BINDS];
    for (int i = 0; i < info->nslots; i++)   // the sampler is part of the layout, so a dispatch does not push it
        bindings[i] = (VkDescriptorSetLayoutBinding){
            info->slot[i].binding, (VkDescriptorType)info->slot[i].type, 1, VK_SHADER_STAGE_COMPUTE_BIT,
            info->slot[i].type == FSR4FI_T_SAMPLER ? &L.sampler : NULL};
    VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
                                          .bindingCount = (uint32_t)info->nslots, .pBindings = bindings};
    VkResult r = vkCreateDescriptorSetLayout(c->device, &li, NULL, &p->dsl);
    if (r != VK_SUCCESS) {
        p->dsl = VK_NULL_HANDLE;
        return rt_log("fsr4fi: the descriptor layout of %s was not made (%d)", info->file, (int)r), 0;
    }
    VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                     .pSetLayouts = &p->dsl};
    if ((r = vkCreatePipelineLayout(c->device, &pi, NULL, &p->layout)) != VK_SUCCESS) {
        p->layout = VK_NULL_HANDLE;
        return rt_log("fsr4fi: the pipeline layout of %s was not made (%d)", info->file, (int)r), 0;
    }
    uint64_t size = 0;
    uint8_t *code = pack_file(folder, info->file, 0, SPV_MAX_BYTES, &size);
    if (!code) return 0;
    uint32_t magic = 0;
    if (size >= 4) memcpy(&magic, code, 4);
    if (size < 20 || size % 4 || magic != 0x07230203u) {
        rt_log("fsr4fi: %s is not a SPIR-V module", info->file);
        free(code);
        return 0;
    }
    VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = (size_t)size,
                                   .pCode = (const uint32_t *)(const void *)code};   // malloc'd: aligned for uint32_t
    VkShaderModule m = VK_NULL_HANDLE;
    r = vkCreateShaderModule(c->device, &mi, NULL, &m);
    free(code);
    if (r != VK_SUCCESS) return rt_log("fsr4fi: the shader module of %s was not made (%d)", info->file, (int)r), 0;
    // AMD's library asks for a subgroup of exactly this many invocations on its network passes: the matrices are spread
    // over the subgroup, and with the driver's own choice a pass computes something else.
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO,
        .requiredSubgroupSize = info->subgroup};
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .pNext = info->subgroup ? &rs : NULL,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m,
                                                .pName = info->entry},
                                      .layout = p->layout};
    r = vkCreateComputePipelines(c->device, cache, 1, &ci, NULL, &p->pipeline);
    vkDestroyShaderModule(c->device, m, NULL);
    if (r != VK_SUCCESS) {
        rt_log("fsr4fi: the pipeline of %s was not made (%d)", info->file, (int)r);
        p->pipeline = VK_NULL_HANDLE;
        return 0;
    }
    return 1;
}

// Everything the worker made. Nothing of it was ever in a command buffer unless the present thread used it, and then
// the caller has the device idle (vk_fsr4fi_release).
static void destroy_loaded(void) {
    VkCtx *c = vk_ctx();
    if (c && c->device) {
        for (int i = 0; i < FSR4FI_MAX_PIPES; i++) {
            if (L.pipe[i].pipeline) vkDestroyPipeline(c->device, L.pipe[i].pipeline, NULL);
            if (L.pipe[i].layout) vkDestroyPipelineLayout(c->device, L.pipe[i].layout, NULL);
            if (L.pipe[i].dsl) vkDestroyDescriptorSetLayout(c->device, L.pipe[i].dsl, NULL);
        }
        for (int i = 0; i < FSR4FI_MAX_IMAGES; i++) {
            if (L.image[i].view) vkDestroyImageView(c->device, L.image[i].view, NULL);
            if (L.image[i].image) vmaDestroyImage(c->vma, L.image[i].image, L.image[i].alloc);
            if (L.image_pq[i].view) vkDestroyImageView(c->device, L.image_pq[i].view, NULL);
            if (L.image_pq[i].image) vmaDestroyImage(c->vma, L.image_pq[i].image, L.image_pq[i].alloc);
        }
        Buf *const bufs[] = {&L.scratch, &L.weights, &L.weights_stage, &L.data_stage, &L.ubo};
        for (size_t i = 0; i < sizeof bufs / sizeof bufs[0]; i++)
            if (bufs[i]->buffer) vmaDestroyBuffer(c->vma, bufs[i]->buffer, bufs[i]->alloc);
        if (L.sampler) vkDestroySampler(c->device, L.sampler, NULL);
    }
    fsr4fi_plan_free(&L.plan);
    memset(&L, 0, sizeof L);
}

// Cache data whose header names another device or driver is dropped before Vulkan sees it (as vk_pipeline.c does).
static VkPipelineCache cache_open(const char *folder) {
    VkCtx *c = vk_ctx();
    char path[1400];
    snprintf(path, sizeof path, "%s/" CACHE_NAME, folder);
    uint64_t size = 0;
    uint8_t *data = plat_file_exists(path) ? plat_file_read(path, &size) : NULL;
    VkPipelineCacheHeaderVersionOne h;
    if (data && size > sizeof h) {
        memcpy(&h, data, sizeof h);
        if (h.headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || h.vendorID != c->props.vendorID ||
            h.deviceID != c->props.deviceID || memcmp(h.pipelineCacheUUID, c->props.pipelineCacheUUID, VK_UUID_SIZE))
            size = 0;
    } else
        size = 0;
    VkPipelineCacheCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
                                    .initialDataSize = (size_t)size, .pInitialData = size ? data : NULL};
    VkPipelineCache cache = VK_NULL_HANDLE;
    if (vkCreatePipelineCache(c->device, &ci, NULL, &cache) != VK_SUCCESS) cache = VK_NULL_HANDLE;
    free(data);
    return cache;
}

static void cache_close(const char *folder, VkPipelineCache cache) {
    VkCtx *c = vk_ctx();
    if (!cache) return;
    size_t size = 0;
    if (vkGetPipelineCacheData(c->device, cache, &size, NULL) == VK_SUCCESS && size) {
        void *data = malloc(size);
        if (data && vkGetPipelineCacheData(c->device, cache, &size, data) == VK_SUCCESS) {
            char path[1400];
            snprintf(path, sizeof path, "%s/" CACHE_NAME, folder);
            plat_file_write_atomic(path, data, size);
        }
        free(data);
    }
    vkDestroyPipelineCache(c->device, cache, NULL);
}

// What the device was made with, for fsr4fi_device_covers: the features (vk_device.c fills VkCtx.fsr4fi_has) and the
// cooperative matrix property entries the driver lists. Entries past FSR4FI_MAX_ENTRIES are left out, which can only
// refuse a pack, never pass one. loose (matrix types in any role, conversions not judged) is the driver's id alone:
// RADV is the one driver the passes were run on (fsr4fi_plan.h, above fsr4fi_device_covers), and nothing in a pack
// can set it.
static void device_needs(const VkCtx *c, Fsr4fiDevice *d) {
    memset(d, 0, sizeof *d);
    d->loose = vk_caps.radv;
    d->feature[FSR4FI_F_MEMORY_MODEL] = c->fsr4fi_has.vulkan_memory_model;
    d->feature[FSR4FI_F_FLOAT16] = c->fsr4fi_has.float16;
    d->feature[FSR4FI_F_INT8] = c->fsr4fi_has.int8;
    d->feature[FSR4FI_F_INT64] = c->fsr4fi_has.int64;
    d->feature[FSR4FI_F_VARIABLE_POINTERS_SB] = c->fsr4fi_has.variable_pointers_storage_buffer;
    d->feature[FSR4FI_F_VARIABLE_POINTERS] = c->fsr4fi_has.variable_pointers;
    d->feature[FSR4FI_F_WRITE_WITHOUT_FORMAT] = c->fsr4fi_has.write_without_format;
    d->feature[FSR4FI_F_BUFFER_INT64_ATOMICS] = c->fsr4fi_has.buffer_int64_atomics;
    d->feature[FSR4FI_F_SHARED_INT64_ATOMICS] = c->fsr4fi_has.shared_int64_atomics;
    d->feature[FSR4FI_F_IMAGE_INT64_ATOMICS] = c->fsr4fi_has.image_int64_atomics;
    d->feature[FSR4FI_F_COOPERATIVE_MATRIX] = (uint8_t)!!c->has_cooperative_matrix;
    d->feature[FSR4FI_F_COOP_CONVERSIONS] = c->fsr4fi_has.coop_conversions;
    d->feature[FSR4FI_F_FLOAT8_COOP] = c->fsr4fi_has.float8_coop;
#ifdef VK_KHR_cooperative_matrix
    PFN_vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR get = (PFN_vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR)
        vkGetInstanceProcAddr(c->instance, "vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR");
    static VkCooperativeMatrixPropertiesKHR e[FSR4FI_MAX_ENTRIES];   // one loader thread at a time
    uint32_t n = FSR4FI_MAX_ENTRIES;
    for (uint32_t i = 0; i < n; i++) e[i] = (VkCooperativeMatrixPropertiesKHR){
        .sType = VK_STRUCTURE_TYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR};
    if (!c->has_cooperative_matrix || !get || get(c->phys, &n, e) < 0) n = 0;   // VK_INCOMPLETE: the first n
    for (uint32_t i = 0; i < n; i++)
        d->entry[i] = (Fsr4fiEntry){e[i].MSize, e[i].NSize, e[i].KSize, (uint32_t)e[i].AType, (uint32_t)e[i].BType,
                                    (uint32_t)e[i].CType, (uint32_t)e[i].ResultType, (uint32_t)e[i].scope,
                                    e[i].saturatingAccumulation};
    d->nentries = (int)n;
#endif
#ifdef VK_NV_cooperative_matrix2
    PFN_vkGetPhysicalDeviceCooperativeMatrixFlexibleDimensionsPropertiesNV flex =
        (PFN_vkGetPhysicalDeviceCooperativeMatrixFlexibleDimensionsPropertiesNV)vkGetInstanceProcAddr(
            c->instance, "vkGetPhysicalDeviceCooperativeMatrixFlexibleDimensionsPropertiesNV");
    if (c->fsr4fi_has.coop_flexible && flex) {
        VkPhysicalDeviceCooperativeMatrix2PropertiesNV p2nv = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_2_PROPERTIES_NV};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p2nv};
        vkGetPhysicalDeviceProperties2(c->phys, &p2);
        static VkCooperativeMatrixFlexibleDimensionsPropertiesNV f[FSR4FI_MAX_ENTRIES];
        uint32_t m = FSR4FI_MAX_ENTRIES;
        for (uint32_t i = 0; i < m; i++) f[i] = (VkCooperativeMatrixFlexibleDimensionsPropertiesNV){
            .sType = VK_STRUCTURE_TYPE_COOPERATIVE_MATRIX_FLEXIBLE_DIMENSIONS_PROPERTIES_NV};
        if (flex(c->phys, &m, f) < 0) m = 0;
        for (uint32_t i = 0; i < m; i++)
            d->flex[i] = (Fsr4fiEntry){f[i].MGranularity, f[i].NGranularity, f[i].KGranularity, (uint32_t)f[i].AType,
                                       (uint32_t)f[i].BType, (uint32_t)f[i].CType, (uint32_t)f[i].ResultType,
                                       (uint32_t)f[i].scope, f[i].saturatingAccumulation};
        d->flexible = 1, d->nflex = (int)m;
        d->max_dimension = p2nv.cooperativeMatrixFlexibleDimensionsMaxDimension;
    }
#endif
}

// The pack folder for fsr4fi_plan_open: ctx is the folder's path.
static int folder_exists(void *ctx, const char *name) {
    char path[1400];
    snprintf(path, sizeof path, "%s/%s", (const char *)ctx, name);
    return plat_file_exists(path);
}
static char *folder_read(void *ctx, const char *name, size_t *len) {
    uint64_t size = 0;
    uint8_t *data = pack_file(ctx, name, 0, PLAN_MAX_BYTES, &size);   // logs why when it cannot
    *len = (size_t)size;
    return (char *)data;
}
// fsr4fi_dll_hint's exists.
static int path_exists(void *ctx, const char *path) {
    (void)ctx;
    return plat_file_exists(path);
}

// Adds the size of a per-size plan's file name to the list in ctx (L.sizes).
static int note_size(const char *name, void *ctx) {
    char *list = ctx;
    unsigned w, h;
    const size_t n = strlen(list);
    if (fsr4fi_plan_name_size(name, &w, &h) && n + 16 < sizeof L.sizes)
        snprintf(list + n, sizeof L.sizes - n, "%s%ux%u", n ? " " : "", w, h);
    return 1;
}

static int load(void) {
    VkCtx *c = vk_ctx();
    char folder[1024], err[160];
    if (!pack_folder(folder, sizeof folder)) return rt_log("fsr4fi: the pack folder's path cannot be formed"), 0;
    const uint64_t t0 = kern_now_ns();
    uint64_t size = 0;
    // The plan for the size of the first frame offered (fsr4fi_plan.h, "which plan of a pack folder is read").
    const Fsr4fiFolder pf = {folder_exists, folder_read, folder};
    plat_file_list(folder, ".txt", note_size, L.sizes);
    switch (fsr4fi_plan_open(&pf, G.load_w, G.load_h, &L.plan, L.plan_name, err)) {
    case FSR4FI_PLAN_READ: break;
    case FSR4FI_PLAN_NONE:
        if (L.sizes[0])
            rt_log("fsr4fi: the pack in %s has no plan for %ux%u, the picture's size; it has plans for %s", folder,
                   G.load_w, G.load_h, L.sizes);
        else
            rt_log("fsr4fi: no pack in %s: DKB's setup makes one (Linux), or tools/fsr4fi/mkpack.py; set fsr4fi_pack "
                   "for another folder (docs/dkb-framegen.md)", folder);
        {   // AMD's DLL file put in by the player: setup makes the pack from it (installer/fsr4fi.py)
            char exe[1024], dll[1400];
            char *cut = plat_exe_path(exe, sizeof exe) ? plat_last_sep(exe) : NULL;
            if (cut) *cut = 0;
            if (fsr4fi_dll_hint(dll, sizeof dll, cfg_get("DKB_FSR_DIR"), cut ? exe : NULL, path_exists, NULL))
                rt_log("fsr4fi: %s is there; the launcher makes the pack from it before play, or run DKB's setup with "
                       "--fsr4fi-pack --dest %s", dll, cut ? exe : "<the game folder>");
        }
        return 0;
    case FSR4FI_PLAN_UNREADABLE: return 0;   // pack_file said why
    case FSR4FI_PLAN_MISNAMED:
        return rt_log("fsr4fi: %s/%s is refused: %s, not the size its name gives", folder, L.plan_name, err), 0;
    default: return rt_log("fsr4fi: %s/%s: %s", folder, L.plan_name, err), 0;
    }
    const Fsr4fiPlan *p = &L.plan;

    // what the plan says the shaders need, against what the device was made with, before any Vulkan object is made
    static Fsr4fiDevice dev;   // about 9 KB, off the loader thread's stack (one loader at a time)
    device_needs(c, &dev);
    if (!fsr4fi_device_covers(p, &dev, err)) {
        rt_log("fsr4fi: %s: %s", folder, err);
        int conversions = 0;
        for (int i = 0; i < p->ncaps; i++) conversions |= !strcmp(p->cap[i], "CooperativeMatrixConversionsNV");
        if (conversions && !dev.feature[FSR4FI_F_COOP_CONVERSIONS] && vk_caps.radv)
            rt_log("fsr4fi: RADV lists VK_NV_cooperative_matrix2, which has cooperativeMatrixConversions, only "
                   "when the game starts with radv_cooperative_matrix2_nv=true in its environment "
                   "(docs/dkb-framegen.md)");
        if (!dev.loose)
            rt_log("fsr4fi: AMD's passes have been run on RADV only: on this driver a pack's cooperative matrices "
                   "must follow the Vulkan specification's rules, and a pack whose shaders convert between matrix "
                   "types is refused (docs/dkb-framegen.md)");
        return 0;
    }

    // the subgroup sizes the plan asks for, against what this device can be told to use in a compute stage
    VkPhysicalDeviceVulkan13Properties p13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p13};
    vkGetPhysicalDeviceProperties2(c->phys, &p2);
    VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f13};
    vkGetPhysicalDeviceFeatures2(c->phys, &f2);
    for (int i = 0; i < FSR4FI_MAX_PIPES; i++) {
        const uint32_t sg = p->pipe[i].present ? p->pipe[i].subgroup : 0;
        if (sg && (!f13.subgroupSizeControl || !(p13.requiredSubgroupSizeStages & VK_SHADER_STAGE_COMPUTE_BIT) ||
                   sg < p13.minSubgroupSize || sg > p13.maxSubgroupSize || (sg & (sg - 1)))) {
            rt_log("fsr4fi: the pack's passes need subgroups of %u invocations, which this GPU cannot be asked for (it "
                   "has %u to %u)", sg, p13.minSubgroupSize, p13.maxSubgroupSize);
            return 0;
        }
    }

    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = (VkFilter)p->sampler_mag,
                              .minFilter = (VkFilter)p->sampler_min, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                              .addressModeU = (VkSamplerAddressMode)p->sampler_address,
                              .addressModeV = (VkSamplerAddressMode)p->sampler_address,
                              .addressModeW = (VkSamplerAddressMode)p->sampler_address, .maxLod = VK_LOD_CLAMP_NONE};
    if (vkCreateSampler(c->device, &si, NULL, &L.sampler) != VK_SUCCESS) {
        L.sampler = VK_NULL_HANDLE;
        return rt_log("fsr4fi: the pack's sampler was not made"), 0;
    }
    for (int i = 0; i <= p->max_image; i++)
        if (p->image[i].present && !make_image(&L.image[i], (VkFormat)p->image[i].format, p->image[i].w, p->image[i].h))
            return 0;
    // Without the HDR format's features here the pack still serves SDR pictures (generate says so once for an HDR one).
    L.have_pq = 1;
    for (int i = 0; i <= p->max_image && L.have_pq; i++)
        if (p->image[i].present && p->image[i].picture)
            L.have_pq = make_image(&L.image_pq[i], (VkFormat)FSR4FI_PICTURE_FORMAT_PQ, p->image[i].w, p->image[i].h);

    // The weights and the one image with content wait in mapped buffers; the first recorded frame copies them in, and
    // the next one frees them (vk_fsr4fi_generate, fsr4fi_stage_next).
    const VkBufferUsageFlags work = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!make_buffer(&L.scratch, p->scratch_bytes, work, 0) || !make_buffer(&L.weights, p->weights_bytes, work, 0) ||
        !make_buffer(&L.weights_stage, p->weights_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 1))
        return 0;
    uint8_t *data = pack_file(folder, p->weights_file, p->weights_bytes, 0, &size);
    if (!data) return 0;
    memcpy(L.weights_stage.map, data, (size_t)size);
    free(data);
    vmaFlushAllocation(c->vma, L.weights_stage.alloc, 0, VK_WHOLE_SIZE);
    if (p->data_image >= 0) {
        const uint64_t bytes = (uint64_t)p->image[p->data_image].w * p->image[p->data_image].h *
                               fsr4fi_format_bytes(p->image[p->data_image].format);
        if (!make_buffer(&L.data_stage, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 1)) return 0;
        if (!(data = pack_file(folder, p->data_file, bytes, 0, &size))) return 0;
        memcpy(L.data_stage.map, data, (size_t)size);
        free(data);
        vmaFlushAllocation(c->vma, L.data_stage.alloc, 0, VK_WHOLE_SIZE);
    }

    // One uniform buffer: the pack's tensor block, which never changes, then the six blocks of the frame being
    // recorded. One set of those is enough: vk_framegen.c waits for its command buffer's fence before it records again.
    VkDeviceSize align = c->props.limits.minUniformBufferOffsetAlignment, at = 0;
    if (align < 16) align = 16;
#define PLACE(where, bytes) ((where) = at, at += ((VkDeviceSize)(bytes) + align - 1) / align * align)
    PLACE(L.at_tensor, FSR4FI_TENSOR_BYTES);
    PLACE(L.at_frame, FSR4FI_FRAME_BYTES);
    PLACE(L.at_dilate, FSR4FI_DILATE_BYTES);
    for (int i = 0; i < 3; i++) PLACE(L.at_splat[i], FSR4FI_SPLAT_BYTES);
    PLACE(L.at_fwdmv, FSR4FI_FWDMV_BYTES);
#undef PLACE
    if (!make_buffer(&L.ubo, at, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 1)) return 0;
    memset(L.ubo.map, 0, (size_t)at);
    if (!(data = pack_file(folder, p->tensor_file, FSR4FI_TENSOR_BYTES, 0, &size))) return 0;
    memcpy((uint8_t *)L.ubo.map + L.at_tensor, data, FSR4FI_TENSOR_BYTES);
    free(data);

    VkPipelineCache cache = cache_open(folder);
    int built = 0, ok = 1;
    for (int i = 0; i < FSR4FI_MAX_PIPES && ok; i++) {
        if (!p->pipe[i].present) continue;
        if (__atomic_load_n(&G.cancel, __ATOMIC_ACQUIRE)) {
            rt_log("fsr4fi: the device is going away: loading stopped after %d pipelines", built);
            ok = 0;
        } else
            ok = make_pipeline(&L.pipe[i], &p->pipe[i], folder, cache), built += ok;
    }
    cache_close(folder, cache);   // kept also when loading stopped half way: the next run starts from it
    if (!ok) return 0;
    rt_log("fsr4fi: the pack in %s is ready: %d pipelines in %.1f s, for a %ux%u picture (%s)", folder, built,
           (double)(kern_now_ns() - t0) / 1e9, p->out_w, p->out_h, L.plan_name);
    return 1;
}

static void worker(void *arg) {
    (void)arg;
    const int ok = load();
    if (!ok) {
        destroy_loaded();
        rt_log("fsr4fi: AMD's frame generation is off for this run: the built-in interpolation makes the frames");
    }
    __atomic_store_n(&G.state, ok ? ST_READY : ST_FAILED, __ATOMIC_RELEASE);
}

// ---- a frame (the present thread)

static void full_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 b = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                          .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                          .srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                          .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                          .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cb, &di);
}

// The plan's images to GENERAL and zero, the scratch buffer zero, the weights and the image data copied in from their
// staging buffers: once, in the first recorded frame's command buffer (fsr4fi_stage_next says when).
static void upload(VkCommandBuffer cb) {
    const Fsr4fiPlan *p = &L.plan;
    const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkClearColorValue zero = {{0}};
    VkImageMemoryBarrier2 b[2 * FSR4FI_MAX_IMAGES];
    VkImage every[2 * FSR4FI_MAX_IMAGES];   // the plan's images, and the HDR copies of the picture ones
    uint32_t n = 0;
    for (int i = 0; i <= p->max_image; i++) {
        if (p->image[i].present) every[n++] = L.image[i].image;
        if (L.image_pq[i].image) every[n++] = L.image_pq[i].image;
    }
    for (uint32_t i = 0; i < n; i++)
        b[i] = (VkImageMemoryBarrier2){.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                       .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                       .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                       .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                       .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                       .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = every[i],
                                       .subresourceRange = all};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = n,
                           .pImageMemoryBarriers = b};
    vkCmdPipelineBarrier2(cb, &di);
    for (uint32_t i = 0; i < n; i++) vkCmdClearColorImage(cb, every[i], VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
    vkCmdFillBuffer(cb, L.scratch.buffer, 0, VK_WHOLE_SIZE, 0);
    const VkBufferCopy whole = {0, 0, p->weights_bytes};
    vkCmdCopyBuffer(cb, L.weights_stage.buffer, L.weights.buffer, 1, &whole);
    if (p->data_image >= 0) {
        full_barrier(cb);   // the clear of that image above
        const VkBufferImageCopy r = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                     .imageExtent = {p->image[p->data_image].w, p->image[p->data_image].h, 1}};
        vkCmdCopyBufferToImage(cb, L.data_stage.buffer, L.image[p->data_image].image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    }
}

// The passes' time on the GPU, one log line every TIMER_EVERY recorded frames: two timestamps around each part of a
// frame, so what the game submits between two parts is not counted. timer_read takes those of the frame before: its
// command buffers are done, since vk_framegen.c waits for them before it records again (results that are not all
// there are skipped, not waited for).
enum { TIMER_EVERY = 1800 };
static void timer_read(void) {
    VkCtx *c = vk_ctx();
    uint64_t ts[2 * FSR4FI_MAX_PARTS];
    if (!G.timer || !G.timer_pending) return;
    const uint32_t parts = (uint32_t)G.timer_pending;
    G.timer_pending = 0;
    const VkResult r = vkGetQueryPoolResults(c->device, G.timer, 0, 2 * parts, sizeof ts, ts, sizeof ts[0],
                                             VK_QUERY_RESULT_64_BIT);
    if (r != VK_SUCCESS) return;
    double ms = 0.0;
    for (uint32_t k = 0; k < parts; k++) {
        if (ts[2 * k + 1] < ts[2 * k]) return;   // a counter that wrapped
        ms += (double)(ts[2 * k + 1] - ts[2 * k]) * (double)c->props.limits.timestampPeriod / 1e6;
    }
    if (ms > 10000.0) return;
    G.timer_ms += ms, G.timer_frames++;
    if (ms > G.timer_longest) G.timer_longest = ms;
    if (G.timer_frames >= TIMER_EVERY) {
        rt_log("fsr4fi: the passes took %.1f ms a frame on the GPU (%u frames, the longest %.1f ms)",
               G.timer_ms / G.timer_frames, G.timer_frames, G.timer_longest);
        G.timer_ms = G.timer_longest = 0.0, G.timer_frames = 0;
    }
}
// which: 2 * part for the timestamp before a part, 2 * part + 1 for the one after it; the first one of a frame resets
// the pool, and the frame's last one says how many parts there are to read.
static void timer_mark(VkCommandBuffer cb, uint32_t which, int last) {
    VkCtx *c = vk_ctx();
    if (!G.timer_tried) {
        G.timer_tried = 1;
        VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                    .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                    .queryCount = 2 * FSR4FI_MAX_PARTS};
        if (!c->props.limits.timestampComputeAndGraphics ||
            vkCreateQueryPool(c->device, &qi, NULL, &G.timer) != VK_SUCCESS)
            G.timer = VK_NULL_HANDLE;
    }
    if (!G.timer) return;
    if (!which) vkCmdResetQueryPool(cb, G.timer, 0, 2 * FSR4FI_MAX_PARTS);
    vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, G.timer, which);
    if (last) G.timer_pending = (int)(which + 1) / 2;
}

// Part `part` of the frame in R into cb: its operations in the plan's order, each after a barrier.
static void record_part(VkCommandBuffer cb, int part) {
    const Fsr4fiPlan *p = &L.plan;
    // The caller's images by the plan's names: fsr4fi_caller_image says which one a name is on this frame.
    const int has_hudless = R.has_hudless;
    const VkImageLayout GEN = VK_IMAGE_LAYOUT_GENERAL;
    // this frame's copy of each of the plan's images: the HDR one for a picture image on an HDR frame
    const Img *img[FSR4FI_MAX_IMAGES];
    for (int i = 0; i < FSR4FI_MAX_IMAGES; i++)
        img[i] = fsr4fi_image_format(p, i, R.picture_format) != p->image[i].format ? &L.image_pq[i]
                                                                                           : &L.image[i];
    const Fsr4fiOp *ops = p->list[R.list];
    full_barrier(cb);   // the first timestamp after what was recorded and submitted before
    timer_mark(cb, 2 * (uint32_t)part, 0);
    for (int k = R.start[part]; k < R.start[part + 1]; k++) {
        const Fsr4fiOp *o = &ops[k];
        // every operation reads what the one before it wrote; the first one, what the caller recorded before us
        full_barrier(cb);
        if (o->op == FSR4FI_OP_CLEAR) {
            const VkClearColorValue zero = {{0}};
            const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(cb, img[o->a.image]->image, GEN, &zero, 1, &all);
        } else if (o->op == FSR4FI_OP_COPY) {
            // fsr4fi_plan_parse: the destination is one of the plan's images, the source one of them or a picture
            const uint8_t from = fsr4fi_caller_image(o->a.kind, has_hudless);
            const VkImage src = from == FSR4FI_IMAGE ? img[o->a.kind == FSR4FI_HUI ? p->ui_image : o->a.image]->image
                              : from == FSR4FI_HSCENE ? R.hudless_image : R.color_image;
            const VkImageCopy r = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0},
                                   {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {o->w, o->h, 1}};
            vkCmdCopyImage(cb, src, GEN, img[o->b.image]->image, GEN, 1, &r);
        } else {
            VkDescriptorImageInfo images[FSR4FI_MAX_BINDS];
            VkDescriptorBufferInfo buffers[FSR4FI_MAX_BINDS];
            VkWriteDescriptorSet writes[FSR4FI_MAX_BINDS];
            for (int i = 0; i < o->nbinds; i++) {
                const Fsr4fiRes res = o->bind[i].res;
                writes[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                                   .dstBinding = o->bind[i].binding, .descriptorCount = 1,
                                                   .descriptorType = (VkDescriptorType)o->bind[i].type};
                VkImageView view = VK_NULL_HANDLE;
                VkBuffer buffer = VK_NULL_HANDLE;
                VkDeviceSize at = 0, bytes = VK_WHOLE_SIZE;
                switch (fsr4fi_caller_image(res.kind, has_hudless)) {
                // one of the plan's own, or for HUI the one its standin line names (plan_parse: it is there)
                case FSR4FI_IMAGE: view = img[res.kind == FSR4FI_HUI ? p->ui_image : res.image]->view; break;
                case FSR4FI_HPRESENT: view = R.color; break;
                case FSR4FI_HDEPTH: view = R.depth; break;
                case FSR4FI_HMOTION: view = R.motion; break;
                case FSR4FI_HOUT: view = R.out; break;
                case FSR4FI_HSCENE: view = R.hudless; break;
                case FSR4FI_SCRATCH: buffer = L.scratch.buffer; break;
                case FSR4FI_WEIGHTS: buffer = L.weights.buffer; break;
                case FSR4FI_TENSOR: buffer = L.ubo.buffer, at = L.at_tensor, bytes = FSR4FI_TENSOR_BYTES; break;
                case FSR4FI_FRAME: buffer = L.ubo.buffer, at = L.at_frame, bytes = FSR4FI_FRAME_BYTES; break;
                case FSR4FI_DILATE: buffer = L.ubo.buffer, at = L.at_dilate, bytes = FSR4FI_DILATE_BYTES; break;
                case FSR4FI_SPLAT0: buffer = L.ubo.buffer, at = L.at_splat[0], bytes = FSR4FI_SPLAT_BYTES; break;
                case FSR4FI_SPLAT1: buffer = L.ubo.buffer, at = L.at_splat[1], bytes = FSR4FI_SPLAT_BYTES; break;
                case FSR4FI_SPLAT2: buffer = L.ubo.buffer, at = L.at_splat[2], bytes = FSR4FI_SPLAT_BYTES; break;
                default: buffer = L.ubo.buffer, at = L.at_fwdmv, bytes = FSR4FI_FWDMV_BYTES; break;   // FSR4FI_FWDMV
                }
                if (buffer) {
                    buffers[i] = (VkDescriptorBufferInfo){buffer, at, bytes};
                    writes[i].pBufferInfo = &buffers[i];
                } else {
                    images[i] = (VkDescriptorImageInfo){VK_NULL_HANDLE, view, GEN};
                    writes[i].pImageInfo = &images[i];
                }
            }
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, L.pipe[o->pipe].pipeline);
            G.push(cb, VK_PIPELINE_BIND_POINT_COMPUTE, L.pipe[o->pipe].layout, 0, (uint32_t)o->nbinds, writes);
            vkCmdDispatch(cb, o->grid[0], o->grid[1], o->grid[2]);
        }
    }
    full_barrier(cb);   // what is recorded next reads what this part wrote; after the last part, the made frame
    timer_mark(cb, 2 * (uint32_t)part + 1, part == R.n - 1);
}

int vk_fsr4fi_generate(VkCommandBuffer cb, const VkFiInputs *in, VkFormat picture_format, VkImage color_image,
                       VkImageView color, VkImage hudless_image, VkImageView hudless, VkImageView out, uint32_t width,
                       uint32_t height, float pq_peak_nits, int parts) {
    R.n = 1;
    if (!vk_fsr4fi_wanted()) return 0;
    if (!in || !in->valid || !in->depth || !in->motion || !color_image || !color || !out) return 0;
    if (!width || !height || !in->render_width || !in->render_height) return 0;
    if (hudless && !hudless_image) hudless = VK_NULL_HANDLE;

    int state = __atomic_load_n(&G.state, __ATOMIC_ACQUIRE);
    if (state == ST_IDLE) {
        // The worker reads the pack's plan for this frame's size, once: a later change of the output size leaves
        // the frames to the built-in interpolation (SAY_SIZE) until the game starts again.
        G.load_w = width, G.load_h = height;
        __atomic_store_n(&G.cancel, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&G.state, ST_LOADING, __ATOMIC_RELEASE);
        G.worker = plat_thread_new(worker, NULL, "fsr4fi-load");
        if (!G.worker) {
            __atomic_store_n(&G.state, ST_FAILED, __ATOMIC_RELEASE);
            rt_log("fsr4fi: the loading thread was not started: the built-in interpolation runs");
            return 0;
        }
        state = ST_LOADING;
    }
    const int ready = state == ST_READY;
    if (!ready) say(SAY_LOADING, "the pack's pipelines are being built");
    int size_ok = 0;
    if (ready) {   // fsr4fi_frame_fits says why each of these is needed
        const int fits = fsr4fi_frame_fits(&L.plan, width, height, in->render_width, in->render_height,
                                           (uint32_t)picture_format);
        if (fits == FSR4FI_OTHER_SIZE)
            say(SAY_SIZE, "the picture is %ux%u and the plan read (%s) is for %ux%u: a plan is read for the first "
                "frame's size, so after a change of output size the game must start again%s%s", width, height,
                L.plan_name, L.plan.out_w, L.plan.out_h, L.sizes[0] ? "; the pack has plans for " : "", L.sizes);
        else if (fits == FSR4FI_OTHER_SHAPE)
            say(SAY_SHAPE, "the 3D (%ux%u) is not the picture's shape (%ux%u)", in->render_width, in->render_height,
                width, height);
        else if (fits == FSR4FI_OTHER_FORMAT)
            say(SAY_FORMAT, "the picture's format is %d, not one the passes take (%d, or %d for an HDR picture)",
                (int)picture_format, (int)FSR4FI_PICTURE_FORMAT, (int)FSR4FI_PICTURE_FORMAT_PQ);
        size_ok = fits == FSR4FI_FITS;
        if (size_ok && picture_format == (VkFormat)FSR4FI_PICTURE_FORMAT_PQ && !L.have_pq) {
            say(SAY_NOPQ, "the HDR picture's format (%d) cannot be a storage and sampled image here",
                (int)picture_format);
            size_ok = 0;
        }
    }
    // The camera's step from the frame before is the upscaler's own, absent on the frame its history restarts on
    // (fsr4fi_consts.h, "the camera steps", has the rules). One that cannot be inverted makes the frame a restart.
    const double *to_prev = in->has_to_prev ? in->to_prev : NULL;
    uint8_t fwdmv[FSR4FI_FWDMV_BYTES];
    const int follows = fsr4fi_follows(&G.seq, in->sequence);
    const int camera_ok = fsr4fi_cam_block(&G.cam, follows, to_prev, width, height, fwdmv);
    if (!camera_ok && ready && size_ok) say(SAY_CAMERA, "a frame's camera step could not be inverted");
    const Fsr4fiStep step = fsr4fi_step(&G.seq, ready, size_ok, in->reset || !camera_ok, hudless != VK_NULL_HANDLE,
                                        in->sequence, (uint32_t)picture_format);
    fsr4fi_cam_next(&G.cam, step.record, to_prev, camera_ok);
    // Where the frames went, one line every WHY_EVERY offered frames, and only when some were not generated.
    enum { WHY_EVERY = 600 };
    G.why[step.why]++;
    if (++G.why_n >= WHY_EVERY) {
        if (G.why[FSR4FI_WHY_MADE] != G.why_n)
            rt_log("fsr4fi: of the last %u frames with depth and motion %u were generated; the others: pipelines not "
                   "built %u, not fitting the pack %u, after a frame that was not recorded %u, after a frame without "
                   "depth and motion %u, the upscaler's history restarted or no camera step %u, the picture before "
                   "the HUD came or went %u, the pictures' format changed %u", G.why_n, G.why[FSR4FI_WHY_MADE],
                   G.why[FSR4FI_WHY_UNREADY], G.why[FSR4FI_WHY_SIZE], G.why[FSR4FI_WHY_FIRST], G.why[FSR4FI_WHY_GAP],
                   G.why[FSR4FI_WHY_UPSCALER], G.why[FSR4FI_WHY_HUD], G.why[FSR4FI_WHY_FORMAT]);
        memset(G.why, 0, sizeof G.why), G.why_n = 0;
    }
    if (!step.record) return 0;

    const Fsr4fiPlan *p = &L.plan;
    // The copy from the staging buffers goes into the first recorded frame; at the next one it is done, since
    // vk_framegen.c record waited for the fence of everything it submitted before calling here, and the two buffers
    // go. dropped is 0: the command buffer the copy is in (cb, record's S.cb) is always submitted (fsr4fi_stage_next).
    const int stage = fsr4fi_stage_next(G.stage, 1, 0);
    if (G.stage == FSR4FI_STAGE_WAITING) upload(cb);
    if (stage == FSR4FI_STAGE_FREED && G.stage == FSR4FI_STAGE_IN_FLIGHT) {
        VkCtx *c = vk_ctx();
        Buf *const stages[] = {&L.weights_stage, &L.data_stage};
        for (int i = 0; i < 2; i++) {
            if (stages[i]->buffer) vmaDestroyBuffer(c->vma, stages[i]->buffer, stages[i]->alloc);
            memset(stages[i], 0, sizeof *stages[i]);   // destroy_loaded skips a null buffer
        }
    }
    G.stage = stage;
    const Fsr4fiFrame f = {.render_w = in->render_width, .render_h = in->render_height, .out_w = width, .out_h = height,
                           .reset = step.reset, .has_hudless = hudless != VK_NULL_HANDLE,
                           .count = (uint32_t)step.count,
                           .pq_peak_nits = picture_format == (VkFormat)FSR4FI_PICTURE_FORMAT_PQ ? pq_peak_nits : 0.0f};
    uint8_t *const ubo = L.ubo.map;
    fsr4fi_frame_block(&f, ubo + L.at_frame);
    fsr4fi_dilate_block(&f, ubo + L.at_dilate);
    for (int i = 0; i < 3; i++) fsr4fi_splat_block(&f, i, ubo + L.at_splat[i]);
    memcpy(ubo + L.at_fwdmv, fwdmv, sizeof fwdmv);
    vmaFlushAllocation(vk_ctx()->vma, L.ubo.alloc, 0, VK_WHOLE_SIZE);

    // The caller's images by the plan's names, kept for the parts recorded after this one
    R.list = step.list, R.has_hudless = hudless != VK_NULL_HANDLE, R.picture_format = (uint32_t)picture_format;
    R.color_image = color_image, R.color = color, R.hudless_image = hudless_image, R.hudless = hudless, R.out = out;
    R.depth = in->depth, R.motion = in->motion;
    // In parts only a frame the caller shows: on a restart its own interpolation writes `out` after these operations
    // in the same command buffer, which a later part would then write over.
    R.n = step.generated && parts > 1 ? fsr4fi_parts(p, step.list, parts, R.start) : 1;
    if (R.n == 1) R.start[0] = 0, R.start[1] = p->nops[step.list];
    timer_read();
    record_part(cb, 0);
    // A restart frame has no frame before it to stand between: the passes ran, which gives the next frame its history,
    // and the caller's own interpolation makes this one.
    if (!step.generated) return 0;
    if (!G.made++)
        rt_log("fsr4fi: making the 2x frames at %ux%u from %ux%u depth and motion%s", width, height, in->render_width,
               in->render_height, hudless ? ", on the picture before the HUD" : "");
    return 1;
}

int vk_fsr4fi_parts_left(void) { return R.n - 1; }

void vk_fsr4fi_restart(void) { G.seq.have_last = 0, R.n = 1; }

void vk_fsr4fi_part(VkCommandBuffer cb, int part) {
    if (part > 0 && part < R.n) record_part(cb, part);
}

void vk_fsr4fi_release(void) {   // device idle, before it goes away
    if (G.worker) {
        __atomic_store_n(&G.cancel, 1, __ATOMIC_RELEASE);
        plat_thread_join(G.worker);
    }
    destroy_loaded();
    if (G.timer_frames)
        rt_log("fsr4fi: the passes took %.1f ms a frame on the GPU (%u frames, the longest %.1f ms)",
               G.timer_ms / G.timer_frames, G.timer_frames, G.timer_longest);
    if (G.timer && vk_ctx() && vk_ctx()->device) vkDestroyQueryPool(vk_ctx()->device, G.timer, NULL);
    memset(&G, 0, sizeof G);
    memset(&R, 0, sizeof R);
}
