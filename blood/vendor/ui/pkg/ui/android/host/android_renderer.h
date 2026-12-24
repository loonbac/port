// Pluggable C23 renderer vtable consumed by `pkg/ui/android/host/native_activity.c`.
//
// Register a backend via `blood_android_set_renderer_ops` before the first window is
// created (e.g. from `JNI_OnLoad`). `ANativeActivity_onCreate` invokes
// `on_activity_create(activity->vm)` when non-`NULL` and `activity->vm != NULL` so
// `android:hasCode="false"` `NativeActivity` APKs, which do not invoke `JNI_OnLoad`, can
// capture the `JavaVM` before the first window is created; linking `bootstrap_android.c`
// auto-registers the Vulkan 1.1 backend during `dlopen`. When no backend is registered
// (or NULL is passed), the host runs as an inert headless shell whose draw/text calls
// return 0 so it compiles and links standalone before a Vulkan renderer is wired in.
#pragma once

#include <jni.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../../ui_host_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ANativeWindow ANativeWindow;
typedef struct BloodAndroidRenderer BloodAndroidRenderer;
struct AndroidImages;
struct BloodAndroidFonts;

// The host retains `window` via `ANativeWindow_acquire` for the entire lifetime of the
// returned renderer until `destroy(r)` returns (even if `onNativeWindowDestroyed` fires
// earlier), then releases it via `ANativeWindow_release`.
typedef struct BloodAndroidRendererOps {
    BloodAndroidRenderer *(*create)(
        ANativeWindow *window,
        uint32_t width_px,
        uint32_t height_px,
        float scale);
    void (*resize)(
        BloodAndroidRenderer *r,
        uint32_t width_px,
        uint32_t height_px,
        float scale);
    void (*destroy)(BloodAndroidRenderer *r);
    uint64_t (*present)(
        BloodAndroidRenderer *r,
        const QuadInst *q,
        uint32_t nq,
        const TriInst *tri,
        uint32_t nt,
        const IconRun *icons,
        uint32_t ni,
        const TextRun *runs,
        uint32_t nr,
        const uint8_t *bytes,
        uint64_t nb,
        const StrokeInst *lines,
        uint32_t nl,
        const ImageInst *images,
        uint32_t nm,
        const ClipRect *clips,
        uint32_t nc,
        bool offscreen);
    float (*measure_text)(
        BloodAndroidRenderer *r,
        const uint8_t *p,
        uint64_t n,
        float pt,
        uint32_t weight,
        const uint8_t *family,
        uint64_t len);
    bool (*font_metrics)(
        BloodAndroidRenderer *r,
        float size_pt,
        uint32_t face,
        float out[4]);
    uint64_t (*dropped_frames)(BloodAndroidRenderer *r);
    // Optional; invoked by `ANativeActivity_onCreate` when `activity->vm != NULL`.
    void (*on_activity_create)(JavaVM *vm);
    // Borrowed until destroy. The activity retains uploads across window changes.
    void (*set_fonts)(BloodAndroidRenderer *r, struct BloodAndroidFonts *fonts);
    void (*set_images)(BloodAndroidRenderer *r, const struct AndroidImages *images);
} BloodAndroidRendererOps;

#ifndef BLOOD_ANDROID_EXPORT
#if defined(__GNUC__) || defined(__clang__)
#define BLOOD_ANDROID_EXPORT __attribute__((visibility("default")))
#else
#define BLOOD_ANDROID_EXPORT
#endif
#endif

// Install (by copying `*ops`) the renderer vtable used for subsequent renderer
// creations. Must be called before `ANativeActivity_onCreate` for `on_activity_create`
// to run (e.g. via `bootstrap_android.c` or `JNI_OnLoad`). Pass NULL to revert to the
// inert headless fallback.
BLOOD_ANDROID_EXPORT void blood_android_set_renderer_ops(const BloodAndroidRendererOps *ops);

#ifdef __cplusplus
}
#endif
