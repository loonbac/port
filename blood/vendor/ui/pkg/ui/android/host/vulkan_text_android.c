// Internal Vulkan 1.1 R8 and optional RGBA8 text atlases and sampled text-pass module for `ui.android`.
//
// Every `vkCreate*`, `vkAllocate*`, and `vkMapMemory` call writes into a local
// temporary handle/pointer and publishes into `BloodVkText` state only after returning
// `VK_SUCCESS`, because Vulkan leaves output handles undefined on failure.
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include "vulkan_text_android.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

#include "shaders_text_spv.h"
#include "text_android.h"
#include "text_atlas_android.h"

#define BLOOD_VK_TEXT_INITIAL_QUADS   256u
#define BLOOD_VK_TEXT_INITIAL_STAGING 65536u


static_assert(sizeof(VkTextQuadGpu) == 96u, "VkTextQuadGpu stride must be 96 bytes");
static_assert(offsetof(VkTextQuadGpu, rect) == 0u, "VkTextQuadGpu.rect offset");
static_assert(offsetof(VkTextQuadGpu, uv) == 16u, "VkTextQuadGpu.uv offset");
static_assert(offsetof(VkTextQuadGpu, color) == 32u, "VkTextQuadGpu.color offset");
static_assert(offsetof(VkTextQuadGpu, clip) == 48u, "VkTextQuadGpu.clip offset");
static_assert(offsetof(VkTextQuadGpu, clip_radii) == 64u, "VkTextQuadGpu.clip_radii offset");
static_assert(offsetof(VkTextQuadGpu, fade) == 80u, "VkTextQuadGpu.fade offset");
static_assert(offsetof(VkTextQuadGpu, pad) == 92u, "VkTextQuadGpu.pad offset");
static_assert(BLOOD_ANDROID_ATLAS_MIN_DIM == 256u, "expected 256 px minimum atlas dim");
static_assert(BLOOD_VK_TEXT_BUCKETS == 512u, "expected 512 (layer, band) buckets");

typedef struct VtMappedBuf {
    VkBuffer buf;
    VkDeviceMemory mem;
    void *mapped;
    size_t cap;
} VtMappedBuf;

typedef struct VtFrame {
    VtMappedBuf vb;
} VtFrame;

typedef struct VtPlane {
    uint32_t height, pending_x0, pending_x1, pending_y0, pending_y1;
    uint64_t pending_gen;
    bool atlas_initialized;
    VkImage atlas_img;
    VkDeviceMemory atlas_mem;
    VkImageView atlas_view;
    VtMappedBuf staging[BLOOD_VK_TEXT_FRAMES];
} VtPlane;

struct BloodVkText {
    BloodVkTextVk vk;
    BloodAndroidText *text;
    float measure_scale;
    BloodAndroidTextAtlas *atlas;
    BloodAndroidTextQuad *scratch;
    uint32_t scratch_cap, dim;
    bool run_cap_logged;
    VtPlane mask, color;
    VkDescriptorSet mixed_set;
    bool color_ready;
    VkSampler atlas_sampler;
    VkDescriptorSetLayout desc_layout;
    VkDescriptorPool desc_pool;
    VkDescriptorSet desc_set;
    VkPipelineLayout pipeline_layout;
    VkPipeline pipeline;
    VtFrame frames[BLOOD_VK_TEXT_FRAMES];
};

static bool vt_src_rasterize(
    void *ctx, const uint8_t *text, uint64_t text_len, float size_pt, uint32_t face,
    float scale, uint32_t ink, BloodAndroidTextBitmap *out) {
    return blood_android_text_rasterize(
        ((BloodVkText *)ctx)->text, text, text_len, size_pt, face, NULL, 0u, scale, ink, out);
}

static bool vt_src_rasterize_locale(
    void *ctx, const uint8_t *text, uint64_t text_len, float size_pt, uint32_t face,
    const uint8_t *locale, uint64_t locale_len, float scale, uint32_t ink,
    BloodAndroidTextBitmap *out) {
    return blood_android_text_rasterize_locale(
        ((BloodVkText *)ctx)->text, text, text_len, size_pt, face, NULL, 0u,
        locale, locale_len, scale, ink, out);
}

static bool vt_src_font_metrics(void *ctx, float size_pt, uint32_t face, float out[4]) {
    return blood_vk_text_font_metrics(ctx, size_pt, face, out);
}

static bool vt_dispatch_complete(const BloodVkTextVk *vk) {
    if (vk == NULL || vk->device == VK_NULL_HANDLE) return false;
#define BLOOD_VK_TEXT_CHECK(s) if (vk->s == NULL) return false;
    BLOOD_VK_TEXT_FNS(BLOOD_VK_TEXT_CHECK)
#undef BLOOD_VK_TEXT_CHECK
    return true;
}

