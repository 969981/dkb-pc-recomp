// SPDX-License-Identifier: GPL-3.0-or-later
// Intel XeSS Super Resolution in place of the game's upscaler (upscaler = xess, Windows), next to DLSS (vk_dlss.c),
// FSR 3.1 (vk_fsr3.c) and FSR 4 (vk_fsr4.c). Nothing of Intel's is built in: libxess.dll from the XeSS SDK
// (https://github.com/intel/xess releases, bin/libxess.dll) is loaded at run time from the executable's folder, as
// vk_fsr4.c loads AMD's library. Without it, or when it fails, upscaler = xess logs one line and FSR 3.1 runs
// (vk_fsr3_wanted). XeSS runs on any GPU with the Vulkan features it asks for (Intel Arc natively, others through its
// DP4a path); it asks for VK_EXT_mutable_descriptor_type, which vk_device.c enables where the device has it.
//
// The inputs are DLSS's (vk_dlss.c vk_temporal_inputs), turned by FSR 4's input pass (vk_fsr4_prep) into what the
// library reads well at the render size: the colour as RGBA16F, the depth as 1 - d in R32F (XESS_INIT_FLAG_INVERTED_DEPTH)
// and the camera motion vectors in render pixels towards the frame before, which is XeSS's own convention (its SR
// developer guide, "Motion Vectors"). The jitter is the viewport offset the scene was drawn with, in render pixels, as
// DLSS takes it. The library writes an RGBA16F picture at the output size, and FSR 3.1's output pass (vk_fsr3_io_out)
// puts it into the game's output image.
//
// The few declarations below restate the parts of XeSS's C ABI (xess.h, xess_vk.h of SDK 3.0) this file calls; Intel's
// headers are not copied. The structs are packed to 8 bytes there, which is their natural layout here.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cfg.h"
#include "host.h"
#include "nvn_api.h"
#include "platform/platform.h"
#include "vk.h"
#include "vk_rec.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef struct XessCtx *XessHandle;
typedef struct { uint32_t x, y; } Xess2d;
typedef struct { uint16_t major, minor, patch, reserved; } XessVersion;
typedef struct {
    VkImageView imageView;
    VkImage image;
    VkImageSubresourceRange subresourceRange;
    VkFormat format;
    unsigned int width, height;
} XessImage;
typedef struct {
    XessImage color, velocity, depth, exposure, responsive, output;
    float jitterX, jitterY, exposureScale;
    uint32_t resetHistory, inputWidth, inputHeight;
    Xess2d colorBase, velocityBase, depthBase, responsiveBase, reserved0, outputBase;
} XessExec;
typedef struct {
    Xess2d outputResolution;
    int qualitySetting;
    uint32_t initFlags, creationNodeMask, visibleNodeMask;
    VkDeviceMemory tempBufferHeap;
    uint64_t bufferHeapOffset;
    VkDeviceMemory tempTextureHeap;
    uint64_t textureHeapOffset;
    VkPipelineCache pipelineCache;
} XessInit;
enum { XESS_OK = 0, XESS_INVERTED_DEPTH = 1 << 1, XESS_LDR_INPUT_COLOR = 1 << 6 };
enum { XESS_ULTRA_PERFORMANCE = 100, XESS_PERFORMANCE, XESS_BALANCED, XESS_QUALITY, XESS_ULTRA_QUALITY, XESS_ULTRA_QUALITY_PLUS, XESS_AA };
typedef void (*XessLog)(const char *message, int level);

#define GRAVE 4

typedef struct {
    VkImage image;
    VmaAllocation alloc;
    VkImageView view;
    VkFormat format;
    uint32_t width, height;
    int laid_out;
} Img;

typedef struct {
    XessHandle h;
    uint32_t width, height;   // its output
    int ldr;
    float max_ratio;          // the most output over render size its preset takes
} Context;

static struct {
    int state;   // 0 not tried, 1 loaded, -1 not available
    HMODULE lib;
    int (*version)(XessVersion *);
    int (*create)(VkInstance, VkPhysicalDevice, VkDevice, XessHandle *);
    int (*init)(XessHandle, const XessInit *);
    int (*execute)(XessHandle, VkCommandBuffer, const XessExec *);
    int (*destroy)(XessHandle);
    int (*set_log)(XessHandle, int, XessLog);
    int (*build)(XessHandle, VkPipelineCache, bool, uint32_t);
    XessHandle early;   // made at the load, its pipelines built in the background for the first context
    Context context;
    struct { XessHandle h; uint64_t fence; } grave[GRAVE];   // old contexts, until the submission that may use them is done
    Img color, depth, motion, output;
    int passes;
    int failed;
    uint64_t frames, temporal, resets;
} X;

