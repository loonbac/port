// C23 Android JNI text measurement, font metrics, and color rasterization backend.
//
// Decodes UTF-8 strictly per RFC 3629 (Unicode Table 3-7 maximal subpart replacement
// with U+FFFD) into UTF-16 for `JNIEnv::NewString` so supplementary code points never
// hit ART's Modified UTF-8 abort in `NewStringUTF`.
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "text_android.h"
#include "font_assets.h"
#include <stdio.h>

#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

#define BLOOD_TEXT_LOG_TAG             "BloodAndroid"
#define BLOOD_TEXT_FACE_SLOTS          7u
#define BLOOD_TEXT_MAX_BYTES           1048576u
#define BLOOD_TEXT_MAX_FAMILY_BYTES    4096u
#define BLOOD_TEXT_STACK_UTF16         256u
#define BLOOD_TEXT_MAX_PX_DIM          4096
#define BLOOD_TEXT_MAX_PX_SIZE         4096.0
#define BLOOD_TEXT_MAX_PIXELS          (4096uLL * 1024uLL)
#define BLOOD_TEXT_PIXEL_CHUNK         4096
#define BLOOD_TEXT_SCRATCH_MAX_W       2048
#define BLOOD_TEXT_SCRATCH_MAX_H       256
#define BLOOD_TEXT_SCRATCH_MAX_PIXELS  ((uint64_t)BLOOD_TEXT_SCRATCH_MAX_W * (uint64_t)BLOOD_TEXT_SCRATCH_MAX_H)
#define BLOOD_PAINT_ANTI_ALIAS_FLAG    1
#define BLOOD_PAINT_LINEAR_TEXT_FLAG   64
#define BLOOD_PAINT_SUBPIXEL_TEXT_FLAG 128

static const jint k_face_weights[BLOOD_TEXT_FACE_SLOTS] = { 400, 500, 600, 700, 400, 300, 400 };

// Widths that Android measured before. Every presented frame measures each visible line again, and
// each of those is a call into Java. A full slot is replaced.
#define BLOOD_TEXT_WIDTHS 1024u
#define BLOOD_TEXT_WIDTH_BYTES 120u

typedef struct {
    float pt, width;
    uint32_t face;
    uint8_t len; // 0 when the slot is empty
    uint8_t text[BLOOD_TEXT_WIDTH_BYTES];
} TextWidth;

// Font metrics that Android gave before. An empty text box asks for them in every frame.
#define BLOOD_TEXT_METRICS_SETS 16u
#define BLOOD_TEXT_METRICS_WAYS 4u
#define BLOOD_TEXT_METRICS (BLOOD_TEXT_METRICS_SETS * BLOOD_TEXT_METRICS_WAYS)

typedef struct {
    float pt; // 0 when the slot is empty
    uint32_t face;
    float values[4];
} TextMetrics;

// Bounded per-handle cache of `android.os.LocaleList` global refs for text runs
// tagged with a BCP-47 locale (e.g. CJK glyph shaping via `Paint.setTextLocales`).
#define BLOOD_TEXT_LOCALE_SLOTS     16u
#define BLOOD_TEXT_MAX_LOCALE_BYTES 64u

typedef struct {
    jobject list; // global ref, or NULL when empty
    uint8_t len;
    uint8_t tag[BLOOD_TEXT_MAX_LOCALE_BYTES];
} TextLocale;

struct BloodAndroidText {
    pthread_mutex_t mu;
    bool mu_init;
    JavaVM *vm;
    bool encoded;
    TextWidth widths[BLOOD_TEXT_WIDTHS]; // guarded by mu
    TextMetrics metrics[BLOOD_TEXT_METRICS]; // guarded by mu
    uint8_t metrics_hand[BLOOD_TEXT_METRICS_SETS]; // guarded by mu

    // Cached global references (released in `text_release_refs`).
    jclass cls_paint, cls_fm, cls_typeface, cls_rect, cls_bitmap, cls_config, cls_canvas;
    jobject paint, fm, rect, argb_8888, default_tf;
    jstring tnum_str, cap_h_str;
    jfloatArray widths_buf;
    // Per-handle grow-only rasterization scratch (guarded by mu; never shared across surfaces).
    jobject clear_paint, scratch_bmp, scratch_canvas;
    jintArray scratch_arr;
    int32_t scratch_w, scratch_h;
    size_t scratch_arr_cap;
    jobject typefaces[BLOOD_TEXT_FACE_SLOTS];
    BloodAndroidFonts *fonts;
    // Lazily resolved `LocaleList` state and bounded global-ref cache (guarded by mu).
    jclass cls_locale_list;
    TextLocale locales[BLOOD_TEXT_LOCALE_SLOTS];
    uint32_t locale_next, active_locale_slot;
    bool locale_ids_tried, locale_ids_ok, paint_locale_set;

    // Cached method and field IDs (not object references; never freed).
    jmethodID paint_init, paint_set_color, paint_set_text_size, paint_set_spacing, paint_set_typeface;
    jmethodID paint_set_features, paint_get_text_widths, paint_get_fm, paint_get_text_bounds;
    jmethodID paint_set_text_locales, ll_for_tags, ll_get_default, ll_size;
    jmethodID fm_init, tf_create_weight, tf_create_family, rect_init;
    jmethodID bmp_create, bmp_get_pixels, bmp_recycle;
    jmethodID canvas_init, canvas_set_bitmap, canvas_draw_rect, canvas_draw_text;
    jfieldID fm_ascent, fm_descent, fm_leading, tf_default, tf_sans_serif, tf_monospace;
    jfieldID rect_left, rect_top, rect_right, rect_bottom, cfg_argb_8888;
};

static bool jni_clear_exc(JNIEnv *env) {
    if (!(*env)->ExceptionCheck(env)) return false;
    (*env)->ExceptionClear(env);
    return true;
}

static void jni_unref_local(JNIEnv *env, jobject obj) {
    if (obj != NULL) (*env)->DeleteLocalRef(env, obj);
}

static void jni_unref_global(JNIEnv *env, jobject obj) {
    if (obj != NULL) (*env)->DeleteGlobalRef(env, obj);
}

static void jni_detach(JavaVM *vm, bool attached) {
    if (attached && vm != NULL) (void)(*vm)->DetachCurrentThread(vm);
}

static bool jni_attach_raw(JavaVM *vm, JNIEnv **out_env, bool *out_attached) {
    *out_env = NULL;
    *out_attached = false;
    if (vm == NULL) return false;
    void *raw = NULL;
    jint rc = (*vm)->GetEnv(vm, &raw, JNI_VERSION_1_6);
    if (rc == JNI_OK) {
        if (raw == NULL) return false;
        *out_env = (JNIEnv *)raw;
        return true;
    }
    if (rc == JNI_EDETACHED) {
        JNIEnv *env = NULL;
        if ((*vm)->AttachCurrentThread(vm, &env, NULL) == JNI_OK) {
            if (env == NULL) {
                (void)(*vm)->DetachCurrentThread(vm);
                return false;
            }
            *out_env = env;
            *out_attached = true;
            return true;
        }
    }
    return false;
}

static bool jni_attach(JavaVM *vm, JNIEnv **out_env, bool *out_attached) {
    if (!jni_attach_raw(vm, out_env, out_attached)) return false;
    if ((**out_env)->ExceptionCheck(*out_env)) {
        jni_detach(vm, *out_attached);
        *out_env = NULL;
        *out_attached = false;
        return false;
    }
    return true;
}

static bool text_enter(BloodAndroidText *t, JNIEnv **env, bool *attached) {
    if (!jni_attach(t->vm, env, attached)) return false;
    if (pthread_mutex_lock(&t->mu) == 0) return true;
    jni_detach(t->vm, *attached);
    *env = NULL;
    *attached = false;
    return false;
}

static void text_leave(BloodAndroidText *t, bool attached) {
    (void)pthread_mutex_unlock(&t->mu);
    jni_detach(t->vm, attached);
}