static uint32_t vt_find_memory_type(
    const VkPhysicalDeviceMemoryProperties *mp, uint32_t type_bits, VkMemoryPropertyFlags want) {
    uint32_t count = mp->memoryTypeCount < VK_MAX_MEMORY_TYPES
        ? mp->memoryTypeCount : VK_MAX_MEMORY_TYPES;
    for (uint32_t i = 0u; i < count; i++) {
        if ((type_bits & (1u << i)) != 0u &&
            (mp->memoryTypes[i].propertyFlags & want) == want) {
            return i;
        }
    }
    return UINT32_MAX;
}

static void vt_destroy_buf(const BloodVkTextVk *vk, VtMappedBuf *b) {
    if (b->mem != VK_NULL_HANDLE) {
        if (b->mapped != NULL) { vk->UnmapMemory(vk->device, b->mem); b->mapped = NULL; }
        vk->FreeMemory(vk->device, b->mem, NULL);
        b->mem = VK_NULL_HANDLE;
    }
    if (b->buf != VK_NULL_HANDLE) { vk->DestroyBuffer(vk->device, b->buf, NULL); b->buf = VK_NULL_HANDLE; }
    b->cap = 0u;
}

static void vt_note_device_lost(VkResult rc, bool *out_device_lost) {
    if (rc == VK_ERROR_DEVICE_LOST && out_device_lost != NULL) *out_device_lost = true;
}

static bool vt_ensure_buf(
    const BloodVkTextVk *vk, VtMappedBuf *b, size_t needed, size_t init_cap,
    size_t max_bytes, VkBufferUsageFlags usage, bool *out_device_lost) {
    if (out_device_lost != NULL) *out_device_lost = false;
    if (needed == 0u || needed <= b->cap) return true;
    if (needed > max_bytes || max_bytes == 0u) return false;

    size_t cap = b->cap == 0u ? (init_cap > max_bytes ? max_bytes : init_cap) : b->cap;
    if (cap == 0u) cap = 1u;
    while (cap < needed) cap = cap > max_bytes / 2u ? max_bytes : cap * 2u;

    const VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (VkDeviceSize)cap,
        .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VkBuffer buf_tmp = VK_NULL_HANDLE;
    VkResult rc = vk->CreateBuffer(vk->device, &bci, NULL, &buf_tmp);
    if (rc != VK_SUCCESS) {
        vt_note_device_lost(rc, out_device_lost);
        return false;
    }
    VkBuffer buf = buf_tmp;

    VkMemoryRequirements req;
    vk->GetBufferMemoryRequirements(vk->device, buf, &req);
    const VkMemoryPropertyFlags want =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t mt = vt_find_memory_type(&vk->mem_props, req.memoryTypeBits, want);
    if (req.size == 0u || mt == UINT32_MAX) {
        vk->DestroyBuffer(vk->device, buf, NULL);
        return false;
    }

    const VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size, .memoryTypeIndex = mt,
    };
    VkDeviceMemory mem_tmp = VK_NULL_HANDLE;
    rc = vk->AllocateMemory(vk->device, &mai, NULL, &mem_tmp);
    if (rc != VK_SUCCESS) {
        vt_note_device_lost(rc, out_device_lost);
        vk->DestroyBuffer(vk->device, buf, NULL);
        return false;
    }
    VkDeviceMemory mem = mem_tmp;

    rc = vk->BindBufferMemory(vk->device, buf, mem, 0u);
    if (rc != VK_SUCCESS) {
        vt_note_device_lost(rc, out_device_lost);
        vk->FreeMemory(vk->device, mem, NULL);
        vk->DestroyBuffer(vk->device, buf, NULL);
        return false;
    }

    void *mapped_tmp = NULL;
    VkResult map_rc = vk->MapMemory(vk->device, mem, 0u, bci.size, 0u, &mapped_tmp);
    if (map_rc != VK_SUCCESS || mapped_tmp == NULL) {
        vt_note_device_lost(map_rc, out_device_lost);
        if (map_rc == VK_SUCCESS) vk->UnmapMemory(vk->device, mem);
        vk->FreeMemory(vk->device, mem, NULL);
        vk->DestroyBuffer(vk->device, buf, NULL);
        return false;
    }

    vt_destroy_buf(vk, b);
    b->buf = buf; b->mem = mem; b->mapped = mapped_tmp; b->cap = cap;
    return true;
}