static PlatMutex load_lock = PLAT_MUTEX_INIT;

static uint64_t frames_now(void) { return __atomic_load_n(&gfx_counters.frames, __ATOMIC_RELAXED); }

static void on_log(const char *message, int level) {
    if (level >= 2) rt_log("xess: Intel's %s: %s", level >= 3 ? "error" : "warning", message ? message : "");
}

// libxess.dll in the executable's folder. 1 when XeSS can run here; the log says why not otherwise. Once.
static int load(void) {
    char path[1280];
    if (!plat_exe_path(path, sizeof path - 16)) return rt_log("xess: the executable's folder is unknown; FSR 3.1 runs instead"), 0;
    char *sep = plat_last_sep(path);
    if (!sep) return 0;
    strcpy(sep + 1, "libxess.dll");
    if (!plat_file_exists(path))
        return rt_log("xess: no libxess.dll beside dkb.exe (bin/libxess.dll of Intel's XeSS SDK, docs/dkb-dlss.md); "
                      "FSR 3.1 runs instead"), 0;
    wchar_t wide[1280];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 1280)) return 0;
    X.lib = LoadLibraryExW(wide, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!X.lib) return rt_log("xess: %s was not loaded (Windows error %lu); FSR 3.1 runs instead", path, GetLastError()), 0;
#define SYM(f, name) (*(void **)&X.f = (void *)GetProcAddress(X.lib, name))
    int ok = SYM(version, "xessGetVersion") && SYM(create, "xessVKCreateContext") && SYM(init, "xessVKInit") &&
             SYM(execute, "xessVKExecute") && SYM(destroy, "xessDestroyContext") && SYM(set_log, "xessSetLoggingCallback") &&
             SYM(build, "xessVKBuildPipelines");
#undef SYM
    XessVersion v = {0};
    if (ok) X.version(&v);
    // The structs above are those of XeSS SR 1.3 to 2.x; another major version may have changed them.
    if (!ok || !((v.major == 1 && v.minor >= 3) || v.major == 2)) {
        if (ok) rt_log("xess: %s is XeSS SR %u.%u.%u, not 1.3 to 2.x; FSR 3.1 runs instead", path, v.major, v.minor, v.patch);
        else rt_log("xess: %s lacks XeSS's Vulkan entry points; FSR 3.1 runs instead", path);
        FreeLibrary(X.lib), X.lib = NULL;
        return 0;
    }
    rt_log("xess: loaded %s, XeSS SR %u.%u.%u", path, v.major, v.minor, v.patch);
    return 1;
}

static int usable(void) {
    if (__atomic_load_n(&X.state, __ATOMIC_ACQUIRE)) return X.state > 0;
    if (!vk_ctx()) return 0;
    plat_mutex_lock(&load_lock);
    if (!X.state) __atomic_store_n(&X.state, load() ? 1 : -1, __ATOMIC_RELEASE);
    plat_mutex_unlock(&load_lock);
    return X.state > 0;
}

// The setting is read once a frame (the draws ask for it thousands of times).
int vk_xess_wanted(void) {
    static uint64_t seen = ~0ull;
    static int chosen;
    uint64_t f = frames_now();
    if (f != __atomic_load_n(&seen, __ATOMIC_RELAXED)) {
        __atomic_store_n(&chosen, !strcmp(cfg_value("DKB_UPSCALER"), "xess"), __ATOMIC_RELAXED);
        __atomic_store_n(&seen, f, __ATOMIC_RELAXED);
    }
    return __atomic_load_n(&chosen, __ATOMIC_RELAXED) && !__atomic_load_n(&X.failed, __ATOMIC_RELAXED) && usable();
}

static int fail(const char *why) {
    if (!__atomic_load_n(&X.failed, __ATOMIC_RELAXED)) rt_log("xess: %s; FSR 3.1 runs", why);
    __atomic_store_n(&X.failed, 1, __ATOMIC_RELAXED);
    return 0;
}

// ---- contexts: one per output size; an old one goes once no submission can use it
//
// Every call into XeSS is made on the replay thread (the guide wants one thread), and those that may submit, wait or
// destroy (xessVKInit uploads its weights through a queue of our device) hold vk_queue_lock, as the recorder and the
// presenter do.

