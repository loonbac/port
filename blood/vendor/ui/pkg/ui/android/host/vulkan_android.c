// C23 Vulkan 1.1 `VK_KHR_android_surface` renderer for `ui.android`.
//
// Loads `libvulkan.so` lazily on `create` (no link-time `-lvulkan` or Vulkan prototypes),
// unpacks geometry records via portable IEEE-754 binary16 decoding (avoiding
// soft-float `__gnu_h2f_ieee` on API 28 and GPU float16 extensions) into 144-byte
// per-instance `VkQuadGpu` vertices, and draws them with embedded Vulkan 1.1 SPIR-V.
//
// Synchronisation contract:
// - `BLOOD_VK_FRAMES` (2) frame slots each own a command pool, primary command buffer,
//   `image_available` semaphore, signaled-on-create `in_flight` fence, unsignaled
//   `acquire_fence` (paired with `vkAcquireNextImageKHR` so recovery/teardown never
//   destroy `image_available` while an async acquire signal is pending), and persistently
//   mapped host-visible/coherent vertex buffer.
// - Scratch partitioning, vertex buffer growth, and scene upload happen after
//   `vkWaitForFences(in_flight)` and before `vkAcquireNextImageKHR`, so OOM never strands
//   an acquired image or semaphore.
// - `in_flight` is reset only immediately before `vkQueueSubmit`, after command recording
//   succeeds; `OUT_OF_DATE` or timeout on acquire leaves the fence signaled.
// - Every `vkCreate*` / `vkAllocate*` writes into a local temporary handle and publishes
//   into renderer state only on `VK_SUCCESS`, because Vulkan leaves out-handles undefined
//   on error.
// - `VK_ERROR_DEVICE_LOST` (or a failed `vkDeviceWaitIdle` during mid-flight recovery) is
//   latched terminally so subsequent `present` calls return 0 without incrementing
//   `dropped_frames` or rescheduling vsync retries.
// - `BLOOD_VK_MAX_TEXT_PREPARE_FAILS` (3) consecutive non-`DEVICE_LOST` `blood_vk_text_prepare` failures latch `text_disabled` and fall through to geometry-only rendering without incrementing `dropped_frames` on or after the degrading frame; any successful `blood_vk_text_prepare` emitting `total_quads > 0` resets the counter.
// - `window` is retained by the host across `create..destroy` per `android_renderer.h`.
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "vulkan_android.h"

#include <dlfcn.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#if defined(__ANDROID__)
#include <android/log.h>
#endif

#define VK_USE_PLATFORM_ANDROID_KHR
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "../../ui_clips.h"
#include "../../ui_icons.h"
#include "image_store.h"
#include "text_atlas_android.h"
#include "shaders_spv.h"
#include "shaders_card_spv.h"
#include "vulkan_text_android.h"

#define BLOOD_VK_FRAMES                     2u
#define BLOOD_VK_INITIAL_QUADS              256u
#define BLOOD_VK_MAX_QUADS                  262144u
#define BLOOD_VK_ACQUIRE_TIMEOUT_NS         1000000000uLL
#define BLOOD_VK_MAX_RECREATE_FAILS         3u
#define BLOOD_VK_MAX_TEXT_PREPARE_FAILS     3u

typedef struct VkQuadGpu {
    float rect[4], clip[4], radii[4], border[4], fill[4], second_ink[4], shadow[4];
    uint32_t meta[2], pad[2];
    float clip_radii[4];
} VkQuadGpu;

_Static_assert(sizeof(VkQuadGpu) == 144u, "VkQuadGpu stride must be 144 bytes");
_Static_assert(offsetof(VkQuadGpu, rect) == 0u, "VkQuadGpu.rect offset");
_Static_assert(offsetof(VkQuadGpu, clip) == 16u, "VkQuadGpu.clip offset");
_Static_assert(offsetof(VkQuadGpu, radii) == 32u, "VkQuadGpu.radii offset");
_Static_assert(offsetof(VkQuadGpu, border) == 48u, "VkQuadGpu.border offset");
_Static_assert(offsetof(VkQuadGpu, fill) == 64u, "VkQuadGpu.fill offset");
_Static_assert(offsetof(VkQuadGpu, second_ink) == 80u, "VkQuadGpu.second_ink offset");
_Static_assert(offsetof(VkQuadGpu, shadow) == 96u, "VkQuadGpu.shadow offset");
_Static_assert(offsetof(VkQuadGpu, meta) == 112u, "VkQuadGpu.meta offset");
_Static_assert(offsetof(VkQuadGpu, clip_radii) == 128u, "VkQuadGpu.clip_radii offset");
_Static_assert(sizeof(blood_f16x4) == sizeof(uint16_t[4]), "blood_f16x4 must be 8 bytes");
_Static_assert(sizeof(blood_f32x4) == sizeof(float[4]), "blood_f32x4 must be 16 bytes");

typedef struct VkQuadPushConstants { float viewport_dp[2], scale; uint32_t flags; } VkQuadPushConstants;
_Static_assert(sizeof(VkQuadPushConstants) == 16u, "VkQuadPushConstants must be 16 bytes");

typedef struct VkChosenFormat {
    VkFormat swapchain_format;
    VkFormat view_format;
    VkColorSpaceKHR color_space;
    bool mutable_format;
} VkChosenFormat;

#define BLOOD_VK_GLOBAL_FNS(X) \
    X(EnumerateInstanceVersion) X(EnumerateInstanceExtensionProperties) X(CreateInstance)

#define BLOOD_VK_INSTANCE_FNS(X) \
    X(DestroyInstance) X(GetDeviceProcAddr) X(EnumeratePhysicalDevices) \
    X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceFormatProperties) \
    X(GetPhysicalDeviceMemoryProperties) X(GetPhysicalDeviceQueueFamilyProperties) \
    X(EnumerateDeviceExtensionProperties) X(GetPhysicalDeviceSurfaceSupportKHR) \
    X(GetPhysicalDeviceSurfaceCapabilitiesKHR) X(GetPhysicalDeviceSurfaceFormatsKHR) \
    X(CreateAndroidSurfaceKHR) X(DestroySurfaceKHR) X(CreateDevice)

#define BLOOD_VK_DEVICE_FNS(X) \
    X(DestroyDevice) X(DeviceWaitIdle) X(GetDeviceQueue) \
    X(CreateSwapchainKHR) X(DestroySwapchainKHR) X(GetSwapchainImagesKHR) \
    X(AcquireNextImageKHR) X(QueuePresentKHR) \
    X(CreateImageView) X(DestroyImageView) \
    X(CreateRenderPass) X(DestroyRenderPass) \
    X(CreateFramebuffer) X(DestroyFramebuffer) \
    X(CreateShaderModule) X(DestroyShaderModule) \
    X(CreatePipelineLayout) X(DestroyPipelineLayout) \
    X(CreateGraphicsPipelines) X(DestroyPipeline) \
    X(CreateCommandPool) X(DestroyCommandPool) X(ResetCommandPool) \
    X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) \
    X(CmdBeginRenderPass) X(CmdEndRenderPass) X(CmdSetViewport) X(CmdSetScissor) \
    X(CmdBindPipeline) X(CmdPushConstants) X(CmdBindVertexBuffers) X(CmdDraw) \
    X(QueueSubmit) X(CreateSemaphore) X(DestroySemaphore) \
    X(CreateFence) X(DestroyFence) X(WaitForFences) X(ResetFences) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) \
    X(AllocateMemory) X(FreeMemory) X(BindBufferMemory) X(MapMemory) X(UnmapMemory) \
    X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) \
    X(CreateSampler) X(DestroySampler) \
    X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) \
    X(CreateDescriptorPool) X(DestroyDescriptorPool) \
    X(AllocateDescriptorSets) X(UpdateDescriptorSets) \
    X(CmdPipelineBarrier) X(CmdCopyBufferToImage) X(CmdBindDescriptorSets)

typedef struct BloodVkDispatch {
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
#define BLOOD_VK_FIELD(s) PFN_vk##s s;
    BLOOD_VK_GLOBAL_FNS(BLOOD_VK_FIELD)
    BLOOD_VK_INSTANCE_FNS(BLOOD_VK_FIELD)
    BLOOD_VK_DEVICE_FNS(BLOOD_VK_FIELD)
#undef BLOOD_VK_FIELD
} BloodVkDispatch;

typedef struct BloodVkFrame {
    VkCommandPool cmd_pool;
    VkCommandBuffer cmd_buf;
    VkSemaphore image_available;
    VkFence in_flight;
    VkFence acquire_fence;
    VkBuffer vb;
    VkDeviceMemory vb_mem;
    void *vb_mapped;
    uint32_t vb_capacity, pixel_capacity;
    VkDescriptorSet pixel_set;
    uint64_t generation;
    uint32_t offsets[ANDROID_IMAGE_SLOTS];
    bool acquire_fence_pending;
} BloodVkFrame;

enum {
    VK_CARD_ROTATE = 0x524f5400u,
    VK_CARD_STRETCH = 0x53545200u,
    VK_CARD_MAX_PIXELS = 16777216u, // 64 MiB at RGBA8; exact in IEEE-754 float (2^24).
    VK_MAX_CARDS = 4u,
};

_Static_assert(BLOOD_VK_FRAMES == 2u, "card fence wait assumes 2 frames in flight");

typedef struct CardPose {
    float viewport[2];
    uint32_t transform;
    float angle;
    float rect[4];
    float pivot[2];
    float stretch[2];
    float uv_scale[2];
    float scale;
    float fade_top;
    float clip[4];
    float clip_radii[4];
    float alpha;
    float _pad[3];
} CardPose;

_Static_assert(sizeof(CardPose) == 112u, "CardPose must be 112 bytes");
_Static_assert(sizeof(CardPose) <= 128u, "CardPose must fit Vulkan 1.1 push-constant minimum");
_Static_assert(offsetof(CardPose, alpha) == 96u, "CardPose.alpha offset");

typedef struct CardSlot {
    VkExtent2D size;
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    VkFramebuffer framebuffer;
    VkDescriptorSet set;
    uint64_t content, pending, key;
} CardSlot;

typedef struct Card {
    CardSlot slots[VK_MAX_CARDS];
    VkRenderPass pass;
    VkSampler sampler;
    VkDescriptorSetLayout bindings;
    VkDescriptorPool pool;
    VkPipelineLayout layout;
    VkPipeline pipeline;
} Card;

typedef struct CardMarkers {
    QuadInst items[VK_MAX_CARDS];
    ClipRect clips[VK_MAX_CARDS];
    uint32_t count;
    bool has_overflow;
    float overflow_alpha[BLOOD_VK_TEXT_BUCKETS];
} CardMarkers;

struct BloodAndroidRenderer {
    Card card;
    void *vk_lib;
    BloodVkDispatch vk;
    ANativeWindow *window;
    uint32_t width_px, height_px, queue_family, image_count, frame_index, max_image_dim_2d;
    uint32_t max_fb_width, max_fb_height;
    uint32_t recreate_fails, text_prepare_fails, quad_scratch_cap;
    float scale;
    VkInstance instance;
    VkSurfaceKHR surface;
    VkPhysicalDevice phys_device;
    VkPhysicalDeviceMemoryProperties mem_props;
    VkDevice device;
    VkQueue queue;
    VkFormat swapchain_format, view_format;
    bool prefer_encoded, translucent;
    VkSurfaceTransformFlagBitsKHR pre_transform;
    VkExtent2D extent;
    bool has_mutable_swapchain, swapchain_dirty;
    bool surface_lost, surface_recreate_pending, device_lost, quad_cap_logged, text_disabled;
    VkSwapchainKHR swapchain;
    VkImageView *image_views;
    VkFramebuffer *framebuffers;
    VkSemaphore *render_finished;
    VkFence *images_in_flight;
    VkRenderPass render_pass;
    VkPipelineLayout pipeline_layout;
    VkDescriptorSetLayout pixel_layout;
    VkDescriptorPool pixel_pool;
    const AndroidImages *images;
    VkPipeline pipeline;
    BloodVkText *text_pass;
    QuadInst *quad_scratch;
    TextRun *text_run_scratch;
    uint8_t *text_byte_scratch;
    ClipRect *text_clip_scratch;
    size_t text_run_scratch_bytes, text_byte_scratch_bytes, text_clip_scratch_bytes;
    BloodVkFrame frames[BLOOD_VK_FRAMES];
    uint64_t dropped_frames;
    uint64_t wait_ns;
};

_Static_assert(BLOOD_VK_FRAMES == BLOOD_VK_TEXT_FRAMES, "frame slot count mismatch");

static pthread_mutex_t g_vk_jvm_mu = PTHREAD_MUTEX_INITIALIZER;
static JavaVM *g_vk_jvm = NULL;
static bool g_vk_jvm_explicit = false;

BLOOD_ANDROID_EXPORT void blood_android_vulkan_set_jvm(JavaVM *vm) {
    pthread_mutex_lock(&g_vk_jvm_mu);
    g_vk_jvm = vm;
    g_vk_jvm_explicit = true;
    pthread_mutex_unlock(&g_vk_jvm_mu);
}

static void blood_vk_on_activity_create(JavaVM *vm) {
    pthread_mutex_lock(&g_vk_jvm_mu);
    if (!g_vk_jvm_explicit && g_vk_jvm == NULL && vm != NULL) {
        g_vk_jvm = vm;
    }
    pthread_mutex_unlock(&g_vk_jvm_mu);
}

static JavaVM *vk_copy_jvm(void) {
    pthread_mutex_lock(&g_vk_jvm_mu);
    JavaVM *vm = g_vk_jvm;
    pthread_mutex_unlock(&g_vk_jvm_mu);
    return vm;
}

// Always assigns every resolving entry (no early return) so destroy pointers stay
// populated even if an unrelated entrypoint fails to resolve.
#define BLOOD_VK_LOAD_ONE(s)                                                    \
    do {                                                                        \
        _Static_assert(sizeof(r->vk.s) == sizeof(PFN_vkVoidFunction), "pfn");   \
        PFN_vkVoidFunction fn_ = loader_(handle_, "vk" #s);                     \
        if (fn_ == NULL) ok_ = false; else memcpy(&r->vk.s, &fn_, sizeof(fn_)); \
    } while (0);

static void *vk_alloc_n(uint32_t n, size_t sz) {
    return (n == 0u || sz == 0u || (size_t)n > SIZE_MAX / sz) ? NULL : calloc((size_t)n, sz);
}

static uint32_t vk_clamp_u32(uint32_t v, uint32_t lo, uint32_t hi) { return v < lo ? lo : (v > hi ? hi : v); }
static bool vk_finite4(const float v[4]) { return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]) && isfinite(v[3]); }

static void vk_note_err(BloodAndroidRenderer *r, VkResult rc) {
    if (rc == VK_ERROR_DEVICE_LOST) {
        r->device_lost = true;
    } else if (rc == VK_ERROR_SURFACE_LOST_KHR) {
        r->surface_lost = true;
        r->swapchain_dirty = true;
        if (r->recreate_fails >= BLOOD_VK_MAX_RECREATE_FAILS) r->device_lost = true;
    }
}

// Waits for every frame slot's pending acquire fence without resetting it (callers reset
// before re-acquiring). Returns false and latches device_lost if any wait fails unexpectedly.
static bool vk_wait_all_acquire_fences(BloodAndroidRenderer *r) {
    for (uint32_t i = 0u; i < BLOOD_VK_FRAMES; i++) {
        const BloodVkFrame *f = &r->frames[i];
        if (!f->acquire_fence_pending || f->acquire_fence == VK_NULL_HANDLE) continue;
        if (r->vk.WaitForFences == NULL) { r->device_lost = true; return false; }
        VkResult rc = r->vk.WaitForFences(r->device, 1u, &f->acquire_fence, VK_TRUE, UINT64_MAX);
        if (rc == VK_ERROR_DEVICE_LOST) { r->device_lost = true; continue; }
        if (rc != VK_SUCCESS) { r->device_lost = true; return false; }
    }
    return true;
}

static bool vk_transform_swaps_axes(VkSurfaceTransformFlagBitsKHR t) {
    return t == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR || t == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
}

static uint32_t vk_transform_rot_bits(VkSurfaceTransformFlagBitsKHR t) {
    switch (t) {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR:  return 1u;
        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: return 2u;
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: return 3u;
        default:                                      return 0u;
    }
}

static bool vk_pick_pre_transform(
    const VkSurfaceCapabilitiesKHR *caps, VkSurfaceTransformFlagBitsKHR *out) {
    const VkSurfaceTransformFlagsKHR k_rot =
        VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR |
        VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
    VkSurfaceTransformFlagsKHR cur = (VkSurfaceTransformFlagsKHR)caps->currentTransform;
    if (cur != 0u && (cur & (cur - 1u)) == 0u && (cur & k_rot) != 0u &&
        (caps->supportedTransforms & cur) == cur) {
        *out = caps->currentTransform;
        return true;
    }
    if ((caps->supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) != 0u) {
        *out = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        return true;
    }
    return false;
}

// Match the window size used for layout, even if currentExtent still reports the
// previous size. A quarter-turn pre-transform swaps the buffer axes.
static VkExtent2D vk_pick_extent(
    const VkSurfaceCapabilitiesKHR *caps, VkSurfaceTransformFlagBitsKHR transform,
    uint32_t width_px, uint32_t height_px) {
    if (!width_px || !height_px || !caps->currentExtent.width || !caps->currentExtent.height)
        return (VkExtent2D){ 0u, 0u };
    bool swap_axes = vk_transform_swaps_axes(transform);
    uint32_t phys_w = swap_axes ? height_px : width_px;
    uint32_t phys_h = swap_axes ? width_px : height_px;
    return (VkExtent2D){
        vk_clamp_u32(phys_w, caps->minImageExtent.width, caps->maxImageExtent.width),
        vk_clamp_u32(phys_h, caps->minImageExtent.height, caps->maxImageExtent.height),
    };
}