static bool vt_ensure_scratch(BloodVkText *vt, uint32_t needed) {
    if (needed == 0u || needed <= vt->scratch_cap) return true;
    if (needed > BLOOD_ANDROID_ATLAS_MAX_RUNS) return false;

    uint32_t cap = vt->scratch_cap == 0u ? BLOOD_VK_TEXT_INITIAL_QUADS : vt->scratch_cap;
    while (cap < needed) {
        cap = cap > BLOOD_ANDROID_ATLAS_MAX_RUNS / 2u ? BLOOD_ANDROID_ATLAS_MAX_RUNS : cap * 2u;
    }
    if ((size_t)cap > SIZE_MAX / sizeof(BloodAndroidTextQuad)) return false;

    BloodAndroidTextQuad *buf = malloc((size_t)cap * sizeof(BloodAndroidTextQuad));
    if (buf == NULL) return false;
    free(vt->scratch);
    vt->scratch = buf;
    vt->scratch_cap = cap;
    return true;
}

static bool vt_ok(VkResult rc, bool *out_device_lost) {
    if (rc == VK_SUCCESS) return true;
    vt_note_device_lost(rc, out_device_lost);
    return false;
}

static bool vt_create_atlas_gpu(BloodVkText *vt, VtPlane *p, VkFormat format, bool *out_device_lost) {
    const BloodVkTextVk *vk = &vt->vk;

    const VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = format, .extent = { vt->dim, p->height, 1u },
        .mipLevels = 1u, .arrayLayers = 1u, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VkImage img_tmp = VK_NULL_HANDLE;
    if (!vt_ok(vk->CreateImage(vk->device, &ici, NULL, &img_tmp), out_device_lost)) return false;
    p->atlas_img = img_tmp;

    VkMemoryRequirements req;
    vk->GetImageMemoryRequirements(vk->device, p->atlas_img, &req);
    uint32_t mt = vt_find_memory_type(
        &vk->mem_props, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == UINT32_MAX) mt = vt_find_memory_type(&vk->mem_props, req.memoryTypeBits, 0u);
    if (req.size == 0u || mt == UINT32_MAX) return false;

    const VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size, .memoryTypeIndex = mt,
    };
    VkDeviceMemory mem_tmp = VK_NULL_HANDLE;
    if (!vt_ok(vk->AllocateMemory(vk->device, &mai, NULL, &mem_tmp), out_device_lost)) return false;
    p->atlas_mem = mem_tmp;

    if (!vt_ok(vk->BindImageMemory(vk->device, p->atlas_img, p->atlas_mem, 0u), out_device_lost)) {
        return false;
    }

    const VkImageViewCreateInfo ivci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = p->atlas_img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u },
    };
    VkImageView view_tmp = VK_NULL_HANDLE;
    if (!vt_ok(vk->CreateImageView(vk->device, &ivci, NULL, &view_tmp), out_device_lost)) return false;
    p->atlas_view = view_tmp;

    return true;
}

static void vt_destroy_plane(const BloodVkTextVk *vk, VtPlane *p) {
    if (p->atlas_view) vk->DestroyImageView(vk->device, p->atlas_view, NULL);
    if (p->atlas_img) vk->DestroyImage(vk->device, p->atlas_img, NULL);
    if (p->atlas_mem) vk->FreeMemory(vk->device, p->atlas_mem, NULL);
    for (uint32_t i = 0; i < BLOOD_VK_TEXT_FRAMES; ++i) vt_destroy_buf(vk, &p->staging[i]);
    *p = (VtPlane){0};
}

static bool vt_create_sampler(BloodVkText *vt, bool *out_device_lost) {
    const BloodVkTextVk *vk = &vt->vk;
    const VkSamplerCreateInfo sci = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .anisotropyEnable = VK_FALSE, .maxAnisotropy = 1.0f,
        .compareEnable = VK_FALSE, .minLod = 0.0f, .maxLod = 0.0f,
        .borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
        .unnormalizedCoordinates = VK_FALSE,
    };
    VkSampler samp_tmp = VK_NULL_HANDLE;
    if (!vt_ok(vk->CreateSampler(vk->device, &sci, NULL, &samp_tmp), out_device_lost)) return false;
    vt->atlas_sampler = samp_tmp;
    return true;
}

// Populate both consecutive sampler bindings, initially aliasing R8. Never
// rewrite a set that an earlier frame may still be using.
static bool vt_allocate_set(BloodVkText *vt, VkImageView second, VkDescriptorSet *set,
                            bool *out_device_lost) {
    const BloodVkTextVk *vk = &vt->vk;
    const VkDescriptorSetAllocateInfo ds_ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = vt->desc_pool, .descriptorSetCount = 1u, .pSetLayouts = &vt->desc_layout };
    VkDescriptorSet ds_tmp = VK_NULL_HANDLE;
    if (!vt_ok(vk->AllocateDescriptorSets(vk->device, &ds_ai, &ds_tmp), out_device_lost)) return false;
    *set = ds_tmp;

    const VkDescriptorImageInfo img_info[2] = {
        { vt->atlas_sampler, vt->mask.atlas_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { vt->atlas_sampler, second, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
    };
    const VkWriteDescriptorSet write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds_tmp,
        .dstBinding = 0u, .dstArrayElement = 0u, .descriptorCount = 2u,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = img_info,
    };
    vk->UpdateDescriptorSets(vk->device, 1u, &write, 0u, NULL);

    return true;
}

