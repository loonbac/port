// Host-runnable C23 unit tests for the Android Vulkan text pass (-DTEST_VK_TEXT) and
// the Android Vulkan renderer present/resize/metrics paths (-DTEST_VK_RENDERER).
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,        \
                    __LINE__, #cond);                                        \
            return 1;                                                        \
        }                                                                    \
    } while (0)

#if defined(TEST_VK_TEXT)

static bool g_fail_malloc = false;

static void *test_malloc(size_t size) {
    if (g_fail_malloc) return NULL;
    return malloc(size);
}

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <math.h>
#include <stddef.h>
#include "vulkan_text_android.h"
#include "shaders_text_spv.h"
#include "text_android.h"
#include "text_atlas_android.h"

#define malloc test_malloc
#include "vulkan_text_android.c"
#undef malloc

#define FAKE_HANDLE(T, n) ((T)(uintptr_t)(n))
#define STUB_MAX_RECS 64

struct BloodAndroidText {
    uint32_t magic;
};

struct BloodAndroidTextAtlas {
    uint32_t dim;
    float scale;
    BloodAndroidTextSource src;
};

typedef struct StubBufRec {
    VkBuffer buf;
    size_t size;
    bool live;
} StubBufRec;

typedef struct StubMemRec {
    VkDeviceMemory mem;
    size_t size;
    void *mapped;
    bool live;
} StubMemRec;

static StubBufRec g_buf_recs[STUB_MAX_RECS];
static StubMemRec g_mem_recs[STUB_MAX_RECS];
static uint32_t g_handle_seq = 100u;
static int g_created_buffers = 0;
static int g_destroyed_buffers = 0;
static int g_created_mems = 0;
static int g_freed_mems = 0;
static int g_live_host_allocs = 0;
static int g_stub_errors = 0;
static int g_gpu_destroy_calls = 0;
static int g_destroy_pipeline_calls = 0;
static int g_destroy_shader_module_calls = 0;

static VkResult g_create_buffer_rc = VK_SUCCESS;
static int g_create_buffer_fail_at = 0;
static int g_create_buffer_calls = 0;
static VkResult g_alloc_rc = VK_SUCCESS;
static VkResult g_map_rc = VK_SUCCESS;
static VkResult g_create_graphics_rc = VK_SUCCESS;

static StubBufRec *find_buf(VkBuffer buf) {
    for (int i = 0; i < STUB_MAX_RECS; i++) {
        if (g_buf_recs[i].live && g_buf_recs[i].buf == buf) return &g_buf_recs[i];
    }
    return NULL;
}

static StubMemRec *find_mem(VkDeviceMemory mem) {
    for (int i = 0; i < STUB_MAX_RECS; i++) {
        if (g_mem_recs[i].live && g_mem_recs[i].mem == mem) return &g_mem_recs[i];
    }
    return NULL;
}

static void reset_stub_state(void) {
    memset(g_buf_recs, 0, sizeof(g_buf_recs));
    memset(g_mem_recs, 0, sizeof(g_mem_recs));
    g_stub_errors = 0;
}

static int g_text_create_calls = 0;
static int g_text_destroy_calls = 0;
static int g_atlas_destroy_calls = 0;
static int g_atlas_create_calls = 0;
static uint32_t g_atlas_create_dim = 0u;
static float g_atlas_create_scale = 0.0f;
static BloodAndroidTextSource g_atlas_create_src;
static BloodAndroidText *g_last_text = NULL;
static int g_seq = 0;
static int g_atlas_destroy_seq = 0;
static int g_text_destroy_seq = 0;

static int g_rasterize_calls = 0;
static BloodAndroidText *g_rasterize_t = NULL;
static const uint8_t *g_rasterize_text = NULL;
static uint64_t g_rasterize_len = 0u;
static float g_rasterize_size = 0.0f;
static uint32_t g_rasterize_face = 0u;
static float g_rasterize_scale = 0.0f;
static BloodAndroidTextBitmap *g_rasterize_out = NULL;
static int g_font_metrics_calls = 0;
static BloodAndroidText *g_font_metrics_t = NULL;
static float g_font_metrics_size = 0.0f;
static uint32_t g_font_metrics_face = 0u;
static float *g_font_metrics_out = NULL;

static bool g_shape_ok = true;
static uint32_t g_shape_base = 0u;
static uint32_t g_shape_ov = 0u;
static bool g_shape_emit = false;
static int g_shape_calls = 0;
static const TextRun *g_shape_runs = NULL;
static uint32_t g_shape_run_count = 0u;
static const uint8_t *g_shape_bytes = NULL;
static uint64_t g_shape_nb = 0u;
static const ClipRect *g_shape_clips = NULL;
static uint32_t g_shape_nc = 0u;
static uint32_t g_shape_out_cap = 0u;

static bool g_dirty_enabled = false;
static uint32_t g_dirty_y0 = 0u;
static uint32_t g_dirty_y1 = 0u;
static int g_take_dirty_calls = 0;
static uint8_t g_pixels_data[256u * 256u];
static const uint8_t *g_pixels_return = g_pixels_data;

static int g_barrier_count = 0;
static VkImageMemoryBarrier g_barriers[8];
static VkPipelineStageFlags g_barrier_src_stages[8];
static VkPipelineStageFlags g_barrier_dst_stages[8];
static bool g_copy_valid = false;
static VkBuffer g_copy_src = VK_NULL_HANDLE;
static VkImage g_copy_dst = VK_NULL_HANDLE;
static VkImageLayout g_copy_layout = VK_IMAGE_LAYOUT_UNDEFINED;
static VkBufferImageCopy g_copy_region;

static JavaVM *fake_vm(void) {
    static uintptr_t token;
    return (JavaVM *)&token;
}

static TextRun g_run_zero;
static ClipRect g_clip_zero;
static const uint8_t g_byte_zero[1] = { 0u };

static bool prep_matches(const BloodVkTextFramePrep *p, bool expect_device_lost) {
    if (p->total_quads != 0u) return false;
    if (p->upload_y0 != 0u || p->upload_y1 != 0u) return false;
    if (p->has_upload) return false;
    if (p->device_lost != expect_device_lost) return false;
    for (uint32_t i = 0u; i < BLOOD_VK_TEXT_BUCKETS; i++) {
        if (p->band_counts[i] != 0u) return false;
    }
    return true;
}

static bool prep_is_zero(const BloodVkTextFramePrep *p) {
    return prep_matches(p, false);
}

static bool prep_only_device_lost(const BloodVkTextFramePrep *p) {
    return prep_matches(p, true);
}

static bool f4_eq(const float a[4], const float b[4]) {
    for (int i = 0; i < 4; i++) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

BloodAndroidText *blood_android_text_create(JavaVM *vm) {
    (void)vm;
    BloodAndroidText *t = calloc(1u, sizeof(*t));
    if (t == NULL) return NULL;
    t->magic = 0x54455854u;
    g_last_text = t;
    g_text_create_calls++;
    return t;
}

void blood_android_text_destroy(BloodAndroidText *t) {
    if (t == NULL) return;
    g_text_destroy_seq = ++g_seq;
    g_text_destroy_calls++;
    free(t);
}

float blood_android_text_measure(
    BloodAndroidText *t, const uint8_t *text, uint64_t text_len, float size_pt,
    uint32_t face, const uint8_t *family, uint64_t family_len) {
    (void)t; (void)text; (void)text_len; (void)size_pt; (void)face;
    (void)family; (void)family_len;
    return 11.0f;
}

bool blood_android_text_font_metrics(
    BloodAndroidText *t, float size_pt, uint32_t face, float out[4]) {
    g_font_metrics_calls++;
    g_font_metrics_t = t;
    g_font_metrics_size = size_pt;
    g_font_metrics_face = face;
    g_font_metrics_out = out;
    if (out != NULL) {
        out[0] = 10.0f;
        out[1] = 2.0f;
        out[2] = 1.0f;
        out[3] = 7.0f;
    }
    return true;
}

bool blood_android_text_rasterize(
    BloodAndroidText *t, const uint8_t *text, uint64_t text_len, float size_pt,
    uint32_t face, const uint8_t *family, uint64_t family_len, float scale,
    BloodAndroidTextBitmap *out) {
    (void)family; (void)family_len;
    g_rasterize_calls++;
    g_rasterize_t = t;
    g_rasterize_text = text;
    g_rasterize_len = text_len;
    g_rasterize_size = size_pt;
    g_rasterize_face = face;
    g_rasterize_scale = scale;
    g_rasterize_out = out;
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->width = 3u;
        out->height = 4u;
        out->offset_x = 1;
        out->baseline_y = 2;
        out->advance_dp = 5.5f;
    }
    return true;
}

void blood_android_text_free_bitmap(BloodAndroidTextBitmap *bmp) {
    if (bmp == NULL) return;
    free(bmp->alpha);
    memset(bmp, 0, sizeof(*bmp));
}

BloodAndroidTextAtlas *blood_android_text_atlas_create(
    uint32_t dim, float scale, const BloodAndroidTextSource *src) {
    g_atlas_create_calls++;
    g_atlas_create_dim = dim;
    g_atlas_create_scale = scale;
    if (src != NULL) g_atlas_create_src = *src;
    else memset(&g_atlas_create_src, 0, sizeof(g_atlas_create_src));
    BloodAndroidTextAtlas *a = calloc(1u, sizeof(*a));
    if (a == NULL) return NULL;
    a->dim = dim;
    a->scale = scale;
    if (src != NULL) a->src = *src;
    return a;
}

void blood_android_text_atlas_destroy(BloodAndroidTextAtlas *a) {
    if (a == NULL) return;
    g_atlas_destroy_seq = ++g_seq;
    g_atlas_destroy_calls++;
    free(a);
}

void blood_android_text_atlas_clear(BloodAndroidTextAtlas *a) {
    (void)a;
}

bool blood_android_text_atlas_set_scale(BloodAndroidTextAtlas *a, float scale) {
    (void)a; (void)scale;
    return false;
}