// Keep triple-buffering when minImageCount < 3 without allocating an extra
// buffer on drivers that already require 3 or more (e.g. 4 on Adreno).
static uint32_t vk_pick_image_count(const VkSurfaceCapabilitiesKHR *caps) {
    uint32_t want = caps->minImageCount < 3u ? 3u : caps->minImageCount;
    if (caps->maxImageCount > 0u && want > caps->maxImageCount) want = caps->maxImageCount;
    if (want < caps->minImageCount) want = caps->minImageCount;
    return want;
}

static uint64_t vk_elapsed_us(struct timespec t0, struct timespec t1) {
    int64_t ds = (int64_t)t1.tv_sec - (int64_t)t0.tv_sec;
    int64_t dn = (int64_t)t1.tv_nsec - (int64_t)t0.tv_nsec;
    if (ds < 0 || (ds == 0 && dn <= 0)) return 1uLL;
    uint64_t us = (uint64_t)ds * 1000000uLL;
    if (dn >= 0) us += (uint64_t)dn / 1000uLL;
    else {
        uint64_t borrow = (uint64_t)((-dn + 999) / 1000);
        us = us > borrow ? us - borrow : 1uLL;
    }
    return us == 0uLL ? 1uLL : us;
}

static uint64_t vk_now_ns(void) {
    struct timespec ts = { 0 };
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0uLL;
    return (uint64_t)ts.tv_sec * 1000000000uLL + (uint64_t)ts.tv_nsec;
}

static void vk_add_wait_ns(BloodAndroidRenderer *r, uint64_t start_ns) {
    if (start_ns == 0uLL) return;
    uint64_t end_ns = vk_now_ns();
    if (end_ns <= start_ns) return;
    uint64_t delta = end_ns - start_ns;
    r->wait_ns = (UINT64_MAX - r->wait_ns < delta) ? UINT64_MAX : (r->wait_ns + delta);
}

#if defined(__aarch64__)
// Baseline ARMv8.0-A NEON fcvtl unpacks four IEEE-754 binary16 lanes (including
// subnormals and signed zero) without `__gnu_h2f_ieee`; mask non-finite lanes
// (all exponent bits set) to +0.0f to match the scalar path.
static void vk_unpack_f16x4(float out[4], const blood_f16x4 *src) {
    uint16x4_t raw;
    memcpy(&raw, src, sizeof(raw));
    float32x4_t f = vcvt_f32_f16(vreinterpret_f16_u16(raw));
    uint32x4_t exp_mask = vdupq_n_u32(0x7F800000u);
    uint32x4_t finite = vcltq_u32(vandq_u32(vreinterpretq_u32_f32(f), exp_mask), exp_mask);
    vst1q_f32(out, vbslq_f32(finite, f, vdupq_n_f32(0.0f)));
}
#else
// Portable IEEE-754 binary16 -> binary32 bit unpack (no soft-float `__gnu_h2f_ieee`).
static float blood_vk_f16_to_f32(uint16_t h) {
    uint32_t sign = (uint32_t)(h & 0x8000u) << 16u;
    uint32_t exp = (uint32_t)(h >> 10u) & 0x1Fu;
    uint32_t mant = (uint32_t)(h & 0x03FFu);
    uint32_t bits;
    if (exp == 0u) {
        if (mant == 0u) {
            bits = sign;
        } else {
            uint32_t fexp = 127u - 14u;
            while ((mant & 0x0400u) == 0u) { mant <<= 1u; fexp--; }
            bits = sign | (fexp << 23u) | ((mant & 0x03FFu) << 13u);
        }
    } else if (exp == 0x1Fu) {
        bits = sign | 0x7F800000u | (mant << 13u);
    } else {
        bits = sign | ((exp + (127u - 15u)) << 23u) | (mant << 13u);
    }
    float out;
    memcpy(&out, &bits, sizeof(out));
    return out;
}

static void vk_unpack_f16x4(float out[4], const blood_f16x4 *src) {
    uint16_t raw[4];
    memcpy(raw, src, sizeof(raw));
    for (uint32_t i = 0u; i < 4u; i++) {
        float v = blood_vk_f16_to_f32(raw[i]);
        out[i] = isfinite(v) ? v : 0.0f;
    }
}
#endif

static bool card_marker_bands(const QuadInst *m, uint32_t *first_out, uint32_t *last_out) {
    float data[4];
    memcpy(data, &m->clip, sizeof(data));
    if (!(data[3] >= 0.0f && data[3] <= 255.0f)) return false;
    uint32_t layer = (m->flags & UI_FLAG_OVERLAY) ? 256u : 0u;
    uint32_t first = layer + ui_draw_band(m->flags);
    uint32_t last = layer + (uint32_t)data[3];
    if (last < first || last >= BLOOD_VK_TEXT_BUCKETS) return false;
    *first_out = first;
    *last_out = last;
    return true;
}

static float card_marker_alpha(const QuadInst *m) {
    float border[4];
    vk_unpack_f16x4(border, &m->border);
    return border[0] > 0.0f ? (border[0] < 1.0f ? border[0] : 1.0f) : 0.0f;
}

static uint32_t vk_unpack_quads(
    VkQuadGpu *dst, const QuadInst *q, uint32_t nq, const ClipRect *clips, uint32_t fb_cn,
    uint32_t quad_band_counts[BLOOD_VK_TEXT_BUCKETS], CardMarkers *markers) {
    static const float k_hidden_clip[4] = { -1.0f, -1.0f, 0.0f, 0.0f };
    static const float k_zero_radii[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    uint32_t out_n = 0u;
    for (uint32_t i = 0u; i < nq; i++) {
        if (q[i].kind == VK_CARD_ROTATE || q[i].kind == VK_CARD_STRETCH) {
            if (markers->count < VK_MAX_CARDS) {
                markers->items[markers->count++] = q[i];
            } else if (q[i].kind == VK_CARD_ROTATE) {
                uint32_t first = 0u, last = 0u;
                float alpha = card_marker_alpha(&q[i]);
                if (alpha < 1.0f && card_marker_bands(&q[i], &first, &last)) {
                    if (!markers->has_overflow) {
                        for (uint32_t b = 0u; b < BLOOD_VK_TEXT_BUCKETS; b++) {
                            markers->overflow_alpha[b] = 1.0f;
                        }
                        markers->has_overflow = true;
                    }
                    for (uint32_t b = first; b <= last; b++) {
                        markers->overflow_alpha[b] *= alpha;
                    }
                }
            }
            continue;
        }
        float rect[4], clip[4], clip_radii[4];
        memcpy(rect, &q[i].rect, sizeof(rect));
        if (!vk_finite4(rect)) continue;
        uint32_t flags = q[i].flags;
        memcpy(clip_radii, k_zero_radii, sizeof(clip_radii));
        if ((flags & UI_FLAG_CLIP_INDEX) != 0u) {
            uint32_t ci = flags >> 16u;
            // Matches pkg/ui/gpu/abi.blood: all-zero means unclipped; (-1, -1, 0, 0) hides.
            if (clips != NULL && ci < fb_cn) {
                memcpy(clip, &clips[ci].rect, sizeof(clip));
                bool all_zero = (clip[0] == 0.0f && clip[1] == 0.0f && clip[2] == 0.0f && clip[3] == 0.0f);
                if (!all_zero && (!vk_finite4(clip) || !(clip[2] > 0.0f && clip[3] > 0.0f))) {
                    memcpy(clip, k_hidden_clip, sizeof(clip));
                } else if (!all_zero) {
                    float raw_r[4];
                    memcpy(raw_r, &clips[ci].radii, sizeof(raw_r));
                    for (uint32_t k = 0u; k < 4u; k++) {
                        clip_radii[k] = (isfinite(raw_r[k]) && raw_r[k] > 0.0f) ? raw_r[k] : 0.0f;
                    }
                }
            } else {
                memcpy(clip, k_hidden_clip, sizeof(clip));
            }
        } else {
            memcpy(clip, &q[i].clip, sizeof(clip));
            if (!vk_finite4(clip)) memcpy(clip, k_hidden_clip, sizeof(clip));
        }
        VkQuadGpu *g = &dst[out_n++];
        memcpy(g->rect, rect, sizeof(rect));
        memcpy(g->clip, clip, sizeof(clip));
        vk_unpack_f16x4(g->radii, &q[i].radii);
        vk_unpack_f16x4(g->border, &q[i].border);
        vk_unpack_f16x4(g->fill, &q[i].fill);
        vk_unpack_f16x4(g->second_ink, &q[i].second_ink);
        vk_unpack_f16x4(g->shadow, &q[i].shadow);
        // Custom desktop materials (kind >= 64) fall back to a solid quad.
        // They must never select an internal geometry or pixel-buffer operation.
        g->meta[0] = q[i].kind < 64 ? q[i].kind : 0;
        g->meta[1] = flags;
        g->pad[0] = 0u;
        g->pad[1] = 0u;
        memcpy(g->clip_radii, clip_radii, sizeof(clip_radii));
        if (quad_band_counts != NULL) {
            quad_band_counts[((flags & UI_FLAG_OVERLAY) != 0u ? 256u : 0u) | ui_draw_band(flags)]++;
        }
    }
    return out_n;
}

static bool vk_has_ext(const VkExtensionProperties *exts, uint32_t n, const char *name) {
    for (uint32_t i = 0u; i < n; i++) {
        if (strcmp(exts[i].extensionName, name) == 0) return true;
    }
    return false;
}

static bool vk_load_global(BloodAndroidRenderer *r) {
    r->vk_lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (r->vk_lib == NULL) return false;
    void *sym = dlsym(r->vk_lib, "vkGetInstanceProcAddr");
    if (sym == NULL) return false;
    memcpy(&r->vk.GetInstanceProcAddr, &sym, sizeof(sym));
    // Per Vulkan 1.1 spec, a NULL `vkEnumerateInstanceVersion` indicates Vulkan 1.0.
    bool ok_ = true;
    PFN_vkGetInstanceProcAddr loader_ = r->vk.GetInstanceProcAddr;
    VkInstance handle_ = VK_NULL_HANDLE;
    BLOOD_VK_GLOBAL_FNS(BLOOD_VK_LOAD_ONE)
    uint32_t ver = 0u;
    return ok_ && r->vk.EnumerateInstanceVersion(&ver) == VK_SUCCESS && ver >= VK_API_VERSION_1_1;
}

static bool vk_load_instance(BloodAndroidRenderer *r) {
    bool ok_ = true;
    PFN_vkGetInstanceProcAddr loader_ = r->vk.GetInstanceProcAddr;
    VkInstance handle_ = r->instance;
    BLOOD_VK_INSTANCE_FNS(BLOOD_VK_LOAD_ONE)
    return ok_;
}

static bool vk_load_device(BloodAndroidRenderer *r) {
    bool ok_ = true;
    PFN_vkGetDeviceProcAddr loader_ = r->vk.GetDeviceProcAddr;
    VkDevice handle_ = r->device;
    BLOOD_VK_DEVICE_FNS(BLOOD_VK_LOAD_ONE)
    return ok_;
}

static bool vk_create_instance(BloodAndroidRenderer *r) {
    uint32_t n = 0u;
    if (r->vk.EnumerateInstanceExtensionProperties(NULL, &n, NULL) != VK_SUCCESS || n == 0u) return false;
    VkExtensionProperties *exts = vk_alloc_n(n, sizeof(*exts));
    if (exts == NULL) return false;
    VkResult res = r->vk.EnumerateInstanceExtensionProperties(NULL, &n, exts);
    bool have = (res == VK_SUCCESS || res == VK_INCOMPLETE) &&
                vk_has_ext(exts, n, VK_KHR_SURFACE_EXTENSION_NAME) &&
                vk_has_ext(exts, n, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);
    free(exts);
    if (!have) return false;
    static const char *const k_exts[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME };
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "Blood", .pEngineName = "BloodUI", .apiVersion = VK_API_VERSION_1_1 };
    const VkInstanceCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app, .enabledExtensionCount = 2u, .ppEnabledExtensionNames = k_exts };
    VkInstance tmp = VK_NULL_HANDLE;
    if (r->vk.CreateInstance(&ci, NULL, &tmp) != VK_SUCCESS) return false;
    r->instance = tmp;
    return true;
}

static VkResult vk_create_surface(BloodAndroidRenderer *r) {
    const VkAndroidSurfaceCreateInfoKHR surf_ci = { .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, .window = r->window };
    VkSurfaceKHR tmp = VK_NULL_HANDLE;
    VkResult rc = r->vk.CreateAndroidSurfaceKHR(r->instance, &surf_ci, NULL, &tmp);
    if (rc == VK_SUCCESS) r->surface = tmp;
    return rc;
}

static bool vk_dev_check_exts(const BloodAndroidRenderer *r, VkPhysicalDevice pd, bool *out_mutable) {
    *out_mutable = false;
    uint32_t n = 0u;
    if (r->vk.EnumerateDeviceExtensionProperties(pd, NULL, &n, NULL) != VK_SUCCESS || n == 0u) return false;
    VkExtensionProperties *exts = vk_alloc_n(n, sizeof(*exts));
    if (exts == NULL) return false;
    VkResult res = r->vk.EnumerateDeviceExtensionProperties(pd, NULL, &n, exts);
    bool found = (res == VK_SUCCESS || res == VK_INCOMPLETE) && vk_has_ext(exts, n, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    if (found) {
        *out_mutable = vk_has_ext(exts, n, VK_KHR_SWAPCHAIN_MUTABLE_FORMAT_EXTENSION_NAME) &&
                       vk_has_ext(exts, n, VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME);
    }
    free(exts);
    return found;
}

static bool vk_pick_physical_device(BloodAndroidRenderer *r) {
    uint32_t n = 0u;
    if (r->vk.EnumeratePhysicalDevices(r->instance, &n, NULL) != VK_SUCCESS || n == 0u) return false;
    VkPhysicalDevice *devs = vk_alloc_n(n, sizeof(*devs));
    if (devs == NULL) return false;
    VkResult res = r->vk.EnumeratePhysicalDevices(r->instance, &n, devs);
    if (res != VK_SUCCESS && res != VK_INCOMPLETE) { free(devs); return false; }

    int best_score = -1;
    VkPhysicalDevice best_pd = VK_NULL_HANDLE;
    uint32_t best_qf = UINT32_MAX, best_max_dim = 0u, best_max_fb_w = 0u, best_max_fb_h = 0u;
    bool best_mutable = false;
    for (uint32_t i = 0u; i < n; i++) {
        VkPhysicalDeviceProperties props;
        r->vk.GetPhysicalDeviceProperties(devs[i], &props);
        int score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 4
                  : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 3
                  : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? 2
                  : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_OTHER ? 1 : 0;
        bool has_mut = false;
        if (props.apiVersion < VK_API_VERSION_1_1 || score <= best_score || !vk_dev_check_exts(r, devs[i], &has_mut)) continue;
        uint32_t qn = 0u;
        r->vk.GetPhysicalDeviceQueueFamilyProperties(devs[i], &qn, NULL);
        VkQueueFamilyProperties *qfs = vk_alloc_n(qn, sizeof(*qfs));
        if (qfs == NULL) continue;
        r->vk.GetPhysicalDeviceQueueFamilyProperties(devs[i], &qn, qfs);
        for (uint32_t qi = 0u; qi < qn; qi++) {
            VkBool32 sup = VK_FALSE;
            if (qfs[qi].queueCount > 0u && (qfs[qi].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0u &&
                r->vk.GetPhysicalDeviceSurfaceSupportKHR(devs[i], qi, r->surface, &sup) == VK_SUCCESS && sup == VK_TRUE) {
                best_score = score; best_pd = devs[i]; best_qf = qi;
                best_max_dim = props.limits.maxImageDimension2D;
                best_max_fb_w = props.limits.maxFramebufferWidth;
                best_max_fb_h = props.limits.maxFramebufferHeight;
                best_mutable = has_mut;
                break;
            }
        }
        free(qfs);
    }
    free(devs);
    if (best_pd == VK_NULL_HANDLE) return false;
    r->phys_device = best_pd;
    r->queue_family = best_qf;
    r->max_image_dim_2d = best_max_dim;
    r->max_fb_width = best_max_fb_w;
    r->max_fb_height = best_max_fb_h;
    r->has_mutable_swapchain = best_mutable;
    r->vk.GetPhysicalDeviceMemoryProperties(best_pd, &r->mem_props);
    return true;
}

static bool vk_create_render_pass(BloodAndroidRenderer *r, VkFormat fmt, bool card) {
    const VkAttachmentDescription att = {
        .format = fmt, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = card ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
    };
    const VkAttachmentReference ref = { .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    const VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1u, .pColorAttachments = &ref };
    const VkSubpassDependency dep = {
        .srcSubpass = VK_SUBPASS_EXTERNAL,
        .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
    };
    const VkRenderPassCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1u, .pAttachments = &att, .subpassCount = 1u, .pSubpasses = &sub,
        .dependencyCount = 1u, .pDependencies = &dep,
    };
    VkRenderPass tmp = VK_NULL_HANDLE;
    VkResult rc = r->vk.CreateRenderPass(r->device, &ci, NULL, &tmp);
    if (rc != VK_SUCCESS) { vk_note_err(r, rc); return false; }
    if (card) r->card.pass = tmp;
    else r->render_pass = tmp;
    return true;
}

static bool vk_create_pipeline(BloodAndroidRenderer *r, bool card) {
    const VkShaderModuleCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = card ? sizeof(card_vert) : sizeof(k_blood_android_quad_vert_spv), .pCode = card ? card_vert : k_blood_android_quad_vert_spv };
    const VkShaderModuleCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = card ? sizeof(card_frag) : sizeof(k_blood_android_quad_frag_spv), .pCode = card ? card_frag : k_blood_android_quad_frag_spv };
    VkShaderModule vert = VK_NULL_HANDLE, frag = VK_NULL_HANDLE, mod_tmp = VK_NULL_HANDLE;
    VkResult rc = r->vk.CreateShaderModule(r->device, &vci, NULL, &mod_tmp);
    if (rc != VK_SUCCESS) { vk_note_err(r, rc); return false; }
    vert = mod_tmp;
    mod_tmp = VK_NULL_HANDLE;
    rc = r->vk.CreateShaderModule(r->device, &fci, NULL, &mod_tmp);
    if (rc != VK_SUCCESS) {
        vk_note_err(r, rc);
        r->vk.DestroyShaderModule(r->device, vert, NULL);
        return false;
    }
    frag = mod_tmp;
    const VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vert, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = frag, .pName = "main" },
    };
    const VkVertexInputBindingDescription binding = { 0u, sizeof(VkQuadGpu), VK_VERTEX_INPUT_RATE_INSTANCE };
    const VkVertexInputAttributeDescription attrs[9] = {
        { 0u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VkQuadGpu, rect) },
        { 1u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VkQuadGpu, clip) },
        { 2u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VkQuadGpu, radii) },
        { 3u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VkQuadGpu, border) },
        { 4u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VkQuadGpu, fill) },
        { 5u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VkQuadGpu, second_ink) },
        { 6u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VkQuadGpu, shadow) },
        { 7u, 0u, VK_FORMAT_R32G32_UINT,         (uint32_t)offsetof(VkQuadGpu, meta) },
        { 8u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VkQuadGpu, clip_radii) },
    };
    const VkDynamicState dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    const VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .vertexBindingDescriptionCount = 1u, .pVertexBindingDescriptions = &binding, .vertexAttributeDescriptionCount = 9u, .pVertexAttributeDescriptions = attrs };
    const VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    const VkPipelineViewportStateCreateInfo vp = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1u, .scissorCount = 1u };
    const VkPipelineDynamicStateCreateInfo dyn = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2u, .pDynamicStates = dyn_states };
    const VkPipelineRasterizationStateCreateInfo rast = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_CLOCKWISE, .lineWidth = 1.0f };
    const VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    const VkPipelineColorBlendAttachmentState batt = {
        .blendEnable = VK_TRUE,
        .srcColorBlendFactor = VK_BLEND_FACTOR_ONE, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .alphaBlendOp = VK_BLEND_OP_ADD,
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
    };
    const VkPipelineColorBlendStateCreateInfo blend = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1u, .pAttachments = &batt };
    const VkPipelineVertexInputStateCreateInfo empty = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    const VkGraphicsPipelineCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2u, .pStages = stages, .pVertexInputState = card ? &empty : &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rast, .pMultisampleState = &ms,
        .pColorBlendState = &blend, .pDynamicState = &dyn, .layout = card ? r->card.layout : r->pipeline_layout, .renderPass = r->render_pass,
    };
    VkPipeline pipe_tmp = VK_NULL_HANDLE;
    rc = r->vk.CreateGraphicsPipelines(r->device, VK_NULL_HANDLE, 1u, &ci, NULL, &pipe_tmp);
    r->vk.DestroyShaderModule(r->device, frag, NULL);
    r->vk.DestroyShaderModule(r->device, vert, NULL);
    if (rc != VK_SUCCESS) { vk_note_err(r, rc); return false; }
    if (card) r->card.pipeline = pipe_tmp;
    else r->pipeline = pipe_tmp;
    return true;
}