static bool vt_create_descriptors_and_layout(BloodVkText *vt, bool *out_device_lost) {
    const BloodVkTextVk *vk = &vt->vk;

    const VkDescriptorSetLayoutBinding bindings[] = {
        { 0u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
    };
    const VkDescriptorSetLayoutCreateInfo dsl_ci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2u, .pBindings = bindings };
    VkDescriptorSetLayout dsl_tmp = VK_NULL_HANDLE;
    if (!vt_ok(vk->CreateDescriptorSetLayout(vk->device, &dsl_ci, NULL, &dsl_tmp), out_device_lost)) return false;
    vt->desc_layout = dsl_tmp;
    const VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4u };
    const VkDescriptorPoolCreateInfo dp_ci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 2u, .poolSizeCount = 1u, .pPoolSizes = &pool_size };
    VkDescriptorPool dp_tmp = VK_NULL_HANDLE;
    if (!vt_ok(vk->CreateDescriptorPool(vk->device, &dp_ci, NULL, &dp_tmp), out_device_lost)) return false;
    vt->desc_pool = dp_tmp;
    if (!vt_allocate_set(vt, vt->mask.atlas_view, &vt->desc_set, out_device_lost)) return false;

    const VkPushConstantRange pcr = {
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0u, sizeof(BloodVkTextPush),
    };
    const VkPipelineLayoutCreateInfo pl_ci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1u, .pSetLayouts = &vt->desc_layout,
        .pushConstantRangeCount = 1u, .pPushConstantRanges = &pcr,
    };
    VkPipelineLayout pl_tmp = VK_NULL_HANDLE;
    if (!vt_ok(vk->CreatePipelineLayout(vk->device, &pl_ci, NULL, &pl_tmp), out_device_lost)) return false;
    vt->pipeline_layout = pl_tmp;
    return true;
}

BLOOD_VK_INTERNAL bool blood_vk_text_rebuild_pipeline(
    BloodVkText *vt, VkRenderPass render_pass, bool encoded, bool *out_device_lost) {
    if (out_device_lost != NULL) *out_device_lost = false;
    if (vt == NULL || vt->vk.device == VK_NULL_HANDLE) return false;
    const BloodVkTextVk *vk = &vt->vk;

    blood_android_text_atlas_set_encoded(vt->atlas, encoded);
    if (vt->pipeline != VK_NULL_HANDLE) {
        vk->DestroyPipeline(vk->device, vt->pipeline, NULL);
        vt->pipeline = VK_NULL_HANDLE;
    }
    if (render_pass == VK_NULL_HANDLE || vt->pipeline_layout == VK_NULL_HANDLE) return false;

    const VkShaderModuleCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(k_blood_android_text_vert_spv), .pCode = k_blood_android_text_vert_spv };
    const VkShaderModuleCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(k_blood_android_text_frag_spv), .pCode = k_blood_android_text_frag_spv };
    VkShaderModule mod_tmp = VK_NULL_HANDLE;
    VkResult rc = vk->CreateShaderModule(vk->device, &vci, NULL, &mod_tmp);
    if (rc != VK_SUCCESS) {
        vt_note_device_lost(rc, out_device_lost);
        return false;
    }
    VkShaderModule vert = mod_tmp;

    mod_tmp = VK_NULL_HANDLE;
    rc = vk->CreateShaderModule(vk->device, &fci, NULL, &mod_tmp);
    if (rc != VK_SUCCESS) {
        vt_note_device_lost(rc, out_device_lost);
        vk->DestroyShaderModule(vk->device, vert, NULL);
        return false;
    }
    VkShaderModule frag = mod_tmp;

    const VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vert, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = frag, .pName = "main" },
    };
    const VkVertexInputBindingDescription binding = { 0u, sizeof(VkTextQuadGpu), VK_VERTEX_INPUT_RATE_INSTANCE };
    const VkVertexInputAttributeDescription attrs[6] = {
        { 0u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VkTextQuadGpu, rect) },
        { 1u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VkTextQuadGpu, uv) },
        { 2u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VkTextQuadGpu, color) },
        { 3u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VkTextQuadGpu, clip) },
        { 4u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(VkTextQuadGpu, clip_radii) },
        { 5u, 0u, VK_FORMAT_R32G32B32_SFLOAT,    (uint32_t)offsetof(VkTextQuadGpu, fade) },
    };
    const VkDynamicState dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    const VkPipelineVertexInputStateCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1u, .pVertexBindingDescriptions = &binding,
        .vertexAttributeDescriptionCount = 6u, .pVertexAttributeDescriptions = attrs,
    };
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
    const VkGraphicsPipelineCreateInfo pci = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2u, .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rast, .pMultisampleState = &ms,
        .pColorBlendState = &blend, .pDynamicState = &dyn,
        .layout = vt->pipeline_layout, .renderPass = render_pass,
    };

    VkPipeline pipe_tmp = VK_NULL_HANDLE;
    rc = vk->CreateGraphicsPipelines(vk->device, VK_NULL_HANDLE, 1u, &pci, NULL, &pipe_tmp);
    vk->DestroyShaderModule(vk->device, frag, NULL);
    vk->DestroyShaderModule(vk->device, vert, NULL);
    if (rc != VK_SUCCESS) {
        vt_note_device_lost(rc, out_device_lost);
        return false;
    }
    vt->pipeline = pipe_tmp;
    return true;
}

