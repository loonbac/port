// C23 Vulkan 1.1 quad and text renderer backend implementing `BloodAndroidRendererOps`.
//
// Register via `blood_android_set_renderer_ops(blood_android_vulkan_renderer_ops())`
// before the first Android window is created (for example in `JNI_OnLoad`). To enable
// JNI-backed text shaping, metrics, and the R8 atlas text pass, also call
// `blood_android_vulkan_set_jvm(vm)` before renderer creation; without a registered
// `JavaVM`, renderers run in quad-only mode and text metrics return `0.0f` / `false`.
//
// `create` dynamically loads `libvulkan.so` at runtime via `dlopen` (no link-time
// `-lvulkan` dependency) and returns `NULL` cleanly if Vulkan 1.1, required extensions
// (`VK_KHR_surface`, `VK_KHR_android_surface`, `VK_KHR_swapchain`), a compatible
// queue family, or a linear-blending sRGB target (native `*_SRGB` swapchain format, or
// `*_UNORM` with an `*_SRGB` view via `VK_KHR_swapchain_mutable_format` and
// `VK_KHR_image_format_list`) are unavailable. `present` renders `QuadInst` and shaped
// `TextRun` instances interleaved in ascending `(layer, draw_band)` order (quads before
// text within each band) with SDF rounded/squircle anti-aliasing, inner borders,
// Gaussian drop shadows, gradients, radial glows, resolved per-quad rounded clipping,
// soft vertical text feathering, and swapchain `preTransform` rotation.
#pragma once

#include <jni.h>

#include "android_renderer.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns the static Vulkan 1.1 renderer vtable (valid for the lifetime of the DSO).
BLOOD_ANDROID_EXPORT const BloodAndroidRendererOps *blood_android_vulkan_renderer_ops(void);

// Set the process-wide `JavaVM` used to initialize the JNI text backend for subsequent
// renderer creations (mutex-protected). Calling this explicitly (including with `NULL`)
// pins the choice and prevents `on_activity_create` from overwriting it automatically;
// when never called, `on_activity_create` captures `activity->vm` automatically during
// `ANativeActivity_onCreate`. Passing `NULL` disables text on subsequent creations
// (quad-only mode). A non-`NULL` `vm` must remain alive and attachable until all
// renderers created with it have been destroyed.
BLOOD_ANDROID_EXPORT void blood_android_vulkan_set_jvm(JavaVM *vm);

#ifdef __cplusplus
}
#endif