static bool vk_blend_supported(const BloodAndroidRenderer *r, VkFormat fmt) {
    VkFormatProperties fp;
    r->vk.GetPhysicalDeviceFormatProperties(r->phys_device, fmt, &fp);
    return (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0u;
}

static bool vk_encoded(VkFormat fmt) {
    return fmt == VK_FORMAT_R8G8B8A8_UNORM || fmt == VK_FORMAT_B8G8R8A8_UNORM;
}

static bool vk_choose_format(BloodAndroidRenderer *r, VkChosenFormat *out) {
    uint32_t n = 0u;
    VkResult res = r->vk.GetPhysicalDeviceSurfaceFormatsKHR(r->phys_device, r->surface, &n, NULL);
    if (res != VK_SUCCESS || n == 0u) {
        if (res != VK_SUCCESS) vk_note_err(r, res);
        return false;
    }
    VkSurfaceFormatKHR *fmts = vk_alloc_n(n, sizeof(*fmts));
    if (fmts == NULL) return false;
    res = r->vk.GetPhysicalDeviceSurfaceFormatsKHR(r->phys_device, r->surface, &n, fmts);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || n == 0u) {
        if (res != VK_SUCCESS && res != VK_INCOMPLETE) vk_note_err(r, res);
        free(fmts);
        return false;
    }
    if (r->prefer_encoded) {
        for (uint32_t i = 0; i < n; ++i) {
            VkSurfaceFormatKHR fmt = fmts[i];
            if (fmt.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR &&
                vk_encoded(fmt.format) && vk_blend_supported(r, fmt.format)) {
                *out = (VkChosenFormat){ fmt.format, fmt.format, fmt.colorSpace, false };
                free(fmts);
                return true;
            }
        }
    }
    for (uint32_t i = 0u; i < n; i++) {
        if (fmts[i].colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) continue;
        if (fmts[i].format == VK_FORMAT_R8G8B8A8_SRGB || fmts[i].format == VK_FORMAT_B8G8R8A8_SRGB) {
            *out = (VkChosenFormat){ fmts[i].format, fmts[i].format, fmts[i].colorSpace, false };
            free(fmts);
            return true;
        }
    }
    if (r->has_mutable_swapchain) {
        for (uint32_t i = 0u; i < n; i++) {
            if (fmts[i].colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) continue;
            VkFormat srgb = fmts[i].format == VK_FORMAT_R8G8B8A8_UNORM ? VK_FORMAT_R8G8B8A8_SRGB
                          : fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM ? VK_FORMAT_B8G8R8A8_SRGB
                          : VK_FORMAT_UNDEFINED;
            if (srgb != VK_FORMAT_UNDEFINED && vk_blend_supported(r, srgb)) {
                *out = (VkChosenFormat){ fmts[i].format, srgb, fmts[i].colorSpace, true };
                free(fmts);
                return true;
            }
        }
    }
    free(fmts);
    return false;
}

static bool vk_choose_alpha(VkCompositeAlphaFlagsKHR sup, VkCompositeAlphaFlagBitsKHR *out) {
    static const VkCompositeAlphaFlagBitsKHR k_order[4] = {
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
        VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
    };
    for (uint32_t i = 0u; i < 4u; i++) {
        if ((sup & k_order[i]) != 0u) { *out = k_order[i]; return true; }
    }
    return false;
}

// The card and the swapchain share attachment format, samples and subpass.
// Existing scene and text pipelines therefore work in either pass.
static void card_free_slot(BloodAndroidRenderer *r, uint32_t slot) {
    if (slot >= VK_MAX_CARDS) return;
    CardSlot *cs = &r->card.slots[slot];
    VkDevice d = r->device;
    if (cs->framebuffer) r->vk.DestroyFramebuffer(d, cs->framebuffer, NULL);
    if (cs->view) r->vk.DestroyImageView(d, cs->view, NULL);
    if (cs->image) r->vk.DestroyImage(d, cs->image, NULL);
    if (cs->memory) r->vk.FreeMemory(d, cs->memory, NULL);
    cs->framebuffer = VK_NULL_HANDLE;
    cs->view = VK_NULL_HANDLE;
    cs->image = VK_NULL_HANDLE;
    cs->memory = VK_NULL_HANDLE;
    cs->size = (VkExtent2D){0};
    cs->pending = cs->content = cs->key = 0u;
}

static void card_free_all_textures(BloodAndroidRenderer *r) {
    for (uint32_t i = 0u; i < VK_MAX_CARDS; i++) card_free_slot(r, i);
}

static void card_destroy(BloodAndroidRenderer *r) {
    card_free_all_textures(r);
    Card *c = &r->card;
    VkDevice d = r->device;
    if (c->pipeline) r->vk.DestroyPipeline(d, c->pipeline, NULL);
    if (c->layout) r->vk.DestroyPipelineLayout(d, c->layout, NULL);
    if (c->pool) r->vk.DestroyDescriptorPool(d, c->pool, NULL);
    if (c->bindings) r->vk.DestroyDescriptorSetLayout(d, c->bindings, NULL);
    if (c->sampler) r->vk.DestroySampler(d, c->sampler, NULL);
    if (c->pass) r->vk.DestroyRenderPass(d, c->pass, NULL);
    *c = (Card){0};
}

// Compiles the card render pass, descriptor layout/set, and pipeline for r->view_format.
// Kept across same-format swapchain recreations and pre-warmed on renderer init so the
// first overscroll, rotation, or scroll fade avoids a shader-compilation stall.
static bool card_ensure_pipeline(BloodAndroidRenderer *r) {
    Card *c = &r->card;
    if (c->pass && c->pipeline) return true;
    VkDevice d = r->device;
    VkFormatProperties fp;
    r->vk.GetPhysicalDeviceFormatProperties(r->phys_device, r->view_format, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) return false;
    VkResult rc = VK_SUCCESS;
#define CARD_CREATE(fn, info, field) do { \
    rc = r->vk.fn(d, &info, NULL, &c->field); \
    if (rc != VK_SUCCESS) { c->field = VK_NULL_HANDLE; goto fail; } \
} while (0)
    if (!c->pass && !vk_create_render_pass(r, r->view_format, true)) goto fail;
    if (!c->pipeline) {
        VkSamplerCreateInfo sampler = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
            .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE };
        CARD_CREATE(CreateSampler, sampler, sampler);
        VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo bindings = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 1, .pBindings = &binding };
        CARD_CREATE(CreateDescriptorSetLayout, bindings, bindings);
        VkDescriptorPoolSize count = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_MAX_CARDS};
        VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .poolSizeCount = 1, .pPoolSizes = &count, .maxSets = VK_MAX_CARDS };
        CARD_CREATE(CreateDescriptorPool, pool, pool);
        VkDescriptorSetAllocateInfo sets = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = c->pool, .descriptorSetCount = 1, .pSetLayouts = &c->bindings };
        for (uint32_t i = 0u; i < VK_MAX_CARDS; i++) {
            rc = r->vk.AllocateDescriptorSets(d, &sets, &c->slots[i].set);
            if (rc != VK_SUCCESS) { c->slots[i].set = VK_NULL_HANDLE; goto fail; }
        }
        VkPushConstantRange range = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(CardPose)};
        VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1, .pSetLayouts = &c->bindings, .pushConstantRangeCount = 1, .pPushConstantRanges = &range };
        CARD_CREATE(CreatePipelineLayout, layout, layout);
        if (!vk_create_pipeline(r, true)) goto fail;
    }
#undef CARD_CREATE
    return true;
fail:
    if (rc != VK_SUCCESS) vk_note_err(r, rc);
    card_destroy(r);
    return false;
}

static bool card_create(BloodAndroidRenderer *r, uint32_t slot, VkExtent2D size) {
    if (slot >= VK_MAX_CARDS || !card_ensure_pipeline(r)) return false;
    Card *c = &r->card;
    CardSlot *cs = &c->slots[slot];
    VkDevice d = r->device;
    VkImageCreateInfo image = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = r->view_format, .extent = {size.width, size.height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT };
    VkResult rc = VK_SUCCESS;
#define CARD_CREATE(fn, info, field) do { \
    rc = r->vk.fn(d, &info, NULL, &cs->field); \
    if (rc != VK_SUCCESS) { cs->field = VK_NULL_HANDLE; goto fail; } \
} while (0)
    CARD_CREATE(CreateImage, image, image);
    VkMemoryRequirements req;
    r->vk.GetImageMemoryRequirements(d, cs->image, &req);
    uint32_t mt = UINT32_MAX;
    for (uint32_t i = 0; i < r->mem_props.memoryTypeCount; i++) {
        if (!(req.memoryTypeBits & (1u << i))) continue;
        mt = i;
        if (r->mem_props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) break;
    }
    if (mt == UINT32_MAX) goto fail;
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size, .memoryTypeIndex = mt };
    CARD_CREATE(AllocateMemory, alloc, memory);
    rc = r->vk.BindImageMemory(d, cs->image, cs->memory, 0);
    if (rc != VK_SUCCESS) goto fail;
    VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = cs->image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = r->view_format,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    CARD_CREATE(CreateImageView, view, view);
    VkFramebufferCreateInfo fb = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = c->pass,
        .attachmentCount = 1, .pAttachments = &cs->view, .width = size.width, .height = size.height, .layers = 1 };
    CARD_CREATE(CreateFramebuffer, fb, framebuffer);
    VkDescriptorImageInfo sample = {c->sampler, cs->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = cs->set, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &sample };
    r->vk.UpdateDescriptorSets(d, 1, &write, 0, NULL);
#undef CARD_CREATE
    cs->size = size;
    return true;
fail:
    if (rc != VK_SUCCESS) vk_note_err(r, rc);
    card_free_slot(r, slot);
    return false;
}

// Caller must ensure the device is idle (or lost) before calling.
static void vk_destroy_swapchain(BloodAndroidRenderer *r) {
    card_free_all_textures(r);
    for (uint32_t i = 0u; i < r->image_count; i++) {
        if (r->framebuffers && r->framebuffers[i] != VK_NULL_HANDLE) r->vk.DestroyFramebuffer(r->device, r->framebuffers[i], NULL);
        if (r->image_views && r->image_views[i] != VK_NULL_HANDLE) r->vk.DestroyImageView(r->device, r->image_views[i], NULL);
        if (r->render_finished && r->render_finished[i] != VK_NULL_HANDLE) r->vk.DestroySemaphore(r->device, r->render_finished[i], NULL);
    }
    free(r->framebuffers); free(r->image_views); free(r->render_finished); free(r->images_in_flight);
    r->framebuffers = NULL; r->image_views = NULL; r->render_finished = NULL; r->images_in_flight = NULL;
    r->image_count = 0u; r->extent = (VkExtent2D){ 0u, 0u };
    r->swapchain_format = VK_FORMAT_UNDEFINED;
    if (r->swapchain != VK_NULL_HANDLE) {
        r->vk.DestroySwapchainKHR(r->device, r->swapchain, NULL);
        r->swapchain = VK_NULL_HANDLE;
    }
}

static bool vk_ensure_pipeline(BloodAndroidRenderer *r, VkFormat view_fmt) {
    if (r->view_format == view_fmt && r->render_pass != VK_NULL_HANDLE && r->pipeline != VK_NULL_HANDLE) return true;
    bool had_card = r->card.pipeline != VK_NULL_HANDLE;
    card_destroy(r);
    if (r->pipeline != VK_NULL_HANDLE) { r->vk.DestroyPipeline(r->device, r->pipeline, NULL); r->pipeline = VK_NULL_HANDLE; }
    if (r->render_pass != VK_NULL_HANDLE) { r->vk.DestroyRenderPass(r->device, r->render_pass, NULL); r->render_pass = VK_NULL_HANDLE; }
    r->view_format = VK_FORMAT_UNDEFINED;
    if (!vk_create_render_pass(r, view_fmt, false) || !vk_create_pipeline(r, false)) return false;
    r->view_format = view_fmt;
    if (had_card && !card_ensure_pipeline(r) && r->device_lost) return false;
    bool text_dev_lost = false;
    if (r->text_pass != NULL && !r->text_disabled && !blood_vk_text_rebuild_pipeline(r->text_pass, r->render_pass, vk_encoded(view_fmt), &text_dev_lost)) {
        if (text_dev_lost) {
            r->device_lost = true;
            return false;
        }
#if defined(__ANDROID__)
        __android_log_print(ANDROID_LOG_WARN, BLOOD_VK_LOG_TAG,
            "failed to rebuild Vulkan text pipeline; continuing in geometry-only mode");
#endif
    }
    return true;
}

// Caller must destroy the swapchain first while the device is idle.
static bool vk_recreate_surface(BloodAndroidRenderer *r) {
    if (r->surface != VK_NULL_HANDLE) {
        r->vk.DestroySurfaceKHR(r->instance, r->surface, NULL);
        r->surface = VK_NULL_HANDLE;
    }
    VkResult rc = vk_create_surface(r);
    if (rc != VK_SUCCESS) {
        if (rc == VK_ERROR_DEVICE_LOST) r->device_lost = true;
        return false;
    }
    VkBool32 sup = VK_FALSE;
    rc = r->vk.GetPhysicalDeviceSurfaceSupportKHR(r->phys_device, r->queue_family, r->surface, &sup);
    if (rc != VK_SUCCESS || sup != VK_TRUE) {
        r->vk.DestroySurfaceKHR(r->instance, r->surface, NULL);
        r->surface = VK_NULL_HANDLE;
        if (rc == VK_ERROR_DEVICE_LOST) r->device_lost = true;
        return false;
    }
    r->surface_lost = false;
    return true;
}