// Consumes `local` (always deletes it) and returns a new global ref, or `NULL`.
static jobject jni_take_global(JNIEnv *env, jobject local) {
    if (jni_clear_exc(env) || local == NULL) {
        jni_unref_local(env, local);
        return NULL;
    }
    jobject g = (*env)->NewGlobalRef(env, local);
    jni_unref_local(env, local);
    if (jni_clear_exc(env) || g == NULL) {
        jni_unref_global(env, g);
        return NULL;
    }
    return g;
}

static jclass jni_find_class(JNIEnv *env, const char *name) {
    return (jclass)jni_take_global(env, (*env)->FindClass(env, name));
}

static jstring jni_new_jchar_global(JNIEnv *env, const jchar *chars, jsize len) {
    return (jstring)jni_take_global(env, (*env)->NewString(env, chars, len));
}

static bool jni_mid(JNIEnv *e, jclass c, const char *n, const char *s, jmethodID *o) {
    *o = (*e)->GetMethodID(e, c, n, s);
    return (!jni_clear_exc(e) && *o != NULL) ? true : ((*o = NULL), false);
}

static bool jni_smid(JNIEnv *e, jclass c, const char *n, const char *s, jmethodID *o) {
    *o = (*e)->GetStaticMethodID(e, c, n, s);
    return (!jni_clear_exc(e) && *o != NULL) ? true : ((*o = NULL), false);
}

static bool jni_fid(JNIEnv *e, jclass c, const char *n, const char *s, jfieldID *o) {
    *o = (*e)->GetFieldID(e, c, n, s);
    return (!jni_clear_exc(e) && *o != NULL) ? true : ((*o = NULL), false);
}

static bool jni_sfid(JNIEnv *e, jclass c, const char *n, const char *s, jfieldID *o) {
    *o = (*e)->GetStaticFieldID(e, c, n, s);
    return (!jni_clear_exc(e) && *o != NULL) ? true : ((*o = NULL), false);
}

// Strict RFC 3629 UTF-8 to UTF-16 decoder using Unicode Table 3-7 maximal subpart
// replacement (emitting U+FFFD per ill-formed maximal subpart). Caller provides `dst`
// of capacity >= `len` (UTF-16 code unit count never exceeds UTF-8 byte count).
static jsize utf8_to_utf16(const uint8_t *src, size_t len, jchar *dst) {
    size_t i = 0u, out = 0u;
    while (i < len) {
        uint8_t b0 = src[i];
        if (b0 < 0x80u) { dst[out++] = (jchar)b0; i += 1u; continue; }
        size_t need = 0u;
        uint8_t lo = 0x80u, hi = 0xBFu;
        uint32_t cp = 0u;
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            need = 2u; cp = b0 & 0x1Fu;
        } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
            need = 3u; cp = b0 & 0x0Fu;
            if (b0 == 0xE0u) lo = 0xA0u;
            if (b0 == 0xEDu) hi = 0x9Fu;
        } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
            need = 4u; cp = b0 & 0x07u;
            if (b0 == 0xF0u) lo = 0x90u;
            if (b0 == 0xF4u) hi = 0x8Fu;
        } else {
            dst[out++] = 0xFFFDu; i += 1u; continue;
        }
        size_t k = 1u;
        for (; k < need && i + k < len; ++k) {
            uint8_t bk = src[i + k];
            uint8_t clo = (k == 1u) ? lo : 0x80u;
            uint8_t chi = (k == 1u) ? hi : 0xBFu;
            if (bk < clo || bk > chi) break;
            cp = (cp << 6u) | (bk & 0x3Fu);
        }
        if (k < need) {
            dst[out++] = 0xFFFDu;
            i += k;
        } else if (cp >= 0x10000u) {
            uint32_t u = cp - 0x10000u;
            dst[out++] = (jchar)(0xD800u | (u >> 10u));
            dst[out++] = (jchar)(0xDC00u | (u & 0x3FFu));
            i += need;
        } else {
            dst[out++] = (jchar)cp;
            i += need;
        }
    }
    return (jsize)out;
}

static jstring jni_new_string_utf8(
    JNIEnv *env, const uint8_t *src, size_t len, jsize *out_utf16_len) {
    if (out_utf16_len != NULL) *out_utf16_len = 0;
    if (src == NULL || len == 0u || len > BLOOD_TEXT_MAX_BYTES) return NULL;
    jchar stack[BLOOD_TEXT_STACK_UTF16];
    jchar *heap = (len > BLOOD_TEXT_STACK_UTF16) ? (jchar *)malloc(len * sizeof(jchar)) : NULL;
    if (len > BLOOD_TEXT_STACK_UTF16 && heap == NULL) return NULL;
    jchar *buf = (heap != NULL) ? heap : stack;
    jsize n = utf8_to_utf16(src, len, buf);
    jstring s = (*env)->NewString(env, buf, n);
    free(heap);
    if (jni_clear_exc(env) || s == NULL) {
        jni_unref_local(env, s);
        return NULL;
    }
    if (out_utf16_len != NULL) *out_utf16_len = n;
    return s;
}

// Matches `size_pt_to_milli` in `pkg/ui/gpu/abi.blood` (1/64 pt); invalid sizes return `0.0f`.
static float size_milli_quantize(float size_pt) {
    if (!(size_pt > 0.0f) || !isfinite(size_pt)) return 0.0f;
    if (size_pt >= 1023.984375f) return 65535.0f / 64.0f;
    long long sm = llround((double)size_pt * 64.0);
    return (float)(sm < 1 ? 1 : sm) / 64.0f;
}

// Encoded callers (blood_vk_text_measure / blood_vk_text_font_metrics) pass an
// already-quantized dp size multiplied by display scale (physical px). Keep it
// without re-quantizing so measurement matches rasterize's px_size across
// integer-pixel boundaries and is not clamped at 1023.984375 px.
static float measure_size_normalize(const BloodAndroidText *t, float size) {
    if (!t->encoded) return size_milli_quantize(size);
    if (!(size > 0.0f) || !isfinite(size)) return 0.0f;
    if ((double)size > BLOOD_TEXT_MAX_PX_SIZE) return (float)BLOOD_TEXT_MAX_PX_SIZE;
    return size;
}

static void text_release_refs(BloodAndroidText *t, JNIEnv *env) {
    // `destroy` may run with a pending caller exception; only call recycle when none is pending.
    if (t->scratch_bmp != NULL && t->bmp_recycle != NULL && !(*env)->ExceptionCheck(env)) {
        (*env)->CallVoidMethod(env, t->scratch_bmp, t->bmp_recycle);
        (void)jni_clear_exc(env);
    }
    t->scratch_w = 0;
    t->scratch_h = 0;
    t->scratch_arr_cap = 0u;
    jobject *slots[] = {
        &t->scratch_arr, &t->scratch_canvas, &t->scratch_bmp, &t->clear_paint,
        &t->widths_buf, &t->cap_h_str, &t->tnum_str, &t->default_tf, &t->argb_8888, &t->rect, &t->fm, &t->paint,
        &t->cls_locale_list, &t->cls_canvas, &t->cls_config, &t->cls_bitmap, &t->cls_rect,
        &t->cls_typeface, &t->cls_fm, &t->cls_paint,
    };
    for (uint32_t i = 0u; i < BLOOD_TEXT_LOCALE_SLOTS; ++i) {
        jni_unref_global(env, t->locales[i].list);
        t->locales[i].list = NULL;
        t->locales[i].len = 0u;
    }
    t->locale_next = 0u;
    t->active_locale_slot = BLOOD_TEXT_LOCALE_SLOTS;
    t->locale_ids_tried = false;
    t->locale_ids_ok = false;
    t->paint_locale_set = false;
    for (uint32_t i = 0u; i < BLOOD_TEXT_FACE_SLOTS; ++i) {
        jni_unref_global(env, t->typefaces[i]);
        t->typefaces[i] = NULL;
    }
    for (size_t i = 0u; i < sizeof(slots) / sizeof(slots[0]); ++i) {
        jni_unref_global(env, *slots[i]);
        *slots[i] = NULL;
    }
}