BLOOD_VK_INTERNAL BloodVkText *blood_vk_text_create(
    JavaVM *vm, float scale, uint32_t max_image_dim_2d,
    const BloodVkTextVk *vk, VkRenderPass render_pass, bool *out_device_lost) {
    if (out_device_lost != NULL) *out_device_lost = false;
    if (vm == NULL || !vt_dispatch_complete(vk) || !isfinite(scale) || scale <= 0.0f ||
        max_image_dim_2d < BLOOD_ANDROID_ATLAS_MIN_DIM) {
        return NULL;
    }

    uint32_t dim = BLOOD_ANDROID_ATLAS_DEFAULT_DIM;
    while (dim > max_image_dim_2d) dim >>= 1u;

    BloodVkText *vt = calloc(1u, sizeof(*vt));
    if (vt == NULL) return NULL;
    vt->vk = *vk;
    vt->dim = dim;
    vt->mask.height = dim;
    vt->mask.pending_x0 = dim;
    vt->mask.pending_x1 = 0u;
    vt->mask.pending_y0 = dim;
    vt->mask.pending_y1 = 0u;

    vt->measure_scale = vk->encoded ? scale : 1.0f;
    vt->text = blood_android_text_create_for_target(vm, vk->encoded);
    if (vt->text == NULL) goto fail;

    const BloodAndroidTextSource src = {
        .encoded = vk->encoded, .ctx = vt, .rasterize = vt_src_rasterize,
        .font_metrics = vt_src_font_metrics, .free_bitmap = blood_android_text_free_bitmap,
        .rasterize_locale = vt_src_rasterize_locale,
    };
    vt->atlas = blood_android_text_atlas_create(dim, scale, &src);
    if (vt->atlas == NULL) goto fail;

    if (!vt_create_atlas_gpu(vt, &vt->mask, VK_FORMAT_R8_UNORM, out_device_lost) ||
        !vt_create_sampler(vt, out_device_lost) ||
        !vt_create_descriptors_and_layout(vt, out_device_lost)) {
        goto fail;
    }
    if (render_pass != VK_NULL_HANDLE &&
        !blood_vk_text_rebuild_pipeline(vt, render_pass, vk->encoded, out_device_lost)) {
        goto fail;
    }
    return vt;

fail:
    blood_vk_text_destroy(vt, true);
    return NULL;
}

BLOOD_VK_INTERNAL void blood_vk_text_destroy(BloodVkText *vt, bool safe_to_destroy_gpu) {
    if (vt == NULL) return;

    // Destroy atlas before text backend so `src.ctx` remains valid until atlas teardown completes.
    blood_android_text_atlas_destroy(vt->atlas);
    vt->atlas = NULL;
    blood_android_text_destroy(vt->text);
    vt->text = NULL;
    free(vt->scratch);
    vt->scratch = NULL;
    vt->scratch_cap = 0u;

    if (safe_to_destroy_gpu && vt->vk.device != VK_NULL_HANDLE) {
        const BloodVkTextVk *vk = &vt->vk;
        if (vt->pipeline != VK_NULL_HANDLE) vk->DestroyPipeline(vk->device, vt->pipeline, NULL);
        if (vt->pipeline_layout != VK_NULL_HANDLE) vk->DestroyPipelineLayout(vk->device, vt->pipeline_layout, NULL);
        if (vt->desc_pool != VK_NULL_HANDLE) vk->DestroyDescriptorPool(vk->device, vt->desc_pool, NULL);
        if (vt->desc_layout != VK_NULL_HANDLE) vk->DestroyDescriptorSetLayout(vk->device, vt->desc_layout, NULL);
        if (vt->atlas_sampler != VK_NULL_HANDLE) vk->DestroySampler(vk->device, vt->atlas_sampler, NULL);
        vt_destroy_plane(vk, &vt->mask);
        vt_destroy_plane(vk, &vt->color);
        for (uint32_t i = 0u; i < BLOOD_VK_TEXT_FRAMES; i++) {
            vt_destroy_buf(vk, &vt->frames[i].vb);
        }
    }
    free(vt);
}