static bool vk_recreate_swapchain(BloodAndroidRenderer *r) {
    VkImage *imgs = NULL;
    if (r->device == VK_NULL_HANDLE || r->device_lost) return false;
    bool need_surface = r->surface_lost || r->surface == VK_NULL_HANDLE;
    bool counted = r->surface_recreate_pending && !need_surface;
    if (r->recreate_fails >= BLOOD_VK_MAX_RECREATE_FAILS && !counted) {
        r->device_lost = true;
        return false;
    }
    if (!vk_wait_all_acquire_fences(r)) return false;
    VkResult wait_rc = r->vk.DeviceWaitIdle(r->device);
    if (wait_rc == VK_ERROR_DEVICE_LOST || (wait_rc == VK_SUCCESS && r->device_lost)) {
        vk_destroy_swapchain(r);
        r->device_lost = true;
        return false;
    }
    if (wait_rc != VK_SUCCESS) {
        r->device_lost = true;
        return false;
    }
    vk_destroy_swapchain(r);
    if (need_surface) {
        r->surface_recreate_pending = false;
        counted = true;
        r->recreate_fails++;
        if (!vk_recreate_surface(r)) goto fail;
    }

    VkSurfaceCapabilitiesKHR caps;
    VkResult rc = r->vk.GetPhysicalDeviceSurfaceCapabilitiesKHR(r->phys_device, r->surface, &caps);
    if (rc != VK_SUCCESS) { vk_note_err(r, rc); goto fail; }
    if ((caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == 0u) {
        r->surface_lost = true;
        goto fail;
    }
    VkSurfaceTransformFlagBitsKHR pre_transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    if (!vk_pick_pre_transform(&caps, &pre_transform)) {
        r->surface_lost = true;
        goto fail;
    }
    VkExtent2D extent = vk_pick_extent(&caps, pre_transform, r->width_px, r->height_px);
    if (extent.width == 0u || extent.height == 0u) {
        r->surface_recreate_pending = counted;
        return false;
    }
    VkChosenFormat fmt;
    VkCompositeAlphaFlagBitsKHR alpha;
    if (!vk_choose_format(r, &fmt) || !vk_choose_alpha(caps.supportedCompositeAlpha, &alpha)) {
        if (!r->device_lost) r->surface_lost = true;
        goto fail;
    }

    uint32_t req_imgs = vk_pick_image_count(&caps);
    if (req_imgs == 0u) {
        r->surface_lost = true;
        goto fail;
    }

    if (r->translucent && (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR))
        alpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    const VkFormat view_fmts[2] = { fmt.swapchain_format, fmt.view_format };
    const VkImageFormatListCreateInfoKHR fmt_list = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO_KHR,
        .viewFormatCount = 2u, .pViewFormats = view_fmts,
    };
    const VkSwapchainCreateInfoKHR sci = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .pNext = fmt.mutable_format ? &fmt_list : NULL,
        .flags = fmt.mutable_format ? VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR : 0u,
        .surface = r->surface, .minImageCount = req_imgs,
        .imageFormat = fmt.swapchain_format, .imageColorSpace = fmt.color_space, .imageExtent = extent,
        .imageArrayLayers = 1u, .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = pre_transform,
        .compositeAlpha = alpha, .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE,
    };
    VkSwapchainKHR sc_tmp = VK_NULL_HANDLE;
    rc = r->vk.CreateSwapchainKHR(r->device, &sci, NULL, &sc_tmp);
    if (rc != VK_SUCCESS) { vk_note_err(r, rc); goto fail; }
    r->swapchain = sc_tmp;

    uint32_t n = 0u;
    if (!vk_ensure_pipeline(r, fmt.view_format)) goto fail;
    rc = r->vk.GetSwapchainImagesKHR(r->device, r->swapchain, &n, NULL);
    if (rc != VK_SUCCESS || n == 0u) { if (rc != VK_SUCCESS) vk_note_err(r, rc); goto fail; }

    imgs = vk_alloc_n(n, sizeof(*imgs));
    r->image_views = vk_alloc_n(n, sizeof(*r->image_views));
    r->framebuffers = vk_alloc_n(n, sizeof(*r->framebuffers));
    r->render_finished = vk_alloc_n(n, sizeof(*r->render_finished));
    r->images_in_flight = vk_alloc_n(n, sizeof(*r->images_in_flight));
    r->image_count = n;
    if (!imgs || !r->image_views || !r->framebuffers || !r->render_finished || !r->images_in_flight) goto fail;
    rc = r->vk.GetSwapchainImagesKHR(r->device, r->swapchain, &n, imgs);
    if (rc != VK_SUCCESS || n != r->image_count) { if (rc != VK_SUCCESS) vk_note_err(r, rc); goto fail; }

    const VkSemaphoreCreateInfo sem_ci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    for (uint32_t i = 0u; i < n; i++) {
        const VkImageViewCreateInfo iv = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = imgs[i],
            .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt.view_format,
            .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1u, .layerCount = 1u },
        };
        VkImageView iv_tmp = VK_NULL_HANDLE;
        rc = r->vk.CreateImageView(r->device, &iv, NULL, &iv_tmp);
        if (rc != VK_SUCCESS) { vk_note_err(r, rc); goto fail; }
        r->image_views[i] = iv_tmp;

        const VkFramebufferCreateInfo fb = {
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = r->render_pass,
            .attachmentCount = 1u, .pAttachments = &r->image_views[i],
            .width = extent.width, .height = extent.height, .layers = 1u,
        };
        VkFramebuffer fb_tmp = VK_NULL_HANDLE;
        rc = r->vk.CreateFramebuffer(r->device, &fb, NULL, &fb_tmp);
        if (rc != VK_SUCCESS) { vk_note_err(r, rc); goto fail; }
        r->framebuffers[i] = fb_tmp;

        VkSemaphore sem_tmp = VK_NULL_HANDLE;
        rc = r->vk.CreateSemaphore(r->device, &sem_ci, NULL, &sem_tmp);
        if (rc != VK_SUCCESS) { vk_note_err(r, rc); goto fail; }
        r->render_finished[i] = sem_tmp;
    }
    free(imgs);
    r->swapchain_format = fmt.swapchain_format;
    r->pre_transform = pre_transform;
    r->extent = extent;
    r->surface_recreate_pending = false;
    r->swapchain_dirty = false;
    return true;
fail:
    free(imgs);
    vk_destroy_swapchain(r);
    r->surface_recreate_pending = false;
    if (!counted && !r->device_lost) r->recreate_fails++;
    if (r->recreate_fails >= BLOOD_VK_MAX_RECREATE_FAILS) r->device_lost = true;
    return false;
}

static bool vk_check_suboptimal(BloodAndroidRenderer *r) {
    VkSurfaceCapabilitiesKHR caps;
    VkResult rc = r->vk.GetPhysicalDeviceSurfaceCapabilitiesKHR(r->phys_device, r->surface, &caps);
    if (rc == VK_ERROR_SURFACE_LOST_KHR || rc == VK_ERROR_DEVICE_LOST) {
        vk_note_err(r, rc);
        return !r->device_lost;
    }
    if (rc != VK_SUCCESS) return false;
    VkSurfaceTransformFlagBitsKHR want_t = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    if (!vk_pick_pre_transform(&caps, &want_t)) {
        r->surface_lost = true;
        r->swapchain_dirty = true;
        if (r->recreate_fails >= BLOOD_VK_MAX_RECREATE_FAILS) {
            r->device_lost = true;
            return false;
        }
        return true;
    }
    VkExtent2D want_e = vk_pick_extent(&caps, want_t, r->width_px, r->height_px);
    if (want_t != r->pre_transform || want_e.width != r->extent.width || want_e.height != r->extent.height) {
        r->swapchain_dirty = true;
        return true;
    }
    return false;
}

static bool vk_create_pixel_sets(BloodAndroidRenderer *r) {
    VkDescriptorSetLayoutBinding binding = { .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT };
    VkDescriptorSetLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1, .pBindings = &binding };
    VkDescriptorSetLayout layout_tmp = VK_NULL_HANDLE;
    if (r->vk.CreateDescriptorSetLayout(r->device, &layout, NULL, &layout_tmp) != VK_SUCCESS) return false;
    r->pixel_layout = layout_tmp;
    VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, BLOOD_VK_FRAMES };
    VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = BLOOD_VK_FRAMES, .poolSizeCount = 1, .pPoolSizes = &size };
    VkDescriptorPool pool_tmp = VK_NULL_HANDLE;
    if (r->vk.CreateDescriptorPool(r->device, &pool, NULL, &pool_tmp) != VK_SUCCESS) return false;
    r->pixel_pool = pool_tmp;
    VkDescriptorSetAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = r->pixel_pool, .descriptorSetCount = 1, .pSetLayouts = &r->pixel_layout };
    for (uint32_t i = 0; i < BLOOD_VK_FRAMES; i++) {
        VkDescriptorSet alloc_tmp = VK_NULL_HANDLE;
        if (r->vk.AllocateDescriptorSets(r->device, &alloc, &alloc_tmp) != VK_SUCCESS) return false;
        r->frames[i].pixel_set = alloc_tmp;
    }
    return true;
}

static bool vk_create_frames(BloodAndroidRenderer *r) {
    const VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, .queueFamilyIndex = r->queue_family };
    const VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    const VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT };
    const VkFenceCreateInfo afci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    for (uint32_t i = 0u; i < BLOOD_VK_FRAMES; i++) {
        BloodVkFrame *f = &r->frames[i];
        VkCommandPool cp_tmp = VK_NULL_HANDLE;
        if (r->vk.CreateCommandPool(r->device, &pci, NULL, &cp_tmp) != VK_SUCCESS) return false;
        f->cmd_pool = cp_tmp;
        const VkCommandBufferAllocateInfo aci = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = f->cmd_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1u };
        VkCommandBuffer cb_tmp = VK_NULL_HANDLE;
        if (r->vk.AllocateCommandBuffers(r->device, &aci, &cb_tmp) != VK_SUCCESS) return false;
        f->cmd_buf = cb_tmp;
        VkSemaphore sem_tmp = VK_NULL_HANDLE;
        if (r->vk.CreateSemaphore(r->device, &sci, NULL, &sem_tmp) != VK_SUCCESS) return false;
        f->image_available = sem_tmp;
        VkFence fen_tmp = VK_NULL_HANDLE;
        if (r->vk.CreateFence(r->device, &fci, NULL, &fen_tmp) != VK_SUCCESS) return false;
        f->in_flight = fen_tmp;
        VkFence acq_tmp = VK_NULL_HANDLE;
        if (r->vk.CreateFence(r->device, &afci, NULL, &acq_tmp) != VK_SUCCESS) return false;
        f->acquire_fence = acq_tmp;
        f->acquire_fence_pending = false;
    }
    return true;
}

// The stable partitions reuse this allocation one geometry type at a time.
static_assert(sizeof(TriInst) <= sizeof(QuadInst) && _Alignof(TriInst) <= _Alignof(QuadInst));
static_assert(sizeof(ImageInst) <= sizeof(QuadInst) && _Alignof(ImageInst) <= _Alignof(QuadInst));
static_assert(sizeof(StrokeInst) <= sizeof(QuadInst) && _Alignof(StrokeInst) <= _Alignof(QuadInst));

static bool vk_ensure_scratch(BloodAndroidRenderer *r, uint32_t needed) {
    if (needed == 0u || needed <= r->quad_scratch_cap) return true;
    if (needed > BLOOD_VK_MAX_QUADS) return false;
    uint32_t cap = r->quad_scratch_cap == 0u ? BLOOD_VK_INITIAL_QUADS : r->quad_scratch_cap;
    while (cap < needed) cap = cap > BLOOD_VK_MAX_QUADS / 2u ? BLOOD_VK_MAX_QUADS : cap * 2u;
    if ((size_t)cap > SIZE_MAX / sizeof(QuadInst)) return false;
    size_t align = _Alignof(QuadInst) < sizeof(void *) ? sizeof(void *) : _Alignof(QuadInst);
    void *mem = NULL;
    if (posix_memalign(&mem, align, (size_t)cap * sizeof(QuadInst)) != 0 || mem == NULL) return false;
    free(r->quad_scratch);
    r->quad_scratch = (QuadInst *)mem;
    r->quad_scratch_cap = cap;
    return true;
}

static void vk_destroy_vb(const BloodAndroidRenderer *r, BloodVkFrame *f) {
    if (f->vb_mem != VK_NULL_HANDLE) {
        if (f->vb_mapped != NULL) { r->vk.UnmapMemory(r->device, f->vb_mem); f->vb_mapped = NULL; }
        r->vk.FreeMemory(r->device, f->vb_mem, NULL);
        f->vb_mem = VK_NULL_HANDLE;
    }
    if (f->vb != VK_NULL_HANDLE) { r->vk.DestroyBuffer(r->device, f->vb, NULL); f->vb = VK_NULL_HANDLE; }
    f->vb_capacity = 0u;
}

// Prefer HOST_CACHED while keeping HOST_COHERENT so rotated-card CPU readback
// avoids uncached memory without requiring explicit flush/invalidate calls.
static uint32_t vk_pick_vb_memory_type(const VkPhysicalDeviceMemoryProperties *props, uint32_t type_bits) {
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const VkMemoryPropertyFlags cached = want | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    uint32_t mt = UINT32_MAX;
    uint32_t mcount = props->memoryTypeCount < VK_MAX_MEMORY_TYPES ? props->memoryTypeCount : VK_MAX_MEMORY_TYPES;
    for (uint32_t i = 0u; i < mcount; i++) {
        if ((type_bits & (1u << i)) == 0u) continue;
        VkMemoryPropertyFlags flags = props->memoryTypes[i].propertyFlags;
        if ((flags & cached) == cached) return i;
        if (mt == UINT32_MAX && (flags & want) == want) mt = i;
    }
    return mt;
}

static bool vk_ensure_vb(BloodAndroidRenderer *r, BloodVkFrame *f, uint32_t needed) {
    uint32_t pixels = r->images ? r->images->bytes : 0;
    if (needed == 0 || (needed <= f->vb_capacity && pixels <= f->pixel_capacity)) return true;
    uint32_t prefix = f->pixel_capacity ? f->pixel_capacity : 16;
    while (prefix < pixels) prefix *= 2;
    if (needed > BLOOD_VK_MAX_QUADS) return false;
    uint32_t cap = f->vb_capacity == 0u ? BLOOD_VK_INITIAL_QUADS : f->vb_capacity;
    while (cap < needed) cap = cap > BLOOD_VK_MAX_QUADS / 2u ? BLOOD_VK_MAX_QUADS : cap * 2u;

    const VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = prefix + (VkDeviceSize)cap * sizeof(VkQuadGpu), .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkBuffer buf_tmp = VK_NULL_HANDLE;
    VkResult rc = r->vk.CreateBuffer(r->device, &bci, NULL, &buf_tmp);
    if (rc != VK_SUCCESS) { vk_note_err(r, rc); return false; }
    VkBuffer buf = buf_tmp;

    VkMemoryRequirements req;
    r->vk.GetBufferMemoryRequirements(r->device, buf, &req);
    uint32_t mt = vk_pick_vb_memory_type(&r->mem_props, req.memoryTypeBits);
    if (mt == UINT32_MAX) { r->vk.DestroyBuffer(r->device, buf, NULL); return false; }

    const VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = mt };
    VkDeviceMemory mem_tmp = VK_NULL_HANDLE;
    rc = r->vk.AllocateMemory(r->device, &mai, NULL, &mem_tmp);
    if (rc != VK_SUCCESS) { vk_note_err(r, rc); r->vk.DestroyBuffer(r->device, buf, NULL); return false; }
    VkDeviceMemory mem = mem_tmp;

    rc = r->vk.BindBufferMemory(r->device, buf, mem, 0u);
    if (rc != VK_SUCCESS) { vk_note_err(r, rc); r->vk.FreeMemory(r->device, mem, NULL); r->vk.DestroyBuffer(r->device, buf, NULL); return false; }

    void *mapped_tmp = NULL;
    rc = r->vk.MapMemory(r->device, mem, 0u, bci.size, 0u, &mapped_tmp);
    if (rc != VK_SUCCESS || mapped_tmp == NULL) {
        if (rc == VK_SUCCESS) r->vk.UnmapMemory(r->device, mem);
        else vk_note_err(r, rc);
        r->vk.FreeMemory(r->device, mem, NULL);
        r->vk.DestroyBuffer(r->device, buf, NULL);
        return false;
    }
    vk_destroy_vb(r, f);
    f->vb = buf; f->vb_mem = mem; f->vb_mapped = mapped_tmp; f->vb_capacity = cap;
    f->pixel_capacity = prefix;
    f->generation = 0;
    VkDescriptorBufferInfo info = { .buffer = buf, .range = prefix };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = f->pixel_set, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .pBufferInfo = &info };
    r->vk.UpdateDescriptorSets(r->device, 1, &write, 0, NULL);
    return true;
}

// The fence protects both the packed RGBA8 prefix and the instance data that
// follows it. A fresh renderer or buffer starts with no uploaded generation.
static void vk_upload_images(BloodVkFrame *f, const AndroidImages *images) {
    if (!images || f->generation == images->generation) return;
    uint32_t offset = 0;
    for (uint32_t i = 0; i < ANDROID_IMAGE_SLOTS; i++) {
        AndroidImage image = images->slots[i];
        if (!image.rgba) continue;
        f->offsets[i] = offset / 4;
        memcpy((uint8_t *)f->vb_mapped + offset, image.rgba, android_image_bytes(image));
        offset += android_image_bytes(image);
    }
    f->generation = images->generation;
}