static bool text_resolve_ids(BloodAndroidText *t, JNIEnv *env) {
    static const char *const k_names[] = {
        "android/graphics/Paint", "android/graphics/Paint$FontMetrics",
        "android/graphics/Typeface", "android/graphics/Rect",
        "android/graphics/Bitmap", "android/graphics/Bitmap$Config",
        "android/graphics/Canvas",
    };
    jclass *cls_dst[] = {
        &t->cls_paint, &t->cls_fm, &t->cls_typeface, &t->cls_rect,
        &t->cls_bitmap, &t->cls_config, &t->cls_canvas,
    };
    for (size_t i = 0u; i < sizeof(k_names) / sizeof(k_names[0]); ++i) {
        if (!(*cls_dst[i] = jni_find_class(env, k_names[i]))) return false;
    }
    return jni_mid(env, t->cls_paint, "<init>", "(I)V", &t->paint_init)
        && jni_mid(env, t->cls_paint, "setColor", "(I)V", &t->paint_set_color)
        && jni_mid(env, t->cls_paint, "setLetterSpacing", "(F)V", &t->paint_set_spacing)
        && jni_mid(env, t->cls_paint, "setTextSize", "(F)V", &t->paint_set_text_size)
        && jni_mid(env, t->cls_paint, "setTypeface",
            "(Landroid/graphics/Typeface;)Landroid/graphics/Typeface;", &t->paint_set_typeface)
        && jni_mid(env, t->cls_paint, "setFontFeatureSettings",
            "(Ljava/lang/String;)V", &t->paint_set_features)
        && jni_mid(env, t->cls_paint, "getTextWidths", "(Ljava/lang/String;[F)I", &t->paint_get_text_widths)
        && jni_mid(env, t->cls_paint, "getFontMetrics",
            "(Landroid/graphics/Paint$FontMetrics;)F", &t->paint_get_fm)
        && jni_mid(env, t->cls_paint, "getTextBounds",
            "(Ljava/lang/String;IILandroid/graphics/Rect;)V", &t->paint_get_text_bounds)
        && jni_mid(env, t->cls_fm, "<init>", "()V", &t->fm_init)
        && jni_fid(env, t->cls_fm, "ascent", "F", &t->fm_ascent)
        && jni_fid(env, t->cls_fm, "descent", "F", &t->fm_descent)
        && jni_fid(env, t->cls_fm, "leading", "F", &t->fm_leading)
        && jni_smid(env, t->cls_typeface, "create",
            "(Landroid/graphics/Typeface;IZ)Landroid/graphics/Typeface;", &t->tf_create_weight)
        && jni_smid(env, t->cls_typeface, "create",
            "(Ljava/lang/String;I)Landroid/graphics/Typeface;", &t->tf_create_family)
        && jni_sfid(env, t->cls_typeface, "DEFAULT", "Landroid/graphics/Typeface;", &t->tf_default)
        && jni_sfid(env, t->cls_typeface, "SANS_SERIF", "Landroid/graphics/Typeface;", &t->tf_sans_serif)
        && jni_sfid(env, t->cls_typeface, "MONOSPACE", "Landroid/graphics/Typeface;", &t->tf_monospace)
        && jni_mid(env, t->cls_rect, "<init>", "()V", &t->rect_init)
        && jni_fid(env, t->cls_rect, "left", "I", &t->rect_left)
        && jni_fid(env, t->cls_rect, "top", "I", &t->rect_top)
        && jni_fid(env, t->cls_rect, "right", "I", &t->rect_right)
        && jni_fid(env, t->cls_rect, "bottom", "I", &t->rect_bottom)
        && jni_smid(env, t->cls_bitmap, "createBitmap",
            "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;", &t->bmp_create)
        && jni_mid(env, t->cls_bitmap, "getPixels", "([IIIIIII)V", &t->bmp_get_pixels)
        && jni_mid(env, t->cls_bitmap, "recycle", "()V", &t->bmp_recycle)
        && jni_sfid(env, t->cls_config, "ARGB_8888",
            "Landroid/graphics/Bitmap$Config;", &t->cfg_argb_8888)
        && jni_mid(env, t->cls_canvas, "<init>", "(Landroid/graphics/Bitmap;)V", &t->canvas_init)
        && jni_mid(env, t->cls_canvas, "setBitmap", "(Landroid/graphics/Bitmap;)V", &t->canvas_set_bitmap)
        && jni_mid(env, t->cls_canvas, "drawRect",
            "(FFFFLandroid/graphics/Paint;)V", &t->canvas_draw_rect)
        && jni_mid(env, t->cls_canvas, "drawText",
            "(Ljava/lang/String;FFLandroid/graphics/Paint;)V", &t->canvas_draw_text);
}

static bool text_init_clear_paint(BloodAndroidText *t, JNIEnv *env) {
    jclass cls_mode = NULL, cls_xfer = NULL;
    jobject mode_clear = NULL, xfer = NULL, paint = NULL, prev = NULL;
    jfieldID fid_clear = NULL;
    jmethodID xfer_init = NULL, set_xfer = NULL;
    bool ok = false;

    cls_mode = (*env)->FindClass(env, "android/graphics/PorterDuff$Mode");
    if (jni_clear_exc(env) || cls_mode == NULL) goto done;
    cls_xfer = (*env)->FindClass(env, "android/graphics/PorterDuffXfermode");
    if (jni_clear_exc(env) || cls_xfer == NULL) goto done;
    if (!jni_sfid(env, cls_mode, "CLEAR", "Landroid/graphics/PorterDuff$Mode;", &fid_clear)
        || !jni_mid(env, cls_xfer, "<init>", "(Landroid/graphics/PorterDuff$Mode;)V", &xfer_init)
        || !jni_mid(env, t->cls_paint, "setXfermode",
            "(Landroid/graphics/Xfermode;)Landroid/graphics/Xfermode;", &set_xfer)) {
        goto done;
    }
    mode_clear = (*env)->GetStaticObjectField(env, cls_mode, fid_clear);
    if (jni_clear_exc(env) || mode_clear == NULL) goto done;
    xfer = (*env)->NewObject(env, cls_xfer, xfer_init, mode_clear);
    if (jni_clear_exc(env) || xfer == NULL) goto done;
    paint = (*env)->NewObject(env, t->cls_paint, t->paint_init, (jint)0);
    if (jni_clear_exc(env) || paint == NULL) goto done;
    prev = (*env)->CallObjectMethod(env, paint, set_xfer, xfer);
    if (jni_clear_exc(env)) goto done;
    t->clear_paint = jni_take_global(env, paint);
    paint = NULL;
    ok = t->clear_paint != NULL;

done:
    jni_unref_local(env, prev);
    jni_unref_local(env, paint);
    jni_unref_local(env, xfer);
    jni_unref_local(env, mode_clear);
    jni_unref_local(env, cls_xfer);
    jni_unref_local(env, cls_mode);
    return ok;
}