bool blood_android_text_atlas_shape(
    BloodAndroidTextAtlas *a, const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len, const ClipRect *clips,
    uint32_t clip_count, BloodAndroidTextQuad *out, uint32_t out_cap,
    uint32_t *out_base_count, uint32_t *out_overlay_count) {
    (void)a;
    g_shape_calls++;
    g_shape_runs = runs;
    g_shape_run_count = run_count;
    g_shape_bytes = text_bytes;
    g_shape_nb = text_len;
    g_shape_clips = clips;
    g_shape_nc = clip_count;
    g_shape_out_cap = out_cap;
    if (!g_shape_ok) return false;
    if (g_shape_emit && out != NULL && out_cap >= 2u) {
        memset(&out[0], 0, sizeof(out[0]));
        out[0].rect[0] = 1.0f; out[0].rect[1] = 2.0f;
        out[0].rect[2] = 30.0f; out[0].rect[3] = 40.0f;
        out[0].uv[0] = 0.125f; out[0].uv[1] = 0.25f;
        out[0].uv[2] = 0.375f; out[0].uv[3] = 0.5f;
        out[0].color[0] = 0.1f; out[0].color[1] = 0.2f;
        out[0].color[2] = 0.3f; out[0].color[3] = 0.4f;
        out[0].clip[0] = 5.0f; out[0].clip[1] = 6.0f;
        out[0].clip[2] = 7.0f; out[0].clip[3] = 8.0f;
        out[0].clip_radii[0] = 1.0f; out[0].clip_radii[1] = 2.0f;
        out[0].clip_radii[2] = 3.0f; out[0].clip_radii[3] = 4.0f;
        out[0].fade_y = 9.5f;
        out[0].fade_clip_y[0] = 10.5f; out[0].fade_clip_y[1] = 11.5f;
        out[0].overlay = 0u; out[0].band = 3u;

        memset(&out[1], 0, sizeof(out[1]));
        out[1].rect[0] = 21.0f; out[1].rect[1] = 22.0f;
        out[1].rect[2] = 23.0f; out[1].rect[3] = 24.0f;
        out[1].uv[0] = 0.625f; out[1].uv[1] = 0.75f;
        out[1].uv[2] = 0.875f; out[1].uv[3] = 1.0f;
        out[1].color[0] = 0.5f; out[1].color[1] = 0.6f;
        out[1].color[2] = 0.7f; out[1].color[3] = 0.8f;
        out[1].clip[0] = 15.0f; out[1].clip[1] = 16.0f;
        out[1].clip[2] = 17.0f; out[1].clip[3] = 18.0f;
        out[1].clip_radii[0] = 2.0f; out[1].clip_radii[1] = 3.0f;
        out[1].clip_radii[2] = 4.0f; out[1].clip_radii[3] = 5.0f;
        out[1].fade_y = 19.5f;
        out[1].fade_clip_y[0] = 20.5f; out[1].fade_clip_y[1] = 21.5f;
        out[1].overlay = 1u; out[1].band = 5u;
    }
    if (out_base_count != NULL) *out_base_count = g_shape_base;
    if (out_overlay_count != NULL) *out_overlay_count = g_shape_ov;
    return true;
}

bool blood_android_text_atlas_take_dirty(
    BloodAndroidTextAtlas *a, uint32_t *out_y0, uint32_t *out_y1) {
    (void)a;
    g_take_dirty_calls++;
    if (!g_dirty_enabled) return false;
    if (out_y0 != NULL) *out_y0 = g_dirty_y0;
    if (out_y1 != NULL) *out_y1 = g_dirty_y1;
    g_dirty_enabled = false;
    return true;
}

const uint8_t *blood_android_text_atlas_pixels(
    const BloodAndroidTextAtlas *a, uint32_t *out_dim) {
    (void)a;
    if (out_dim != NULL) *out_dim = 256u;
    return g_pixels_return;
}