// Once a frame while XeSS is chosen (vk_dlss.c vk_temporal_idle_tick, the replay thread). The first one makes a
// context whose pipelines build on Intel's threads, long before the first scene to upscale, so the first xessVKInit
// does not stall a frame for most of a second (782 ms without it on an RTX 5060 Ti, 9 ms with it).
void vk_xess_tick(void) {
    static int done;
    if (done || X.state <= 0) return;
    done = 1;
    VkCtx *c = vk_ctx();
    vk_queue_lock();
    if (X.create(c->instance, c->phys, c->device, &X.early) == XESS_OK && X.early) {
        X.set_log(X.early, 2, on_log);
        if (X.build(X.early, VK_NULL_HANDLE, false, XESS_INVERTED_DEPTH) != XESS_OK) X.destroy(X.early), X.early = NULL;
    } else X.early = NULL;
    vk_queue_unlock();
}

static void sweep(void) {
    uint64_t done = vk_sync_fence_done();
    for (int i = 0; i < GRAVE; i++)
        if (X.grave[i].h && X.grave[i].fence <= done) {
            vk_queue_lock();
            X.destroy(X.grave[i].h), X.grave[i].h = NULL;
            vk_queue_unlock();
        }
}

static int retire(uint64_t fence) {
    if (!X.context.h) return 1;
    int slot = 0;
    while (slot < GRAVE && X.grave[slot].h) slot++;
    if (slot == GRAVE) return 0;
    X.grave[slot].h = X.context.h, X.grave[slot].fence = fence;
    X.context.h = NULL;
    return 1;
}

// The presets of XeSS SR 1.3 and later with the most output over render size each takes when the render size moves (the
// SR guide, "Dynamic Input Resolution": from 1.0 up to its maximum). The game's dynamic resolution moves the render size,
// so a context is given the first preset whose range covers this frame's ratio, and is made again (vk_xess_record)
// when a later frame goes past it.
static const struct { int preset; float max; } presets[] = {
    {XESS_ULTRA_QUALITY, 1.5f}, {XESS_QUALITY, 1.7f}, {XESS_BALANCED, 2.0f}, {XESS_PERFORMANCE, 2.3f},
    {XESS_ULTRA_PERFORMANCE, 3.0f},
};

static int preset_for(float ratio) {
    int i = 0;
    while (i < (int)(sizeof presets / sizeof *presets) - 1 && ratio > presets[i].max + 1e-3f) i++;
    return i;
}

// A context for outputs of w x h. xessVKInit builds XeSS's pipelines: the first one takes a moment.
static int make_context(uint32_t w, uint32_t h, float ratio, int ldr) {
    VkCtx *c = vk_ctx();
    XessHandle hd = X.early;   // its pipelines were built for the flags without LDR colour
    X.early = NULL;
    int r = XESS_OK, p = preset_for(ratio);
    vk_queue_lock();
    if (hd && ldr) X.destroy(hd), hd = NULL;
    if (!hd) r = X.create(c->instance, c->phys, c->device, &hd);
    if (r == XESS_OK && hd) {
        X.set_log(hd, 2, on_log);
        XessInit in = {.outputResolution = {w, h}, .qualitySetting = presets[p].preset,
                       .initFlags = XESS_INVERTED_DEPTH | (ldr ? XESS_LDR_INPUT_COLOR : 0)};
        uint64_t t0 = kern_now_ns();
        r = X.init(hd, &in);
        if (r == XESS_OK)
            rt_log("xess: context for %ux%u, quality preset %d (output over render size %.2f, up to %.1f)%s, made in %.0f ms",
                   w, h, in.qualitySetting, (double)ratio, (double)presets[p].max, ldr ? ", LDR colour" : "",
                   (double)(kern_now_ns() - t0) / 1e6);
        else rt_log("xess: xessVKInit failed (%d)", r), X.destroy(hd), hd = NULL;
    } else rt_log("xess: xessVKCreateContext failed (%d)", r), hd = NULL;
    vk_queue_unlock();
    if (!hd) return 0;
    X.context = (Context){hd, w, h, ldr, presets[p].max};
    return 1;
}

// ---- images

static void drop_image(Img *t) {
    if (t->view) vk_defer_view(t->view);
    if (t->image) vk_defer_image(t->image, t->alloc);
    memset(t, 0, sizeof *t);
}

static int make_image(Img *t, VkFormat format, uint32_t width, uint32_t height) {
    VkCtx *c = vk_ctx();
    drop_image(t);
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format,
                            .extent = {width, height, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(c->vma, &ci, &ai, &t->image, &t->alloc, NULL) != VK_SUCCESS) return t->image = VK_NULL_HANDLE, 0;
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = t->image,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(c->device, &vi, NULL, &t->view) != VK_SUCCESS) return t->view = VK_NULL_HANDLE, 0;
    t->format = format, t->width = width, t->height = height;
    return 1;
}