static bool text_init_objects(BloodAndroidText *t, JNIEnv *env, bool encoded) {
    static const jchar k_tnum[4] = { 't', 'n', 'u', 'm' };
    static const jchar k_cap_h[1] = { 'H' };
    jobject sans = NULL, mono = NULL;
    bool ok = false;

    if (!text_init_clear_paint(t, env)) goto done;

    t->paint = jni_take_global(env, (*env)->NewObject(
        env, t->cls_paint, t->paint_init,
        // The default measures in logical points and needs linear advances.
        // Encoded mode uses Android's hinted advances at device size.
        (jint)(BLOOD_PAINT_ANTI_ALIAS_FLAG | (encoded ? 0 :
            BLOOD_PAINT_LINEAR_TEXT_FLAG | BLOOD_PAINT_SUBPIXEL_TEXT_FLAG))));
    if (t->paint == NULL) goto done;

    if (!(t->fm = jni_take_global(env, (*env)->NewObject(env, t->cls_fm, t->fm_init)))
        || !(t->rect = jni_take_global(env, (*env)->NewObject(env, t->cls_rect, t->rect_init)))
        || !(t->argb_8888 = jni_take_global(
            env, (*env)->GetStaticObjectField(env, t->cls_config, t->cfg_argb_8888)))
        || !(t->default_tf = jni_take_global(
            env, (*env)->GetStaticObjectField(env, t->cls_typeface, t->tf_default)))
        || !(t->tnum_str = jni_new_jchar_global(env, k_tnum, 4))
        || !(t->cap_h_str = jni_new_jchar_global(env, k_cap_h, 1))
        || !(t->widths_buf = (jfloatArray)jni_take_global(
            env, (*env)->NewFloatArray(env, (jsize)BLOOD_TEXT_STACK_UTF16)))) {
        goto done;
    }

    sans = (*env)->GetStaticObjectField(env, t->cls_typeface, t->tf_sans_serif);
    if (jni_clear_exc(env) || sans == NULL) goto done;
    mono = (*env)->GetStaticObjectField(env, t->cls_typeface, t->tf_monospace);
    if (jni_clear_exc(env) || mono == NULL) goto done;

    for (uint32_t i = 0u; i < BLOOD_TEXT_FACE_SLOTS; ++i) {
        jobject base = (i == 4u || i == 6u) ? mono : sans;
        jobject tf = (*env)->CallStaticObjectMethod(
            env, t->cls_typeface, t->tf_create_weight, base, k_face_weights[i], (jint)JNI_FALSE);
        if (!(t->typefaces[i] = jni_take_global(env, tf))) goto done;
    }
    ok = true;

done:
    jni_unref_local(env, mono);
    jni_unref_local(env, sans);
    return ok;
}

static bool ascii_eq_ci(const uint8_t *s, size_t len, const char *lit) {
    for (size_t i = 0u; i < len; ++i) {
        uint8_t c = (uint8_t)lit[i];
        if (c == 0u) return false;
        uint8_t a = s[i];
        if (a >= 'A' && a <= 'Z') a = (uint8_t)(a + ('a' - 'A'));
        if (c >= 'A' && c <= 'Z') c = (uint8_t)(c + ('a' - 'A'));
        if (a != c) return false;
    }
    return lit[len] == '\0';
}

void blood_android_text_set_fonts(BloodAndroidText *t, BloodAndroidFonts *fonts) {
    t->fonts = fonts;
}

// Builder reads directly from the APK's AssetManager and keeps system fallback.
// All temporary Java objects live in the caller's local frame.
static jobject build_asset(JNIEnv *env, jobject context, BloodFontAsset *asset) {
    jclass ctx = (*env)->FindClass(env, "android/content/Context");
    jmethodID get_assets, init, build, variation, create, get_weight;
    if (!ctx || !jni_mid(env, ctx, "getAssets", "()Landroid/content/res/AssetManager;", &get_assets)) return NULL;
    jobject assets = (*env)->CallObjectMethod(env, context, get_assets);
    if (jni_clear_exc(env) || !assets) return NULL;

    jclass cls = (*env)->FindClass(env, "android/graphics/Typeface$Builder");
    if (!cls || !jni_mid(env, cls, "<init>", "(Landroid/content/res/AssetManager;Ljava/lang/String;)V", &init)
        || !jni_mid(env, cls, "build", "()Landroid/graphics/Typeface;", &build)) return NULL;
    jstring path = jni_new_string_utf8(env, asset->path, asset->len, NULL);
    if (!path) return NULL;
    jobject builder = (*env)->NewObject(env, cls, init, assets, path);
    if (jni_clear_exc(env) || !builder) return NULL;
    if (asset->weight) {
        if (!jni_mid(env, cls, "setFontVariationSettings",
            "(Ljava/lang/String;)Landroid/graphics/Typeface$Builder;", &variation)) return NULL;
        char axis[16];
        int n = snprintf(axis, sizeof axis, "'wght' %u", (unsigned)asset->weight);
        jstring settings = jni_new_string_utf8(env, (const uint8_t *)axis, (size_t)n, NULL);
        if (!settings) return NULL;
        (*env)->CallObjectMethod(env, builder, variation, settings);
        if (jni_clear_exc(env)) return NULL;
    }
    jobject base = (*env)->CallObjectMethod(env, builder, build);
    if (jni_clear_exc(env) || !base || !asset->italic) return base;
    jclass tf = (*env)->FindClass(env, "android/graphics/Typeface");
    if (!tf || !jni_smid(env, tf, "create", "(Landroid/graphics/Typeface;IZ)Landroid/graphics/Typeface;", &create)
        || !jni_mid(env, tf, "getWeight", "()I", &get_weight)) return NULL;
    jint weight = asset->weight ? asset->weight : (*env)->CallIntMethod(env, base, get_weight);
    if (jni_clear_exc(env)) return NULL;
    return (*env)->CallStaticObjectMethod(env, tf, create, base, weight, (jint)1);
}

jobject blood_android_typeface(JNIEnv *env, BloodAndroidFonts *fonts, uint32_t face) {
    if (!fonts || face > 255 || !fonts->slots[face]) return NULL;
    BloodFontAsset *asset = fonts->slots[face];
    if (!asset->tried) {
        asset->tried = true;
        if ((*env)->PushLocalFrame(env, 12) == 0) {
            asset->typeface = jni_take_global(env, build_asset(env, fonts->context, asset));
            (*env)->PopLocalFrame(env, NULL);
        }
        jni_clear_exc(env);
    }
    return asset->typeface;
}

// Resolve `LocaleList` and `Paint.setTextLocales` on the first locale-tagged run
// so untagged sessions pay zero extra JNI calls. Caller holds `t->mu`.
static bool text_ensure_locale_ids(BloodAndroidText *t, JNIEnv *env) {
    if (t->locale_ids_tried) return t->locale_ids_ok;
    t->locale_ids_tried = true;
    t->cls_locale_list = jni_find_class(env, "android/os/LocaleList");
    if (t->cls_locale_list == NULL) return false;
    if (!jni_mid(env, t->cls_paint, "setTextLocales",
            "(Landroid/os/LocaleList;)V", &t->paint_set_text_locales)
        || !jni_smid(env, t->cls_locale_list, "forLanguageTags",
            "(Ljava/lang/String;)Landroid/os/LocaleList;", &t->ll_for_tags)
        || !jni_smid(env, t->cls_locale_list, "getDefault",
            "()Landroid/os/LocaleList;", &t->ll_get_default)
        || !jni_mid(env, t->cls_locale_list, "size", "()I", &t->ll_size)) {
        jni_unref_global(env, t->cls_locale_list);
        t->cls_locale_list = NULL;
        return false;
    }
    t->locale_ids_ok = true;
    return true;
}

static bool text_restore_default_locale(BloodAndroidText *t, JNIEnv *env) {
    if (!t->paint_locale_set) return true;
    jobject def = (*env)->CallStaticObjectMethod(env, t->cls_locale_list, t->ll_get_default);
    if (jni_clear_exc(env) || def == NULL) {
        jni_unref_local(env, def);
        return false;
    }
    jint sz = (*env)->CallIntMethod(env, def, t->ll_size);
    if (jni_clear_exc(env) || sz <= 0) {
        jni_unref_local(env, def);
        return false;
    }
    (*env)->CallVoidMethod(env, t->paint, t->paint_set_text_locales, def);
    jni_unref_local(env, def);
    if (jni_clear_exc(env)) return false;
    t->paint_locale_set = false;
    t->active_locale_slot = BLOOD_TEXT_LOCALE_SLOTS;
    return true;
}

// Allow only ASCII BCP-47 tag-list bytes ([A-Za-z0-9-,]) with no leading or
// trailing '-' or ',' so malformed tags fall back to default instead of caching
// Locale.ROOT.
static bool text_valid_locale_tag(const uint8_t *locale, uint64_t locale_len) {
    if (locale == NULL || locale_len == 0u || locale_len > BLOOD_TEXT_MAX_LOCALE_BYTES) {
        return false;
    }
    if (locale[0] == '-' || locale[0] == ','
        || locale[locale_len - 1u] == '-' || locale[locale_len - 1u] == ',') {
        return false;
    }
    for (uint64_t i = 0u; i < locale_len; ++i) {
        uint8_t c = locale[i];
        bool ok = (c >= 'A' && c <= 'Z')
            || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9')
            || c == '-' || c == ',';
        if (!ok) return false;
    }
    return true;
}