enum { RECT, TRIANGLE, IMAGE, STROKE, DRAW_TYPES };
typedef struct VkDraws {
    CardMarkers cards;
    uint32_t first[DRAW_TYPES];
    uint32_t counts[DRAW_TYPES][BLOOD_VK_TEXT_BUCKETS];
} VkDraws;

// Additional kinds use the existing instance layout. Only the vertex shader
// interprets rect as two vertices for triangles, or control points for strokes.
enum { VK_TRI = 100, VK_IMAGE = 101, VK_STROKE = 102 };

static void vk_set_clip(VkQuadGpu *g, const ClipRect *clips, uint32_t ix) {
    if (ix == UI_NO_CLIP) return;
    memcpy(g->clip, &clips[ix].rect, sizeof(g->clip));
    memcpy(g->clip_radii, &clips[ix].radii, sizeof(g->clip_radii));
}

static uint32_t vk_pack_scene(BloodAndroidRenderer *r, BloodVkFrame *f, VkDraws *draws,
    const QuadInst *q, uint32_t nq, const TriInst *tri, uint32_t nt, const ImageInst *images,
    uint32_t nm, const StrokeInst *lines, uint32_t nl, const ClipRect *clips, uint32_t nc) {
    VkQuadGpu *dst = (VkQuadGpu *)((uint8_t *)f->vb_mapped + f->pixel_capacity);
    uint32_t base, ov;
    void *scratch = r->quad_scratch;
    ui_partition_quads_banded(q, nq, nc, scratch, nq, &base, NULL, NULL, &ov, NULL, NULL);
    uint32_t n = vk_unpack_quads(dst, scratch, base + ov, clips, nc, draws->counts[RECT], &draws->cards);
    for (uint32_t mi = 0u; mi < draws->cards.count; mi++) {
        const QuadInst *mk = &draws->cards.items[mi];
        if (mk->kind == VK_CARD_STRETCH && (mk->flags & UI_FLAG_CLIP_INDEX) != 0u) {
            uint32_t ci = mk->flags >> 16u;
            if (clips != NULL && ci < nc) draws->cards.clips[mi] = clips[ci];
        }
    }
    draws->first[TRIANGLE] = n;
    ui_partition_tris_banded(tri, nt, nc, scratch, nt, &base, NULL, NULL, &ov, NULL, NULL);
    const TriInst *tris = scratch;
    for (uint32_t i = 0; i < base + ov; i++) {
        const TriInst *t = &tris[i];
        VkQuadGpu *g = &dst[n++];
        *g = (VkQuadGpu){ .meta = { VK_TRI }, .rect = { t->a[0], t->a[1], t->b[0], t->b[1] },
                          .radii = { t->c[0], t->c[1] } };
        vk_unpack_f16x4(g->fill, &t->ink_a);
        vk_unpack_f16x4(g->second_ink, &t->ink_b);
        vk_unpack_f16x4(g->shadow, &t->ink_c);
        vk_set_clip(g, clips, t->meta[0]);
        draws->counts[TRIANGLE][(i < base ? 0 : 256) + ui_tri_band(t)]++;
    }
    draws->first[IMAGE] = n;
    ui_partition_images_banded(images, nm, nc, scratch, nm, &base, NULL, NULL, &ov, NULL, NULL);
    const ImageInst *sorted = scratch;
    for (uint32_t i = 0; i < base + ov; i++) {
        const ImageInst *m = &sorted[i];
        if (!r->images || !m->image || m->image > ANDROID_IMAGE_SLOTS) continue;
        uint32_t ix = m->image - 1;
        AndroidImage image = r->images->slots[ix];
        if (!image.rgba) continue;
        VkQuadGpu *g = &dst[n++];
        *g = (VkQuadGpu){ .meta = { VK_IMAGE, f->offsets[ix] }, .border = { image.width, image.height } };
        memcpy(g->rect, &m->rect, sizeof(g->rect));
        memcpy(g->radii, &m->uv, sizeof(g->radii));
        vk_unpack_f16x4(g->fill, &m->tint);
        if (m->flags & UI_FLAG_CLIP_INDEX) vk_set_clip(g, clips, m->flags >> 16);
        else memcpy(g->clip, &m->clip, sizeof(g->clip));
        draws->counts[IMAGE][(i < base ? 0 : 256) + ui_draw_band(m->flags)]++;
    }
    draws->first[STROKE] = n;
    ui_partition_strokes_banded(lines, nl, nc, scratch, nl, &base, NULL, NULL, &ov, NULL, NULL);
    const StrokeInst *strokes = scratch;
    for (uint32_t i = 0; i < base + ov; i++) {
        const StrokeInst *line = &strokes[i];
        VkQuadGpu *g = &dst[n++];
        *g = (VkQuadGpu){ .meta = { VK_STROKE, line->meta[2] }, .shadow = { line->meta[1], line->meta[3] } };
        memcpy(g->rect, &line->ctrl, sizeof(g->rect));
        memcpy(g->radii, &line->end_w, sizeof(g->radii));
        vk_unpack_f16x4(g->border, &line->arc);
        vk_unpack_f16x4(g->fill, &line->ink);
        vk_set_clip(g, clips, line->meta[0]);
        draws->counts[STROKE][(i < base ? 0 : 256) + ui_stroke_band(line)]++;
    }
    return n;
}

typedef struct CardRange {
    uint32_t slot, first, last;
    VkExtent2D size;
    CardPose pose;
} CardRange;

typedef struct CardCand {
    uint32_t marker_ix, slot, first, last;
    bool is_stretch;
    float alpha, origin[2];
    float box[4], data[4];
    VkExtent2D size;
    uint64_t key;
} CardCand;

typedef struct CardTextSnap {
    uint32_t first, last;
    float dx, dy;
} CardTextSnap;

// Snap an axis-aligned card origin (in dp) down to an integer physical pixel.
// Rejects non-finite values and coordinates past 2^24 px where float32 stops
// representing every integer pixel.
static bool card_snap_origin(float bx, float by, float s, float *sx_out, float *sy_out) {
    if (!isfinite(bx) || !isfinite(by) || !(isfinite(s) && s > 0.0f)) return false;
    double ds = (double)s;
    double x0 = floor((double)bx * ds);
    double y0 = floor((double)by * ds);
    if (!isfinite(x0) || !isfinite(y0) ||
        fabs(x0) > 16777216.0 || fabs(y0) > 16777216.0) {
        return false;
    }
    double sx_d = x0 / ds;
    double sy_d = y0 / ds;
    if (!(fabs(sx_d) <= (double)FLT_MAX) || !(fabs(sy_d) <= (double)FLT_MAX)) {
        return false;
    }
    *sx_out = (float)sx_d;
    *sy_out = (float)sy_d;
    return true;
}

// Axis-aligned VK_CARD_ROTATE (angle == 0) snaps its offscreen origin and
// padded extent to integer physical pixels so every texel maps 1:1 to a
// screen pixel under the linear card sampler, avoiding bilinear blur on
// group_opacity handoff to direct draw.
static bool card_snap_bounds(const float box[4], float s, float pad,
    float *ox_out, float *oy_out, float *w_out, float *h_out) {
    if (!vk_finite4(box) || !(box[2] > 0.0f) || !(box[3] > 0.0f) ||
        !(isfinite(s) && s > 0.0f) || !(isfinite(pad) && pad >= 0.0f)) {
        return false;
    }
    double ds = (double)s;
    double dp = (double)pad;
    double x0 = floor((double)box[0] * ds);
    double y0 = floor((double)box[1] * ds);
    double x1 = ceil(((double)box[0] + (double)box[2]) * ds);
    double y1 = ceil(((double)box[1] + (double)box[3]) * ds);
    double ox_px = x0 - dp;
    double oy_px = y0 - dp;
    double w = (x1 - x0) + 2.0 * dp;
    double h = (y1 - y0) + 2.0 * dp;
    if (!isfinite(x0) || !isfinite(y0) ||
        !isfinite(ox_px) || !isfinite(oy_px) || !isfinite(w) || !isfinite(h)) {
        return false;
    }
    if (fabs(x0) > 16777216.0 || fabs(y0) > 16777216.0 ||
        fabs(ox_px) > 16777216.0 || fabs(oy_px) > 16777216.0) {
        return false;
    }
    if (!(w >= 1.0 && w <= (double)VK_CARD_MAX_PIXELS) ||
        !(h >= 1.0 && h <= (double)VK_CARD_MAX_PIXELS)) {
        return false;
    }
    double ox_d = ox_px / ds;
    double oy_d = oy_px / ds;
    if (!(fabs(x0 / ds) <= (double)FLT_MAX) || !(fabs(y0 / ds) <= (double)FLT_MAX) ||
        !(fabs(ox_d) <= (double)FLT_MAX) || !(fabs(oy_d) <= (double)FLT_MAX) ||
        !(fabs(w / ds) <= (double)FLT_MAX) || !(fabs(h / ds) <= (double)FLT_MAX)) {
        return false;
    }
    *ox_out = (float)ox_d;
    *oy_out = (float)oy_d;
    *w_out = (float)w;
    *h_out = (float)h;
    return true;
}

static uint64_t card_hash(uint64_t h, const void *bytes, size_t n) {
    const unsigned char *p = bytes;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * UINT64_C(1099511628211);
    return h;
}

// Remove translation from both the draw and its key. Quantize local
// coordinates to ignore roundoff from subtracting the card's world origin.
static void card_point(float p[2], float x, float y) {
    p[0] = roundf((p[0] - x) * 1024) / 1024;
    p[1] = roundf((p[1] - y) * 1024) / 1024;
}

static uint32_t card_grow_dim(uint32_t cur, uint32_t need, uint32_t limit) {
    uint32_t want = need > cur ? need : cur;
    if (cur > 0u && need > cur && cur <= VK_CARD_MAX_PIXELS) {
        uint32_t grown = cur + cur / 2u;
        if (grown > want) want = grown;
    }
    return want > limit ? limit : want;
}

// When an offscreen group-opacity card cannot be allocated or exceeds device
// limits, scale the already-unpacked premultiplied draws in [first, last] so
// the subtree falls back to per-primitive alpha instead of popping to opaque.
static void card_scale_fallback_alpha(const BloodVkFrame *f, const VkDraws *draws,
    const BloodVkTextFramePrep *text, uint32_t first, uint32_t last, float alpha) {
    if (!(alpha < 1.0f)) return;
    VkQuadGpu *q = (VkQuadGpu *)((uint8_t *)f->vb_mapped + f->pixel_capacity);
    uint32_t idx[DRAW_TYPES], t = 0;
    memcpy(idx, draws->first, sizeof(idx));
    for (uint32_t b = 0; b <= last; b++) {
        for (uint32_t type = 0; type < DRAW_TYPES; type++) {
            uint32_t n = draws->counts[type][b];
            if (b >= first && n) {
                for (uint32_t i = idx[type]; i < idx[type] + n; i++) {
                    VkQuadGpu *g = &q[i];
                    for (uint32_t k = 0; k < 4u; k++) g->fill[k] *= alpha;
                    if (type == RECT) {
                        for (uint32_t k = 0; k < 4u; k++) g->second_ink[k] *= alpha;
                        if (g->meta[0] == 0u) g->shadow[3] *= alpha;
                        else if (g->meta[0] == 5u) g->shadow[1] *= alpha;
                    } else if (type == TRIANGLE) {
                        for (uint32_t k = 0; k < 4u; k++) {
                            g->second_ink[k] *= alpha;
                            g->shadow[k] *= alpha;
                        }
                    }
                }
            }
            idx[type] += n;
        }
        uint32_t end = t + text->band_counts[b];
        if (b >= first) {
            for (uint32_t i = t; i < end; i++) {
                for (uint32_t k = 0; k < 4u; k++) text->vertices[i].color[k] *= alpha;
            }
        }
        t = end;
    }
}

static uint64_t card_marker_key(const QuadInst *m) {
    uint64_t r_bits = 0u, s_bits = 0u;
    memcpy(&r_bits, &m->radii, sizeof(r_bits));
    memcpy(&s_bits, &m->shadow, sizeof(s_bits));
    uint64_t tag = ((uint64_t)m->kind << 1u) | ((m->flags & UI_FLAG_OVERLAY) ? 1u : 0u);
    uint64_t k = r_bits ^ (s_bits * UINT64_C(0x9e3779b97f4a7c15)) ^ (tag * UINT64_C(0xbf58476d1ce4e5b9));
    return k ? k : 1u;
}

static uint64_t card_other_pixels(const Card *c, uint32_t skip) {
    uint64_t total = 0u;
    for (uint32_t i = 0u; i < VK_MAX_CARDS; i++) {
        if (i == skip || !c->slots[i].image) continue;
        uint64_t px = (uint64_t)c->slots[i].size.width * (uint64_t)c->slots[i].size.height;
        if (px > UINT64_MAX - total) return UINT64_MAX;
        total += px;
    }
    return total;
}

static bool card_wait_other_frame(BloodAndroidRenderer *r, bool *waited, bool *failed) {
    if (*failed) return false;
    if (*waited) return true;
    // The preceding frame may still sample card textures being freed or resized.
    VkFence fence = r->frames[(r->frame_index + 1u) % BLOOD_VK_FRAMES].in_flight;
    VkResult rc = r->vk.WaitForFences(r->device, 1u, &fence, VK_TRUE, UINT64_MAX);
    if (rc != VK_SUCCESS) {
        vk_note_err(r, rc);
        *failed = true;
        return false;
    }
    *waited = true;
    return true;
}

static uint64_t card_localize_and_hash(const BloodVkFrame *f, const VkDraws *draws,
    const BloodVkTextFramePrep *text, float s, VkExtent2D size,
    uint32_t first, uint32_t last, float x, float y) {
    uint64_t hash = card_hash(UINT64_C(14695981039346656037), &s, sizeof(s));
    hash = card_hash(hash, &size, sizeof(size));
    VkQuadGpu *q = (VkQuadGpu *)((uint8_t *)f->vb_mapped + f->pixel_capacity);
    uint32_t idx[DRAW_TYPES], t = 0u;
    memcpy(idx, draws->first, sizeof(idx));
    for (uint32_t b = 0u; b <= last; b++) {
        for (uint32_t type = 0u; type < DRAW_TYPES; type++) {
            uint32_t n = draws->counts[type][b];
            if (b >= first && n) {
                hash = card_hash(hash, &n, sizeof(n));
                if (type == IMAGE) hash = card_hash(hash, &f->generation, sizeof(f->generation));
                for (uint32_t i = idx[type]; i < idx[type] + n; i++) {
                    VkQuadGpu *g = &q[i];
                    card_point(g->rect, x, y);
                    if (type == TRIANGLE || (type == STROKE && g->shadow[1] != 2.0f)) {
                        card_point(g->rect + 2, x, y);
                        card_point(g->radii, x, y);
                    }
                    if (g->clip[2] > 0) card_point(g->clip, x, y);
                    hash = card_hash(hash, g, sizeof(*g));
                }
            }
            idx[type] += n;
        }
        uint32_t end = t + text->band_counts[b];
        if (b >= first) {
            for (uint32_t i = t; i < end; i++) {
                VkTextQuadGpu *g = &text->vertices[i];
                card_point(g->rect, x, y);
                if (g->clip[2] > 0) card_point(g->clip, x, y);
                if (g->fade[0] > 0) g->fade[1] = roundf((g->fade[1] - y) * 1024) / 1024;
                // Atlas slots can be reused after a reset. New glyphs elsewhere
                // in the same atlas leave the card's pixels unchanged.
                uint64_t generation = g->color[3] < 0 ? text->color_generation : text->mask_generation;
                hash = card_hash(hash, &generation, sizeof(generation));
                hash = card_hash(hash, g, sizeof(*g));
            }
        }
        t = end;
    }
    return hash | 1u;
}