uint64_t blood_android_text_atlas_generation(const BloodAndroidTextAtlas *a) {
    (void)a;
    return 0u;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_CreateImage(
    VkDevice device, const VkImageCreateInfo *ci,
    const VkAllocationCallbacks *alloc, VkImage *out) {
    (void)device; (void)ci; (void)alloc;
    *out = FAKE_HANDLE(VkImage, ++g_handle_seq);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_DestroyImage(
    VkDevice device, VkImage image, const VkAllocationCallbacks *alloc) {
    (void)device; (void)image; (void)alloc;
    g_gpu_destroy_calls++;
}

static VKAPI_ATTR void VKAPI_CALL stub_GetImageMemoryRequirements(
    VkDevice device, VkImage image, VkMemoryRequirements *req) {
    (void)device; (void)image;
    req->size = 65536u;
    req->alignment = 1u;
    req->memoryTypeBits = 0x1u;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_BindImageMemory(
    VkDevice device, VkImage image, VkDeviceMemory mem, VkDeviceSize offset) {
    (void)device; (void)image; (void)mem; (void)offset;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_CreateImageView(
    VkDevice device, const VkImageViewCreateInfo *ci,
    const VkAllocationCallbacks *alloc, VkImageView *out) {
    (void)device; (void)ci; (void)alloc;
    *out = FAKE_HANDLE(VkImageView, ++g_handle_seq);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_DestroyImageView(
    VkDevice device, VkImageView view, const VkAllocationCallbacks *alloc) {
    (void)device; (void)view; (void)alloc;
    g_gpu_destroy_calls++;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_CreateSampler(
    VkDevice device, const VkSamplerCreateInfo *ci,
    const VkAllocationCallbacks *alloc, VkSampler *out) {
    (void)device; (void)ci; (void)alloc;
    *out = FAKE_HANDLE(VkSampler, ++g_handle_seq);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_DestroySampler(
    VkDevice device, VkSampler sampler, const VkAllocationCallbacks *alloc) {
    (void)device; (void)sampler; (void)alloc;
    g_gpu_destroy_calls++;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_CreateBuffer(
    VkDevice device, const VkBufferCreateInfo *ci,
    const VkAllocationCallbacks *alloc, VkBuffer *out) {
    (void)device; (void)alloc;
    g_create_buffer_calls++;
    if (g_create_buffer_rc != VK_SUCCESS) return g_create_buffer_rc;
    if (g_create_buffer_fail_at != 0 &&
        g_create_buffer_calls == g_create_buffer_fail_at) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkBuffer buf = FAKE_HANDLE(VkBuffer, ++g_handle_seq);
    int slot = -1;
    for (int i = 0; i < STUB_MAX_RECS; i++) {
        if (!g_buf_recs[i].live) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        g_stub_errors++;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    g_buf_recs[slot].buf = buf;
    g_buf_recs[slot].size = (size_t)ci->size;
    g_buf_recs[slot].live = true;
    g_created_buffers++;
    *out = buf;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_DestroyBuffer(
    VkDevice device, VkBuffer buf, const VkAllocationCallbacks *alloc) {
    (void)device; (void)alloc;
    StubBufRec *rec = find_buf(buf);
    if (rec != NULL) {
        rec->live = false;
        g_destroyed_buffers++;
    } else if (buf != VK_NULL_HANDLE) {
        g_stub_errors++;
    }
    g_gpu_destroy_calls++;
}

static VKAPI_ATTR void VKAPI_CALL stub_GetBufferMemoryRequirements(
    VkDevice device, VkBuffer buf, VkMemoryRequirements *req) {
    (void)device;
    StubBufRec *rec = find_buf(buf);
    req->size = (rec != NULL && rec->size > 0u) ? rec->size : 16u;
    req->alignment = 16u;
    req->memoryTypeBits = 0x2u;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_AllocateMemory(
    VkDevice device, const VkMemoryAllocateInfo *ai,
    const VkAllocationCallbacks *alloc, VkDeviceMemory *out) {
    (void)device; (void)alloc;
    if (g_alloc_rc != VK_SUCCESS) return g_alloc_rc;
    VkDeviceMemory mem = FAKE_HANDLE(VkDeviceMemory, ++g_handle_seq);
    int slot = -1;
    for (int i = 0; i < STUB_MAX_RECS; i++) {
        if (!g_mem_recs[i].live) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        g_stub_errors++;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    g_mem_recs[slot].mem = mem;
    g_mem_recs[slot].size = (size_t)ai->allocationSize;
    g_mem_recs[slot].mapped = NULL;
    g_mem_recs[slot].live = true;
    g_created_mems++;
    *out = mem;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_FreeMemory(
    VkDevice device, VkDeviceMemory mem, const VkAllocationCallbacks *alloc) {
    (void)device; (void)alloc;
    StubMemRec *rec = find_mem(mem);
    if (rec != NULL) {
        if (rec->mapped != NULL) {
            free(rec->mapped);
            rec->mapped = NULL;
            g_live_host_allocs--;
        }
        rec->live = false;
        g_freed_mems++;
    } else if (mem != VK_NULL_HANDLE) {
        g_stub_errors++;
    }
    g_gpu_destroy_calls++;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_BindBufferMemory(
    VkDevice device, VkBuffer buf, VkDeviceMemory mem, VkDeviceSize offset) {
    (void)device; (void)buf; (void)mem; (void)offset;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_MapMemory(
    VkDevice device, VkDeviceMemory mem, VkDeviceSize offset, VkDeviceSize size,
    VkMemoryMapFlags flags, void **ppData) {
    (void)device; (void)offset; (void)size; (void)flags;
    if (g_map_rc != VK_SUCCESS) return g_map_rc;
    StubMemRec *rec = find_mem(mem);
    if (rec == NULL) return VK_ERROR_MEMORY_MAP_FAILED;
    if (rec->mapped != NULL) {
        g_stub_errors++;
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    size_t alloc_size = rec->size > 0u ? rec->size : 1u;
    void *p = malloc(alloc_size);
    if (p == NULL) return VK_ERROR_OUT_OF_HOST_MEMORY;
    memset(p, 0xCC, alloc_size);
    rec->mapped = p;
    g_live_host_allocs++;
    *ppData = p;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_UnmapMemory(VkDevice device, VkDeviceMemory mem) {
    (void)device; (void)mem;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_CreateDescriptorSetLayout(
    VkDevice device, const VkDescriptorSetLayoutCreateInfo *ci,
    const VkAllocationCallbacks *alloc, VkDescriptorSetLayout *out) {
    (void)device; (void)ci; (void)alloc;
    *out = FAKE_HANDLE(VkDescriptorSetLayout, ++g_handle_seq);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_DestroyDescriptorSetLayout(
    VkDevice device, VkDescriptorSetLayout layout,
    const VkAllocationCallbacks *alloc) {
    (void)device; (void)layout; (void)alloc;
    g_gpu_destroy_calls++;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_CreateDescriptorPool(
    VkDevice device, const VkDescriptorPoolCreateInfo *ci,
    const VkAllocationCallbacks *alloc, VkDescriptorPool *out) {
    (void)device; (void)ci; (void)alloc;
    *out = FAKE_HANDLE(VkDescriptorPool, ++g_handle_seq);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_DestroyDescriptorPool(
    VkDevice device, VkDescriptorPool pool, const VkAllocationCallbacks *alloc) {
    (void)device; (void)pool; (void)alloc;
    g_gpu_destroy_calls++;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_AllocateDescriptorSets(
    VkDevice device, const VkDescriptorSetAllocateInfo *ai,
    VkDescriptorSet *out) {
    (void)device; (void)ai;
    *out = FAKE_HANDLE(VkDescriptorSet, ++g_handle_seq);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_UpdateDescriptorSets(
    VkDevice device, uint32_t write_count, const VkWriteDescriptorSet *writes,
    uint32_t copy_count, const VkCopyDescriptorSet *copies) {
    (void)device; (void)write_count; (void)writes; (void)copy_count; (void)copies;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_CreatePipelineLayout(
    VkDevice device, const VkPipelineLayoutCreateInfo *ci,
    const VkAllocationCallbacks *alloc, VkPipelineLayout *out) {
    (void)device; (void)ci; (void)alloc;
    *out = FAKE_HANDLE(VkPipelineLayout, ++g_handle_seq);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_DestroyPipelineLayout(
    VkDevice device, VkPipelineLayout layout,
    const VkAllocationCallbacks *alloc) {
    (void)device; (void)layout; (void)alloc;
    g_gpu_destroy_calls++;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_CreateShaderModule(
    VkDevice device, const VkShaderModuleCreateInfo *ci,
    const VkAllocationCallbacks *alloc, VkShaderModule *out) {
    (void)device; (void)ci; (void)alloc;
    *out = FAKE_HANDLE(VkShaderModule, ++g_handle_seq);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_DestroyShaderModule(
    VkDevice device, VkShaderModule mod, const VkAllocationCallbacks *alloc) {
    (void)device; (void)mod; (void)alloc;
    g_destroy_shader_module_calls++;
    g_gpu_destroy_calls++;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_CreateGraphicsPipelines(
    VkDevice device, VkPipelineCache cache, uint32_t count,
    const VkGraphicsPipelineCreateInfo *cis,
    const VkAllocationCallbacks *alloc, VkPipeline *out) {
    (void)device; (void)cache; (void)count; (void)cis; (void)alloc;
    if (g_create_graphics_rc != VK_SUCCESS) return g_create_graphics_rc;
    *out = FAKE_HANDLE(VkPipeline, ++g_handle_seq);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_DestroyPipeline(
    VkDevice device, VkPipeline pipe, const VkAllocationCallbacks *alloc) {
    (void)device; (void)pipe; (void)alloc;
    g_destroy_pipeline_calls++;
    g_gpu_destroy_calls++;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdPipelineBarrier(
    VkCommandBuffer cmd, VkPipelineStageFlags src_stage,
    VkPipelineStageFlags dst_stage, VkDependencyFlags dep_flags,
    uint32_t mem_count, const VkMemoryBarrier *mem_bars,
    uint32_t buf_count, const VkBufferMemoryBarrier *buf_bars,
    uint32_t img_count, const VkImageMemoryBarrier *img_bars) {
    (void)cmd; (void)dep_flags;
    (void)mem_count; (void)mem_bars; (void)buf_count; (void)buf_bars;
    if (img_count == 1u && img_bars != NULL && g_barrier_count < 8) {
        g_barriers[g_barrier_count] = img_bars[0];
        g_barrier_src_stages[g_barrier_count] = src_stage;
        g_barrier_dst_stages[g_barrier_count] = dst_stage;
        g_barrier_count++;
    }
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdCopyBufferToImage(
    VkCommandBuffer cmd, VkBuffer src, VkImage dst, VkImageLayout layout,
    uint32_t region_count, const VkBufferImageCopy *regions) {
    (void)cmd;
    if (region_count == 1u && regions != NULL) {
        g_copy_valid = true;
        g_copy_src = src;
        g_copy_dst = dst;
        g_copy_layout = layout;
        g_copy_region = regions[0];
    }
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdBindPipeline(
    VkCommandBuffer cmd, VkPipelineBindPoint bind_point, VkPipeline pipe) {
    (void)cmd; (void)bind_point; (void)pipe;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdPushConstants(
    VkCommandBuffer cmd, VkPipelineLayout layout, VkShaderStageFlags stages,
    uint32_t offset, uint32_t size, const void *values) {
    (void)cmd; (void)layout; (void)stages; (void)offset; (void)size; (void)values;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdBindDescriptorSets(
    VkCommandBuffer cmd, VkPipelineBindPoint bind_point, VkPipelineLayout layout,
    uint32_t first_set, uint32_t count, const VkDescriptorSet *sets,
    uint32_t dyn_count, const uint32_t *dyn_offsets) {
    (void)cmd; (void)bind_point; (void)layout; (void)first_set; (void)count;
    (void)sets; (void)dyn_count; (void)dyn_offsets;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdBindVertexBuffers(
    VkCommandBuffer cmd, uint32_t first_binding, uint32_t binding_count,
    const VkBuffer *buffers, const VkDeviceSize *offsets) {
    (void)cmd; (void)first_binding; (void)binding_count; (void)buffers;
    (void)offsets;
}

static BloodVkTextVk make_vk(void) {
    BloodVkTextVk vk;
    memset(&vk, 0, sizeof(vk));
    vk.device = FAKE_HANDLE(VkDevice, 1u);
    vk.mem_props.memoryTypeCount = 2u;
    vk.mem_props.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    vk.mem_props.memoryTypes[0].heapIndex = 0u;
    vk.mem_props.memoryTypes[1].propertyFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    vk.mem_props.memoryTypes[1].heapIndex = 0u;
    vk.mem_props.memoryHeapCount = 1u;
    vk.mem_props.memoryHeaps[0].size = 1u << 30u;
    vk.mem_props.memoryHeaps[0].flags = 0u;
    vk.CreateImage = stub_CreateImage;
    vk.DestroyImage = stub_DestroyImage;
    vk.GetImageMemoryRequirements = stub_GetImageMemoryRequirements;
    vk.BindImageMemory = stub_BindImageMemory;
    vk.CreateImageView = stub_CreateImageView;
    vk.DestroyImageView = stub_DestroyImageView;
    vk.CreateSampler = stub_CreateSampler;
    vk.DestroySampler = stub_DestroySampler;
    vk.CreateBuffer = stub_CreateBuffer;
    vk.DestroyBuffer = stub_DestroyBuffer;
    vk.GetBufferMemoryRequirements = stub_GetBufferMemoryRequirements;
    vk.AllocateMemory = stub_AllocateMemory;
    vk.FreeMemory = stub_FreeMemory;
    vk.BindBufferMemory = stub_BindBufferMemory;
    vk.MapMemory = stub_MapMemory;
    vk.UnmapMemory = stub_UnmapMemory;
    vk.CreateDescriptorSetLayout = stub_CreateDescriptorSetLayout;
    vk.DestroyDescriptorSetLayout = stub_DestroyDescriptorSetLayout;
    vk.CreateDescriptorPool = stub_CreateDescriptorPool;
    vk.DestroyDescriptorPool = stub_DestroyDescriptorPool;
    vk.AllocateDescriptorSets = stub_AllocateDescriptorSets;
    vk.UpdateDescriptorSets = stub_UpdateDescriptorSets;
    vk.CreatePipelineLayout = stub_CreatePipelineLayout;
    vk.DestroyPipelineLayout = stub_DestroyPipelineLayout;
    vk.CreateShaderModule = stub_CreateShaderModule;
    vk.DestroyShaderModule = stub_DestroyShaderModule;
    vk.CreateGraphicsPipelines = stub_CreateGraphicsPipelines;
    vk.DestroyPipeline = stub_DestroyPipeline;
    vk.CmdPipelineBarrier = stub_CmdPipelineBarrier;
    vk.CmdCopyBufferToImage = stub_CmdCopyBufferToImage;
    vk.CmdBindPipeline = stub_CmdBindPipeline;
    vk.CmdPushConstants = stub_CmdPushConstants;
    vk.CmdBindDescriptorSets = stub_CmdBindDescriptorSets;
    vk.CmdBindVertexBuffers = stub_CmdBindVertexBuffers;
    return vk;
}

static int run_text_tests(void) {
    reset_stub_state();
    for (uint32_t y = 0u; y < 256u; y++) {
        for (uint32_t x = 0u; x < 256u; x++) {
            g_pixels_data[y * 256u + x] =
                (uint8_t)(((y * 37u) ^ (x * 13u) ^ 0xA5u) & 0xFFu);
        }
    }

    BloodVkTextVk vk = make_vk();
    JavaVM *vm = fake_vm();
    VkRenderPass rp = FAKE_HANDLE(VkRenderPass, 7u);
    bool dl = true;

    // 1. Create clamps dim to 256 and supplies atlas source callbacks.
    BloodVkText *vt = blood_vk_text_create(vm, 2.5f, 300u, &vk, rp, &dl);
    CHECK(g_text_create_calls == 1);
    CHECK(vt != NULL);
    CHECK(dl == false);
    CHECK(vt->dim == 256u);
    CHECK(vt->pipeline != VK_NULL_HANDLE);
    CHECK(g_atlas_create_calls == 1);
    CHECK(g_atlas_create_dim == 256u);
    CHECK(g_atlas_create_scale == 2.5f);
    BloodAndroidText *fake_text = g_last_text;
    CHECK(fake_text != NULL);
    CHECK(g_atlas_create_src.ctx == (void *)fake_text);
    CHECK(g_atlas_create_src.free_bitmap == blood_android_text_free_bitmap);
    CHECK(g_atlas_create_src.rasterize != NULL);
    CHECK(g_atlas_create_src.font_metrics != NULL);

    BloodAndroidTextBitmap bmp;
    memset(&bmp, 0, sizeof(bmp));
    const uint8_t sample_text[2] = { 'h', 'i' };
    CHECK(g_atlas_create_src.rasterize(
        g_atlas_create_src.ctx, sample_text, 2u, 14.0f, 2u, 1.25f, &bmp) == true);
    CHECK(g_rasterize_calls == 1);
    CHECK(g_rasterize_t == fake_text);
    CHECK(g_rasterize_text == sample_text && g_rasterize_len == 2u);
    CHECK(g_rasterize_size == 14.0f && g_rasterize_face == 2u);
    CHECK(g_rasterize_scale == 1.25f && g_rasterize_out == &bmp);
    CHECK(bmp.width == 3u && bmp.height == 4u && bmp.advance_dp == 5.5f);

    float fm[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    CHECK(g_atlas_create_src.font_metrics(
        g_atlas_create_src.ctx, 15.0f, 3u, fm) == true);
    CHECK(g_font_metrics_calls == 1);
    CHECK(g_font_metrics_t == fake_text);
    CHECK(g_font_metrics_size == 15.0f && g_font_metrics_face == 3u);
    CHECK(g_font_metrics_out == fm);
    CHECK(fm[0] == 10.0f && fm[1] == 2.0f && fm[2] == 1.0f && fm[3] == 7.0f);

    // 2. Every blood_vk_text_prepare early-return branch zeroes *out first.
    BloodVkTextFramePrep prep;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, g_byte_zero, 1u,
                                &g_clip_zero, 1u, NULL) == false);

    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(NULL, 0u, &g_run_zero, 1u, g_byte_zero, 1u,
                                &g_clip_zero, 1u, &prep) == true);
    CHECK(prep_is_zero(&prep));

    bool dl_nopipe = true;
    BloodVkText *vt_nopipe = blood_vk_text_create(
        vm, 2.5f, 300u, &vk, VK_NULL_HANDLE, &dl_nopipe);
    CHECK(g_text_create_calls == 2);
    CHECK(vt_nopipe != NULL && dl_nopipe == false);
    CHECK(vt_nopipe->pipeline == VK_NULL_HANDLE);
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt_nopipe, 0u, &g_run_zero, 1u, g_byte_zero,
                                1u, &g_clip_zero, 1u, &prep) == true);
    CHECK(prep_is_zero(&prep));
    blood_vk_text_destroy(vt_nopipe, true);

    BloodAndroidTextAtlas *saved_atlas = vt->atlas;
    vt->atlas = NULL;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, g_byte_zero, 1u,
                                &g_clip_zero, 1u, &prep) == true);
    CHECK(prep_is_zero(&prep));
    vt->atlas = saved_atlas;

    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, BLOOD_VK_TEXT_FRAMES, &g_run_zero, 1u,
                                g_byte_zero, 1u, &g_clip_zero, 1u, &prep) == false);
    CHECK(prep_is_zero(&prep));

    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 0u, g_byte_zero, 1u,
                                &g_clip_zero, 1u, &prep) == true);
    CHECK(prep_is_zero(&prep));

    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, NULL, 1u, g_byte_zero, 1u,
                                &g_clip_zero, 1u, &prep) == true);
    CHECK(prep_is_zero(&prep));

    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 1u,
                                &g_clip_zero, 1u, &prep) == true);
    CHECK(prep_is_zero(&prep));

    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, g_byte_zero, 1u,
                                NULL, 1u, &prep) == true);
    CHECK(prep_is_zero(&prep));

    g_shape_ok = true;
    g_shape_base = 0u;
    g_shape_ov = 0u;
    g_shape_emit = false;
    int shape_before = g_shape_calls;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == true);
    CHECK(prep_is_zero(&prep));
    CHECK(g_shape_calls == shape_before + 1);
    CHECK(g_shape_run_count == 1u && g_shape_runs == &g_run_zero);
    CHECK(g_shape_bytes == NULL && g_shape_nb == 0u);
    CHECK(g_shape_clips == NULL && g_shape_nc == 0u);

    // 3. nr above the atlas run cap clamps and logs once.
    CHECK(vt->run_cap_logged == false);
    g_shape_base = 0u;
    g_shape_ov = 0u;
    g_shape_emit = false;
    shape_before = g_shape_calls;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero,
                                BLOOD_ANDROID_ATLAS_MAX_RUNS + 7u, NULL, 0u,
                                NULL, 0u, &prep) == true);
    CHECK(vt->run_cap_logged == true);
    CHECK(g_shape_calls == shape_before + 1);
    CHECK(g_shape_run_count == BLOOD_ANDROID_ATLAS_MAX_RUNS);
    CHECK(g_shape_out_cap == BLOOD_ANDROID_ATLAS_MAX_RUNS);
    CHECK(g_shape_runs == &g_run_zero);
    CHECK(vt->scratch != NULL);
    CHECK(vt->scratch_cap == BLOOD_ANDROID_ATLAS_MAX_RUNS);

    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero,
                                BLOOD_ANDROID_ATLAS_MAX_RUNS + 7u, NULL, 0u,
                                NULL, 0u, &prep) == true);
    CHECK(vt->run_cap_logged == true);
    CHECK(g_shape_calls == shape_before + 2);
    CHECK(g_shape_run_count == BLOOD_ANDROID_ATLAS_MAX_RUNS);

    // 4. vt_ensure_scratch OOM on first allocation and on growth preserves scratch.
    bool dl_oom = true;
    BloodVkText *vt_oom = blood_vk_text_create(
        vm, 1.0f, 256u, &vk, rp, &dl_oom);
    CHECK(g_text_create_calls == 3);
    CHECK(vt_oom != NULL && dl_oom == false);
    g_shape_ok = true;
    g_shape_base = 0u;
    g_shape_ov = 0u;
    g_shape_emit = false;
    g_fail_malloc = true;
    shape_before = g_shape_calls;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt_oom, 0u, &g_run_zero, 1u, NULL, 0u, NULL,
                                0u, &prep) == false);
    CHECK(prep.device_lost == false);
    CHECK(prep_is_zero(&prep));
    CHECK(vt_oom->scratch == NULL && vt_oom->scratch_cap == 0u);
    CHECK(g_shape_calls == shape_before);
    g_fail_malloc = false;

    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt_oom, 0u, &g_run_zero, 1u, NULL, 0u, NULL,
                                0u, &prep) == true);
    CHECK(prep_is_zero(&prep));
    CHECK(vt_oom->scratch != NULL);
    CHECK(vt_oom->scratch_cap == BLOOD_VK_TEXT_INITIAL_QUADS);
    BloodAndroidTextQuad *old_scratch = vt_oom->scratch;

    g_fail_malloc = true;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt_oom, 0u, &g_run_zero, 257u, NULL, 0u, NULL,
                                0u, &prep) == false);
    CHECK(prep.device_lost == false);
    CHECK(prep_is_zero(&prep));
    CHECK(vt_oom->scratch == old_scratch);
    CHECK(vt_oom->scratch_cap == BLOOD_VK_TEXT_INITIAL_QUADS);
    CHECK(g_stub_errors == 0);
    g_fail_malloc = false;
    blood_vk_text_destroy(vt_oom, true);

    // 5. Shape failure is a transient prepare failure (not device lost).
    g_shape_ok = false;
    shape_before = g_shape_calls;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_is_zero(&prep));
    CHECK(g_shape_calls == shape_before + 1);
    g_shape_ok = true;

    // 6. Invalid emitted counts are rejected before overflow.
    g_shape_base = 2u;
    g_shape_ov = 0u;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_is_zero(&prep));

    g_shape_base = 1u;
    g_shape_ov = UINT32_MAX;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_is_zero(&prep));

    g_shape_base = 1u;
    g_shape_ov = 1u;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_is_zero(&prep));

    // 7. Zero quads returns true without touching dirty rows.
    g_shape_base = 0u;
    g_shape_ov = 0u;
    g_dirty_enabled = true;
    g_dirty_y0 = 0u;
    g_dirty_y1 = 1u;
    int dirty_before = g_take_dirty_calls;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == true);
    CHECK(prep_is_zero(&prep));
    CHECK(g_take_dirty_calls == dirty_before);

    // 8. Non-empty quads with uninitialized atlas and no pending rows fails.
    CHECK(vt->atlas_initialized == false);
    CHECK(vt->pending_y0 == vt->dim && vt->pending_y1 == 0u);
    g_shape_base = 1u;
    g_shape_ov = 0u;
    g_dirty_enabled = false;
    dirty_before = g_take_dirty_calls;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_is_zero(&prep));
    CHECK(g_take_dirty_calls == dirty_before + 1);
    CHECK(vt->atlas_initialized == false);
    CHECK(vt->pending_y0 == vt->dim && vt->pending_y1 == 0u);

    // 9. Dirty-row clamp and retention across each failure path.
    g_shape_base = 1u;
    g_shape_ov = 0u;
    g_dirty_enabled = true;
    g_dirty_y0 = 10u;
    g_dirty_y1 = 500u;
    g_pixels_return = NULL;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_is_zero(&prep));
    CHECK(g_dirty_enabled == false);
    CHECK(vt->pending_y0 == 10u && vt->pending_y1 == 256u);
    CHECK(vt->atlas_initialized == false);

    g_pixels_return = g_pixels_data;
    g_create_buffer_rc = VK_ERROR_OUT_OF_HOST_MEMORY;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_is_zero(&prep));
    CHECK(g_dirty_enabled == false);
    CHECK(vt->pending_y0 == 10u && vt->pending_y1 == 256u);
    CHECK(vt->frames[0].staging.buf == VK_NULL_HANDLE);
    g_create_buffer_rc = VK_SUCCESS;

    g_alloc_rc = VK_ERROR_DEVICE_LOST;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_only_device_lost(&prep));
    CHECK(g_dirty_enabled == false);
    CHECK(vt->pending_y0 == 10u && vt->pending_y1 == 256u);
    CHECK(vt->frames[0].staging.buf == VK_NULL_HANDLE);
    g_alloc_rc = VK_SUCCESS;

    int buf_calls_before = g_create_buffer_calls;
    g_create_buffer_fail_at = buf_calls_before + 2;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_is_zero(&prep));
    CHECK(g_dirty_enabled == false);
    CHECK(g_create_buffer_calls == buf_calls_before + 2);
    CHECK(vt->frames[0].staging.buf != VK_NULL_HANDLE);
    CHECK(vt->frames[0].staging.mapped != NULL);
    CHECK(vt->frames[0].vb.buf == VK_NULL_HANDLE);
    CHECK(vt->pending_y0 == 10u && vt->pending_y1 == 256u);
    g_create_buffer_fail_at = 0;

    g_map_rc = VK_ERROR_DEVICE_LOST;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_only_device_lost(&prep));
    CHECK(g_dirty_enabled == false);
    CHECK(vt->frames[0].staging.buf != VK_NULL_HANDLE);
    CHECK(vt->frames[0].vb.buf == VK_NULL_HANDLE);
    CHECK(vt->pending_y0 == 10u && vt->pending_y1 == 256u);
    CHECK(vt->atlas_initialized == false);
    g_map_rc = VK_SUCCESS;
    blood_vk_text_destroy(vt, true);
    CHECK(g_live_host_allocs == 0);
    CHECK(g_destroyed_buffers == g_created_buffers);
    CHECK(g_freed_mems == g_created_mems);
    CHECK(g_stub_errors == 0);

    // 10. Successful prepare with upload copies rows and emits exact GPU quads.
    bool dl_up = true;
    BloodVkText *vtup = blood_vk_text_create(vm, 1.75f, 256u, &vk, rp, &dl_up);
    CHECK(g_text_create_calls == 4);
    CHECK(vtup != NULL && dl_up == false);
    CHECK(vtup->dim == 256u);
    CHECK(vtup->pending_y0 == 256u && vtup->pending_y1 == 0u);
    CHECK(vtup->atlas_initialized == false);

    g_shape_ok = true;
    g_shape_base = 1u;
    g_shape_ov = 1u;
    g_shape_emit = true;
    g_dirty_enabled = true;
    g_dirty_y0 = 4u;
    g_dirty_y1 = 8u;
    g_pixels_return = g_pixels_data;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vtup, 0u, &g_run_zero, 2u, NULL, 0u, NULL, 0u,
                                &prep) == true);
    CHECK(g_dirty_enabled == false);
    CHECK(prep.has_upload == true);
    CHECK(prep.upload_y0 == 4u && prep.upload_y1 == 8u);
    CHECK(prep.total_quads == 2u);
    CHECK(prep.band_counts[3] == 1u);
    CHECK(prep.band_counts[256u + 5u] == 1u);
    CHECK(prep.device_lost == false);
    CHECK(vtup->frames[0].staging.mapped != NULL);
    CHECK(vtup->frames[0].vb.mapped != NULL);
    CHECK(memcmp(vtup->frames[0].staging.mapped,
                 g_pixels_data + 4u * 256u, 4u * 256u) == 0);
    CHECK(((uint8_t *)vtup->frames[0].staging.mapped)[4u * 256u] == 0xCCu);
    const VkTextQuadGpu *gpu = (const VkTextQuadGpu *)vtup->frames[0].vb.mapped;
    const float exp_rect0[4] = { 1.0f, 2.0f, 30.0f, 40.0f };
    const float exp_uv0[4] = { 0.125f, 0.25f, 0.375f, 0.5f };
    const float exp_color0[4] = { 0.1f, 0.2f, 0.3f, 0.4f };
    const float exp_clip0[4] = { 5.0f, 6.0f, 7.0f, 8.0f };
    const float exp_rad0[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
    CHECK(f4_eq(gpu[0].rect, exp_rect0));
    CHECK(f4_eq(gpu[0].uv, exp_uv0));
    CHECK(f4_eq(gpu[0].color, exp_color0));
    CHECK(f4_eq(gpu[0].clip, exp_clip0));
    CHECK(f4_eq(gpu[0].clip_radii, exp_rad0));
    CHECK(gpu[0].fade[0] == 9.5f && gpu[0].fade[1] == 10.5f);
    CHECK(gpu[0].fade[2] == 11.5f && gpu[0].pad == 0.0f);
    const float exp_rect1[4] = { 21.0f, 22.0f, 23.0f, 24.0f };
    const float exp_uv1[4] = { 0.625f, 0.75f, 0.875f, 1.0f };
    const float exp_color1[4] = { 0.5f, 0.6f, 0.7f, 0.8f };
    const float exp_clip1[4] = { 15.0f, 16.0f, 17.0f, 18.0f };
    const float exp_rad1[4] = { 2.0f, 3.0f, 4.0f, 5.0f };
    CHECK(f4_eq(gpu[1].rect, exp_rect1));
    CHECK(f4_eq(gpu[1].uv, exp_uv1));
    CHECK(f4_eq(gpu[1].color, exp_color1));
    CHECK(f4_eq(gpu[1].clip, exp_clip1));
    CHECK(f4_eq(gpu[1].clip_radii, exp_rad1));
    CHECK(gpu[1].fade[0] == 19.5f && gpu[1].fade[1] == 20.5f);
    CHECK(gpu[1].fade[2] == 21.5f && gpu[1].pad == 0.0f);
    CHECK(vtup->atlas_initialized == false);
    CHECK(vtup->pending_y0 == 4u && vtup->pending_y1 == 8u);

    // 11. Pending rows union before commit (asymmetric spans); record_upload keeps UNDEFINED.
    blood_vk_text_commit_submit(vtup, false);
    CHECK(vtup->atlas_initialized == false);
    CHECK(vtup->pending_y0 == 4u && vtup->pending_y1 == 8u);
    g_shape_base = 1u;
    g_shape_ov = 1u;
    g_shape_emit = true;
    g_dirty_enabled = true;
    g_dirty_y0 = 2u;
    g_dirty_y1 = 6u;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vtup, 0u, &g_run_zero, 2u, NULL, 0u, NULL, 0u,
                                &prep) == true);
    CHECK(g_dirty_enabled == false);
    CHECK(prep.has_upload == true);
    CHECK(prep.upload_y0 == 2u && prep.upload_y1 == 8u);
    CHECK(prep.total_quads == 2u);
    CHECK(vtup->atlas_initialized == false);
    CHECK(vtup->pending_y0 == 2u && vtup->pending_y1 == 8u);
    CHECK(memcmp(vtup->frames[0].staging.mapped,
                 g_pixels_data + 2u * 256u, 6u * 256u) == 0);
    CHECK(((uint8_t *)vtup->frames[0].staging.mapped)[6u * 256u] == 0xCCu);

    g_dirty_enabled = true;
    g_dirty_y0 = 6u;
    g_dirty_y1 = 12u;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vtup, 0u, &g_run_zero, 2u, NULL, 0u, NULL, 0u,
                                &prep) == true);
    CHECK(g_dirty_enabled == false);
    CHECK(prep.has_upload == true);
    CHECK(prep.upload_y0 == 2u && prep.upload_y1 == 12u);
    CHECK(prep.total_quads == 2u);
    CHECK(vtup->atlas_initialized == false);
    CHECK(vtup->pending_y0 == 2u && vtup->pending_y1 == 12u);
    CHECK(memcmp(vtup->frames[0].staging.mapped,
                 g_pixels_data + 2u * 256u, 10u * 256u) == 0);
    CHECK(((uint8_t *)vtup->frames[0].staging.mapped)[10u * 256u] == 0xCCu);

    VkCommandBuffer cmd = FAKE_HANDLE(VkCommandBuffer, 77u);
    g_barrier_count = 0;
    g_copy_valid = false;
    blood_vk_text_record_upload(vtup, cmd, 0u, 2u, 12u);
    CHECK(g_barrier_count == 2);
    CHECK(g_copy_valid == true);
    CHECK(g_copy_src == vtup->frames[0].staging.buf);
    CHECK(g_copy_dst == vtup->atlas_img);
    CHECK(g_copy_layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    CHECK(g_copy_region.imageOffset.x == 0);
    CHECK(g_copy_region.imageOffset.y == 2);
    CHECK(g_copy_region.imageOffset.z == 0);
    CHECK(g_copy_region.imageExtent.width == 256u);
    CHECK(g_copy_region.imageExtent.height == 10u);
    CHECK(g_copy_region.imageExtent.depth == 1u);
    CHECK(g_barriers[0].oldLayout == VK_IMAGE_LAYOUT_UNDEFINED);
    CHECK(g_barriers[0].newLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    CHECK(g_barriers[0].srcAccessMask == 0u);
    CHECK(g_barriers[0].dstAccessMask == VK_ACCESS_TRANSFER_WRITE_BIT);
    CHECK(g_barrier_src_stages[0] == VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
    CHECK(g_barrier_dst_stages[0] == VK_PIPELINE_STAGE_TRANSFER_BIT);
    CHECK(g_barriers[1].oldLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    CHECK(g_barriers[1].newLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    CHECK(g_barriers[1].srcAccessMask == VK_ACCESS_TRANSFER_WRITE_BIT);
    CHECK(g_barriers[1].dstAccessMask == VK_ACCESS_SHADER_READ_BIT);
    CHECK(vtup->atlas_initialized == false);

    // 12. Commit clears pending rows and switches later barriers to read layout.
    blood_vk_text_commit_submit(vtup, true);
    CHECK(vtup->atlas_initialized == true);
    CHECK(vtup->pending_y0 == vtup->dim);
    CHECK(vtup->pending_y1 == 0u);

    g_dirty_enabled = false;
    g_shape_base = 1u;
    g_shape_ov = 1u;
    g_shape_emit = true;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vtup, 0u, &g_run_zero, 2u, NULL, 0u, NULL, 0u,
                                &prep) == true);
    CHECK(prep.has_upload == false);
    CHECK(prep.upload_y0 == 0u && prep.upload_y1 == 0u);
    CHECK(prep.total_quads == 2u);
    CHECK(prep.band_counts[3] == 1u);
    CHECK(prep.band_counts[256u + 5u] == 1u);
    CHECK(vtup->atlas_initialized == true);
    CHECK(vtup->pending_y0 == vtup->dim && vtup->pending_y1 == 0u);

    g_dirty_enabled = true;
    g_dirty_y0 = 20u;
    g_dirty_y1 = 24u;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vtup, 0u, &g_run_zero, 2u, NULL, 0u, NULL, 0u,
                                &prep) == true);
    CHECK(prep.has_upload == true);
    CHECK(prep.upload_y0 == 20u && prep.upload_y1 == 24u);
    CHECK(g_dirty_enabled == false);
    CHECK(vtup->atlas_initialized == true);
    CHECK(vtup->pending_y0 == 20u && vtup->pending_y1 == 24u);
    CHECK(memcmp(vtup->frames[0].staging.mapped,
                 g_pixels_data + 20u * 256u, 4u * 256u) == 0);
    g_barrier_count = 0;
    g_copy_valid = false;
    blood_vk_text_record_upload(vtup, cmd, 0u, 20u, 24u);
    CHECK(g_barrier_count == 2);
    CHECK(g_barriers[0].oldLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    CHECK(g_barriers[0].srcAccessMask == VK_ACCESS_SHADER_READ_BIT);
    CHECK(g_barrier_src_stages[0] == VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    CHECK(g_copy_valid == true);
    CHECK(g_copy_region.imageOffset.y == 20);
    CHECK(g_copy_region.imageExtent.height == 4u);

    // 13. Pipeline rebuild device-lost latch; destroy order and GPU cleanup.
    g_seq = 0;
    g_atlas_destroy_calls = 0;
    g_text_destroy_calls = 0;
    g_atlas_destroy_seq = 0;
    g_text_destroy_seq = 0;
    CHECK(vtup->pipeline != VK_NULL_HANDLE);
    g_create_graphics_rc = VK_ERROR_DEVICE_LOST;
    g_destroy_pipeline_calls = 0;
    g_destroy_shader_module_calls = 0;
    bool pdl = false;
    CHECK(blood_vk_text_rebuild_pipeline(vtup, rp, &pdl) == false);
    CHECK(pdl == true);
    CHECK(vtup->pipeline == VK_NULL_HANDLE);
    CHECK(g_destroy_pipeline_calls == 1);
    CHECK(g_destroy_shader_module_calls == 2);
    g_create_graphics_rc = VK_SUCCESS;

    CHECK(g_live_host_allocs == 2);
    int gpu_before = g_gpu_destroy_calls;
    blood_vk_text_destroy(vtup, true);
    CHECK(g_atlas_destroy_calls == 1);
    CHECK(g_text_destroy_calls == 1);
    CHECK(g_atlas_destroy_seq > 0 && g_text_destroy_seq > g_atlas_destroy_seq);
    CHECK(g_gpu_destroy_calls > gpu_before);
    CHECK(g_live_host_allocs == 0);
    CHECK(g_destroyed_buffers == g_created_buffers);
    CHECK(g_freed_mems == g_created_mems);

    bool dl_skip = true;
    BloodVkText *vt_skip = blood_vk_text_create(
        vm, 1.0f, 256u, &vk, rp, &dl_skip);
    CHECK(g_text_create_calls == 5);
    CHECK(vt_skip != NULL && dl_skip == false);
    g_atlas_destroy_calls = 0;
    g_text_destroy_calls = 0;
    gpu_before = g_gpu_destroy_calls;
    blood_vk_text_destroy(vt_skip, false);
    CHECK(g_atlas_destroy_calls == 1);
    CHECK(g_text_destroy_calls == 1);
    CHECK(g_gpu_destroy_calls == gpu_before);
    CHECK(g_live_host_allocs == 0);
    CHECK(g_stub_errors == 0);

    printf("vulkan_android_test[text]: ok\n");
    return 0;
}

int main(void) {
    return run_text_tests();
}

#elif defined(TEST_VK_RENDERER)

#include "vulkan_android.c"

#define FAKE_HANDLE(T, n) ((T)(uintptr_t)(n))

static int g_text_prepare_calls = 0;
static bool g_text_ok = true;
static bool g_text_device_lost = false;
static bool g_text_write_garbage = false;
static uint32_t g_text_total_quads = 0u;
static uint32_t g_text_band0 = 0u;
static bool g_text_has_upload = false;
static uint32_t g_text_upload_y0 = 0u;
static uint32_t g_text_upload_y1 = 0u;
static int g_record_upload_calls = 0;
static uint32_t g_record_upload_frame = 0u;
static uint32_t g_record_upload_y0 = 0u;
static uint32_t g_record_upload_y1 = 0u;
static int g_text_bind_calls = 0;
static int g_commit_submit_calls = 0;
static BloodVkText *g_commit_vt = NULL;
static bool g_commit_had_upload = false;
static int g_text_destroy_calls = 0;
static bool g_text_destroy_last_safe = false;
static int g_destroy_device_calls = 0;
static int g_device_wait_idle_calls = 0;
static VkResult g_device_wait_idle_rc = VK_SUCCESS;
static int g_set_scale_calls = 0;
static int g_measure_calls = 0;
static BloodVkText *g_measure_vt = NULL;
static float g_measure_pt = 0.0f;
static uint32_t g_measure_weight = 0u;
static int g_metrics_calls = 0;
static BloodVkText *g_metrics_vt = NULL;
static float g_metrics_size = 0.0f;
static uint32_t g_metrics_face = 0u;
static int g_acquire_calls = 0;
static VkResult g_acquire_rc = VK_SUCCESS;
static int g_present_calls = 0;
static int g_wait_fences_calls = 0;
static int g_submit_calls = 0;
static int g_cmd_draw_calls = 0;
static uint32_t g_last_draw_vertices = 0u;
static uint32_t g_last_draw_instances = 0u;
static int g_text_rebuild_calls = 0;
static int g_create_render_pass_calls = 0;
static int g_destroy_render_pass_calls = 0;
static int g_create_shader_module_calls = 0;
static int g_destroy_shader_module_calls = 0;
static int g_create_graphics_pipelines_calls = 0;
static int g_destroy_pipeline_calls = 0;
static VkFormat g_render_pass_format = VK_FORMAT_UNDEFINED;

static VkFramebuffer g_fbs[1];
static VkImageView g_views[1];
static VkSemaphore g_sems[1];
static VkFence g_img_fences[1];
static VkQuadGpu g_vb_storage[2][4];

BloodVkText *blood_vk_text_create(
    JavaVM *vm, float scale, uint32_t max_image_dim_2d,
    const BloodVkTextVk *vk, VkRenderPass render_pass, bool *out_device_lost) {
    (void)vm; (void)scale; (void)max_image_dim_2d; (void)vk;
    (void)render_pass;
    if (out_device_lost != NULL) *out_device_lost = false;
    return NULL;
}

void blood_vk_text_destroy(BloodVkText *vt, bool safe_to_destroy_gpu) {
    (void)vt;
    g_text_destroy_calls++;
    g_text_destroy_last_safe = safe_to_destroy_gpu;
}

bool blood_vk_text_rebuild_pipeline(
    BloodVkText *vt, VkRenderPass render_pass, bool *out_device_lost) {
    (void)vt; (void)render_pass;
    g_text_rebuild_calls++;
    if (out_device_lost != NULL) *out_device_lost = false;
    return false;
}

void blood_vk_text_set_scale(BloodVkText *vt, float scale) {
    (void)vt; (void)scale;
    g_set_scale_calls++;
}

bool blood_vk_text_prepare(
    BloodVkText *vt, uint32_t frame_idx, const TextRun *runs, uint32_t nr,
    const uint8_t *bytes, uint64_t nb, const ClipRect *clips, uint32_t nc,
    BloodVkTextFramePrep *out) {
    (void)vt; (void)frame_idx; (void)runs; (void)nr;
    (void)bytes; (void)nb; (void)clips; (void)nc;
    g_text_prepare_calls++;
    if (g_text_write_garbage && out != NULL) {
        out->has_upload = true;
        out->total_quads = 7u;
        out->band_counts[0] = 7u;
        out->upload_y1 = 4u;
    }
    if (out != NULL) {
        out->device_lost = g_text_device_lost;
        if (g_text_ok) {
            out->total_quads = g_text_total_quads;
            out->band_counts[0] = g_text_band0;
            out->has_upload = g_text_has_upload;
            out->upload_y0 = g_text_upload_y0;
            out->upload_y1 = g_text_upload_y1;
        }
    }
    return g_text_ok;
}

void blood_vk_text_record_upload(
    const BloodVkText *vt, VkCommandBuffer cmd, uint32_t frame_idx,
    uint32_t row_y0, uint32_t row_y1) {
    (void)vt; (void)cmd;
    g_record_upload_calls++;
    g_record_upload_frame = frame_idx;
    g_record_upload_y0 = row_y0;
    g_record_upload_y1 = row_y1;
}

void blood_vk_text_bind(
    const BloodVkText *vt, VkCommandBuffer cmd, uint32_t frame_idx,
    const BloodVkTextPush *pc) {
    (void)vt; (void)cmd; (void)frame_idx; (void)pc;
    g_text_bind_calls++;
}

void blood_vk_text_commit_submit(BloodVkText *vt, bool had_upload) {
    g_commit_submit_calls++;
    g_commit_vt = vt;
    g_commit_had_upload = had_upload;
}

float blood_vk_text_measure(
    BloodVkText *vt, const uint8_t *p, uint64_t n, float pt,
    uint32_t weight, const uint8_t *family, uint64_t len) {
    (void)p; (void)n; (void)family; (void)len;
    g_measure_calls++;
    g_measure_vt = vt;
    g_measure_pt = pt;
    g_measure_weight = weight;
    return 42.5f;
}

bool blood_vk_text_font_metrics(
    BloodVkText *vt, float size_pt, uint32_t face, float out[4]) {
    g_metrics_calls++;
    g_metrics_vt = vt;
    g_metrics_size = size_pt;
    g_metrics_face = face;
    if (out != NULL) {
        out[0] = 10.0f;
        out[1] = 2.0f;
        out[2] = 1.0f;
        out[3] = 7.0f;
    }
    return true;
}

static VKAPI_ATTR void VKAPI_CALL stub_DestroyDevice(
    VkDevice device, const VkAllocationCallbacks *alloc) {
    (void)device; (void)alloc;
    g_destroy_device_calls++;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_DeviceWaitIdle(VkDevice device) {
    (void)device;
    g_device_wait_idle_calls++;
    return g_device_wait_idle_rc;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_WaitForFences(
    VkDevice device, uint32_t count, const VkFence *fences, VkBool32 wait_all,
    uint64_t timeout) {
    (void)device; (void)count; (void)fences; (void)wait_all; (void)timeout;
    g_wait_fences_calls++;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_ResetFences(
    VkDevice device, uint32_t count, const VkFence *fences) {
    (void)device; (void)count; (void)fences;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_AcquireNextImageKHR(
    VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout,
    VkSemaphore semaphore, VkFence fence, uint32_t *image_index) {
    (void)device; (void)swapchain; (void)timeout; (void)semaphore; (void)fence;
    g_acquire_calls++;
    if (g_acquire_rc == VK_SUCCESS || g_acquire_rc == VK_SUBOPTIMAL_KHR) {
        if (image_index != NULL) *image_index = 0u;
    }
    return g_acquire_rc;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_QueueSubmit(
    VkQueue queue, uint32_t submit_count, const VkSubmitInfo *submits,
    VkFence fence) {
    (void)queue; (void)submit_count; (void)submits; (void)fence;
    g_submit_calls++;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_QueuePresentKHR(
    VkQueue queue, const VkPresentInfoKHR *present_info) {
    (void)queue; (void)present_info;
    g_present_calls++;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_ResetCommandPool(
    VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags flags) {
    (void)device; (void)pool; (void)flags;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_BeginCommandBuffer(
    VkCommandBuffer cmd, const VkCommandBufferBeginInfo *info) {
    (void)cmd; (void)info;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_EndCommandBuffer(VkCommandBuffer cmd) {
    (void)cmd;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdBeginRenderPass(
    VkCommandBuffer cmd, const VkRenderPassBeginInfo *info,
    VkSubpassContents contents) {
    (void)cmd; (void)info; (void)contents;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdEndRenderPass(VkCommandBuffer cmd) {
    (void)cmd;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdSetViewport(
    VkCommandBuffer cmd, uint32_t first, uint32_t count,
    const VkViewport *viewports) {
    (void)cmd; (void)first; (void)count; (void)viewports;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdSetScissor(
    VkCommandBuffer cmd, uint32_t first, uint32_t count,
    const VkRect2D *scissors) {
    (void)cmd; (void)first; (void)count; (void)scissors;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdBindPipeline(
    VkCommandBuffer cmd, VkPipelineBindPoint bind_point, VkPipeline pipe) {
    (void)cmd; (void)bind_point; (void)pipe;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdPushConstants(
    VkCommandBuffer cmd, VkPipelineLayout layout, VkShaderStageFlags stages,
    uint32_t offset, uint32_t size, const void *values) {
    (void)cmd; (void)layout; (void)stages; (void)offset; (void)size; (void)values;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdBindVertexBuffers(
    VkCommandBuffer cmd, uint32_t first_binding, uint32_t binding_count,
    const VkBuffer *buffers, const VkDeviceSize *offsets) {
    (void)cmd; (void)first_binding; (void)binding_count; (void)buffers;
    (void)offsets;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_CreateRenderPass(
    VkDevice device, const VkRenderPassCreateInfo *ci,
    const VkAllocationCallbacks *alloc, VkRenderPass *out) {
    (void)device; (void)alloc;
    g_create_render_pass_calls++;
    if (ci != NULL && ci->attachmentCount > 0u && ci->pAttachments != NULL) {
        g_render_pass_format = ci->pAttachments[0].format;
    }
    *out = FAKE_HANDLE(VkRenderPass, 50u);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_DestroyRenderPass(
    VkDevice device, VkRenderPass render_pass,
    const VkAllocationCallbacks *alloc) {
    (void)device; (void)render_pass; (void)alloc;
    g_destroy_render_pass_calls++;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_CreateShaderModule(
    VkDevice device, const VkShaderModuleCreateInfo *ci,
    const VkAllocationCallbacks *alloc, VkShaderModule *out) {
    (void)device; (void)ci; (void)alloc;
    g_create_shader_module_calls++;
    *out = FAKE_HANDLE(VkShaderModule, 51u + (uintptr_t)g_create_shader_module_calls);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_DestroyShaderModule(
    VkDevice device, VkShaderModule mod, const VkAllocationCallbacks *alloc) {
    (void)device; (void)mod; (void)alloc;
    g_destroy_shader_module_calls++;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_CreateGraphicsPipelines(
    VkDevice device, VkPipelineCache cache, uint32_t count,
    const VkGraphicsPipelineCreateInfo *cis,
    const VkAllocationCallbacks *alloc, VkPipeline *out) {
    (void)device; (void)cache; (void)count; (void)cis; (void)alloc;
    g_create_graphics_pipelines_calls++;
    *out = FAKE_HANDLE(VkPipeline, 60u);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_DestroyPipeline(
    VkDevice device, VkPipeline pipe, const VkAllocationCallbacks *alloc) {
    (void)device; (void)pipe; (void)alloc;
    g_destroy_pipeline_calls++;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdDraw(
    VkCommandBuffer cmd, uint32_t vertex_count, uint32_t instance_count,
    uint32_t first_vertex, uint32_t first_instance) {
    (void)cmd; (void)first_vertex; (void)first_instance;
    g_cmd_draw_calls++;
    g_last_draw_vertices = vertex_count;
    g_last_draw_instances = instance_count;
}

static void init_renderer(struct BloodAndroidRenderer *r) {
    memset(r, 0, sizeof(*r));
    r->device = FAKE_HANDLE(VkDevice, 1u);
    r->queue = FAKE_HANDLE(VkQueue, 2u);
    r->surface = FAKE_HANDLE(VkSurfaceKHR, 3u);
    r->swapchain = FAKE_HANDLE(VkSwapchainKHR, 4u);
    r->render_pass = FAKE_HANDLE(VkRenderPass, 5u);
    r->pipeline = FAKE_HANDLE(VkPipeline, 6u);
    r->pipeline_layout = FAKE_HANDLE(VkPipelineLayout, 7u);
    r->text_pass = (BloodVkText *)(uintptr_t)8u;
    r->image_count = 1u;
    r->extent = (VkExtent2D){ 64u, 64u };
    r->scale = 1.0f;
    r->pre_transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    r->width_px = 64u;
    r->height_px = 64u;
    r->queue_family = 0u;
    g_fbs[0] = FAKE_HANDLE(VkFramebuffer, 9u);
    g_views[0] = FAKE_HANDLE(VkImageView, 10u);
    g_sems[0] = FAKE_HANDLE(VkSemaphore, 11u);
    g_img_fences[0] = VK_NULL_HANDLE;
    r->framebuffers = g_fbs;
    r->image_views = g_views;
    r->render_finished = g_sems;
    r->images_in_flight = g_img_fences;
    for (uint32_t i = 0u; i < BLOOD_VK_FRAMES; i++) {
        BloodVkFrame *f = &r->frames[i];
        f->cmd_pool = FAKE_HANDLE(VkCommandPool, 20u + i);
        f->cmd_buf = FAKE_HANDLE(VkCommandBuffer, 22u + i);
        f->image_available = FAKE_HANDLE(VkSemaphore, 24u + i);
        f->in_flight = FAKE_HANDLE(VkFence, 26u + i);
        f->acquire_fence = FAKE_HANDLE(VkFence, 28u + i);
        f->acquire_fence_pending = false;
        f->vb = FAKE_HANDLE(VkBuffer, 30u + i);
        f->vb_mapped = g_vb_storage[i];
        f->vb_capacity = 4u;
    }
    r->vk.WaitForFences = stub_WaitForFences;
    r->vk.ResetFences = stub_ResetFences;
    r->vk.AcquireNextImageKHR = stub_AcquireNextImageKHR;
    r->vk.QueueSubmit = stub_QueueSubmit;
    r->vk.QueuePresentKHR = stub_QueuePresentKHR;
    r->vk.ResetCommandPool = stub_ResetCommandPool;
    r->vk.BeginCommandBuffer = stub_BeginCommandBuffer;
    r->vk.EndCommandBuffer = stub_EndCommandBuffer;
    r->vk.CmdBeginRenderPass = stub_CmdBeginRenderPass;
    r->vk.CmdEndRenderPass = stub_CmdEndRenderPass;
    r->vk.CmdSetViewport = stub_CmdSetViewport;
    r->vk.CmdSetScissor = stub_CmdSetScissor;
    r->vk.CmdBindPipeline = stub_CmdBindPipeline;
    r->vk.CmdPushConstants = stub_CmdPushConstants;
    r->vk.CmdBindVertexBuffers = stub_CmdBindVertexBuffers;
    r->vk.CmdDraw = stub_CmdDraw;
    r->vk.CreateRenderPass = stub_CreateRenderPass;
    r->vk.DestroyRenderPass = stub_DestroyRenderPass;
    r->vk.CreateShaderModule = stub_CreateShaderModule;
    r->vk.DestroyShaderModule = stub_DestroyShaderModule;
    r->vk.CreateGraphicsPipelines = stub_CreateGraphicsPipelines;
    r->vk.DestroyPipeline = stub_DestroyPipeline;
}

static uint64_t present_frame(
    struct BloodAndroidRenderer *r, const QuadInst *q, uint32_t nq) {
    return blood_vk_present(
        r, q, nq, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u,
        NULL, 0u, NULL, 0u, false);
}

static void set_f16_ones(void *dst) {
    const uint16_t ones[4] = { 0x3C00u, 0x3C00u, 0x3C00u, 0x3C00u };
    memcpy(dst, ones, sizeof(ones));
}

static QuadInst make_valid_quad(void) {
    QuadInst q;
    memset(&q, 0, sizeof(q));
    q.rect = (blood_f32x4){ 4.0f, 5.0f, 16.0f, 12.0f };
    q.kind = 0u;
    q.flags = 0u;
    set_f16_ones(&q.radii);
    set_f16_ones(&q.border);
    set_f16_ones(&q.fill);
    set_f16_ones(&q.second_ink);
    set_f16_ones(&q.shadow);
    return q;
}

static int run_renderer_tests(void) {
    // 1. Renderer ops table exposes the Android Vulkan entry points.
    const BloodAndroidRendererOps *ops = blood_android_vulkan_renderer_ops();
    CHECK(ops != NULL);
    CHECK(ops->present == blood_vk_present);
    CHECK(ops->resize == blood_vk_resize);
    CHECK(ops->measure_text == blood_vk_measure_text);
    CHECK(ops->font_metrics == blood_vk_font_metrics);

    struct BloodAndroidRenderer r;
    init_renderer(&r);
    QuadInst q = make_valid_quad();
    g_text_ok = false;
    g_text_device_lost = false;
    g_text_write_garbage = false;
    g_acquire_rc = VK_SUCCESS;

    // 2. First non-DEVICE_LOST text prepare failure drops the frame.
    CHECK(present_frame(&r, NULL, 0u) == 0u);
    CHECK(r.dropped_frames == 1u);
    CHECK(r.text_prepare_fails == 1u);
    CHECK(r.text_disabled == false);
    CHECK(r.device_lost == false);
    CHECK(g_text_prepare_calls == 1);
    CHECK(g_acquire_calls == 0);
    CHECK(g_commit_submit_calls == 0);

    // 3. Second non-DEVICE_LOST failure stays in retry mode.
    CHECK(present_frame(&r, NULL, 0u) == 0u);
    CHECK(r.dropped_frames == 2u);
    CHECK(r.text_prepare_fails == 2u);
    CHECK(r.text_disabled == false);
    CHECK(r.device_lost == false);
    CHECK(g_text_prepare_calls == 2);
    CHECK(g_acquire_calls == 0);
    CHECK(g_commit_submit_calls == 0);

    // 4. Empty success presents but does not reset the consecutive fail count.
    g_text_ok = true;
    g_text_total_quads = 0u;
    g_text_band0 = 0u;
    g_text_has_upload = false;
    g_text_upload_y0 = 0u;
    g_text_upload_y1 = 0u;
    int acquire_before = g_acquire_calls;
    int present_before = g_present_calls;
    CHECK(present_frame(&r, NULL, 0u) != 0u);
    CHECK(r.dropped_frames == 2u);
    CHECK(r.text_prepare_fails == 2u);
    CHECK(r.text_disabled == false);
    CHECK(g_acquire_calls == acquire_before + 1);
    CHECK(g_present_calls == present_before + 1);
    CHECK(g_commit_submit_calls == 0);
    CHECK(g_record_upload_calls == 0);
    CHECK(g_text_bind_calls == 0);

    // 5. Non-empty success resets fail count, uploads, binds text, commits.
    g_text_ok = true;
    g_text_total_quads = 1u;
    g_text_band0 = 1u;
    g_text_has_upload = true;
    g_text_upload_y0 = 0u;
    g_text_upload_y1 = 4u;
    acquire_before = g_acquire_calls;
    present_before = g_present_calls;
    int record_before = g_record_upload_calls;
    int bind_before = g_text_bind_calls;
    int commit_before = g_commit_submit_calls;
    CHECK(present_frame(&r, NULL, 0u) != 0u);
    CHECK(r.text_prepare_fails == 0u);
    CHECK(r.dropped_frames == 2u);
    CHECK(g_record_upload_calls == record_before + 1);
    CHECK(g_record_upload_frame == 1u);
    CHECK(g_record_upload_y0 == 0u && g_record_upload_y1 == 4u);
    CHECK(g_text_bind_calls == bind_before + 1);
    CHECK(g_commit_submit_calls == commit_before + 1);
    CHECK(g_commit_vt == r.text_pass);
    CHECK(g_commit_had_upload == true);
    CHECK(g_acquire_calls == acquire_before + 1);
    CHECK(g_present_calls == present_before + 1);

    // 6. Acquire timeout after prepare succeeds leaves upload pending (no commit).
    g_acquire_rc = VK_TIMEOUT;
    g_text_ok = true;
    g_text_total_quads = 1u;
    g_text_band0 = 1u;
    g_text_has_upload = true;
    g_text_upload_y0 = 0u;
    g_text_upload_y1 = 4u;
    record_before = g_record_upload_calls;
    commit_before = g_commit_submit_calls;
    present_before = g_present_calls;
    acquire_before = g_acquire_calls;
    CHECK(present_frame(&r, NULL, 0u) == 0u);
    CHECK(r.dropped_frames == 3u);
    CHECK(r.text_prepare_fails == 0u);
    CHECK(g_acquire_calls == acquire_before + 1);
    CHECK(g_commit_submit_calls == commit_before);
    CHECK(g_record_upload_calls == record_before);
    CHECK(g_present_calls == present_before);
    g_acquire_rc = VK_SUCCESS;

    // 7. Three consecutive failures latch quad-only fallthrough on the third;
    //    garbage written by a failed prepare must be cleared by memset.
    g_text_ok = false;
    g_text_device_lost = false;
    g_text_write_garbage = true;
    acquire_before = g_acquire_calls;
    present_before = g_present_calls;
    record_before = g_record_upload_calls;
    bind_before = g_text_bind_calls;
    commit_before = g_commit_submit_calls;
    int draw_before = g_cmd_draw_calls;
    int submit_before = g_submit_calls;

    CHECK(present_frame(&r, NULL, 0u) == 0u);
    CHECK(r.dropped_frames == 4u);
    CHECK(r.text_prepare_fails == 1u);
    CHECK(r.text_disabled == false);
    CHECK(r.device_lost == false);
    CHECK(g_acquire_calls == acquire_before);
    CHECK(g_present_calls == present_before);
    CHECK(g_submit_calls == submit_before);

    CHECK(present_frame(&r, NULL, 0u) == 0u);
    CHECK(r.dropped_frames == 5u);
    CHECK(r.text_prepare_fails == 2u);
    CHECK(r.text_disabled == false);
    CHECK(r.device_lost == false);
    CHECK(g_acquire_calls == acquire_before);
    CHECK(g_present_calls == present_before);
    CHECK(g_submit_calls == submit_before);

    CHECK(present_frame(&r, &q, 1u) != 0u);
    CHECK(r.text_prepare_fails == 3u);
    CHECK(r.text_disabled == true);
    CHECK(r.device_lost == false);
    CHECK(r.dropped_frames == 5u);
    CHECK(g_acquire_calls == acquire_before + 1);
    CHECK(g_present_calls == present_before + 1);
    CHECK(g_submit_calls == submit_before + 1);
    CHECK(g_record_upload_calls == record_before);
    CHECK(g_text_bind_calls == bind_before);
    CHECK(g_commit_submit_calls == commit_before);
    CHECK(g_cmd_draw_calls == draw_before + 1);
    CHECK(g_last_draw_vertices == 6u);
    CHECK(g_last_draw_instances == 1u);
    g_text_write_garbage = false;

    // 8. Frames after text_disabled skip prepare/commit and present normally.
    int prepare_before = g_text_prepare_calls;
    commit_before = g_commit_submit_calls;
    acquire_before = g_acquire_calls;
    present_before = g_present_calls;
    CHECK(present_frame(&r, NULL, 0u) != 0u);
    CHECK(g_text_prepare_calls == prepare_before);
    CHECK(g_commit_submit_calls == commit_before);
    CHECK(g_acquire_calls == acquire_before + 1);
    CHECK(g_present_calls == present_before + 1);
    CHECK(r.dropped_frames == 5u);
    CHECK(r.text_disabled == true);
    CHECK(r.device_lost == false);
    CHECK(r.text_prepare_fails == 3u);

    // 9. Resize while text enabled updates text scale.
    struct BloodAndroidRenderer r_on;
    init_renderer(&r_on);
    CHECK(r_on.text_pass != NULL && r_on.text_disabled == false);
    int scale_before = g_set_scale_calls;
    blood_vk_resize(&r_on, 96u, 48u, 2.5f);
    CHECK(g_set_scale_calls == scale_before + 1);
    CHECK(r_on.scale == 2.5f && r_on.width_px == 96u && r_on.height_px == 48u);
    CHECK(r_on.swapchain_dirty == true);

    // 10. Resize while text_disabled does not update text scale.
    scale_before = g_set_scale_calls;
    blood_vk_resize(&r, 128u, 256u, 2.0f);
    CHECK(g_set_scale_calls == scale_before);
    CHECK(r.text_disabled == true);
    CHECK(r.scale == 2.0f && r.width_px == 128u && r.height_px == 256u);
    r.swapchain_dirty = false;
    r.scale = 1.0f;
    r.width_px = 64u;
    r.height_px = 64u;

    // 11. Measure and font metrics still forward while text_disabled.
    int measure_before = g_measure_calls;
    int metrics_before = g_metrics_calls;
    const uint8_t sample[2] = { 'h', 'i' };
    CHECK(blood_vk_measure_text(&r, sample, 2u, 12.0f, 400u, NULL, 0u) == 42.5f);
    CHECK(g_measure_calls == measure_before + 1);
    CHECK(g_measure_vt == r.text_pass);
    CHECK(g_measure_pt == 12.0f && g_measure_weight == 400u);
    float fm[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    CHECK(blood_vk_font_metrics(&r, 14.0f, 2u, fm) == true);
    CHECK(g_metrics_calls == metrics_before + 1);
    CHECK(g_metrics_vt == r.text_pass);
    CHECK(g_metrics_size == 14.0f && g_metrics_face == 2u);
    CHECK(fm[0] == 10.0f && fm[1] == 2.0f && fm[2] == 1.0f && fm[3] == 7.0f);
    CHECK(r.text_disabled == true);

    // 12. Quad-only frame with nq == 1 calls CmdDraw but never text_bind.
    g_text_ok = true;
    g_text_total_quads = 0u;
    g_text_band0 = 0u;
    g_text_has_upload = false;
    prepare_before = g_text_prepare_calls;
    bind_before = g_text_bind_calls;
    draw_before = g_cmd_draw_calls;
    record_before = g_record_upload_calls;
    acquire_before = g_acquire_calls;
    present_before = g_present_calls;
    CHECK(present_frame(&r, &q, 1u) != 0u);
    CHECK(r.quad_scratch != NULL);
    CHECK(g_cmd_draw_calls == draw_before + 1);
    CHECK(g_last_draw_vertices == 6u);
    CHECK(g_last_draw_instances == 1u);
    CHECK(g_text_bind_calls == bind_before);
    CHECK(g_text_prepare_calls == prepare_before);
    CHECK(g_record_upload_calls == record_before);
    CHECK(g_acquire_calls == acquire_before + 1);
    CHECK(g_present_calls == present_before + 1);
    CHECK(r.dropped_frames == 5u);
    CHECK(r.device_lost == false);
    free(r.quad_scratch);
    r.quad_scratch = NULL;

    // 13. device_lost from a failed prepare latches terminally without drop.
    struct BloodAndroidRenderer r2;
    init_renderer(&r2);
    g_text_prepare_calls = 0;
    g_acquire_calls = 0;
    g_present_calls = 0;
    g_wait_fences_calls = 0;
    g_record_upload_calls = 0;
    g_text_bind_calls = 0;
    g_commit_submit_calls = 0;
    g_text_ok = false;
    g_text_device_lost = true;
    CHECK(present_frame(&r2, NULL, 0u) == 0u);
    CHECK(r2.device_lost == true);
    CHECK(r2.text_disabled == false);
    CHECK(r2.dropped_frames == 0u);
    CHECK(g_text_prepare_calls == 1);
    CHECK(g_acquire_calls == 0);
    CHECK(g_present_calls == 0);
    CHECK(g_record_upload_calls == 0);
    CHECK(g_text_bind_calls == 0);
    CHECK(g_commit_submit_calls == 0);
    int wait_before = g_wait_fences_calls;
    int prep2_before = g_text_prepare_calls;
    CHECK(present_frame(&r2, NULL, 0u) == 0u);
    CHECK(g_wait_fences_calls == wait_before);
    CHECK(g_text_prepare_calls == prep2_before);
    CHECK(g_acquire_calls == 0);
    CHECK(r2.dropped_frames == 0u);

    // 14. device_lost latches even when the stub returns text_ok == true.
    struct BloodAndroidRenderer r3;
    init_renderer(&r3);
    g_text_prepare_calls = 0;
    g_acquire_calls = 0;
    g_present_calls = 0;
    g_record_upload_calls = 0;
    g_text_bind_calls = 0;
    g_commit_submit_calls = 0;
    g_text_ok = true;
    g_text_device_lost = true;
    g_text_total_quads = 1u;
    g_text_band0 = 1u;
    g_text_has_upload = true;
    g_text_upload_y0 = 0u;
    g_text_upload_y1 = 4u;
    CHECK(present_frame(&r3, NULL, 0u) == 0u);
    CHECK(r3.device_lost == true);
    CHECK(r3.text_disabled == false);
    CHECK(r3.dropped_frames == 0u);
    CHECK(g_text_prepare_calls == 1);
    CHECK(g_acquire_calls == 0);
    CHECK(g_present_calls == 0);
    CHECK(g_record_upload_calls == 0);
    CHECK(g_text_bind_calls == 0);
    CHECK(g_commit_submit_calls == 0);

    // 15. vk_ensure_pipeline skips text rebuild when text_disabled, rebuilds otherwise.
    struct BloodAndroidRenderer r_off;
    init_renderer(&r_off);
    r_off.text_disabled = true;
    r_off.render_pass = VK_NULL_HANDLE;
    r_off.pipeline = VK_NULL_HANDLE;
    r_off.view_format = VK_FORMAT_R8G8B8A8_UNORM;
    g_text_rebuild_calls = 0;
    g_create_render_pass_calls = 0;
    g_destroy_render_pass_calls = 0;
    g_create_shader_module_calls = 0;
    g_destroy_shader_module_calls = 0;
    g_create_graphics_pipelines_calls = 0;
    g_destroy_pipeline_calls = 0;
    g_render_pass_format = VK_FORMAT_UNDEFINED;
    CHECK(vk_ensure_pipeline(&r_off, VK_FORMAT_B8G8R8A8_SRGB) == true);
    CHECK(r_off.view_format == VK_FORMAT_B8G8R8A8_SRGB);
    CHECK(r_off.render_pass != VK_NULL_HANDLE && r_off.pipeline != VK_NULL_HANDLE);
    CHECK(g_render_pass_format == VK_FORMAT_B8G8R8A8_SRGB);
    CHECK(g_create_render_pass_calls == 1);
    CHECK(g_destroy_render_pass_calls == 0);
    CHECK(g_create_shader_module_calls == 2);
    CHECK(g_destroy_shader_module_calls == 2);
    CHECK(g_create_graphics_pipelines_calls == 1);
    CHECK(g_destroy_pipeline_calls == 0);
    CHECK(g_text_rebuild_calls == 0);

    struct BloodAndroidRenderer r_en;
    init_renderer(&r_en);
    CHECK(r_en.text_disabled == false && r_en.text_pass != NULL);
    g_text_rebuild_calls = 0;
    g_create_render_pass_calls = 0;
    g_destroy_render_pass_calls = 0;
    g_create_shader_module_calls = 0;
    g_destroy_shader_module_calls = 0;
    g_create_graphics_pipelines_calls = 0;
    g_destroy_pipeline_calls = 0;
    g_render_pass_format = VK_FORMAT_UNDEFINED;
    CHECK(vk_ensure_pipeline(&r_en, VK_FORMAT_B8G8R8A8_SRGB) == true);
    CHECK(r_en.view_format == VK_FORMAT_B8G8R8A8_SRGB);
    CHECK(r_en.render_pass != VK_NULL_HANDLE && r_en.pipeline != VK_NULL_HANDLE);
    CHECK(g_render_pass_format == VK_FORMAT_B8G8R8A8_SRGB);
    CHECK(g_create_render_pass_calls == 1);
    CHECK(g_destroy_render_pass_calls == 1);
    CHECK(g_create_shader_module_calls == 2);
    CHECK(g_destroy_shader_module_calls == 2);
    CHECK(g_create_graphics_pipelines_calls == 1);
    CHECK(g_destroy_pipeline_calls == 1);
    CHECK(g_text_rebuild_calls == 1);
    CHECK(vk_ensure_pipeline(&r_en, VK_FORMAT_B8G8R8A8_SRGB) == true);
    CHECK(g_create_render_pass_calls == 1);
    CHECK(g_destroy_render_pass_calls == 1);
    CHECK(g_text_rebuild_calls == 1);

    // 16. blood_vk_destroy with an idle device destroys text safely and the device.
    struct BloodAndroidRenderer *rd = calloc(1u, sizeof(*rd));
    CHECK(rd != NULL);
    rd->device = FAKE_HANDLE(VkDevice, 1u);
    rd->queue = FAKE_HANDLE(VkQueue, 2u);
    rd->text_pass = (BloodVkText *)(uintptr_t)8u;
    rd->text_disabled = true;
    rd->quad_scratch = calloc(1u, sizeof(QuadInst));
    CHECK(rd->quad_scratch != NULL);
    rd->vk.DestroyDevice = stub_DestroyDevice;
    rd->vk.DeviceWaitIdle = stub_DeviceWaitIdle;
    g_device_wait_idle_rc = VK_SUCCESS;
    g_text_destroy_calls = 0;
    g_text_destroy_last_safe = false;
    g_destroy_device_calls = 0;
    g_device_wait_idle_calls = 0;
    blood_vk_destroy(rd);
    CHECK(g_device_wait_idle_calls == 1);
    CHECK(g_text_destroy_calls == 1);
    CHECK(g_text_destroy_last_safe == true);
    CHECK(g_destroy_device_calls == 1);

    // 17. blood_vk_destroy with a failed idle wait skips GPU teardown.
    rd = calloc(1u, sizeof(*rd));
    CHECK(rd != NULL);
    rd->device = FAKE_HANDLE(VkDevice, 1u);
    rd->queue = FAKE_HANDLE(VkQueue, 2u);
    rd->text_pass = (BloodVkText *)(uintptr_t)8u;
    rd->text_disabled = true;
    rd->device_lost = false;
    rd->quad_scratch = calloc(1u, sizeof(QuadInst));
    CHECK(rd->quad_scratch != NULL);
    rd->vk.DestroyDevice = stub_DestroyDevice;
    rd->vk.DeviceWaitIdle = stub_DeviceWaitIdle;
    g_device_wait_idle_rc = VK_ERROR_OUT_OF_HOST_MEMORY;
    g_text_destroy_calls = 0;
    g_text_destroy_last_safe = true;
    g_destroy_device_calls = 0;
    g_device_wait_idle_calls = 0;
    blood_vk_destroy(rd);
    CHECK(g_device_wait_idle_calls == 1);
    CHECK(g_text_destroy_calls == 1);
    CHECK(g_text_destroy_last_safe == false);
    CHECK(g_destroy_device_calls == 0);

    printf("vulkan_android_test[renderer]: ok\n");
    return 0;
}

int main(void) {
    return run_renderer_tests();
}

#else
#error "define TEST_VK_TEXT or TEST_VK_RENDERER"
#endif