// Apply a BCP-47 locale tag to `t->paint`, or restore the default `LocaleList`
// only when transitioning away from a previously set custom locale.
static bool text_apply_locale(
    BloodAndroidText *t, JNIEnv *env, const uint8_t *locale, uint64_t locale_len) {
    if (!text_valid_locale_tag(locale, locale_len)) {
        return t->paint_locale_set ? text_restore_default_locale(t, env) : true;
    }
    if (!text_ensure_locale_ids(t, env)) return true;

    for (uint32_t i = 0u; i < BLOOD_TEXT_LOCALE_SLOTS; ++i) {
        if (t->locales[i].list != NULL && t->locales[i].len == locale_len
            && memcmp(t->locales[i].tag, locale, (size_t)locale_len) == 0) {
            if (t->paint_locale_set && t->active_locale_slot == i) return true;
            (*env)->CallVoidMethod(env, t->paint, t->paint_set_text_locales, t->locales[i].list);
            if (jni_clear_exc(env)) return false;
            t->paint_locale_set = true;
            t->active_locale_slot = i;
            return true;
        }
    }

    jstring tag_s = jni_new_string_utf8(env, locale, (size_t)locale_len, NULL);
    if (tag_s == NULL) return text_restore_default_locale(t, env);
    jobject local_ll = (*env)->CallStaticObjectMethod(
        env, t->cls_locale_list, t->ll_for_tags, tag_s);
    jni_unref_local(env, tag_s);
    if (jni_clear_exc(env) || local_ll == NULL) {
        jni_unref_local(env, local_ll);
        return text_restore_default_locale(t, env);
    }
    jint sz = (*env)->CallIntMethod(env, local_ll, t->ll_size);
    if (jni_clear_exc(env) || sz <= 0) {
        jni_unref_local(env, local_ll);
        return text_restore_default_locale(t, env);
    }
    jobject global_ll = jni_take_global(env, local_ll);
    if (global_ll == NULL) return text_restore_default_locale(t, env);

    (*env)->CallVoidMethod(env, t->paint, t->paint_set_text_locales, global_ll);
    if (jni_clear_exc(env)) {
        jni_unref_global(env, global_ll);
        return text_restore_default_locale(t, env);
    }

    uint32_t slot = t->locale_next;
    t->locale_next = (slot + 1u) % BLOOD_TEXT_LOCALE_SLOTS;
    jni_unref_global(env, t->locales[slot].list);
    t->locales[slot].list = global_ll;
    t->locales[slot].len = (uint8_t)locale_len;
    memcpy(t->locales[slot].tag, locale, (size_t)locale_len);
    t->paint_locale_set = true;
    t->active_locale_slot = slot;
    return true;
}

static bool apply_paint(
    BloodAndroidText *t, JNIEnv *env, float size, uint32_t face,
    const uint8_t *family, uint64_t family_len,
    const uint8_t *locale, uint64_t locale_len) {
    // Paint shapes the full string, including joining scripts and emoji sequences.
    uint32_t spacing = face >> 8;
    face &= 255u;
    // Mirrors Font.feature_bits: three units per step above 1/16 em.
    uint32_t magnitude = spacing & 511u;
    if (magnitude > 256u) magnitude = 256u + (magnitude - 256u) * 3u;
    float em = (float)magnitude / 4096.0f;
    (*env)->CallVoidMethod(env, t->paint, t->paint_set_spacing, (spacing & 1024u) ? -em : em);
    if (jni_clear_exc(env)) return false;
    uint32_t slot = face < BLOOD_TEXT_FACE_SLOTS ? face : 0u;
    (*env)->CallVoidMethod(env, t->paint, t->paint_set_text_size, (jfloat)size);
    if (jni_clear_exc(env)) return false;

    jobject chosen = blood_android_typeface(env, t->fonts, face), custom = NULL;
    if (!chosen) chosen = t->typefaces[slot];
    if (family != NULL && family_len > 0u && family_len <= BLOOD_TEXT_MAX_FAMILY_BYTES &&
        memchr(family, 0, (size_t)family_len) == NULL) {
        // AOSP Typeface.create(String, int) returns Typeface.DEFAULT (never NULL) when a
        // family is unknown; keep the built-in slot (e.g. MONOSPACE) unless the caller
        // explicitly asked for sans-serif or roboto.
        bool wants_default = ascii_eq_ci(family, (size_t)family_len, "sans-serif")
            || ascii_eq_ci(family, (size_t)family_len, "roboto");
        jstring fam_s = jni_new_string_utf8(env, family, (size_t)family_len, NULL);
        if (fam_s != NULL) {
            jobject base = (*env)->CallStaticObjectMethod(
                env, t->cls_typeface, t->tf_create_family, fam_s, (jint)0);
            jni_unref_local(env, fam_s);
            if (!jni_clear_exc(env) && base != NULL &&
                (wants_default || (*env)->IsSameObject(env, base, t->default_tf) == JNI_FALSE)) {
                jobject weighted = (*env)->CallStaticObjectMethod(
                    env, t->cls_typeface, t->tf_create_weight,
                    base, k_face_weights[slot], (jint)JNI_FALSE);
                if (!jni_clear_exc(env) && weighted != NULL) chosen = custom = weighted;
                else jni_unref_local(env, weighted);
            }
            jni_unref_local(env, base);
        }
    }

    jobject ret_tf = (*env)->CallObjectMethod(env, t->paint, t->paint_set_typeface, chosen);
    jni_unref_local(env, ret_tf);
    jni_unref_local(env, custom);
    if (jni_clear_exc(env)) return false;

    (*env)->CallVoidMethod(env, t->paint, t->paint_set_features, (slot == 6u || (spacing & 512u)) ? t->tnum_str : NULL);
    if (jni_clear_exc(env)) return false;
    return text_apply_locale(t, env, locale, locale_len);
}

static bool valid_text_args(
    const BloodAndroidText *t, const uint8_t *text, uint64_t text_len,
    const uint8_t *family, uint64_t family_len) {
    return t != NULL && text != NULL && text_len > 0u && text_len <= BLOOD_TEXT_MAX_BYTES
        && (family_len == 0u || family != NULL);
}

BloodAndroidText *blood_android_text_create(JavaVM *vm) {
    return blood_android_text_create_for_target(vm, false);
}

BloodAndroidText *blood_android_text_create_for_target(JavaVM *vm, bool encoded) {
    if (vm == NULL) return NULL;
    BloodAndroidText *t = (BloodAndroidText *)calloc(1u, sizeof(*t));
    if (t == NULL) return NULL;
    t->vm = vm;
    t->encoded = encoded;

    JNIEnv *env = NULL;
    bool attached = false;
    if (!jni_attach(vm, &env, &attached)) { free(t); return NULL; }
    if (pthread_mutex_init(&t->mu, NULL) != 0) { jni_detach(vm, attached); free(t); return NULL; }
    t->mu_init = true;

    if (!text_resolve_ids(t, env) || !text_init_objects(t, env, encoded)) {
        (void)jni_clear_exc(env);
        text_release_refs(t, env);
        jni_detach(vm, attached);
        (void)pthread_mutex_destroy(&t->mu);
        free(t);
        return NULL;
    }
    jni_detach(vm, attached);
    return t;
}

void blood_android_text_destroy(BloodAndroidText *t) {
    if (t == NULL) return;
    JNIEnv *env = NULL;
    bool attached = false;
    if (jni_attach_raw(t->vm, &env, &attached)) {
        text_release_refs(t, env);
        jni_detach(t->vm, attached);
    } else {
#if defined(__ANDROID__)
        __android_log_print(
            ANDROID_LOG_WARN, BLOOD_TEXT_LOG_TAG,
            "blood_android_text_destroy: failed to attach JavaVM; skipping global ref release");
#endif
    }
    if (t->mu_init) { (void)pthread_mutex_destroy(&t->mu); t->mu_init = false; }
    free(t);
}