BLOOD_VK_INTERNAL void blood_vk_text_set_fonts(BloodVkText *vt, struct BloodAndroidFonts *fonts) {
    if (vt) blood_android_text_set_fonts(vt->text, fonts);
}

BLOOD_VK_INTERNAL void blood_vk_text_set_scale(BloodVkText *vt, float scale) {
    if (vt && vt->atlas && blood_android_text_atlas_set_scale(vt->atlas, scale) && vt->vk.encoded)
        vt->measure_scale = scale;
}

static bool vt_plane_dirty(const VtPlane *p) {
    return p->pending_y1 > p->pending_y0 && p->pending_x1 > p->pending_x0;
}

static void vt_plane_reset_pending(VtPlane *p, uint32_t dim) {
    p->pending_x0 = dim;
    p->pending_x1 = 0u;
    p->pending_y0 = p->height;
    p->pending_y1 = 0u;
}

static bool vt_stage(BloodVkText *vt, VtPlane *p, BloodAndroidTextAtlas *atlas,
                     uint32_t stride, uint32_t frame_idx, bool *lost) {
    uint64_t gen = blood_android_text_atlas_generation(atlas);
    if (p->pending_gen != gen) {
        vt_plane_reset_pending(p, vt->dim);
        p->pending_gen = gen;
    }
    uint32_t dx0 = 0u, dy0 = 0u, dx1 = 0u, dy1 = 0u;
    if (blood_android_text_atlas_take_dirty_rect(atlas, &dx0, &dy0, &dx1, &dy1)) {
        if (dx0 < p->pending_x0) p->pending_x0 = dx0;
        if (dx1 > p->pending_x1) p->pending_x1 = dx1;
        if (dy0 < p->pending_y0) p->pending_y0 = dy0;
        if (dy1 > p->pending_y1) p->pending_y1 = dy1;
    }
    if (p->pending_x1 > vt->dim) p->pending_x1 = vt->dim;
    if (p->pending_y1 > p->height) p->pending_y1 = p->height;

    bool need_upload = vt_plane_dirty(p);
    if (need_upload && stride == 1u) {
        // Keep tightly packed R8 staging rows 4-byte aligned (vt->dim is a power of two >= 256).
        p->pending_x0 &= ~3u;
        uint32_t aligned_x1 = (p->pending_x1 + 3u) & ~3u;
        p->pending_x1 = aligned_x1 > vt->dim ? vt->dim : aligned_x1;
    }
    if (!p->atlas_initialized && !need_upload) return false;

    if (need_upload) {
        const uint8_t *pixels = blood_android_text_atlas_pixels(atlas, NULL);
        if (pixels == NULL) return false;
        uint32_t copy_w = p->pending_x1 - p->pending_x0;
        uint32_t copy_h = p->pending_y1 - p->pending_y0;
        size_t src_row_bytes = (size_t)vt->dim * stride;
        size_t dst_row_bytes = (size_t)copy_w * stride;
        size_t upload_bytes = (size_t)copy_h * dst_row_bytes;
        if (!vt_ensure_buf(
                &vt->vk, &p->staging[frame_idx], upload_bytes, BLOOD_VK_TEXT_INITIAL_STAGING,
                src_row_bytes * p->height, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, lost)) {
            return false;
        }
        uint8_t *dst = (uint8_t *)p->staging[frame_idx].mapped;
        const uint8_t *src = pixels + (size_t)p->pending_y0 * src_row_bytes
            + (size_t)p->pending_x0 * stride;
        if (copy_w == vt->dim) {
            memcpy(dst, src, upload_bytes);
        } else {
            for (uint32_t row = 0u; row < copy_h; ++row) {
                memcpy(dst + (size_t)row * dst_row_bytes,
                       src + (size_t)row * src_row_bytes, dst_row_bytes);
            }
        }
    }
    return true;
}