static int images(uint32_t w, uint32_t h, uint32_t ow, uint32_t oh) {
    if (!X.color.image || X.color.width != w || X.color.height != h) {
        if (!make_image(&X.color, VK_FORMAT_R16G16B16A16_SFLOAT, w, h) || !make_image(&X.depth, VK_FORMAT_R32_SFLOAT, w, h) ||
            !make_image(&X.motion, VK_FORMAT_R16G16_SFLOAT, w, h))
            return drop_image(&X.color), drop_image(&X.depth), drop_image(&X.motion), 0;
    }
    if (!X.output.image || X.output.width != ow || X.output.height != oh)
        if (!make_image(&X.output, VK_FORMAT_R16G16B16A16_SFLOAT, ow, oh)) return drop_image(&X.output), 0;
    return 1;
}

static XessImage image_info(const Img *t, uint32_t w, uint32_t h) {
    return (XessImage){t->view, t->image, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}, t->format, w, h};
}

static VkImageMemoryBarrier2 barrier(const Img *t, VkAccessFlags2 src, VkAccessFlags2 dst, VkImageLayout from, VkImageLayout to) {
    return (VkImageMemoryBarrier2){.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                   .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = src,
                                   .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .dstAccessMask = dst,
                                   .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = t->image,
                                   .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
}

static void barriers(VkCommandBuffer cb, const VkImageMemoryBarrier2 *b, uint32_t n) {
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = n, .pImageMemoryBarriers = b};
    vkCmdPipelineBarrier2(cb, &di);
}

static VkImageView view_of(VkImage img, VkFormat fmt, VkImageUsageFlags usage) {
    VkImageViewUsageCreateInfo u = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, .usage = usage};
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .pNext = &u, .image = img,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView v = VK_NULL_HANDLE;
    return vkCreateImageView(vk_ctx()->device, &vi, NULL, &v) == VK_SUCCESS ? v : VK_NULL_HANDLE;
}

// Float and _SRGB colour is linear to the library; a UNORM one is taken as perceptual (LDR) colour.
static int ldr_format(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
        return 1;
    default:
        return 0;
    }
}

// The game's upscaler runs for this frame after the inputs were made: the jitter and the camera are reset for the next
// one. -1 when the motion pass may have bound its own pipeline (the caller binds the game's again), else 0.
static int give_up(VkTemporalIn *t, uint32_t w, uint32_t h, uint32_t ow) {
    int bound = t->temporal;
    t->temporal = 0;
    vk_temporal_done(t, w, h, ow);
    return bound ? -1 : 0;
}

