// C23 Android JNI text measurement, font metrics, and color rasterization backend.
//
// Targets Android API 28+ using `android.graphics.{Paint,Typeface,Rect,Bitmap,Canvas}`
// over JNI (backed by Minikin/HarfBuzz/Skia). No `-ljnigraphics` link dependency is
// required; rasterized bitmaps are allocated as `ARGB_8888` and read back
// via `Bitmap.getPixels` as straight sRGB pixels.
//
// Threading, lifetime, and JNI exception contract:
// - All operations on a `BloodAndroidText` handle are thread-safe (serialized by an
//   internal mutex). Calling threads not yet attached to `vm` are attached for the
//   duration of the call and detached before returning; already-attached threads stay
//   attached.
// - The `JavaVM` passed to `blood_android_text_create` must remain alive until
//   `blood_android_text_destroy` returns, and callers must not race `destroy` with
//   other calls on the same handle. `destroy` must only be called from an attached
//   thread or while `vm` is attachable (`AttachCurrentThread` succeeds); if attach
//   fails, cached JNI global references cannot be released while host memory is freed.
// - Do not invoke `create`, `measure`, `font_metrics`, or `rasterize` with a pending
//   JNI exception. If one is already pending on entry, those functions fail closed
//   (`NULL`, `0.0f`, or `false`) without clearing the caller-owned exception, except
//   that `measure` and `font_metrics` cache hits return the cached result without
//   calling `jni_attach` or `ExceptionCheck` (making zero JNI calls and preserving
//   any pending exception). Any exception thrown by internal JNI calls is cleared
//   before returning.
// - `destroy` may be called with a pending JNI exception; it releases cached global
//   references via `DeleteGlobalRef` and preserves the caller's exception.
// - `face` matches the `ui` face slots in `pkg/ui/gpu/abi.blood`:
//     0 = regular (400), 1 = medium (500), 2 = semibold (600), 3 = bold (700),
//     4 = mono (400), 5 = light (300), 6 = tabular mono (400, OpenType `tnum`).
//   Unknown face indices fall back to slot 0.
#pragma once

#include <jni.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "android_renderer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BloodAndroidText BloodAndroidText;

typedef struct BloodAndroidTextBitmap {
    uint32_t width;      // Physical pixel width.
    uint32_t height;     // Physical pixel height.
    int32_t offset_x;    // Horizontal bearing from pen origin x=0 to left edge (px; may be < 0).
    int32_t baseline_y;  // Distance from top edge y=0 down to baseline (px; >= 0).
    float advance_dp;    // Horizontal advance in logical dp.
    uint32_t *argb;      // Android Color ints (straight sRGB, AARRGGBB).
    uint8_t *alpha;      // Plain text uses only this mask; exactly one pointer is set.
} BloodAndroidTextBitmap;

// Bind before rendering. Resolve fonts on the host UI thread. A native editor
// may borrow the same global Typeface until fonts_close; NULL means use its
// ordinary system face. Never delete the returned reference.
struct BloodAndroidFonts;
void blood_android_text_set_fonts(BloodAndroidText *t, struct BloodAndroidFonts *fonts);
jobject blood_android_typeface(JNIEnv *env, struct BloodAndroidFonts *fonts, uint32_t face);

// Create a text backend bound to `vm` (API 28+). Caches class, method, field, and
// default typeface references. Returns `NULL` on failure or pending JNI exception.
BLOOD_ANDROID_EXPORT BloodAndroidText *blood_android_text_create(JavaVM *vm);
BloodAndroidText *blood_android_text_create_for_target(JavaVM *vm, bool encoded);

// Release all cached JNI global references, synchronization state, and memory for `t`.
// Must only be called while `vm` is attachable (or from an already-attached thread)
// so global references can be deleted. Safe to call with `NULL`.
BLOOD_ANDROID_EXPORT void blood_android_text_destroy(BloodAndroidText *t);

// Measure UTF-8 `text` (`text_len` bytes, `1..1048576`) at logical `size_pt` (quantized
// to 1/64 pt; `encoded` handles take pre-quantized physical px, skip re-quantization,
// and clamp at `4096.0` px) and `face` slot, optionally requesting a UTF-8 `family` name (<= 4096
// bytes, no embedded NUL; falls back to the built-in slot if unavailable or if Android
// returns `Typeface.DEFAULT` for a name other than `sans-serif` / `roboto`). Returns advance
// in logical dp, or `0.0f` on invalid input, error, or pending JNI exception on a
// cache miss. Cache hits return without calling `jni_attach` or `ExceptionCheck`,
// making zero JNI calls and preserving any pending exception.
BLOOD_ANDROID_EXPORT float blood_android_text_measure(
    BloodAndroidText *t,
    const uint8_t *text,
    uint64_t text_len,
    float size_pt,
    uint32_t face,
    const uint8_t *family,
    uint64_t family_len);

// Query vertical font metrics for `size_pt` and `face` slot in logical dp (quantized to
// 1/64 pt; `encoded` handles skip re-quantization and clamp at `4096.0` px):
// `out[4]` receives `{ ascent, descent, leading, cap_height }`, all `>= 0` with
// `ascent > 0`. Returns `false` on invalid input, error, or pending JNI exception on
// a cache miss. Cache hits return without calling `jni_attach` or `ExceptionCheck`,
// making zero JNI calls and preserving any pending exception.
BLOOD_ANDROID_EXPORT bool blood_android_text_font_metrics(
    BloodAndroidText *t,
    float size_pt,
    uint32_t face,
    float out[4]);

// `ink` is opaque Android Color. Use the actual foreground for Android coverage,
// or probe with white to share a mask across colors in the linear renderer.
// Rasterize UTF-8 `text` at `size_pt * scale` physical pixels into `out` (zeroed on
// entry). On success returns `true` and transfers ownership of the pixels to the
// caller until `blood_android_text_free_bitmap` is called.
BLOOD_ANDROID_EXPORT bool blood_android_text_rasterize(
    BloodAndroidText *t,
    const uint8_t *text,
    uint64_t text_len,
    float size_pt,
    uint32_t face,
    const uint8_t *family,
    uint64_t family_len,
    float scale,
    uint32_t ink,
    BloodAndroidTextBitmap *out);

// Like `blood_android_text_rasterize`, shaping with the BCP-47 `locale` tag
// (e.g. "ja", "zh-Hans") via `Paint.setTextLocales` when `locale_len > 0`.
// When `locale_len == 0`, uses the default `LocaleList` with zero extra JNI
// calls while `Paint` is already at default. Returns `false` if `locale_len > 0`
// and `locale == NULL`.
BLOOD_ANDROID_EXPORT bool blood_android_text_rasterize_locale(
    BloodAndroidText *t,
    const uint8_t *text,
    uint64_t text_len,
    float size_pt,
    uint32_t face,
    const uint8_t *family,
    uint64_t family_len,
    const uint8_t *locale,
    uint64_t locale_len,
    float scale,
    uint32_t ink,
    BloodAndroidTextBitmap *out);

// Free the pixels and zero `*bmp`. Safe to call with `NULL` or an empty bitmap.
BLOOD_ANDROID_EXPORT void blood_android_text_free_bitmap(BloodAndroidTextBitmap *bmp);

#ifdef __cplusplus
}
#endif