BLOOD_VK_INTERNAL bool blood_vk_text_prepare(
    BloodVkText *vt, uint32_t frame_idx, const TextRun *runs, uint32_t nr,
    const uint8_t *bytes, uint64_t nb, const ClipRect *clips, uint32_t nc,
    BloodVkTextFramePrep *out) {
    if (out == NULL) return false;
    memset(out, 0, sizeof(*out));
    if (vt == NULL || vt->atlas == NULL || vt->pipeline == VK_NULL_HANDLE) return true;
    if (frame_idx >= BLOOD_VK_TEXT_FRAMES) return false;
    if (nr == 0u || runs == NULL || (nb > 0u && bytes == NULL) ||
        (nc > 0u && clips == NULL)) {
        return true;
    }
    uint32_t run_n = nr;
    if (run_n > BLOOD_ANDROID_ATLAS_MAX_RUNS) {
        run_n = BLOOD_ANDROID_ATLAS_MAX_RUNS;
        if (!vt->run_cap_logged) {
            vt->run_cap_logged = true;
#if defined(__ANDROID__)
            __android_log_print(ANDROID_LOG_WARN, BLOOD_VK_LOG_TAG,
                "clamping text run batch from %u to %u", nr, BLOOD_ANDROID_ATLAS_MAX_RUNS);
#endif
        }
    }
    if (!vt_ensure_scratch(vt, run_n)) return false;

    uint32_t base_n = 0u, ov_n = 0u;
    if (!blood_android_text_atlas_shape(
            vt->atlas, runs, run_n, bytes, nb, clips, nc, vt->scratch, run_n, &base_n, &ov_n)) {
        return false;
    }
    if (base_n > run_n || ov_n > run_n - base_n) return false;
    uint32_t total = base_n + ov_n;
    if (total == 0u) return true;

    if (!vt_stage(vt, &vt->mask, vt->atlas, 1u, frame_idx, &out->device_lost)) return false;
    uint32_t height;
    BloodAndroidTextAtlas *color = blood_android_text_atlas_color(vt->atlas, &height);
    // A failed optional upload must not disable ordinary text. Keep the dirty
    // rows pending and bind the mask-only set until a retry succeeds.
    vt->color_ready = false;
    if (color) {
        if (!vt->mixed_set) {
            vt->color.height = height;
            vt_plane_reset_pending(&vt->color, vt->dim);
            if (!vt_create_atlas_gpu(vt, &vt->color, VK_FORMAT_R8G8B8A8_UNORM, &out->device_lost)
                || !vt_allocate_set(vt, vt->color.atlas_view, &vt->mixed_set, &out->device_lost)) {
                vt_destroy_plane(&vt->vk, &vt->color);
            }
        }
        if (out->device_lost) return false;
        vt->color_ready = vt->mixed_set && vt_stage(vt, &vt->color, color, 4u, frame_idx, &out->device_lost);
        if (out->device_lost) return false;
    }
    VtFrame *f = &vt->frames[frame_idx];
    size_t vb_needed = (size_t)total * sizeof(VkTextQuadGpu);
    if (!vt_ensure_buf(
            &vt->vk, &f->vb, vb_needed,
            (size_t)BLOOD_VK_TEXT_INITIAL_QUADS * sizeof(VkTextQuadGpu),
            (size_t)BLOOD_ANDROID_ATLAS_MAX_RUNS * sizeof(VkTextQuadGpu),
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &out->device_lost)) {
        return false;
    }

    bool mask_dirty = vt_plane_dirty(&vt->mask);
    out->has_upload = mask_dirty || (vt->color_ready && vt_plane_dirty(&vt->color));
    if (mask_dirty) {
        out->upload_y0 = vt->mask.pending_y0;
        out->upload_y1 = vt->mask.pending_y1;
    }

    VkTextQuadGpu *dst = (VkTextQuadGpu *)f->vb.mapped;
    for (uint32_t i = 0u; i < total; i++) {
        const BloodAndroidTextQuad *src_q = &vt->scratch[i];
        VkTextQuadGpu *g = &dst[i];
        memcpy(g->rect, src_q->rect, sizeof(g->rect));
        memcpy(g->uv, src_q->uv, sizeof(g->uv));
        memcpy(g->color, src_q->color, sizeof(g->color));
        // The flat alpha sign selects the plane without splitting a draw band.
        if (src_q->colored) g->color[3] = vt->color_ready ? -g->color[3] : 0.0f;
        memcpy(g->clip, src_q->clip, sizeof(g->clip));
        memcpy(g->clip_radii, src_q->clip_radii, sizeof(g->clip_radii));
        g->fade[0] = src_q->fade_y;
        g->fade[1] = src_q->fade_clip_y[0];
        g->fade[2] = src_q->fade_clip_y[1];
        g->pad = 0.0f;
        uint32_t bucket = ((src_q->overlay != 0u ? 1u : 0u) << 8u) | (uint32_t)src_q->band;
        out->band_counts[bucket]++;
    }
    out->vertices = dst;
    out->mask_generation = blood_android_text_atlas_generation(vt->atlas);
    if (vt->color_ready) out->color_generation = blood_android_text_atlas_generation(color);
    out->total_quads = total;
    return true;
}