// The slot this text belongs in, or NULL for text that is not remembered.
static TextWidth *width_slot(BloodAndroidText *t, const uint8_t *text, uint64_t len, float pt, uint32_t face,
                             uint64_t family_len) {
    if (len == 0u || len > BLOOD_TEXT_WIDTH_BYTES || family_len != 0u) return NULL;
    uint32_t hash = 2166136261u ^ face ^ (uint32_t)(pt * 1000.0f);
    for (uint64_t i = 0; i < len; ++i) hash = (hash ^ text[i]) * 16777619u;
    return &t->widths[(hash ^ (hash >> 16)) % BLOOD_TEXT_WIDTHS];
}

static bool width_known(const TextWidth *w, const uint8_t *text, uint64_t len, float pt, uint32_t face) {
    return w->len == len && w->pt == pt && w->face == face && memcmp(w->text, text, (size_t)len) == 0;
}

// Paint.measureText calls Math.ceil on the total advance, rounding every word
// and space up and making wrapped lines break early. Paint.getTextWidths returns
// the same per-cluster advances without rounding.
static bool paint_advance(
    BloodAndroidText *t, JNIEnv *env, jstring jstr, jsize utf16_len, float *out) {
    if (utf16_len <= 0) {
        *out = 0.0f;
        return true;
    }
    jfloatArray arr = t->widths_buf;
    bool own_arr = false;
    if ((size_t)utf16_len > BLOOD_TEXT_STACK_UTF16) {
        arr = (*env)->NewFloatArray(env, utf16_len);
        if (jni_clear_exc(env) || arr == NULL) return false;
        own_arr = true;
    }
    jint count = (*env)->CallIntMethod(env, t->paint, t->paint_get_text_widths, jstr, arr);
    if (jni_clear_exc(env) || count < 0 || count > utf16_len) {
        if (own_arr) jni_unref_local(env, arr);
        return false;
    }
    jfloat stack[BLOOD_TEXT_STACK_UTF16];
    jfloat *vals = stack;
    if ((size_t)count > BLOOD_TEXT_STACK_UTF16) {
        vals = (jfloat *)malloc((size_t)count * sizeof(jfloat));
        if (vals == NULL) {
            if (own_arr) jni_unref_local(env, arr);
            return false;
        }
    }
    if (count > 0) (*env)->GetFloatArrayRegion(env, arr, 0, count, vals);
    bool failed = jni_clear_exc(env);
    if (own_arr) jni_unref_local(env, arr);
    double total = 0.0;
    if (!failed) {
        for (jint i = 0; i < count; ++i) total += (double)vals[i];
    }
    if (vals != stack) free(vals);
    if (failed || !isfinite(total) || total < 0.0) return false;
    *out = (float)total;
    return true;
}

float blood_android_text_measure(
    BloodAndroidText *t, const uint8_t *text, uint64_t text_len, float size_pt,
    uint32_t face, const uint8_t *family, uint64_t family_len) {
    if (!valid_text_args(t, text, text_len, family, family_len)) return 0.0f;
    float pt = measure_size_normalize(t, size_pt);
    if (pt == 0.0f) return 0.0f;

    if (text_len > 0u && text_len <= BLOOD_TEXT_WIDTH_BYTES && family_len == 0u
        && t->mu_init && pthread_mutex_lock(&t->mu) == 0) {
        TextWidth *hit = width_slot(t, text, text_len, pt, face, family_len);
        if (hit != NULL && width_known(hit, text, text_len, pt, face)) {
            float known = hit->width;
            (void)pthread_mutex_unlock(&t->mu);
            return known;
        }
        (void)pthread_mutex_unlock(&t->mu);
    }

    JNIEnv *env = NULL;
    bool attached = false;
    if (!text_enter(t, &env, &attached)) return 0.0f;

    TextWidth *slot = width_slot(t, text, text_len, pt, face, family_len);
    if (slot != NULL && width_known(slot, text, text_len, pt, face)) {
        float known = slot->width;
        text_leave(t, attached);
        return known;
    }

    float width = 0.0f;
    if (apply_paint(t, env, pt, face, family, family_len, NULL, 0u)) {
        jsize utf16_len = 0;
        jstring jstr = jni_new_string_utf8(env, text, (size_t)text_len, &utf16_len);
        if (jstr != NULL) {
            float w = 0.0f;
            bool ok = paint_advance(t, env, jstr, utf16_len, &w);
            jni_unref_local(env, jstr);
            if (ok && isfinite(w) && w > 0.0f) width = w;
        }
    }
    if (slot != NULL && width > 0.0f) {
        slot->pt = pt;
        slot->width = width;
        slot->face = face;
        slot->len = (uint8_t)text_len;
        memcpy(slot->text, text, (size_t)text_len);
    }
    text_leave(t, attached);
    return width;
}

bool blood_android_text_font_metrics(
    BloodAndroidText *t, float size_pt, uint32_t face, float out[4]) {
    if (t == NULL || out == NULL) return false;
    float pt = measure_size_normalize(t, size_pt);
    if (pt == 0.0f) return false;

    uint32_t q = (uint32_t)(pt * 64.0f);
    uint32_t set = ((q ^ (q >> 6u)) ^ (face * 31u)) & (BLOOD_TEXT_METRICS_SETS - 1u);
    TextMetrics *base = &t->metrics[set * BLOOD_TEXT_METRICS_WAYS];
    if (t->mu_init && pthread_mutex_lock(&t->mu) == 0) {
        for (uint32_t w = 0u; w < BLOOD_TEXT_METRICS_WAYS; ++w) {
            if (base[w].pt == pt && base[w].face == face) {
                memcpy(out, base[w].values, sizeof(base[w].values));
                (void)pthread_mutex_unlock(&t->mu);
                return true;
            }
        }
        (void)pthread_mutex_unlock(&t->mu);
    }

    JNIEnv *env = NULL;
    bool attached = false;
    if (!text_enter(t, &env, &attached)) return false;

    TextMetrics *slot = NULL;
    for (uint32_t w = 0u; w < BLOOD_TEXT_METRICS_WAYS; ++w) {
        if (base[w].pt == pt && base[w].face == face) {
            memcpy(out, base[w].values, sizeof(base[w].values));
            text_leave(t, attached);
            return true;
        }
        if (slot == NULL && base[w].pt == 0.0f) slot = &base[w];
    }
    if (slot == NULL) {
        uint8_t hand = t->metrics_hand[set] & (BLOOD_TEXT_METRICS_WAYS - 1u);
        slot = &base[hand];
        t->metrics_hand[set] = (uint8_t)((hand + 1u) & (BLOOD_TEXT_METRICS_WAYS - 1u));
    }

    bool ok = false;
    if (!apply_paint(t, env, pt, face, NULL, 0u, NULL, 0u)) goto cleanup;
    (void)(*env)->CallFloatMethod(env, t->paint, t->paint_get_fm, t->fm);
    if (jni_clear_exc(env)) goto cleanup;
    jfloat raw_asc = (*env)->GetFloatField(env, t->fm, t->fm_ascent);
    jfloat raw_desc = (*env)->GetFloatField(env, t->fm, t->fm_descent);
    jfloat raw_lead = (*env)->GetFloatField(env, t->fm, t->fm_leading);
    if (jni_clear_exc(env) || !isfinite(raw_asc) || !isfinite(raw_desc) || !isfinite(raw_lead)) {
        goto cleanup;
    }
    (*env)->CallVoidMethod(
        env, t->paint, t->paint_get_text_bounds, t->cap_h_str, (jint)0, (jint)1, t->rect);
    if (jni_clear_exc(env)) goto cleanup;
    jint rtop = (*env)->GetIntField(env, t->rect, t->rect_top);
    jint rbot = (*env)->GetIntField(env, t->rect, t->rect_bottom);
    if (jni_clear_exc(env)) goto cleanup;

    float ascent = -raw_asc;
    float descent = fmaxf(raw_desc, 0.0f);
    float leading = fmaxf(raw_lead, 0.0f);
    float cap = (float)fmax((double)((int64_t)rbot - (int64_t)rtop), 0.0);
    if (isfinite(ascent) && ascent > 0.0f && isfinite(descent) && isfinite(leading) && isfinite(cap)) {
        out[0] = ascent; out[1] = descent; out[2] = leading; out[3] = cap;
        slot->pt = pt;
        slot->face = face;
        memcpy(slot->values, out, sizeof(slot->values));
        ok = true;
    }

cleanup:
    text_leave(t, attached);
    return ok;
}