static uint32_t card_prepare_all(BloodAndroidRenderer *r, const BloodVkFrame *f, VkDraws *draws,
    const BloodVkTextFramePrep *text, float s, CardRange ranges[VK_MAX_CARDS]) {
    Card *c = &r->card;
    // Reset pending to last submitted content so a prior failed submit cannot leak forward.
    for (uint32_t i = 0u; i < VK_MAX_CARDS; i++) {
        c->slots[i].pending = c->slots[i].content;
    }
    if (draws->cards.has_overflow) {
        uint32_t b = 0u;
        while (b < BLOOD_VK_TEXT_BUCKETS) {
            float a = draws->cards.overflow_alpha[b];
            if (!(a < 1.0f)) { b++; continue; }
            uint32_t end = b;
            while (end + 1u < BLOOD_VK_TEXT_BUCKETS && draws->cards.overflow_alpha[end + 1u] == a) {
                end++;
            }
            card_scale_fallback_alpha(f, draws, text, b, end, a);
            b = end + 1u;
        }
    }
    uint32_t max_w = r->max_image_dim_2d < r->max_fb_width ? r->max_image_dim_2d : r->max_fb_width;
    uint32_t max_h = r->max_image_dim_2d < r->max_fb_height ? r->max_image_dim_2d : r->max_fb_height;
    // Capping at 2^24 keeps (float)max_w/max_h exact so the cast below cannot overflow.
    if (max_w > VK_CARD_MAX_PIXELS) max_w = VK_CARD_MAX_PIXELS;
    if (max_h > VK_CARD_MAX_PIXELS) max_h = VK_CARD_MAX_PIXELS;

    CardCand cand[VK_MAX_CARDS];
    uint32_t cand_n = 0u;
    uint32_t mcount = draws->cards.count < VK_MAX_CARDS ? draws->cards.count : VK_MAX_CARDS;
    for (uint32_t mi = 0u; mi < mcount; mi++) {
        const QuadInst *marker = &draws->cards.items[mi];
        if (marker->kind != VK_CARD_ROTATE && marker->kind != VK_CARD_STRETCH) continue;
        bool is_stretch = marker->kind == VK_CARD_STRETCH;
        uint32_t first = 0u, last = 0u;
        if (!card_marker_bands(marker, &first, &last)) continue;
        float alpha = is_stretch ? 1.0f : card_marker_alpha(marker);
        float box[4], data[4];
        memcpy(box, &marker->rect, sizeof(box));
        memcpy(data, &marker->clip, sizeof(data));
        if (!vk_finite4(box) || !vk_finite4(data) || !(box[2] > 0.0f) || !(box[3] > 0.0f) ||
            !(isfinite(s) && s > 0.0f)) {
            if (!is_stretch && alpha < 1.0f) card_scale_fallback_alpha(f, draws, text, first, last, alpha);
            continue;
        }
        bool overlaps = false;
        for (uint32_t j = 0u; j < cand_n; j++) {
            if (first <= cand[j].last && last >= cand[j].first) { overlaps = true; break; }
        }
        if (overlaps) {
            if (!is_stretch && alpha < 1.0f) card_scale_fallback_alpha(f, draws, text, first, last, alpha);
            continue;
        }
        float pad = is_stretch ? 0.0f : 2.0f;
        if (!is_stretch) {
            // Match quad.vert's full shadow support, plus a transparent filter gutter.
            VkQuadGpu *q = (VkQuadGpu *)((uint8_t *)f->vb_mapped + f->pixel_capacity);
            uint32_t at = 0u;
            for (uint32_t b = 0u; b <= last; b++) {
                uint32_t end = at + draws->counts[RECT][b];
                if (b >= first) {
                    for (uint32_t i = at; i < end; i++) {
                        float *sh = q[i].shadow;
                        if (sh[0] > 0 && sh[3] > 0) {
                            pad = fmaxf(pad, sh[0] * 2.4f + fabsf(sh[1]) + fmaxf(sh[2], 0) + 3);
                        }
                    }
                }
                at = end;
            }
            pad = ceilf(pad * s) + 2;
        }
        float ox = 0.0f, oy = 0.0f, w = 0.0f, h = 0.0f;
        if (!is_stretch && data[0] == 0.0f) {
            if (!card_snap_bounds(box, s, pad, &ox, &oy, &w, &h)) {
                if (alpha < 1.0f) card_scale_fallback_alpha(f, draws, text, first, last, alpha);
                continue;
            }
        } else {
            w = ceilf(box[2] * s) + 2 * pad;
            h = ceilf(box[3] * s) + 2 * pad;
            ox = box[0] - pad / s;
            oy = box[1] - pad / s;
        }
        if (!(w >= 1.0f && w <= (float)max_w) || !(h >= 1.0f && h <= (float)max_h)) {
            if (!is_stretch && alpha < 1.0f) card_scale_fallback_alpha(f, draws, text, first, last, alpha);
            continue;
        }
        uint32_t uw = (uint32_t)w, uh = (uint32_t)h;
        if ((uint64_t)uw * (uint64_t)uh > VK_CARD_MAX_PIXELS) {
            if (!is_stretch && alpha < 1.0f) card_scale_fallback_alpha(f, draws, text, first, last, alpha);
            continue;
        }
        CardCand *cc = &cand[cand_n++];
        *cc = (CardCand){
            .marker_ix = mi, .slot = UINT32_MAX, .first = first, .last = last,
            .is_stretch = is_stretch, .alpha = alpha, .origin = { ox, oy },
            .size = { uw, uh }, .key = card_marker_key(marker),
        };
        memcpy(cc->box, box, sizeof(box));
        memcpy(cc->data, data, sizeof(data));
    }

    // Stable slot matching: (1) exact key, (2) smallest fitting texture, (3) empty, (4) remaining.
    bool slot_used[VK_MAX_CARDS] = {0};
    for (uint32_t ci = 0u; ci < cand_n; ci++) {
        for (uint32_t si = 0u; si < VK_MAX_CARDS; si++) {
            if (!slot_used[si] && c->slots[si].image && c->slots[si].key == cand[ci].key) {
                cand[ci].slot = si;
                slot_used[si] = true;
                break;
            }
        }
    }
    for (uint32_t ci = 0u; ci < cand_n; ci++) {
        if (cand[ci].slot != UINT32_MAX) continue;
        uint32_t best = UINT32_MAX;
        uint64_t best_px = UINT64_MAX;
        for (uint32_t si = 0u; si < VK_MAX_CARDS; si++) {
            if (slot_used[si] || !c->slots[si].image) continue;
            if (c->slots[si].size.width >= cand[ci].size.width &&
                c->slots[si].size.height >= cand[ci].size.height) {
                uint64_t px = (uint64_t)c->slots[si].size.width * (uint64_t)c->slots[si].size.height;
                if (best == UINT32_MAX || px < best_px) { best = si; best_px = px; }
            }
        }
        if (best != UINT32_MAX) { cand[ci].slot = best; slot_used[best] = true; }
    }
    for (uint32_t ci = 0u; ci < cand_n; ci++) {
        if (cand[ci].slot != UINT32_MAX) continue;
        for (uint32_t si = 0u; si < VK_MAX_CARDS; si++) {
            if (!slot_used[si] && !c->slots[si].image) {
                cand[ci].slot = si;
                slot_used[si] = true;
                break;
            }
        }
    }
    for (uint32_t ci = 0u; ci < cand_n; ci++) {
        if (cand[ci].slot != UINT32_MAX) continue;
        for (uint32_t si = 0u; si < VK_MAX_CARDS; si++) {
            if (!slot_used[si]) {
                cand[ci].slot = si;
                slot_used[si] = true;
                break;
            }
        }
    }

    // Free unused slot textures first so their pixels return to the aggregate budget.
    bool waited = false, fence_failed = false;
    for (uint32_t si = 0u; si < VK_MAX_CARDS; si++) {
        if (slot_used[si] || !c->slots[si].image) continue;
        if (!card_wait_other_frame(r, &waited, &fence_failed)) break;
        card_free_slot(r, si);
    }

    uint32_t out_n = 0u;
    for (uint32_t ci = 0u; ci < cand_n; ci++) {
        const CardCand *cc = &cand[ci];
        uint32_t si = cc->slot;
        CardSlot *cs = &c->slots[si];
        VkExtent2D size = cc->size;
        uint64_t other_px = card_other_pixels(c, si);
        uint64_t budget = other_px < VK_CARD_MAX_PIXELS ? ((uint64_t)VK_CARD_MAX_PIXELS - other_px) : 0u;
        uint64_t need_px = (uint64_t)size.width * (uint64_t)size.height;
        if (need_px > budget) {
            if (!cc->is_stretch && cc->alpha < 1.0f) {
                card_scale_fallback_alpha(f, draws, text, cc->first, cc->last, cc->alpha);
            }
            continue;
        }
        VkExtent2D alloc = size;
        if (cs->image && (size.width > cs->size.width || size.height > cs->size.height)) {
            uint32_t gw = card_grow_dim(cs->size.width, size.width, max_w);
            uint32_t gh = card_grow_dim(cs->size.height, size.height, max_h);
            if ((uint64_t)gw * (uint64_t)gh <= budget) {
                alloc = (VkExtent2D){ gw, gh };
            } else {
                uint32_t kw = size.width > cs->size.width ? size.width : cs->size.width;
                uint32_t kh = size.height > cs->size.height ? size.height : cs->size.height;
                if (kw <= max_w && kh <= max_h && (uint64_t)kw * (uint64_t)kh <= budget) {
                    alloc = (VkExtent2D){ kw, kh };
                }
            }
            if (!card_wait_other_frame(r, &waited, &fence_failed)) {
                if (!cc->is_stretch && cc->alpha < 1.0f) {
                    card_scale_fallback_alpha(f, draws, text, cc->first, cc->last, cc->alpha);
                }
                continue;
            }
            card_free_slot(r, si);
        } else if (cs->image && (uint64_t)cs->size.width * (uint64_t)cs->size.height > budget) {
            if (!cc->is_stretch && cc->alpha < 1.0f) {
                card_scale_fallback_alpha(f, draws, text, cc->first, cc->last, cc->alpha);
            }
            continue;
        }
        if (!cs->image) {
            if (r->device_lost || (!card_create(r, si, alloc) &&
                (r->device_lost || (alloc.width == size.width && alloc.height == size.height) ||
                 !card_create(r, si, size)))) {
                if (!cc->is_stretch && cc->alpha < 1.0f) {
                    card_scale_fallback_alpha(f, draws, text, cc->first, cc->last, cc->alpha);
                }
                continue;
            }
        }
        cs->key = cc->key;
        CardRange *range = &ranges[out_n++];
        range->slot = si;
        range->first = cc->first;
        range->last = cc->last;
        range->size = size;
        float x = cc->origin[0], y = cc->origin[1];
        if (cc->is_stretch) {
            range->pose = (CardPose){
                .rect = { cc->box[0], cc->box[1], cc->box[2], cc->box[3] },
                .pivot = { cc->box[0], cc->box[1] },
                .stretch = { cc->data[0], cc->data[1] },
                .uv_scale = { (cc->box[2] * s) / (float)cs->size.width, (cc->box[3] * s) / (float)cs->size.height },
                .scale = s,
                .fade_top = cc->data[2] > 1e-3f ? cc->data[2] : 0.0f,
                .alpha = 1.0f,
            };
            float mc[4], mr[4];
            memcpy(mc, &draws->cards.clips[cc->marker_ix].rect, sizeof(mc));
            memcpy(mr, &draws->cards.clips[cc->marker_ix].radii, sizeof(mr));
            if (vk_finite4(mc) && mc[2] > 0.0f && mc[3] > 0.0f) {
                memcpy(range->pose.clip, mc, sizeof(mc));
                for (uint32_t k = 0u; k < 4u; k++) {
                    range->pose.clip_radii[k] = (isfinite(mr[k]) && mr[k] > 0.0f) ? mr[k] : 0.0f;
                }
            }
        } else {
            range->pose = (CardPose){
                .angle = cc->data[0] * 0.01745329252f,
                .rect = { x, y, (float)size.width / s, (float)size.height / s },
                .pivot = { cc->box[0] + cc->data[1] * cc->box[2], cc->box[1] + cc->data[2] * cc->box[3] },
                .uv_scale = { (float)size.width / (float)cs->size.width, (float)size.height / (float)cs->size.height },
                .scale = s,
                .alpha = cc->alpha,
            };
        }
        cs->pending = card_localize_and_hash(f, draws, text, s, size, cc->first, cc->last, x, y);
    }
    return out_n;
}

static bool vk_record_frame(
    BloodAndroidRenderer *r, const BloodVkFrame *f, uint32_t frame_idx, uint32_t img_idx,
    VkDraws *draws,
    const BloodVkTextFramePrep *tprep) {
    const VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkResult rc = r->vk.ResetCommandPool(r->device, f->cmd_pool, 0u);
    if (rc != VK_SUCCESS) { vk_note_err(r, rc); return false; }
    rc = r->vk.BeginCommandBuffer(f->cmd_buf, &bi);
    if (rc != VK_SUCCESS) { vk_note_err(r, rc); return false; }
    if (tprep->has_upload) {
        blood_vk_text_record_upload(r->text_pass, f->cmd_buf, frame_idx, tprep->upload_y0, tprep->upload_y1);
    }
    float s = (isfinite(r->scale) && r->scale > 0.0f) ? r->scale : 1.0f;
    CardRange ranges[VK_MAX_CARDS] = {0};
    Card *c = &r->card;
    uint32_t card_n = card_prepare_all(r, f, draws, tprep, s, ranges);
    bool need_barrier = false;
    for (uint32_t i = 0u; i < card_n; i++) {
        const CardSlot *cs = &c->slots[ranges[i].slot];
        if (cs->pending != cs->content && cs->content != 0u) {
            need_barrier = true;
            break;
        }
    }
    if (need_barrier) {
        r->vk.CmdPipelineBarrier(f->cmd_buf, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 0, NULL);
    }
    for (uint32_t pass = 0u; pass <= card_n; pass++) {
        bool offscreen = pass < card_n;
        CardRange *cur = offscreen ? &ranges[pass] : NULL;
        CardSlot *cs = offscreen ? &c->slots[cur->slot] : NULL;
        if (offscreen && cs->pending == cs->content) continue;
        VkExtent2D size = offscreen ? cur->size : r->extent;
        // Widen renderArea by 1 px inside the backing image to clear the linear-filter neighbor texel.
        VkExtent2D area = size;
        if (offscreen) {
            if (area.width < cs->size.width) area.width += 1u;
            if (area.height < cs->size.height) area.height += 1u;
        }
        const VkClearValue clear = { .color = { .float32 = { 0, 0, 0, offscreen || r->translucent ? 0.0f : 1.0f } } };
        const VkRenderPassBeginInfo rp = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = offscreen ? c->pass : r->render_pass,
            .framebuffer = offscreen ? cs->framebuffer : r->framebuffers[img_idx],
            .renderArea = { .extent = area }, .clearValueCount = 1, .pClearValues = &clear };
        const VkViewport vp = { 0, 0, (float)size.width, (float)size.height, 0, 1 };
        const VkRect2D sc = { .extent = size };
        r->vk.CmdBeginRenderPass(f->cmd_buf, &rp, VK_SUBPASS_CONTENTS_INLINE);
        r->vk.CmdSetViewport(f->cmd_buf, 0, 1, &vp);
        r->vk.CmdSetScissor(f->cmd_buf, 0, 1, &sc);
        bool swap_axes = !offscreen && vk_transform_swaps_axes(r->pre_transform);
        float vp_w = (float)(swap_axes ? size.height : size.width) / s;
        float vp_h = (float)(swap_axes ? size.width : size.height) / s;
        uint32_t rot = offscreen ? 0 : vk_transform_rot_bits(r->pre_transform);
        const VkQuadPushConstants pc = { { vp_w, vp_h }, s, rot | (vk_encoded(r->view_format) ? 4u : 0u) };
        const BloodVkTextPush tpc = { { vp_w, vp_h }, s, rot };
        const VkDeviceSize off = f->pixel_capacity;
        uint32_t bound = 0u, t_off = 0u;
        uint32_t first[DRAW_TYPES];
        memcpy(first, draws->first, sizeof(first));
        for (uint32_t b = 0u; b < BLOOD_VK_TEXT_BUCKETS; b++) {
            if (offscreen) {
                if (b > cur->last) break;
                if (b < cur->first) {
                    for (uint32_t type = 0; type < DRAW_TYPES; type++) first[type] += draws->counts[type][b];
                    t_off += tprep->band_counts[b];
                    continue;
                }
            } else if (card_n > 0u) {
                uint32_t hit = UINT32_MAX;
                for (uint32_t k = 0u; k < card_n; k++) {
                    if (b >= ranges[k].first && b <= ranges[k].last) { hit = k; break; }
                }
                if (hit != UINT32_MAX) {
                    if (b == ranges[hit].first) {
                        CardRange *hr = &ranges[hit];
                        CardSlot *hs = &c->slots[hr->slot];
                        hr->pose.viewport[0] = vp_w;
                        hr->pose.viewport[1] = vp_h;
                        hr->pose.transform = rot;
                        r->vk.CmdBindPipeline(f->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, c->pipeline);
                        r->vk.CmdPushConstants(f->cmd_buf, c->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(CardPose), &hr->pose);
                        r->vk.CmdBindDescriptorSets(f->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, c->layout, 0, 1, &hs->set, 0, NULL);
                        r->vk.CmdDraw(f->cmd_buf, 6, 1, 0, 0);
                        bound = 0u;
                    }
                    for (uint32_t type = 0; type < DRAW_TYPES; type++) first[type] += draws->counts[type][b];
                    t_off += tprep->band_counts[b];
                    continue;
                }
            }
            for (uint32_t type = 0; type < DRAW_TYPES; type++) {
                uint32_t count = draws->counts[type][b];
                if (!count) continue;
                if (bound != 1u) {
                    r->vk.CmdBindPipeline(f->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, r->pipeline);
                    r->vk.CmdPushConstants(f->cmd_buf, r->pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0u, sizeof(pc), &pc);
                    r->vk.CmdBindVertexBuffers(f->cmd_buf, 0u, 1u, &f->vb, &off);
                    r->vk.CmdBindDescriptorSets(f->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        r->pipeline_layout, 0, 1, &f->pixel_set, 0, NULL);
                    bound = 1u;
                }
                r->vk.CmdDraw(f->cmd_buf, type == TRIANGLE ? 3 : 6, count, 0, first[type]);
                first[type] += count;
            }
            if (tprep->band_counts[b] > 0u) {
                if (bound != 2u) {
                    blood_vk_text_bind(r->text_pass, f->cmd_buf, frame_idx, &tpc);
                    bound = 2u;
                }
                r->vk.CmdDraw(f->cmd_buf, 6u, tprep->band_counts[b], 0u, t_off);
                t_off += tprep->band_counts[b];
            }
        }
        r->vk.CmdEndRenderPass(f->cmd_buf);
        if (offscreen) {
            VkImageMemoryBarrier read = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = cs->image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
            r->vk.CmdPipelineBarrier(f->cmd_buf, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &read);
        }
    }
    rc = r->vk.EndCommandBuffer(f->cmd_buf);
    if (rc != VK_SUCCESS) { vk_note_err(r, rc); return false; }
    return true;
}