static void vt_upload(const VtPlane *p,
    const BloodVkText *vt, VkCommandBuffer cmd, uint32_t frame_idx,
    uint32_t row_y0, uint32_t row_y1) {
    if (vt == NULL || cmd == VK_NULL_HANDLE || frame_idx >= BLOOD_VK_TEXT_FRAMES ||
        row_y1 <= row_y0 || row_y1 > p->height ||
        p->pending_x1 <= p->pending_x0 || p->pending_x1 > vt->dim) {
        return;
    }
    VkBuffer staging = p->staging[frame_idx].buf;
    if (staging == VK_NULL_HANDLE || p->atlas_img == VK_NULL_HANDLE) return;

    const BloodVkTextVk *vk = &vt->vk;
    VkImageMemoryBarrier bar = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = p->atlas_initialized ? VK_ACCESS_SHADER_READ_BIT : 0u,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = p->atlas_initialized ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = p->atlas_img, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u },
    };
    VkPipelineStageFlags src_stage = p->atlas_initialized
        ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    vk->CmdPipelineBarrier(cmd, src_stage, VK_PIPELINE_STAGE_TRANSFER_BIT, 0u, 0u, NULL, 0u, NULL, 1u, &bar);
    const VkBufferImageCopy region = {
        .bufferOffset = 0u,
        .bufferRowLength = 0u,
        .bufferImageHeight = 0u,
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u },
        .imageOffset = { (int32_t)p->pending_x0, (int32_t)row_y0, 0 },
        .imageExtent = { p->pending_x1 - p->pending_x0, row_y1 - row_y0, 1u },
    };
    vk->CmdCopyBufferToImage(cmd, staging, p->atlas_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &region);
    bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    bar.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vk->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0u, 0u, NULL, 0u, NULL, 1u, &bar);
}

BLOOD_VK_INTERNAL void blood_vk_text_record_upload(
    const BloodVkText *vt, VkCommandBuffer cmd, uint32_t frame_idx,
    uint32_t row_y0, uint32_t row_y1) {
    if (!vt) return;
    vt_upload(&vt->mask, vt, cmd, frame_idx, row_y0, row_y1);
    if (vt->color_ready) vt_upload(&vt->color, vt, cmd, frame_idx, vt->color.pending_y0, vt->color.pending_y1);
}

BLOOD_VK_INTERNAL void blood_vk_text_bind(
    const BloodVkText *vt, VkCommandBuffer cmd, uint32_t frame_idx, const BloodVkTextPush *pc) {
    if (vt == NULL || cmd == VK_NULL_HANDLE || pc == NULL ||
        frame_idx >= BLOOD_VK_TEXT_FRAMES || vt->pipeline == VK_NULL_HANDLE ||
        vt->frames[frame_idx].vb.buf == VK_NULL_HANDLE) {
        return;
    }
    const BloodVkTextVk *vk = &vt->vk;
    const VkDeviceSize off = 0u;
    vk->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vt->pipeline);
    vk->CmdPushConstants(
        cmd, vt->pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        0u, sizeof(*pc), pc);
    vk->CmdBindDescriptorSets(
        cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vt->pipeline_layout, 0u, 1u, vt->color_ready ? &vt->mixed_set : &vt->desc_set, 0u, NULL);
    vk->CmdBindVertexBuffers(cmd, 0u, 1u, &vt->frames[frame_idx].vb.buf, &off);
}

BLOOD_VK_INTERNAL void blood_vk_text_commit_submit(BloodVkText *vt, bool had_upload) {
    if (vt != NULL && had_upload) {
        if (vt->color_ready && vt_plane_dirty(&vt->color)) {
            vt->color.atlas_initialized = true;
            vt_plane_reset_pending(&vt->color, vt->dim);
        }
        vt->mask.atlas_initialized = true;
        vt_plane_reset_pending(&vt->mask, vt->dim);
    }
}

// Matches size_pt_to_milli in pkg/ui/gpu/abi.blood so layout measures the same
// 1/64 pt size that TextRun encodes and expand_frame_runs_with checks.
static float vt_quantize_pt(float pt) {
    if (!isfinite(pt) || !(pt > 0.0f)) return pt;
    if (pt >= 1023.984375f) return 65535.0f / 64.0f;
    float q = floorf(pt * 64.0f + 0.5f);
    if (q < 1.0f) q = 1.0f;
    else if (q >= 65535.0f) q = 65535.0f;
    return q / 64.0f;
}

BLOOD_VK_INTERNAL float blood_vk_text_measure(
    BloodVkText *vt, const uint8_t *p, uint64_t n, float pt,
    uint32_t weight, const uint8_t *family, uint64_t len) {
    if (vt == NULL || vt->text == NULL) return 0.0f;
    float qpt = vt_quantize_pt(pt);
    return blood_android_text_measure(vt->text, p, n, qpt * vt->measure_scale, weight, family, len)
        / vt->measure_scale;
}

BLOOD_VK_INTERNAL bool blood_vk_text_font_metrics(
    BloodVkText *vt, float size_pt, uint32_t face, float out[4]) {
    if (vt == NULL || vt->text == NULL) return false;
    float qpt = vt_quantize_pt(size_pt);
    if (!blood_android_text_font_metrics(vt->text, qpt * vt->measure_scale, face, out)) return false;
    for (int i = 0; i < 4; i++) out[i] /= vt->measure_scale;
    return true;
}