// Reuse a per-handle grow-only ARGB_8888 Bitmap and Canvas (caller holds t->mu).
// Clears only [0, w_px) x [0, h_px) on reuse; newly created Bitmaps start transparent.
static bool text_ensure_scratch_surface(
    BloodAndroidText *t, JNIEnv *env, int32_t w_px, int32_t h_px,
    jobject *out_bmp, jobject *out_canvas) {
    if (w_px > BLOOD_TEXT_SCRATCH_MAX_W || h_px > BLOOD_TEXT_SCRATCH_MAX_H) return false;
    if (t->scratch_bmp != NULL && t->scratch_canvas != NULL
        && w_px <= t->scratch_w && h_px <= t->scratch_h) {
        (*env)->CallVoidMethod(
            env, t->scratch_canvas, t->canvas_draw_rect,
            (jfloat)0.0f, (jfloat)0.0f, (jfloat)w_px, (jfloat)h_px, t->clear_paint);
        if (jni_clear_exc(env)) return false;
        *out_bmp = t->scratch_bmp;
        *out_canvas = t->scratch_canvas;
        return true;
    }

    int32_t new_w = t->scratch_w > 0 ? t->scratch_w : 256;
    while (new_w < w_px) {
        new_w = new_w > BLOOD_TEXT_SCRATCH_MAX_W / 2 ? BLOOD_TEXT_SCRATCH_MAX_W : new_w * 2;
    }
    int32_t new_h = t->scratch_h > 0 ? t->scratch_h : 64;
    while (new_h < h_px) {
        new_h = new_h > BLOOD_TEXT_SCRATCH_MAX_H / 2 ? BLOOD_TEXT_SCRATCH_MAX_H : new_h * 2;
    }

    jobject bmp_local = (*env)->CallStaticObjectMethod(
        env, t->cls_bitmap, t->bmp_create, (jint)new_w, (jint)new_h, t->argb_8888);
    jobject bmp_global = jni_take_global(env, bmp_local);
    if (bmp_global == NULL) return false;

    if (t->scratch_canvas == NULL) {
        jobject canvas_local = (*env)->NewObject(env, t->cls_canvas, t->canvas_init, bmp_global);
        jobject canvas_global = jni_take_global(env, canvas_local);
        if (canvas_global == NULL) {
            (*env)->CallVoidMethod(env, bmp_global, t->bmp_recycle);
            (void)jni_clear_exc(env);
            jni_unref_global(env, bmp_global);
            return false;
        }
        t->scratch_canvas = canvas_global;
    } else {
        (*env)->CallVoidMethod(env, t->scratch_canvas, t->canvas_set_bitmap, bmp_global);
        if (jni_clear_exc(env)) {
            (*env)->CallVoidMethod(env, bmp_global, t->bmp_recycle);
            (void)jni_clear_exc(env);
            jni_unref_global(env, bmp_global);
            return false;
        }
    }

    // Recycle the previous bitmap only after Canvas points at the new one.
    if (t->scratch_bmp != NULL) {
        (*env)->CallVoidMethod(env, t->scratch_bmp, t->bmp_recycle);
        (void)jni_clear_exc(env);
        jni_unref_global(env, t->scratch_bmp);
    }
    t->scratch_bmp = bmp_global;
    t->scratch_w = new_w;
    t->scratch_h = new_h;
    *out_bmp = t->scratch_bmp;
    *out_canvas = t->scratch_canvas;
    return true;
}

static bool text_ensure_scratch_array(
    BloodAndroidText *t, JNIEnv *env, size_t total_px, jintArray *out_arr) {
    size_t max_cap = (size_t)BLOOD_TEXT_SCRATCH_MAX_PIXELS;
    if (total_px > max_cap) return false;
    if (t->scratch_arr != NULL && total_px <= t->scratch_arr_cap) {
        *out_arr = t->scratch_arr;
        return true;
    }
    size_t new_cap = t->scratch_arr_cap > 0u ? t->scratch_arr_cap : 16384u;
    while (new_cap < total_px) {
        new_cap = new_cap > max_cap / 2u ? max_cap : new_cap * 2u;
    }
    jintArray arr_local = (*env)->NewIntArray(env, (jsize)new_cap);
    jintArray arr_global = (jintArray)jni_take_global(env, arr_local);
    if (arr_global == NULL) return false;
    jni_unref_global(env, t->scratch_arr);
    t->scratch_arr = arr_global;
    t->scratch_arr_cap = new_cap;
    *out_arr = t->scratch_arr;
    return true;
}

// Pure-ASCII UTF-8 cannot contain color emoji (keycap sequences include
// U+FE0F/U+20E3, both >= 0x80), and Canvas.drawText receives a plain String
// with a single Paint color.
static bool text_is_ascii(const uint8_t *text, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        if (text[i] >= 0x80u) return false;
    }
    return true;
}

// Skia premultiplies with SkAlpha255To256 ((c * (a + 1)) >> 8) or truncating
// c * a / 255, and Bitmap.getPixels un-premultiplies back to straight sRGB.
// Each step can lose under 1 LSB, so |u - c| * a <= 510 (2 * 255) for every
// (c, a) in [0..255] x [1..255] (max 316/338 rounded, 498/506 truncated).
static bool text_pixel_is_color(uint32_t p, uint32_t ink, bool encoded) {
    uint32_t a = p >> 24;
    if (a == 0u || (p & 0xffffffu) == (ink & 0xffffffu)) return false;
    if (!encoded) return true;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        int delta = (int)((p >> shift) & 255u) - (int)((ink >> shift) & 255u);
        if (abs(delta) * (int)a > 510) return true;
    }
    return false;
}

bool blood_android_text_rasterize(
    BloodAndroidText *t, const uint8_t *text, uint64_t text_len, float size_pt,
    uint32_t face, const uint8_t *family, uint64_t family_len, float scale,
    uint32_t ink,
    BloodAndroidTextBitmap *out) {
    return blood_android_text_rasterize_locale(
        t, text, text_len, size_pt, face, family, family_len, NULL, 0u, scale, ink, out);
}