// Caller must have already observed f->acquire_fence signaled (WaitForFences == VK_SUCCESS).
static bool vk_reset_acquire_fence(BloodAndroidRenderer *r, BloodVkFrame *f) {
    VkResult rc = r->vk.ResetFences(r->device, 1u, &f->acquire_fence);
    if (rc == VK_SUCCESS) return true;
    vk_note_err(r, rc);
    r->vk.DestroyFence(r->device, f->acquire_fence, NULL);
    f->acquire_fence = VK_NULL_HANDLE;
    if (r->device_lost) return false;
    const VkFenceCreateInfo afci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence acq_tmp = VK_NULL_HANDLE;
    if (r->vk.CreateFence(r->device, &afci, NULL, &acq_tmp) != VK_SUCCESS) {
        r->device_lost = true;
        return false;
    }
    f->acquire_fence = acq_tmp;
    return true;
}

static bool vk_recover_sync(BloodAndroidRenderer *r, BloodVkFrame *f, bool reset_fence) {
    bool waited_acq = false;
    if (f->acquire_fence_pending && f->acquire_fence != VK_NULL_HANDLE) {
        VkResult acq_wait = r->vk.WaitForFences(r->device, 1u, &f->acquire_fence, VK_TRUE, UINT64_MAX);
        if (acq_wait == VK_SUCCESS) {
            waited_acq = true;
            f->acquire_fence_pending = false;
        } else if (acq_wait == VK_ERROR_DEVICE_LOST) {
            f->acquire_fence_pending = false;
            r->device_lost = true;
        } else {
            // Async acquire signal may still be pending; leave image_available and acquire_fence intact.
            r->device_lost = true;
            return false;
        }
    }
    VkResult wait_rc = r->vk.DeviceWaitIdle(r->device);
    if (wait_rc != VK_SUCCESS && wait_rc != VK_ERROR_DEVICE_LOST) {
        // In-flight sync objects may still be referenced by the device; leave them for teardown.
        r->device_lost = true;
        return false;
    }
    if (f->image_available != VK_NULL_HANDLE) {
        r->vk.DestroySemaphore(r->device, f->image_available, NULL);
        f->image_available = VK_NULL_HANDLE;
    }
    if (reset_fence) {
        VkFence old = f->in_flight;
        if (r->images_in_flight != NULL) {
            for (uint32_t i = 0u; i < r->image_count; i++) {
                if (r->images_in_flight[i] == old) r->images_in_flight[i] = VK_NULL_HANDLE;
            }
        }
        if (old != VK_NULL_HANDLE) {
            r->vk.DestroyFence(r->device, old, NULL);
            f->in_flight = VK_NULL_HANDLE;
        }
    }
    if (wait_rc == VK_ERROR_DEVICE_LOST || r->device_lost) {
        r->device_lost = true;
        return false;
    }
    if (waited_acq && !vk_reset_acquire_fence(r, f)) return false;
    const VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkSemaphore sem_tmp = VK_NULL_HANDLE;
    if (r->vk.CreateSemaphore(r->device, &sci, NULL, &sem_tmp) != VK_SUCCESS) {
        r->device_lost = true;
        return false;
    }
    f->image_available = sem_tmp;
    if (reset_fence) {
        const VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT };
        VkFence fen_tmp = VK_NULL_HANDLE;
        if (r->vk.CreateFence(r->device, &fci, NULL, &fen_tmp) != VK_SUCCESS) {
            r->device_lost = true;
            return false;
        }
        f->in_flight = fen_tmp;
    }
    return true;
}

static void blood_vk_destroy(BloodAndroidRenderer *r) {
    if (r == NULL) return;
    bool safe_to_destroy = true;
    if (r->device != VK_NULL_HANDLE) {
        if (r->vk.DestroyDevice == NULL) {
            safe_to_destroy = false;
        } else if (r->queue != VK_NULL_HANDLE) {
            bool acq_ok = vk_wait_all_acquire_fences(r);
            VkResult wait_rc = (r->vk.DeviceWaitIdle != NULL)
                ? r->vk.DeviceWaitIdle(r->device)
                : VK_ERROR_OUT_OF_HOST_MEMORY;
            safe_to_destroy = acq_ok && (wait_rc == VK_SUCCESS || wait_rc == VK_ERROR_DEVICE_LOST);
        }
        if (safe_to_destroy) {
            blood_vk_text_destroy(r->text_pass, true);
            r->text_pass = NULL;
            vk_destroy_swapchain(r);
            card_destroy(r);
            if (r->pipeline != VK_NULL_HANDLE && r->vk.DestroyPipeline != NULL) r->vk.DestroyPipeline(r->device, r->pipeline, NULL);
            if (r->pixel_pool) r->vk.DestroyDescriptorPool(r->device, r->pixel_pool, NULL);
            if (r->pixel_layout) r->vk.DestroyDescriptorSetLayout(r->device, r->pixel_layout, NULL);
            if (r->pipeline_layout != VK_NULL_HANDLE && r->vk.DestroyPipelineLayout != NULL) r->vk.DestroyPipelineLayout(r->device, r->pipeline_layout, NULL);
            if (r->render_pass != VK_NULL_HANDLE && r->vk.DestroyRenderPass != NULL) r->vk.DestroyRenderPass(r->device, r->render_pass, NULL);
            for (uint32_t i = 0u; i < BLOOD_VK_FRAMES; i++) {
                BloodVkFrame *f = &r->frames[i];
                vk_destroy_vb(r, f);
                if (f->in_flight != VK_NULL_HANDLE && r->vk.DestroyFence != NULL) r->vk.DestroyFence(r->device, f->in_flight, NULL);
                if (f->acquire_fence != VK_NULL_HANDLE && r->vk.DestroyFence != NULL) r->vk.DestroyFence(r->device, f->acquire_fence, NULL);
                if (f->image_available != VK_NULL_HANDLE && r->vk.DestroySemaphore != NULL) r->vk.DestroySemaphore(r->device, f->image_available, NULL);
                if (f->cmd_pool != VK_NULL_HANDLE && r->vk.DestroyCommandPool != NULL) r->vk.DestroyCommandPool(r->device, f->cmd_pool, NULL);
            }
            if (r->vk.DestroyDevice != NULL) r->vk.DestroyDevice(r->device, NULL);
        } else {
#if defined(__ANDROID__)
            __android_log_print(ANDROID_LOG_WARN, BLOOD_VK_LOG_TAG, "skipping Vulkan teardown: %s",
                r->vk.DestroyDevice == NULL ? "DestroyDevice missing" : "idle wait failed");
#endif
            blood_vk_text_destroy(r->text_pass, false);
            r->text_pass = NULL;
            free(r->framebuffers);
            free(r->image_views);
            free(r->render_finished);
            free(r->images_in_flight);
        }
    }
    if (safe_to_destroy) {
        if (r->surface != VK_NULL_HANDLE && r->instance != VK_NULL_HANDLE && r->vk.DestroySurfaceKHR != NULL)
            r->vk.DestroySurfaceKHR(r->instance, r->surface, NULL);
        if (r->instance != VK_NULL_HANDLE && r->vk.DestroyInstance != NULL) r->vk.DestroyInstance(r->instance, NULL);
        if (r->vk_lib != NULL) (void)dlclose(r->vk_lib);
    }
    free(r->text_clip_scratch);
    free(r->text_byte_scratch);
    free(r->text_run_scratch);
    free(r->quad_scratch);
    free(r);
}

BloodAndroidRenderer *blood_android_vulkan_create_view(ANativeWindow *window, uint32_t w_px, uint32_t h_px,
                                                       float scale, bool encoded, bool translucent) {
    if (window == NULL || w_px == 0u || h_px == 0u || !isfinite(scale) || scale <= 0.0f) return NULL;
    BloodAndroidRenderer *r = calloc(1u, sizeof(*r));
    if (r == NULL) return NULL;
    r->prefer_encoded = encoded;
    r->translucent = translucent;
    r->window = window; r->width_px = w_px; r->height_px = h_px; r->scale = scale;
    r->swapchain_format = VK_FORMAT_UNDEFINED; r->view_format = VK_FORMAT_UNDEFINED;
    r->pre_transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    r->queue_family = UINT32_MAX;

    if (!vk_load_global(r) || !vk_create_instance(r) || !vk_load_instance(r) ||
        vk_create_surface(r) != VK_SUCCESS || !vk_pick_physical_device(r)) goto fail;

    const float prio = 1.0f;
    static const char *const k_dev_exts[3] = {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
        VK_KHR_SWAPCHAIN_MUTABLE_FORMAT_EXTENSION_NAME,
        VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME,
    };
    const VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = r->queue_family, .queueCount = 1u, .pQueuePriorities = &prio };
    const VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1u, .pQueueCreateInfos = &qci,
        .enabledExtensionCount = r->has_mutable_swapchain ? 3u : 1u, .ppEnabledExtensionNames = k_dev_exts,
    };
    const VkPushConstantRange pcr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0u, sizeof(VkQuadPushConstants) };
    const VkPipelineLayoutCreateInfo lci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &r->pixel_layout, .pushConstantRangeCount = 1u, .pPushConstantRanges = &pcr };
    VkDevice dev_tmp = VK_NULL_HANDLE;
    if (r->vk.CreateDevice(r->phys_device, &dci, NULL, &dev_tmp) != VK_SUCCESS) goto fail;
    r->device = dev_tmp;
    if (!vk_load_device(r)) goto fail;
    r->vk.GetDeviceQueue(r->device, r->queue_family, 0u, &r->queue);
    if (!vk_create_frames(r) || !vk_create_pixel_sets(r)) goto fail;
    VkPipelineLayout layout_tmp = VK_NULL_HANDLE;
    if (r->vk.CreatePipelineLayout(r->device, &lci, NULL, &layout_tmp) != VK_SUCCESS) goto fail;
    r->pipeline_layout = layout_tmp;
    if (!vk_recreate_swapchain(r)) goto fail;
    if (!card_ensure_pipeline(r) && r->device_lost) goto fail;
    JavaVM *vm = vk_copy_jvm();
    if (vm != NULL) {
        BloodVkTextVk tvk = { .encoded = vk_encoded(r->view_format), .device = r->device, .mem_props = r->mem_props };
#define BLOOD_VK_COPY_TEXT_FN(s) tvk.s = r->vk.s;
        BLOOD_VK_TEXT_FNS(BLOOD_VK_COPY_TEXT_FN)
#undef BLOOD_VK_COPY_TEXT_FN
        bool text_dev_lost = false;
        r->text_pass = blood_vk_text_create(
            vm, scale, r->max_image_dim_2d, &tvk, r->render_pass, &text_dev_lost);
        if (text_dev_lost) {
            r->device_lost = true;
            goto fail;
        }
#if defined(__ANDROID__)
        if (r->text_pass == NULL) {
            __android_log_print(ANDROID_LOG_WARN, BLOOD_VK_LOG_TAG,
                "failed to initialize Vulkan text pass; continuing in geometry-only mode");
        }
#endif
    }
    return r;
fail:
    blood_vk_destroy(r);
    return NULL;
}

static void blood_vk_resize(BloodAndroidRenderer *r, uint32_t w_px, uint32_t h_px, float scale) {
    if (r == NULL || r->device_lost || w_px == 0u || h_px == 0u || !isfinite(scale) || scale <= 0.0f) return;
    r->width_px = w_px; r->height_px = h_px; r->scale = scale; r->swapchain_dirty = true;
    if (r->text_pass != NULL && !r->text_disabled) blood_vk_text_set_scale(r->text_pass, scale);
}

// Use the same Unicode fallback as Linux. Rasterize at the current display scale
// through Paint, so a density change invalidates symbols along with regular text.
static bool vk_icon_run(BloodAndroidRenderer *r, const IconRun *ic, const uint8_t *bytes,
    uint64_t nb, uint32_t nc, TextRun *tr, const char **glyph) {
    uint8_t kind = ic->kind & UI_ICON_KIND_MASK;
    if (kind == UI_ICON_PREWARM || !ic->rgba[3] || !ic->byte_len ||
        (uint64_t)ic->byte_off + ic->byte_len > nb || ic->byte_len > BLOOD_ANDROID_ATLAS_MAX_KEY_BYTES ||
        !vk_finite4((const float *)&ic->rect) || ic->rect[2] <= 1 || ic->rect[3] <= 1) return false;
    *tr = (TextRun){ .rect = ic->rect, .clip = ic->clip, .align = 1u | UI_RUN_TRIM_CAP,
                     .byte_off = ic->byte_off, .byte_len = ic->byte_len };
    if (ic->kind & UI_ICON_OVERLAY) tr->align |= 0x80u;
    if (ic->kind & UI_ICON_CLIP_INDEX) {
        uint32_t ix;
        memcpy(&ix, &ic->clip, sizeof(ix));
        if (ix >= nc) return false;
        tr->align |= UI_RUN_CLIP_INDEX;
    }
    memcpy(tr->rgba, ic->rgba, 4);
    if ((kind != UI_ICON_SYMBOL || (ic->weight & UI_ICON_MULTICOLOR)) &&
        !(tr->rgba[0] | tr->rgba[1] | tr->rgba[2])) memset(tr->rgba, 128, 3);

    const uint8_t *name = bytes + ic->byte_off;
    *glyph = NULL;
    if (kind == UI_ICON_FILE) {
        *glyph = ui_icon_is_folder(name, ic->byte_len) ? "■" : "□";
    } else if (kind == UI_ICON_SYMBOL && name[0] < 128 && !ui_is_ascii_keycap(name, ic->byte_len)) {
        *glyph = ui_lookup_symbol(name, ic->byte_len);
    }
    if (*glyph) tr->byte_len = (uint32_t)strlen(*glyph);
    float side = fminf(ic->rect[2], ic->rect[3]);
    float pt = side * (kind == UI_ICON_EMOJI ? 0.65f : 0.8f);
    if (kind == UI_ICON_SYMBOL && ic->size_milli) pt = fminf(ic->size_milli / 64.0f, side * 0.95f);
    pt = fminf(pt, 1023.984375f);
    float advance = blood_vk_text_measure(r->text_pass, *glyph ? (const uint8_t *)*glyph : name,
                                          tr->byte_len, pt, 0, NULL, 0);
    if (advance > side) pt *= side * 0.96f / advance;
    tr->size_milli = (uint16_t)lroundf(fmaxf(pt, 1.0f) * 64.0f);
    return true;
}

// Grow-only scratch buffer that skips copying stale bytes from the previous frame.
// Returns NULL on overflow or OOM while leaving cur and *cap intact.
static void *vk_grow_scratch(void *cur, size_t *cap, size_t count, size_t elem, size_t max_bytes) {
    if (count == 0u || elem == 0u || count > max_bytes / elem) return NULL;
    size_t need = count * elem;
    if (need <= *cap) return cur;
    size_t next = *cap == 0u ? need : *cap;
    while (next < need) {
        if (next > max_bytes / 2u) { next = max_bytes; break; }
        next *= 2u;
    }
    void *mem = malloc(next);
    if (mem == NULL) return NULL;
    free(cur);
    *cap = next;
    return mem;
}

// encode.blood shifts card TextRuns by the raw card origin (rect -= at, shift += at)
// so text_atlas_android.c snaps glyphs relative to the card texture. For snapped
// axis-aligned VK_CARD_ROTATE cards, move the fractional remainder (at - snapped)
// back into rect so glyphs snap to the exact same screen pixels as direct draw.
static void vk_snap_card_text_runs(TextRun *runs, uint32_t nr,
    const CardTextSnap *snaps, uint32_t snap_n) {
    for (uint32_t i = 0u; i < nr; i++) {
        TextRun *tr = &runs[i];
        if (tr->size_milli == 0u) continue;
        uint32_t bucket = ((tr->align & 0x80u) ? 256u : 0u) + ui_run_band(tr);
        for (uint32_t si = 0u; si < snap_n; si++) {
            if (bucket < snaps[si].first || bucket > snaps[si].last) continue;
            float rx = tr->rect[0] + snaps[si].dx;
            float ry = tr->rect[1] + snaps[si].dy;
            float sx = tr->shift[0] - snaps[si].dx;
            float sy = tr->shift[1] - snaps[si].dy;
            if (isfinite(rx) && isfinite(ry) && isfinite(sx) && isfinite(sy)) {
                tr->rect[0] = rx;
                tr->rect[1] = ry;
                tr->shift[0] = sx;
                tr->shift[1] = sy;
            }
            break;
        }
    }
}

