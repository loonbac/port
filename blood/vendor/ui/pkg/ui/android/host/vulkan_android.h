// C23 Vulkan 1.1 renderer backend implementing `BloodAndroidRendererOps`.
//
// Register via `blood_android_set_renderer_ops(blood_android_vulkan_renderer_ops())`
// before the first Android window is created (for example in `JNI_OnLoad`). To enable
// JNI-backed text shaping, metrics, and the R8 atlas text pass, also call
// `blood_android_vulkan_set_jvm(vm)` before renderer creation; without a registered
// `JavaVM`, renderers run in geometry-only mode and text metrics return `0.0f` / `false`.
//
// `create` dynamically loads `libvulkan.so` at runtime via `dlopen` (no link-time
// `-lvulkan` dependency) and returns `NULL` cleanly if Vulkan 1.1, required extensions
// (`VK_KHR_surface`, `VK_KHR_android_surface`, `VK_KHR_swapchain`), a compatible
// queue family, or a linear-blending sRGB target (native `*_SRGB` swapchain format, or
// `*_UNORM` with an `*_SRGB` view via `VK_KHR_swapchain_mutable_format` and
// `VK_KHR_image_format_list`) are unavailable. `present` visits each (layer, draw_band)
// in ascending order, drawing quads, triangles, images, strokes, icons and text
// with rounded clipping and swapchain `preTransform` rotation.
#pragma once

#include <jni.h>

#include "android_renderer.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns the static Vulkan 1.1 renderer vtable (valid for the lifetime of the DSO).
BLOOD_ANDROID_EXPORT const BloodAndroidRendererOps *blood_android_vulkan_renderer_ops(void);

// Optional View creator. Falls back to linear blending without a blendable UNORM surface.
BloodAndroidRenderer *blood_android_vulkan_create_view(ANativeWindow *, uint32_t, uint32_t, float,
                                                       bool encoded, bool translucent);

// Returns and resets blocking Vulkan wait nanoseconds (fence waits, swapchain
// acquire, and present) accumulated on `r` since the previous call.
uint64_t blood_android_vulkan_take_wait_ns(BloodAndroidRenderer *r);

// Set the process-wide `JavaVM` used to initialize the JNI text backend for subsequent
// renderer creations (mutex-protected). Calling this explicitly (including with `NULL`)
// pins the choice and prevents `on_activity_create` from overwriting it automatically;
// when never called, `on_activity_create` captures `activity->vm` automatically during
// `ANativeActivity_onCreate`. Passing `NULL` disables text and icons on subsequent creations
// (geometry-only mode). A non-`NULL` `vm` must remain alive and attachable until all
// renderers created with it have been destroyed.
BLOOD_ANDROID_EXPORT void blood_android_vulkan_set_jvm(JavaVM *vm);

#ifdef __cplusplus
}
#endif