bool blood_android_text_rasterize_locale(
    BloodAndroidText *t, const uint8_t *text, uint64_t text_len, float size_pt,
    uint32_t face, const uint8_t *family, uint64_t family_len,
    const uint8_t *locale, uint64_t locale_len, float scale,
    uint32_t ink,
    BloodAndroidTextBitmap *out) {
    if (out != NULL) memset(out, 0, sizeof(*out));
    if (!valid_text_args(t, text, text_len, family, family_len) || out == NULL) return false;
    if (locale_len > 0u && locale == NULL) return false;
    if (!isfinite(scale) || !(scale > 0.0f)) return false;

    float pt = size_milli_quantize(size_pt);
    if (pt == 0.0f) return false;
    double px_size_d = (double)pt * (double)scale;
    if (!isfinite(px_size_d) || !(px_size_d > 0.0) || px_size_d > BLOOD_TEXT_MAX_PX_SIZE) {
        return false;
    }
    float px_size = (float)px_size_d;
    if (!(px_size > 0.0f) || !isfinite(px_size)) return false;

    JNIEnv *env = NULL;
    bool attached = false;
    if (!text_enter(t, &env, &attached)) return false;

    bool ok = false;
    bool own_surface = false, own_arr = false;
    jstring jstr = NULL;
    jobject bitmap = NULL, canvas = NULL;
    jintArray arr = NULL;
    uint32_t *argb = NULL;
    uint8_t *alpha = NULL;

    if (!apply_paint(t, env, px_size, face, family, family_len, locale, locale_len)) goto cleanup;
    jsize utf16_len = 0;
    jstr = jni_new_string_utf8(env, text, (size_t)text_len, &utf16_len);
    if (jstr == NULL || utf16_len <= 0) goto cleanup;

    float adv_px = 0.0f;
    if (!paint_advance(t, env, jstr, utf16_len, &adv_px) || !isfinite(adv_px)) goto cleanup;
    float adv_dp = (adv_px == 0.0f) ? 0.0f : (adv_px / scale);
    if (!isfinite(adv_dp) || adv_dp < 0.0f) goto cleanup;

    (void)(*env)->CallFloatMethod(env, t->paint, t->paint_get_fm, t->fm);
    if (jni_clear_exc(env)) goto cleanup;
    jfloat raw_asc = (*env)->GetFloatField(env, t->fm, t->fm_ascent);
    jfloat raw_desc = (*env)->GetFloatField(env, t->fm, t->fm_descent);
    if (jni_clear_exc(env) || !isfinite(raw_asc) || !isfinite(raw_desc)) goto cleanup;
    double asc_d = ceil(fmax(-(double)raw_asc, 0.0));
    double desc_d = ceil(fmax((double)raw_desc, 0.0));
    if (!isfinite(asc_d) || !isfinite(desc_d) || asc_d > 65536.0 || desc_d > 65536.0) goto cleanup;

    (*env)->CallVoidMethod(
        env, t->paint, t->paint_get_text_bounds, jstr, (jint)0, utf16_len, t->rect);
    if (jni_clear_exc(env)) goto cleanup;
    jint rl = (*env)->GetIntField(env, t->rect, t->rect_left);
    jint rt = (*env)->GetIntField(env, t->rect, t->rect_top);
    jint rr = (*env)->GetIntField(env, t->rect, t->rect_right);
    jint rb = (*env)->GetIntField(env, t->rect, t->rect_bottom);
    if (jni_clear_exc(env)) goto cleanup;

    int64_t min_x = rl < 0 ? (int64_t)rl : 0;
    int64_t adv_ceil = (adv_px > 65536.0f) ? 65537 : (int64_t)ceil((double)adv_px);
    int64_t max_x = (int64_t)rr > adv_ceil ? (int64_t)rr : adv_ceil;
    int64_t top_y = (int64_t)rt < -(int64_t)asc_d ? (int64_t)rt : -(int64_t)asc_d;
    int64_t bot_y = (int64_t)rb > (int64_t)desc_d ? (int64_t)rb : (int64_t)desc_d;
    int64_t w_px = max_x - min_x, h_px = bot_y - top_y;
    if (w_px <= 0 || h_px <= 0 || w_px > BLOOD_TEXT_MAX_PX_DIM || h_px > BLOOD_TEXT_MAX_PX_DIM) {
        goto cleanup;
    }
    uint64_t total_px = (uint64_t)w_px * (uint64_t)h_px;
    if (total_px > BLOOD_TEXT_MAX_PIXELS) goto cleanup;
    int64_t baseline_y = -top_y;

    (*env)->CallVoidMethod(env, t->paint, t->paint_set_color, (jint)ink);
    if (jni_clear_exc(env)) goto cleanup;

    if (w_px <= BLOOD_TEXT_SCRATCH_MAX_W && h_px <= BLOOD_TEXT_SCRATCH_MAX_H) {
        if (!text_ensure_scratch_surface(t, env, (int32_t)w_px, (int32_t)h_px, &bitmap, &canvas)) {
            goto cleanup;
        }
    } else {
        jobject bmp_local = (*env)->CallStaticObjectMethod(
            env, t->cls_bitmap, t->bmp_create, (jint)w_px, (jint)h_px, t->argb_8888);
        if (jni_clear_exc(env) || bmp_local == NULL) { jni_unref_local(env, bmp_local); goto cleanup; }
        bitmap = bmp_local;
        own_surface = true;

        canvas = (*env)->NewObject(env, t->cls_canvas, t->canvas_init, bitmap);
        if (jni_clear_exc(env) || canvas == NULL) goto cleanup;
    }
    (*env)->CallVoidMethod(
        env, canvas, t->canvas_draw_text, jstr, (jfloat)(-min_x), (jfloat)baseline_y, t->paint);
    if (jni_clear_exc(env)) goto cleanup;

    if (total_px <= BLOOD_TEXT_SCRATCH_MAX_PIXELS) {
        if (!text_ensure_scratch_array(t, env, (size_t)total_px, &arr)) goto cleanup;
    } else {
        arr = (*env)->NewIntArray(env, (jsize)total_px);
        if (jni_clear_exc(env) || arr == NULL) { jni_unref_local(env, arr); arr = NULL; goto cleanup; }
        own_arr = true;
    }
    (*env)->CallVoidMethod(
        env, bitmap, t->bmp_get_pixels,
        arr, (jint)0, (jint)w_px, (jint)0, (jint)0, (jint)w_px, (jint)h_px);
    if (jni_clear_exc(env)) goto cleanup;

    // Compare premultiplied channels: getPixels rounds when undoing premultiplication.
    bool color = !t->encoded && ink != UINT32_MAX;
    if (!color) {
        bool probe_color = !text_is_ascii(text, (size_t)text_len);
        alpha = malloc((size_t)total_px);
        if (!alpha) goto cleanup;
        jint chunk[BLOOD_TEXT_PIXEL_CHUNK];
        for (size_t off = 0; off < total_px && !color;) {
            jsize n = (jsize)(total_px - off);
            if (n > BLOOD_TEXT_PIXEL_CHUNK) n = BLOOD_TEXT_PIXEL_CHUNK;
            (*env)->GetIntArrayRegion(env, arr, (jsize)off, n, chunk);
            if (jni_clear_exc(env)) goto cleanup;
            if (!probe_color) {
                for (jsize k = 0; k < n; ++k) {
                    alpha[off + (size_t)k] = (uint8_t)((uint32_t)chunk[k] >> 24);
                }
            } else {
                for (jsize k = 0; k < n; ++k) {
                    uint32_t p = (uint32_t)chunk[k];
                    alpha[off + (size_t)k] = (uint8_t)(p >> 24);
                    if (text_pixel_is_color(p, ink, t->encoded)) {
                        color = true;
                        break;
                    }
                }
            }
            off += (size_t)n;
        }
    }
    if (color) {
        free(alpha);
        alpha = NULL;
        argb = malloc((size_t)total_px * sizeof(*argb));
        if (!argb) goto cleanup;
        (*env)->GetIntArrayRegion(env, arr, 0, (jsize)total_px, (jint *)argb);
        if (jni_clear_exc(env)) goto cleanup;
    }

    out->width = (uint32_t)w_px;
    out->height = (uint32_t)h_px;
    out->offset_x = (int32_t)min_x;
    out->baseline_y = (int32_t)baseline_y;
    out->advance_dp = adv_dp;
    out->argb = argb;
    out->alpha = alpha;
    alpha = NULL;
    argb = NULL;
    ok = true;

cleanup:
    if (own_surface) {
        if (bitmap != NULL) {
            (*env)->CallVoidMethod(env, bitmap, t->bmp_recycle);
            (void)jni_clear_exc(env);
        }
        jni_unref_local(env, canvas);
        jni_unref_local(env, bitmap);
    }
    if (own_arr) jni_unref_local(env, arr);
    jni_unref_local(env, jstr);
    free(alpha);
    free(argb);
    text_leave(t, attached);
    return ok;
}

void blood_android_text_free_bitmap(BloodAndroidTextBitmap *bmp) {
    if (bmp == NULL) return;
    free(bmp->alpha);
    free(bmp->argb);
    memset(bmp, 0, sizeof(*bmp));
}