static bool vk_prepare_text(BloodAndroidRenderer *r, const IconRun *icons, uint32_t ni,
    const TextRun *runs, uint32_t nr, const uint8_t *bytes, uint64_t nb, const ClipRect *clips,
    uint32_t nc, const CardMarkers *cards, BloodVkTextFramePrep *prep) {
    const size_t max_input_bytes = 16u * 1024u * 1024u;
    const size_t max_run_bytes = (size_t)BLOOD_ANDROID_ATLAS_MAX_RUNS * sizeof(TextRun);
    float s = (isfinite(r->scale) && r->scale > 0.0f) ? r->scale : 1.0f;
    uint32_t mcount = 0u;
    if (cards != NULL) {
        mcount = cards->count < VK_MAX_CARDS ? cards->count : VK_MAX_CARDS;
    }
    CardTextSnap snaps[VK_MAX_CARDS];
    uint32_t snap_n = 0u;
    uint32_t seen_first[VK_MAX_CARDS], seen_last[VK_MAX_CARDS], seen_ix[VK_MAX_CARDS], seen_n = 0u;
    for (uint32_t mi = 0u; mi < mcount; mi++) {
        const QuadInst *mk = &cards->items[mi];
        if (mk->kind != VK_CARD_ROTATE && mk->kind != VK_CARD_STRETCH) continue;
        uint32_t first = 0u, last = 0u;
        if (!card_marker_bands(mk, &first, &last)) continue;
        float box[4], data[4];
        memcpy(box, &mk->rect, sizeof(box));
        memcpy(data, &mk->clip, sizeof(data));
        if (!vk_finite4(box) || !vk_finite4(data) || !(box[2] > 0.0f) || !(box[3] > 0.0f)) continue;
        bool overlaps = false;
        for (uint32_t j = 0u; j < seen_n; j++) {
            if (first <= seen_last[j] && last >= seen_first[j]) { overlaps = true; break; }
        }
        if (overlaps) continue;
        seen_first[seen_n] = first;
        seen_last[seen_n] = last;
        seen_ix[seen_n] = mi;
        seen_n++;
        if (mk->kind != VK_CARD_ROTATE || data[0] != 0.0f) continue;
        float sx = 0.0f, sy = 0.0f;
        if (!card_snap_origin(box[0], box[1], s, &sx, &sy)) continue;
        float dx = box[0] - sx, dy = box[1] - sy;
        if (dx != 0.0f || dy != 0.0f) {
            snaps[snap_n++] = (CardTextSnap){ first, last, dx, dy };
        }
    }
    // Leave caller text intact when there is no room for the icon prefix.
    if (!icons || !ni || !bytes || nb > max_input_bytes || (nr && !runs) ||
        nr >= BLOOD_ANDROID_ATLAS_MAX_RUNS) {
        if (snap_n > 0u && nr > 0u && runs != NULL && nr <= BLOOD_ANDROID_ATLAS_MAX_RUNS) {
            TextRun *copy = vk_grow_scratch(r->text_run_scratch, &r->text_run_scratch_bytes,
                nr, sizeof(TextRun), max_run_bytes);
            if (!copy) return false;
            r->text_run_scratch = copy;
            memcpy(copy, runs, (size_t)nr * sizeof(TextRun));
            vk_snap_card_text_runs(copy, nr, snaps, snap_n);
            runs = copy;
        }
        return blood_vk_text_prepare(r->text_pass, r->frame_index, runs, nr, bytes, nb, clips, nc, prep);
    }
    if (ni > BLOOD_ANDROID_ATLAS_MAX_RUNS - nr) ni = BLOOD_ANDROID_ATLAS_MAX_RUNS - nr;
    if (nc > UI_CLIP_CAP) nc = UI_CLIP_CAP;
    uint32_t cap = ni < UI_CLIP_CAP - nc ? nc + ni : UI_CLIP_CAP;
    const size_t max_text_bytes = max_input_bytes + (size_t)BLOOD_ANDROID_ATLAS_MAX_RUNS * 4u;
    const size_t max_clip_bytes = (size_t)UI_CLIP_CAP * sizeof(ClipRect);
    TextRun *merged = vk_grow_scratch(r->text_run_scratch, &r->text_run_scratch_bytes,
        (size_t)ni + nr, sizeof(TextRun), max_run_bytes);
    if (!merged) return false;
    r->text_run_scratch = merged;
    uint8_t *text = vk_grow_scratch(r->text_byte_scratch, &r->text_byte_scratch_bytes,
        (size_t)nb + (size_t)ni * 4u, 1u, max_text_bytes);
    if (!text) return false;
    r->text_byte_scratch = text;
    ClipRect *slots = vk_grow_scratch(r->text_clip_scratch, &r->text_clip_scratch_bytes,
        cap, sizeof(ClipRect), max_clip_bytes);
    if (!slots) return false;
    r->text_clip_scratch = slots;
    if (nb) memcpy(text, bytes, (size_t)nb);
    if (nc) memcpy(slots, clips, nc * sizeof(ClipRect));
    uint32_t count = 0, used = nc;
    uint64_t len = nb;
    for (uint32_t i = 0; i < ni; i++) {
        TextRun tr;
        const char *glyph;
        if (!vk_icon_run(r, &icons[i], bytes, nb, nc, &tr, &glyph)) continue;
        uint32_t band = ui_icon_band(&icons[i]);
        uint32_t bucket = ((icons[i].kind & UI_ICON_OVERLAY) ? 256u : 0u) + band;
        for (uint32_t j = 0u; j < seen_n; j++) {
            if (bucket < seen_first[j] || bucket > seen_last[j]) continue;
            const QuadInst *mk = &cards->items[seen_ix[j]];
            float sx = mk->rect[0], sy = mk->rect[1];
            if (mk->kind == VK_CARD_ROTATE && mk->clip[0] == 0.0f) {
                if (!card_snap_origin(sx, sy, s, &sx, &sy)) break;
            }
            tr.shift[0] = sx;
            tr.shift[1] = sy;
            tr.rect[0] -= sx;
            tr.rect[1] -= sy;
            break;
        }
        if (band) {
            uint32_t slot = UI_NO_CLIP;
            if (tr.align & UI_RUN_CLIP_INDEX) {
                memcpy(&slot, &tr.clip, sizeof(slot));
            } else if (tr.clip[0] || tr.clip[1] || tr.clip[2] || tr.clip[3]) {
                if (used == cap) continue;
                slot = used++;
                slots[slot] = (ClipRect){ .rect = tr.clip };
            }
            tr.align |= UI_RUN_BANDED | UI_RUN_CLIP_INDEX;
            uint32_t lanes[4] = { slot, band };
            memcpy(&tr.clip, lanes, sizeof(lanes));
        }
        if (glyph) {
            if (tr.byte_len > 4) continue;
            tr.byte_off = (uint32_t)len;
            memcpy(text + len, glyph, tr.byte_len);
            len += tr.byte_len;
        }
        merged[count++] = tr;
    }
    if (nr) {
        memcpy(merged + count, runs, nr * sizeof(TextRun));
        if (snap_n > 0u) vk_snap_card_text_runs(merged + count, nr, snaps, snap_n);
    }
    return blood_vk_text_prepare(r->text_pass, r->frame_index, merged, count + nr, text, len, slots, used, prep);
}

static uint64_t blood_vk_present(
    BloodAndroidRenderer *r, const QuadInst *q, uint32_t nq, const TriInst *tri, uint32_t nt,
    const IconRun *icons, uint32_t ni, const TextRun *runs, uint32_t nr, const uint8_t *bytes,
    uint64_t nb, const StrokeInst *lines, uint32_t nl, const ImageInst *images, uint32_t nm,
    const ClipRect *clips, uint32_t nc, bool offscreen) {
    if ((nt && !tri) || (nm && !images) || (nl && !lines)) return 0;
    if (r == NULL || offscreen || r->device_lost || (nq > 0u && q == NULL)) return 0uLL;

    struct timespec t0 = { 0 };
    bool have_t0 = clock_gettime(CLOCK_MONOTONIC, &t0) == 0;
    uint32_t dst_cap = nq;
    if (dst_cap > BLOOD_VK_MAX_QUADS) {
        dst_cap = BLOOD_VK_MAX_QUADS;
        if (!r->quad_cap_logged) {
            r->quad_cap_logged = true;
#if defined(__ANDROID__)
            __android_log_print(ANDROID_LOG_WARN, BLOOD_VK_LOG_TAG, "clamping quad batch from %u to %u", nq, BLOOD_VK_MAX_QUADS);
#endif
        }
    }

    BloodVkFrame *f = &r->frames[r->frame_index];
    if (f->in_flight == VK_NULL_HANDLE || f->image_available == VK_NULL_HANDLE ||
        f->acquire_fence == VK_NULL_HANDLE) {
        r->device_lost = true;
        return 0uLL;
    }
    uint64_t w0 = vk_now_ns();
    VkResult rc = r->vk.WaitForFences(r->device, 1u, &f->in_flight, VK_TRUE, UINT64_MAX);
    vk_add_wait_ns(r, w0);
    if (rc != VK_SUCCESS) { vk_note_err(r, rc); goto drop; }
    if ((r->surface_lost || r->surface == VK_NULL_HANDLE || r->swapchain == VK_NULL_HANDLE || r->swapchain_dirty) &&
        !vk_recreate_swapchain(r)) goto drop;

    // Partition, grow, and upload before acquiring so OOM never strands an acquired image or semaphore.
    uint32_t fb_cn = (clips == NULL) ? 0u : (nc > UI_CLIP_CAP ? UI_CLIP_CAP : nc);
    VkDraws draws = {0};
    nq = dst_cap;
    if (nt > BLOOD_VK_MAX_QUADS - nq) nt = BLOOD_VK_MAX_QUADS - nq;
    if (nm > BLOOD_VK_MAX_QUADS - nq - nt) nm = BLOOD_VK_MAX_QUADS - nq - nt;
    if (nl > BLOOD_VK_MAX_QUADS - nq - nt - nm) nl = BLOOD_VK_MAX_QUADS - nq - nt - nm;
    uint32_t total = nq + nt + nm + nl;
    if (total) {
        if (!vk_ensure_scratch(r, total) || !vk_ensure_vb(r, f, total)) goto drop;
        if (nm) vk_upload_images(f, r->images);
        (void)vk_pack_scene(r, f, &draws, q, nq, tri, nt, images, nm, lines, nl, clips, fb_cn);
    }
    BloodVkTextFramePrep tprep = { 0 };
    if (r->text_pass != NULL && !r->text_disabled) {
        bool text_ok = vk_prepare_text(r, icons, ni, runs, nr, bytes, nb, clips, fb_cn, &draws.cards, &tprep);
        if (tprep.device_lost) {
            r->device_lost = true;
            goto drop;
        }
        if (!text_ok) {
            memset(&tprep, 0, sizeof(tprep));
            if (r->text_prepare_fails < BLOOD_VK_MAX_TEXT_PREPARE_FAILS) r->text_prepare_fails++;
            if (r->text_prepare_fails >= BLOOD_VK_MAX_TEXT_PREPARE_FAILS) {
                r->text_disabled = true;
#if defined(__ANDROID__)
                __android_log_print(ANDROID_LOG_WARN, BLOOD_VK_LOG_TAG,
                    "Vulkan text prepare failed %u consecutive times; continuing in geometry-only mode",
                    r->text_prepare_fails);
#endif
            } else {
                goto drop;
            }
        } else if (tprep.total_quads > 0u) {
            r->text_prepare_fails = 0u;
        }
    }

    if (f->acquire_fence_pending) {
        w0 = vk_now_ns();
        rc = r->vk.WaitForFences(r->device, 1u, &f->acquire_fence, VK_TRUE, UINT64_MAX);
        vk_add_wait_ns(r, w0);
        if (rc != VK_SUCCESS) { vk_note_err(r, rc); goto drop; }
        f->acquire_fence_pending = false;
        if (!vk_reset_acquire_fence(r, f)) goto drop;
    }
    uint32_t img_idx = 0u;
    w0 = vk_now_ns();
    VkResult acq = r->vk.AcquireNextImageKHR(
        r->device, r->swapchain, BLOOD_VK_ACQUIRE_TIMEOUT_NS, f->image_available, f->acquire_fence, &img_idx);
    vk_add_wait_ns(r, w0);
    if (acq == VK_TIMEOUT || acq == VK_NOT_READY) goto drop;
    if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) {
        vk_note_err(r, acq);
        if (!r->device_lost) r->swapchain_dirty = true;
        goto drop;
    }
    f->acquire_fence_pending = true;
    if (img_idx >= r->image_count) {
        (void)vk_recover_sync(r, f, false);
        if (!r->device_lost) r->swapchain_dirty = true;
        goto drop;
    }
    bool suboptimal = (acq == VK_SUBOPTIMAL_KHR);
    if (r->images_in_flight[img_idx] != VK_NULL_HANDLE && r->images_in_flight[img_idx] != f->in_flight) {
        w0 = vk_now_ns();
        rc = r->vk.WaitForFences(r->device, 1u, &r->images_in_flight[img_idx], VK_TRUE, UINT64_MAX);
        vk_add_wait_ns(r, w0);
        if (rc != VK_SUCCESS) {
            vk_note_err(r, rc);
            (void)vk_recover_sync(r, f, false);
            if (!r->device_lost) r->swapchain_dirty = true;
            goto drop;
        }
    }
    r->images_in_flight[img_idx] = f->in_flight;

    if (!vk_record_frame(r, f, r->frame_index, img_idx, &draws, &tprep)) {
        (void)vk_recover_sync(r, f, false);
        if (!r->device_lost) r->swapchain_dirty = true;
        goto drop;
    }
    rc = r->vk.ResetFences(r->device, 1u, &f->in_flight);
    if (rc != VK_SUCCESS) {
        vk_note_err(r, rc);
        (void)vk_recover_sync(r, f, true);
        if (!r->device_lost) r->swapchain_dirty = true;
        goto drop;
    }
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = 1u, .pWaitSemaphores = &f->image_available, .pWaitDstStageMask = &wait_stage,
        .commandBufferCount = 1u, .pCommandBuffers = &f->cmd_buf,
        .signalSemaphoreCount = 1u, .pSignalSemaphores = &r->render_finished[img_idx],
    };
    rc = r->vk.QueueSubmit(r->queue, 1u, &submit, f->in_flight);
    if (rc != VK_SUCCESS) {
        vk_note_err(r, rc);
        (void)vk_recover_sync(r, f, true);
        if (!r->device_lost) r->swapchain_dirty = true;
        goto drop;
    }
    for (uint32_t i = 0u; i < VK_MAX_CARDS; i++) {
        r->card.slots[i].content = r->card.slots[i].pending;
    }
    if (r->text_pass != NULL && !r->text_disabled && tprep.has_upload) blood_vk_text_commit_submit(r->text_pass, true);
    const VkPresentInfoKHR pres_ci = {
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1u, .pWaitSemaphores = &r->render_finished[img_idx],
        .swapchainCount = 1u, .pSwapchains = &r->swapchain, .pImageIndices = &img_idx,
    };
    w0 = vk_now_ns();
    VkResult pres = r->vk.QueuePresentKHR(r->queue, &pres_ci);
    vk_add_wait_ns(r, w0);
    r->frame_index = (r->frame_index + 1u) % BLOOD_VK_FRAMES;
    if (pres != VK_SUCCESS && pres != VK_SUBOPTIMAL_KHR) {
        vk_note_err(r, pres);
        if (!r->device_lost) r->swapchain_dirty = true;
        goto drop;
    }
    bool need_redraw = false;
    if (pres == VK_SUBOPTIMAL_KHR || suboptimal) need_redraw = vk_check_suboptimal(r);
    if (r->device_lost) return 0uLL;
    if (!r->surface_lost && !r->swapchain_dirty) r->recreate_fails = 0u;
    if (need_redraw) {
        if (r->recreate_fails >= BLOOD_VK_MAX_RECREATE_FAILS) {
            r->device_lost = true;
            return 0uLL;
        }
        r->dropped_frames++;
    }

    struct timespec t1 = { 0 };
    return (have_t0 && clock_gettime(CLOCK_MONOTONIC, &t1) == 0) ? vk_elapsed_us(t0, t1) : 1uLL;
drop:
    if (!r->device_lost) r->dropped_frames++;
    return 0uLL;
}

static float blood_vk_measure_text(
    BloodAndroidRenderer *r, const uint8_t *p, uint64_t n, float pt,
    uint32_t weight, const uint8_t *family, uint64_t len) {
    return (r != NULL && r->text_pass != NULL)
        ? blood_vk_text_measure(r->text_pass, p, n, pt, weight, family, len)
        : 0.0f;
}

static bool blood_vk_font_metrics(BloodAndroidRenderer *r, float size_pt, uint32_t face, float out[4]) {
    return (r != NULL && r->text_pass != NULL)
        ? blood_vk_text_font_metrics(r->text_pass, size_pt, face, out)
        : false;
}

static uint64_t blood_vk_dropped_frames(BloodAndroidRenderer *r) { return r != NULL ? r->dropped_frames : 0uLL; }

static void blood_vk_set_fonts(BloodAndroidRenderer *r, struct BloodAndroidFonts *fonts) {
    blood_vk_text_set_fonts(r->text_pass, fonts);
}

static void blood_vk_set_images(BloodAndroidRenderer *r, const AndroidImages *images) {
    r->images = images;
}

static BloodAndroidRenderer *blood_vk_create(ANativeWindow *w, uint32_t width, uint32_t height, float scale) {
    return blood_android_vulkan_create_view(w, width, height, scale, false, false);
}

static const BloodAndroidRendererOps k_blood_android_vulkan_ops = {
    .create = blood_vk_create,
    .resize = blood_vk_resize,
    .destroy = blood_vk_destroy,
    .present = blood_vk_present,
    .measure_text = blood_vk_measure_text,
    .font_metrics = blood_vk_font_metrics,
    .dropped_frames = blood_vk_dropped_frames,
    .on_activity_create = blood_vk_on_activity_create,
    .set_fonts = blood_vk_set_fonts,
    .set_images = blood_vk_set_images,
};

uint64_t blood_android_vulkan_take_wait_ns(BloodAndroidRenderer *r) {
    if (r == NULL) return 0uLL;
    uint64_t ns = r->wait_ns;
    r->wait_ns = 0uLL;
    return ns;
}

BLOOD_ANDROID_EXPORT const BloodAndroidRendererOps *blood_android_vulkan_renderer_ops(void) {
    return &k_blood_android_vulkan_ops;
}