int vk_xess_record(VkCommandBuffer cb, uint64_t fence, const VkTexImage *in, const VkTexImage *out) {
    if (!vk_xess_wanted()) return 0;
    uint32_t w = in->width, h = in->height, ow = out->width, oh = out->height;
    if (w < 32 || h < 32 || w > ow || h > oh) {
        static int logged;
        if (!logged++) rt_log("xess: unsupported size %ux%u -> %ux%u: the game's upscaler runs for it", w, h, ow, oh);
        return 0;
    }
    if (!X.passes) {   // FSR 4's input pass and FSR 3.1's output pass, once (here: the thread that records)
        X.passes = vk_fsr3_io_init() && vk_fsr4_prep_init() ? 1 : -1;
        if (X.passes < 0) fail("the input and output passes could not be made (no push descriptors?)");
    }
    if (X.passes < 0) return 0;
    sweep();
    VkImageView iv = view_of(in->image, in->format, VK_IMAGE_USAGE_SAMPLED_BIT);
    VkImageView ov = view_of(out->image, out->format, VK_IMAGE_USAGE_STORAGE_BIT);
    vk_defer_view(iv), vk_defer_view(ov);   // views of the game's images for this frame only
    if (!iv || !ov) return fail("no sampled view of the input or storage view of the output");
    VkTemporalIn t;
    if (!vk_temporal_inputs(cb, w, h, ow, oh, 0, &t)) return fail("its motion-vector image could not be made");
    if (!t.temporal || t.depth_level || t.depth_layer) return give_up(&t, w, h, ow);
    int reset_ctx = 0;
    const int ldr = ldr_format(in->format);
    const float ratio = (float)ow / (float)w;
    if (!X.context.h || X.context.width != ow || X.context.height != oh || X.context.ldr != ldr ||
        ratio > X.context.max_ratio + 1e-3f) {
        if (!retire(fence)) return give_up(&t, w, h, ow);   // every old context still in flight: try again next frame
        if (!make_context(ow, oh, ratio, ldr)) {
            fail("its context could not be made");
            return give_up(&t, w, h, ow);
        }
        reset_ctx = 1;
    }
    if (!images(w, h, ow, oh)) {
        fail("its images could not be made");
        return give_up(&t, w, h, ow);
    }

    const VkImageLayout GEN = VK_IMAGE_LAYOUT_GENERAL, RO = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkAccessFlags2 any = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    Img *all[4] = {&X.color, &X.depth, &X.motion, &X.output};
    VkImageMemoryBarrier2 b[4];
    for (int i = 0; i < 4; i++) {
        b[i] = barrier(all[i], any, any, all[i]->laid_out ? GEN : VK_IMAGE_LAYOUT_UNDEFINED, GEN);
        all[i]->laid_out = 1;
    }
    barriers(cb, b, 4);
    vk_fsr4_prep(cb, iv, t.depth, t.mv, w, h, X.color.view, X.depth.view, X.motion.view);
    // XeSS reads its inputs in SHADER_READ_ONLY_OPTIMAL and writes its output in GENERAL (xess_vk.h)
    for (int i = 0; i < 3; i++) b[i] = barrier(all[i], VK_ACCESS_2_MEMORY_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT, GEN, RO);
    b[3] = barrier(&X.output, any, any, GEN, GEN);
    barriers(cb, b, 4);

    const int reset = t.reset || reset_ctx;
    XessExec e = {.color = image_info(&X.color, w, h), .velocity = image_info(&X.motion, w, h),
                  .depth = image_info(&X.depth, w, h), .output = image_info(&X.output, ow, oh),
                  .jitterX = t.jx, .jitterY = t.jy, .exposureScale = 1.0f, .resetHistory = (uint32_t)reset,
                  .inputWidth = w, .inputHeight = h};
    rec_drain();   // Intel records into cb on this thread: everything queued for the recorder first
    int r = X.execute(X.context.h, cb, &e);

    for (int i = 0; i < 3; i++) b[i] = barrier(all[i], VK_ACCESS_2_SHADER_READ_BIT, any, RO, GEN);
    b[3] = barrier(&X.output, any, any, GEN, GEN);
    barriers(cb, b, 4);
    if (r != XESS_OK) {
        char why[48];
        snprintf(why, sizeof why, "xessVKExecute failed (%d)", r);
        fail(why);
        give_up(&t, w, h, ow);
        return -1;
    }
    vk_fsr3_io_out(cb, X.output.view, ov, ow, oh);   // the caller's full barrier follows
    t.reset = reset;
    vk_temporal_done(&t, w, h, ow);
    vk_fsr3fi_note_picture(cb, out);   // the picture before the game's HUD, for FSR 3.1's frame interpolation
    X.frames++, X.temporal++, X.resets += (uint64_t)reset;
    if (X.frames == 1 || X.frames % 1800 == 0)
        rt_log("xess: %llu frames, %llu resets; %ux%u -> %ux%u, jitter %+.3f %+.3f px of %u phases",
               (unsigned long long)X.frames, (unsigned long long)X.resets, w, h, ow, oh, t.jx, t.jy, t.phases);
    return 1;
}

// ponytail: the images and the context stay while another upscaler is chosen (no idle release as FSR 4 has); they go
// at the device's release. Add vk_temporal_idle_tick's rule if switching away from XeSS should give the VRAM back.
void vk_xess_release(void) {   // device idle
    VkCtx *c = vk_ctx();
    if (X.state > 0) rt_log("xess: %llu frames, %llu resets", (unsigned long long)X.frames, (unsigned long long)X.resets);
    vk_queue_lock();
    for (int i = 0; i < GRAVE; i++)
        if (X.grave[i].h) X.destroy(X.grave[i].h), X.grave[i].h = NULL;
    if (X.context.h) X.destroy(X.context.h);
    if (X.early) X.destroy(X.early), X.early = NULL;
    vk_queue_unlock();
    X.context = (Context){0};
    Img *all[4] = {&X.color, &X.depth, &X.motion, &X.output};
    for (int i = 0; i < 4; i++) {
        if (c && all[i]->view) vkDestroyImageView(c->device, all[i]->view, NULL);
        if (c && all[i]->image) vmaDestroyImage(c->vma, all[i]->image, all[i]->alloc);
        memset(all[i], 0, sizeof *all[i]);
    }
    X.passes = 0;
}
#else
int vk_xess_wanted(void) { return 0; }
void vk_xess_tick(void) {}
int vk_xess_record(VkCommandBuffer cb, uint64_t fence, const VkTexImage *in, const VkTexImage *out) {
    (void)cb, (void)fence, (void)in, (void)out;
    return 0;
}
void vk_xess_release(void) {}
#endif
