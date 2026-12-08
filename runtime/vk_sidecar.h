// Output-resolution Vulkan sidecar render-target pool for pre-tonemap temporal upscaling.
// Allocates host-only VkImages (never mutating aliased NVN guest pools), gated by
// vkGetPhysicalDeviceFormatProperties and keyed to handle guest pool aliasing and resize cleanly.
#pragma once

struct VkTexImage;

typedef enum {
    VK_UPSCALE_STAGE_PRE = 0,
    VK_UPSCALE_STAGE_POST = 1,
    VK_UPSCALE_STAGE_UI = 2,
} VkUpscaleStage;

typedef struct {
    VkImage guest_image;
    uint64_t addr;
    VkFormat format;
    uint32_t in_w, in_h;
    uint32_t out_w, out_h;
    uint32_t levels, layers;
    VkImageAspectFlags aspect;
    uint8_t want_storage;
} VkSidecarKey;

// Single runtime gate for the split-resolution pre-tonemap DLSS pipeline.
int vk_pre_tonemap_active(void);
int vk_pre_tonemap_dof_post(void);

// Compute scaled output extent proportionally from (in_dim, scene_dim, out_dim), clamped >= 1.
uint32_t vk_sidecar_scale_dim(uint32_t dim, uint32_t scene_dim, uint32_t out_dim);

// Compute the mip count appropriate for output dimensions (keeping >= levels requested).
uint32_t vk_sidecar_mip_levels(uint32_t in_levels, uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h);

// Acquire or reuse a sidecar VkImage described by key, populating *out_tex (if non-NULL). Returns 1 on success.
int vk_sidecar_acquire(const VkSidecarKey *key, struct VkTexImage *out_tex);

// Acquire the dedicated linear HDR output sidecar (VK_FORMAT_R16G16B16A16_SFLOAT, storage-capable) for DLSS.
int vk_sidecar_dlss_hdr_output(uint32_t out_w, uint32_t out_h, struct VkTexImage *out_tex);

// Return a cached VkImageView for a live sidecar VkImage. Returns VK_NULL_HANDLE on failure.
VkImageView vk_sidecar_view(VkImage sidecar_image, VkImageViewType view_type, VkFormat format,
                            VkImageAspectFlags aspect, uint32_t base_mip, uint32_t mip_count,
                            uint32_t base_layer, uint32_t layer_count);

// Variant with explicit 4-component NVN texture swizzle selectors.
VkImageView vk_sidecar_view_swz(VkImage sidecar_image, VkImageViewType view_type, VkFormat format,
                                VkImageAspectFlags aspect, uint32_t base_mip, uint32_t mip_count,
                                uint32_t base_layer, uint32_t layer_count, const uint8_t swz[4]);

// Advance and return the monotonic epoch identifying sidecars written during the current frame's STAGE_POST_UPSCALE.
uint64_t vk_sidecar_begin_post_epoch(void);

// Mark a sidecar image as written during post_epoch for guest_gen so downstream STAGE_POST_UPSCALE reads resolve to it.
void vk_sidecar_mark_post(VkImage sidecar_image, uint64_t post_epoch, uint32_t guest_gen);

// Find a sidecar written during post_epoch matching guest_tex's handle/addr/format/size/guest_gen and scaled to (scene->out).
int vk_sidecar_find_post(const struct VkTexImage *guest_tex, uint64_t post_epoch, uint32_t scene_w, uint32_t scene_h,
                         uint32_t out_w, uint32_t out_h, struct VkTexImage *out_tex);

// Monotonic generation bumped on sidecar invalidation and post-stage transitions so descriptor memos drop stale entries.
uint32_t vk_sidecar_gen(void);

// Monotonic generation bumped on swapchain/device teardown or active scene image destruction.
uint32_t vk_sidecar_teardown_gen(void);

// Record the active scene VkImage for invalidation on destruction and return the current teardown generation.
uint32_t vk_sidecar_set_active_scene(VkImage scene_image);

// Transition a newly created sidecar from VK_IMAGE_LAYOUT_UNDEFINED to VK_IMAGE_LAYOUT_GENERAL once before first use.
void vk_sidecar_ensure_general(VkCommandBuffer cb, VkImage sidecar_image);

// Emit an image memory barrier across all mips/layers of image.
void vk_sidecar_barrier(VkCommandBuffer cb, VkImage image, VkImageAspectFlags aspect, VkImageLayout old_layout,
                        VkImageLayout new_layout, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                        VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access);

// Retire all sidecars associated with a destroyed guest VkImage (deferred until GPU work completes).
void vk_sidecar_image_gone(VkImage guest_image);

// Retire all cached sidecars cleanly (deferred destruction) on window resize, display mode change, or swapchain rebuild.
void vk_sidecar_invalidate(void);

// Destroy all sidecars immediately at device shutdown (must be called after vkDeviceWaitIdle).
void vk_sidecar_release(void);
