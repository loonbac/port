// Host-runnable C23 unit tests for the Android JNI text backend (-DTEST_ANDROID_TEXT),
// Vulkan text pass (-DTEST_VK_TEXT), and renderer present/resize/metrics paths
// (-DTEST_VK_RENDERER).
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

#if defined(TEST_ANDROID_TEXT)

#include <math.h>
#include <stdarg.h>
#include <jni.h>

// Minimal host JNI implementation. The fake Paint models Android's non-linear hinted
// advances without LINEAR_TEXT_FLAG and exact size-proportional advances with it.
typedef struct FakeObject FakeObject;
typedef FakeObject *jobject;
typedef jobject jclass;
typedef jobject jstring;
typedef jobject jintArray;
typedef jobject jfloatArray;
typedef jobject jbyteArray;
typedef jobject jbooleanArray;
typedef int8_t jbyte;
typedef int32_t jint;
typedef int64_t jlong;
typedef int32_t jsize;
typedef uint16_t jchar;
typedef float jfloat;
typedef uint8_t jboolean;
typedef struct _jmethodID *jmethodID;
typedef struct _jfieldID *jfieldID;
typedef struct {
    const char *name;
    const char *signature;
    void *fnPtr;
} JNINativeMethod;
typedef const struct JNINativeInterface_ *JNIEnv;

#define JNI_FALSE 0u
#define JNI_TRUE 1u
#define JNI_OK 0
#define JNI_ERR (-1)
#define JNI_EDETACHED (-2)
#define JNI_ABORT 2
#define JNI_VERSION_1_6 0x00010006

struct JNIInvokeInterface_ {
    jint (*GetEnv)(JavaVM *, void **, jint);
    jint (*AttachCurrentThread)(JavaVM *, JNIEnv **, void *);
    jint (*DetachCurrentThread)(JavaVM *);
};

struct JNINativeInterface_ {
    jint (*PushLocalFrame)(JNIEnv *, jint);
    jobject (*PopLocalFrame)(JNIEnv *, jobject);
    jint (*CallIntMethod)(JNIEnv *, jobject, jmethodID, ...);
    jboolean (*ExceptionCheck)(JNIEnv *);
    void (*ExceptionClear)(JNIEnv *);
    void (*DeleteLocalRef)(JNIEnv *, jobject);
    void (*DeleteGlobalRef)(JNIEnv *, jobject);
    jobject (*NewGlobalRef)(JNIEnv *, jobject);
    jclass (*FindClass)(JNIEnv *, const char *);
    jstring (*NewString)(JNIEnv *, const jchar *, jsize);
    jmethodID (*GetMethodID)(JNIEnv *, jclass, const char *, const char *);
    jmethodID (*GetStaticMethodID)(JNIEnv *, jclass, const char *, const char *);
    jfieldID (*GetFieldID)(JNIEnv *, jclass, const char *, const char *);
    jfieldID (*GetStaticFieldID)(JNIEnv *, jclass, const char *, const char *);
    jobject (*NewObject)(JNIEnv *, jclass, jmethodID, ...);
    void (*CallVoidMethod)(JNIEnv *, jobject, jmethodID, ...);
    jobject (*CallObjectMethod)(JNIEnv *, jobject, jmethodID, ...);
    jobject (*CallStaticObjectMethod)(JNIEnv *, jclass, jmethodID, ...);
    jfloat (*CallFloatMethod)(JNIEnv *, jobject, jmethodID, ...);
    jobject (*GetStaticObjectField)(JNIEnv *, jclass, jfieldID);
    jboolean (*IsSameObject)(JNIEnv *, jobject, jobject);
    jfloat (*GetFloatField)(JNIEnv *, jobject, jfieldID);
    jint (*GetIntField)(JNIEnv *, jobject, jfieldID);
    jintArray (*NewIntArray)(JNIEnv *, jsize);
    void (*GetIntArrayRegion)(JNIEnv *, jintArray, jsize, jsize, jint *);
    jfloatArray (*NewFloatArray)(JNIEnv *, jsize);
    void (*GetFloatArrayRegion)(JNIEnv *, jfloatArray, jsize, jsize, jfloat *);
    jobject (*NewLocalRef)(JNIEnv *, jobject);
    jclass (*GetObjectClass)(JNIEnv *, jobject);
    jstring (*NewStringUTF)(JNIEnv *, const char *);
    jboolean (*CallBooleanMethod)(JNIEnv *, jobject, jmethodID, ...);
    jsize (*GetArrayLength)(JNIEnv *, jobject);
    jbyte *(*GetByteArrayElements)(JNIEnv *, jbyteArray, jboolean *);
    void (*ReleaseByteArrayElements)(JNIEnv *, jbyteArray, jbyte *, jint);
    jbyteArray (*NewByteArray)(JNIEnv *, jsize);
    void (*SetByteArrayRegion)(JNIEnv *, jbyteArray, jsize, jsize, const jbyte *);
    void (*GetBooleanArrayRegion)(JNIEnv *, jbooleanArray, jsize, jsize, jboolean *);
    void (*SetBooleanArrayRegion)(JNIEnv *, jbooleanArray, jsize, jsize, const jboolean *);
    jint (*MonitorEnter)(JNIEnv *, jobject);
    jint (*MonitorExit)(JNIEnv *, jobject);
    jint (*RegisterNatives)(JNIEnv *, jclass, const JNINativeMethod *, jint);
};

#include "text_android.h"
#include "text_android.c"
#include "text_atlas_android.h"
#include "../../ui_clips.h"

static bool g_fail_atlas_malloc = false;
static void *test_atlas_malloc(size_t size) {
    if (g_fail_atlas_malloc) return NULL;
    return malloc(size);
}
#define malloc test_atlas_malloc
#include "text_atlas_android.c"
#undef malloc

typedef enum FakeKind {
    FK_CLASS,
    FK_PAINT,
    FK_FONT_METRICS,
    FK_TYPEFACE,
    FK_RECT,
    FK_BITMAP,
    FK_CONFIG,
    FK_CANVAS,
    FK_STRING,
    FK_INT_ARRAY,
    FK_FLOAT_ARRAY,
    FK_XFERMODE,
    FK_LOCALE_LIST,
} FakeKind;

typedef enum FakeMethod {
    FM_PAINT_INIT = 1,
    FM_PAINT_SET_COLOR,
    FM_PAINT_SET_TEXT_SIZE,
    FM_PAINT_SET_SPACING,
    FM_PAINT_SET_TYPEFACE,
    FM_PAINT_SET_FEATURES,
    FM_PAINT_MEASURE_TEXT,
    FM_PAINT_GET_TEXT_WIDTHS,
    FM_PAINT_GET_FONT_METRICS,
    FM_PAINT_GET_TEXT_BOUNDS,
    FM_FONT_METRICS_INIT,
    FM_TYPEFACE_CREATE_WEIGHT,
    FM_TYPEFACE_CREATE_FAMILY,
    FM_RECT_INIT,
    FM_BITMAP_CREATE,
    FM_BITMAP_GET_PIXELS,
    FM_BITMAP_RECYCLE,
    FM_CANVAS_INIT,
    FM_CANVAS_SET_BITMAP,
    FM_CANVAS_DRAW_RECT,
    FM_CANVAS_DRAW_TEXT,
    FM_PAINT_SET_XFERMODE,
    FM_XFERMODE_INIT,
    FM_PAINT_SET_TEXT_LOCALES,
    FM_LL_FOR_TAGS,
    FM_LL_GET_DEFAULT,
    FM_LL_SIZE,
} FakeMethod;

typedef enum FakeField {
    FF_ASCENT = 1,
    FF_DESCENT,
    FF_LEADING,
    FF_TF_DEFAULT,
    FF_TF_SANS_SERIF,
    FF_TF_MONOSPACE,
    FF_RECT_LEFT,
    FF_RECT_TOP,
    FF_RECT_RIGHT,
    FF_RECT_BOTTOM,
    FF_CONFIG_ARGB_8888,
    FF_PD_CLEAR,
} FakeField;

struct FakeObject {
    FakeKind kind;
    uint32_t refs;
    bool immortal;
    union {
        struct { jint flags; float size; bool clear; } paint;
        struct { jfloat ascent, descent, leading; } metrics;
        struct { jint left, top, right, bottom; } rect;
        struct { jint width, height; jint *pixels; bool recycled; } bitmap;
        struct { FakeObject *bitmap; } canvas;
        struct { jsize len; char ascii[80]; } string;
        struct { jsize len; jint *values; } array;
        struct { jsize len; jfloat *values; } farray;
        struct { jint size; char tag[80]; } locales;
    } as;
};

static FakeObject g_paint_class = { .kind = FK_CLASS, .immortal = true };
static FakeObject g_metrics_class = { .kind = FK_CLASS, .immortal = true };
static FakeObject g_typeface_class = { .kind = FK_CLASS, .immortal = true };
static FakeObject g_rect_class = { .kind = FK_CLASS, .immortal = true };
static FakeObject g_bitmap_class = { .kind = FK_CLASS, .immortal = true };
static FakeObject g_config_class = { .kind = FK_CLASS, .immortal = true };
static FakeObject g_canvas_class = { .kind = FK_CLASS, .immortal = true };
static FakeObject g_default_typeface = { .kind = FK_TYPEFACE, .immortal = true };
static FakeObject g_sans_typeface = { .kind = FK_TYPEFACE, .immortal = true };
static FakeObject g_mono_typeface = { .kind = FK_TYPEFACE, .immortal = true };
static FakeObject g_argb_config = { .kind = FK_CONFIG, .immortal = true };
static FakeObject g_pd_mode_class = { .kind = FK_CLASS, .immortal = true };
static FakeObject g_pd_xfer_class = { .kind = FK_CLASS, .immortal = true };
static FakeObject g_pd_clear = { .kind = FK_CONFIG, .immortal = true };
static FakeObject g_locale_list_class = { .kind = FK_CLASS, .immortal = true };
static FakeObject *g_fake_paint = NULL;
static int g_ll_find_calls = 0;
static int g_ll_for_tags_calls = 0;
static int g_ll_get_default_calls = 0;
static int g_set_locales_calls = 0;
static bool g_ll_throw_next = false;
static bool g_ll_empty_next = false;
static char g_active_locale[80] = "default";
static JNIEnv g_fake_env;
static jint g_created_paint_flags = 0;
static jint g_bounds_left = 0;
static jint g_bounds_right_overhang = 0;
static int g_last_ink_x = -1;
static jint g_ink_rgb = 0xffffff;
static int g_live_objects = 0;
static int g_width_calls = 0;
static int g_metrics_calls = 0;
static int g_bitmap_creates = 0;
static int g_bitmap_recycles = 0;
static int g_canvas_creates = 0;
static int g_int_array_creates = 0;
static int g_draw_rect_clears = 0;
static int g_recycled_use = 0;
static int g_call_with_exc = 0;
static bool g_pending_exc = false;

static FakeObject *fake_new(FakeKind kind) {
    FakeObject *o = (FakeObject *)calloc(1u, sizeof(*o));
    if (o == NULL) return NULL;
    o->kind = kind;
    o->refs = 1u;
    g_live_objects++;
    return o;
}

static void fake_delete(JNIEnv *env, jobject obj) {
    (void)env;
    if (obj == NULL || obj->immortal) return;
    if (obj->refs > 1u) {
        obj->refs--;
        return;
    }
    if (obj->kind == FK_BITMAP) free(obj->as.bitmap.pixels);
    if (obj->kind == FK_INT_ARRAY) free(obj->as.array.values);
    if (obj->kind == FK_FLOAT_ARRAY) free(obj->as.farray.values);
    free(obj);
    g_live_objects--;
}

static jboolean fake_ExceptionCheck(JNIEnv *env) {
    (void)env;
    return g_pending_exc ? 1u : JNI_FALSE;
}

static void fake_ExceptionClear(JNIEnv *env) {
    (void)env;
    g_pending_exc = false;
}

static jobject fake_NewGlobalRef(JNIEnv *env, jobject obj) {
    (void)env;
    if (obj != NULL && !obj->immortal) obj->refs++;
    return obj;
}

static jclass fake_FindClass(JNIEnv *env, const char *name) {
    (void)env;
    if (strcmp(name, "android/graphics/Paint") == 0) return &g_paint_class;
    if (strcmp(name, "android/graphics/Paint$FontMetrics") == 0) return &g_metrics_class;
    if (strcmp(name, "android/graphics/Typeface") == 0) return &g_typeface_class;
    if (strcmp(name, "android/graphics/Rect") == 0) return &g_rect_class;
    if (strcmp(name, "android/graphics/Bitmap") == 0) return &g_bitmap_class;
    if (strcmp(name, "android/graphics/Bitmap$Config") == 0) return &g_config_class;
    if (strcmp(name, "android/graphics/Canvas") == 0) return &g_canvas_class;
    if (strcmp(name, "android/graphics/PorterDuff$Mode") == 0) return &g_pd_mode_class;
    if (strcmp(name, "android/graphics/PorterDuffXfermode") == 0) return &g_pd_xfer_class;
    if (strcmp(name, "android/os/LocaleList") == 0) {
        g_ll_find_calls++;
        return &g_locale_list_class;
    }
    return NULL;
}

static jstring fake_NewString(JNIEnv *env, const jchar *chars, jsize len) {
    (void)env;
    FakeObject *s = fake_new(FK_STRING);
    if (s != NULL) {
        s->as.string.len = len;
        jsize copy = len < (jsize)(sizeof(s->as.string.ascii) - 1u)
            ? len : (jsize)(sizeof(s->as.string.ascii) - 1u);
        for (jsize i = 0; i < copy; ++i) {
            s->as.string.ascii[i] = chars[i] < 0x80u ? (char)chars[i] : '?';
        }
        s->as.string.ascii[copy] = '\0';
    }
    return s;
}

static jmethodID fake_GetMethodID(
    JNIEnv *env, jclass cls, const char *name, const char *sig) {
    (void)env;
    (void)cls;
    (void)sig;
    FakeMethod id = 0;
    if (strcmp(name, "<init>") == 0 && strcmp(sig, "(I)V") == 0) id = FM_PAINT_INIT;
    else if (strcmp(name, "<init>") == 0 && strcmp(sig, "()V") == 0 && cls == &g_metrics_class) id = FM_FONT_METRICS_INIT;
    else if (strcmp(name, "<init>") == 0 && strcmp(sig, "()V") == 0 && cls == &g_rect_class) id = FM_RECT_INIT;
    else if (strcmp(name, "<init>") == 0 && cls == &g_pd_xfer_class) id = FM_XFERMODE_INIT;
    else if (strcmp(name, "<init>") == 0) id = FM_CANVAS_INIT;
    else if (strcmp(name, "setColor") == 0) id = FM_PAINT_SET_COLOR;
    else if (strcmp(name, "setLetterSpacing") == 0) id = FM_PAINT_SET_SPACING;
    else if (strcmp(name, "setTextSize") == 0) id = FM_PAINT_SET_TEXT_SIZE;
    else if (strcmp(name, "setTypeface") == 0) id = FM_PAINT_SET_TYPEFACE;
    else if (strcmp(name, "setFontFeatureSettings") == 0) id = FM_PAINT_SET_FEATURES;
    else if (strcmp(name, "measureText") == 0) id = FM_PAINT_MEASURE_TEXT;
    else if (strcmp(name, "getTextWidths") == 0) id = FM_PAINT_GET_TEXT_WIDTHS;
    else if (strcmp(name, "getFontMetrics") == 0) id = FM_PAINT_GET_FONT_METRICS;
    else if (strcmp(name, "getTextBounds") == 0) id = FM_PAINT_GET_TEXT_BOUNDS;
    else if (strcmp(name, "getPixels") == 0) id = FM_BITMAP_GET_PIXELS;
    else if (strcmp(name, "recycle") == 0) id = FM_BITMAP_RECYCLE;
    else if (strcmp(name, "setBitmap") == 0) id = FM_CANVAS_SET_BITMAP;
    else if (strcmp(name, "drawRect") == 0) id = FM_CANVAS_DRAW_RECT;
    else if (strcmp(name, "drawText") == 0) id = FM_CANVAS_DRAW_TEXT;
    else if (strcmp(name, "setXfermode") == 0) id = FM_PAINT_SET_XFERMODE;
    else if (strcmp(name, "setTextLocales") == 0
             && strcmp(sig, "(Landroid/os/LocaleList;)V") == 0) id = FM_PAINT_SET_TEXT_LOCALES;
    else if (strcmp(name, "size") == 0 && cls == &g_locale_list_class
             && strcmp(sig, "()I") == 0) id = FM_LL_SIZE;
    return (jmethodID)(uintptr_t)id;
}

static jmethodID fake_GetStaticMethodID(
    JNIEnv *env, jclass cls, const char *name, const char *sig) {
    (void)env;
    if (cls == &g_locale_list_class) {
        if (strcmp(name, "forLanguageTags") == 0
            && strcmp(sig, "(Ljava/lang/String;)Landroid/os/LocaleList;") == 0) {
            return (jmethodID)(uintptr_t)FM_LL_FOR_TAGS;
        }
        if (strcmp(name, "getDefault") == 0
            && strcmp(sig, "()Landroid/os/LocaleList;") == 0) {
            return (jmethodID)(uintptr_t)FM_LL_GET_DEFAULT;
        }
        return NULL;
    }
    FakeMethod id = strcmp(sig, "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;") == 0
        ? FM_BITMAP_CREATE
        : (strstr(sig, "Ljava/lang/String;") != NULL ? FM_TYPEFACE_CREATE_FAMILY : FM_TYPEFACE_CREATE_WEIGHT);
    return (jmethodID)(uintptr_t)id;
}

static jfieldID fake_GetFieldID(
    JNIEnv *env, jclass cls, const char *name, const char *sig) {
    (void)env;
    (void)cls;
    (void)sig;
    FakeField id = 0;
    if (strcmp(name, "ascent") == 0) id = FF_ASCENT;
    else if (strcmp(name, "descent") == 0) id = FF_DESCENT;
    else if (strcmp(name, "leading") == 0) id = FF_LEADING;
    else if (strcmp(name, "left") == 0) id = FF_RECT_LEFT;
    else if (strcmp(name, "top") == 0) id = FF_RECT_TOP;
    else if (strcmp(name, "right") == 0) id = FF_RECT_RIGHT;
    else if (strcmp(name, "bottom") == 0) id = FF_RECT_BOTTOM;
    return (jfieldID)(uintptr_t)id;
}

static jfieldID fake_GetStaticFieldID(
    JNIEnv *env, jclass cls, const char *name, const char *sig) {
    (void)env;
    (void)cls;
    (void)sig;
    FakeField id = 0;
    if (strcmp(name, "DEFAULT") == 0) id = FF_TF_DEFAULT;
    else if (strcmp(name, "SANS_SERIF") == 0) id = FF_TF_SANS_SERIF;
    else if (strcmp(name, "MONOSPACE") == 0) id = FF_TF_MONOSPACE;
    else if (strcmp(name, "ARGB_8888") == 0) id = FF_CONFIG_ARGB_8888;
    else if (strcmp(name, "CLEAR") == 0) id = FF_PD_CLEAR;
    return (jfieldID)(uintptr_t)id;
}

static jobject fake_NewObject(JNIEnv *env, jclass cls, jmethodID mid, ...) {
    (void)env;
    (void)cls;
    va_list ap;
    va_start(ap, mid);
    FakeObject *o = NULL;
    switch ((FakeMethod)(uintptr_t)mid) {
        case FM_PAINT_INIT:
            o = fake_new(FK_PAINT);
            if (o != NULL) {
                o->as.paint.flags = va_arg(ap, jint);
                o->as.paint.size = 1.0f;
                g_created_paint_flags = o->as.paint.flags;
                g_fake_paint = o;
            }
            break;
        case FM_FONT_METRICS_INIT: o = fake_new(FK_FONT_METRICS); break;
        case FM_RECT_INIT: o = fake_new(FK_RECT); break;
        case FM_CANVAS_INIT:
            o = fake_new(FK_CANVAS);
            if (o != NULL) {
                o->as.canvas.bitmap = va_arg(ap, FakeObject *);
                g_canvas_creates++;
            }
            break;
        case FM_XFERMODE_INIT:
            (void)va_arg(ap, FakeObject *);
            o = fake_new(FK_XFERMODE);
            break;
        default: break;
    }
    va_end(ap);
    return o;
}

static float fake_measure(const FakeObject *paint, const FakeObject *string) {
    float per_glyph = paint->as.paint.size * 0.52f;
    if ((paint->as.paint.flags & BLOOD_PAINT_LINEAR_TEXT_FLAG) == 0) {
        per_glyph = roundf(per_glyph);
    }
    return per_glyph * (float)string->as.string.len;
}

static void fake_text_bounds(const FakeObject *paint, const FakeObject *string, FakeObject *rect) {
    rect->as.rect.left = g_bounds_left;
    rect->as.rect.top = (jint)-ceilf(paint->as.paint.size * 0.75f);
    rect->as.rect.right = (jint)ceilf(fake_measure(paint, string)) + g_bounds_right_overhang;
    rect->as.rect.bottom = (jint)ceilf(paint->as.paint.size * 0.25f);
}

static jobject fake_CallStaticObjectMethod(JNIEnv *env, jclass cls, jmethodID mid, ...) {
    (void)env;
    (void)cls;
    va_list ap;
    va_start(ap, mid);
    FakeObject *o = NULL;
    if ((FakeMethod)(uintptr_t)mid == FM_BITMAP_CREATE) {
        jint width = va_arg(ap, jint);
        jint height = va_arg(ap, jint);
        (void)va_arg(ap, jobject);
        o = fake_new(FK_BITMAP);
        if (o != NULL) {
            g_bitmap_creates++;
            o->as.bitmap.width = width;
            o->as.bitmap.height = height;
            o->as.bitmap.pixels = (jint *)calloc((size_t)width * (size_t)height, sizeof(jint));
            if (o->as.bitmap.pixels == NULL) {
                fake_delete(env, o);
                o = NULL;
            }
        }
    } else if ((FakeMethod)(uintptr_t)mid == FM_LL_FOR_TAGS) {
        FakeObject *tag = va_arg(ap, FakeObject *);
        if (g_pending_exc) g_call_with_exc++;
        g_ll_for_tags_calls++;
        if (g_ll_throw_next) {
            g_ll_throw_next = false;
            g_pending_exc = true;
        } else {
            o = fake_new(FK_LOCALE_LIST);
            if (o != NULL) {
                o->as.locales.size = g_ll_empty_next ? 0 : 1;
                g_ll_empty_next = false;
                snprintf(o->as.locales.tag, sizeof(o->as.locales.tag), "%s",
                         tag != NULL ? tag->as.string.ascii : "");
            }
        }
    } else if ((FakeMethod)(uintptr_t)mid == FM_LL_GET_DEFAULT) {
        if (g_pending_exc) g_call_with_exc++;
        g_ll_get_default_calls++;
        o = fake_new(FK_LOCALE_LIST);
        if (o != NULL) {
            o->as.locales.size = 1;
            snprintf(o->as.locales.tag, sizeof(o->as.locales.tag), "default");
        }
    } else {
        o = fake_new(FK_TYPEFACE);
    }
    va_end(ap);
    return o;
}

static jobject applied;
static int attempts;

static jint reject_frame(JNIEnv *env, jint capacity) {
    (void)env; (void)capacity;
    attempts++;
    return -1;
}

static jobject fake_CallObjectMethod(JNIEnv *env, jobject obj, jmethodID mid, ...) {
    (void)env;
    (void)obj;
    if ((uintptr_t)mid == FM_PAINT_SET_TYPEFACE) {
        va_list ap;
        va_start(ap, mid);
        applied = va_arg(ap, jobject);
        va_end(ap);
    } else if ((uintptr_t)mid == FM_PAINT_SET_XFERMODE) {
        obj->as.paint.clear = true;
        return NULL;
    }
    return &g_default_typeface;
}

static jobject fake_GetStaticObjectField(JNIEnv *env, jclass cls, jfieldID fid) {
    (void)env;
    (void)cls;
    switch ((FakeField)(uintptr_t)fid) {
        case FF_TF_DEFAULT: return &g_default_typeface;
        case FF_TF_SANS_SERIF: return &g_sans_typeface;
        case FF_TF_MONOSPACE: return &g_mono_typeface;
        case FF_CONFIG_ARGB_8888: return &g_argb_config;
        case FF_PD_CLEAR: return &g_pd_clear;
        default: return NULL;
    }
}

static jboolean fake_IsSameObject(JNIEnv *env, jobject a, jobject b) {
    (void)env;
    return a == b ? 1u : JNI_FALSE;
}

static void fake_draw_text(FakeObject *canvas, jstring string, float x, FakeObject *paint) {
    FakeObject *bitmap = canvas->as.canvas.bitmap;
    if (bitmap == NULL || bitmap->as.bitmap.recycled) { g_recycled_use++; return; }
    FakeObject bounds = { .kind = FK_RECT };
    fake_text_bounds(paint, string, &bounds);
    int x0 = (int)floorf(x + (float)bounds.as.rect.left);
    int x1 = (int)ceilf(x + (float)bounds.as.rect.right);
    g_last_ink_x = x1 - 1;
    int clipped_x0 = x0 < 0 ? 0 : x0;
    int clipped_x1 = x1 > bitmap->as.bitmap.width ? bitmap->as.bitmap.width : x1;
    for (jint y = 0; y < bitmap->as.bitmap.height; ++y) {
        for (int px = clipped_x0; px < clipped_x1; ++px) {
            jint alpha = px == x1 - 1 ? 0x20000000 : 0x40000000;
            bitmap->as.bitmap.pixels[(size_t)y * (size_t)bitmap->as.bitmap.width + (size_t)px] = alpha | g_ink_rgb;
        }
    }
}

static float g_spacing;
static jstring g_features;
static void fake_CallVoidMethod(JNIEnv *env, jobject obj, jmethodID mid, ...) {
    (void)env;
    if (g_pending_exc) g_call_with_exc++;
    va_list ap;
    va_start(ap, mid);
    switch ((FakeMethod)(uintptr_t)mid) {
        case FM_PAINT_SET_FEATURES:
            g_features = va_arg(ap, jstring);
            break;
        case FM_PAINT_SET_SPACING:
            g_spacing = (float)va_arg(ap, double);
            break;
        case FM_PAINT_SET_TEXT_SIZE:
            obj->as.paint.size = (float)va_arg(ap, double);
            break;
        case FM_PAINT_SET_TEXT_LOCALES: {
            FakeObject *ll = va_arg(ap, FakeObject *);
            g_set_locales_calls++;
            if (ll == NULL || ll->kind != FK_LOCALE_LIST || ll->as.locales.size <= 0) {
                g_pending_exc = true;
            } else {
                snprintf(g_active_locale, sizeof(g_active_locale), "%s", ll->as.locales.tag);
            }
            break;
        }
        case FM_PAINT_GET_TEXT_BOUNDS: {
            FakeObject *string = va_arg(ap, FakeObject *);
            (void)va_arg(ap, jint);
            (void)va_arg(ap, jint);
            FakeObject *rect = va_arg(ap, FakeObject *);
            fake_text_bounds(obj, string, rect);
            break;
        }
        case FM_CANVAS_DRAW_TEXT: {
            FakeObject *string = va_arg(ap, FakeObject *);
            float x = (float)va_arg(ap, double);
            (void)va_arg(ap, double);
            FakeObject *paint = va_arg(ap, FakeObject *);
            fake_draw_text(obj, string, x, paint);
            break;
        }
        case FM_CANVAS_SET_BITMAP:
            obj->as.canvas.bitmap = va_arg(ap, FakeObject *);
            break;
        case FM_CANVAS_DRAW_RECT: {
            int x0 = (int)va_arg(ap, double);
            int y0 = (int)va_arg(ap, double);
            int x1 = (int)va_arg(ap, double);
            int y1 = (int)va_arg(ap, double);
            FakeObject *paint = va_arg(ap, FakeObject *);
            FakeObject *bmp = obj->as.canvas.bitmap;
            if (bmp == NULL || bmp->as.bitmap.recycled) { g_recycled_use++; break; }
            if (paint != NULL && paint->as.paint.clear) {
                if (x0 < 0) x0 = 0;
                if (y0 < 0) y0 = 0;
                if (x1 > bmp->as.bitmap.width) x1 = bmp->as.bitmap.width;
                if (y1 > bmp->as.bitmap.height) y1 = bmp->as.bitmap.height;
                if (x1 > x0) {
                    for (int row = y0; row < y1; ++row) {
                        memset(bmp->as.bitmap.pixels + (size_t)row * (size_t)bmp->as.bitmap.width + (size_t)x0,
                               0, (size_t)(x1 - x0) * sizeof(jint));
                    }
                }
                g_draw_rect_clears++;
            }
            break;
        }
        case FM_BITMAP_RECYCLE:
            if (obj->as.bitmap.recycled) g_recycled_use++;
            obj->as.bitmap.recycled = true;
            g_bitmap_recycles++;
            break;
        case FM_BITMAP_GET_PIXELS: {
            if (obj->as.bitmap.recycled) { g_recycled_use++; break; }
            FakeObject *array = va_arg(ap, FakeObject *);
            jint offset = va_arg(ap, jint);
            jint stride = va_arg(ap, jint);
            (void)va_arg(ap, jint);
            jint y = va_arg(ap, jint);
            jint width = va_arg(ap, jint);
            jint height = va_arg(ap, jint);
            for (jint row = 0; row < height; ++row) {
                for (jint col = 0; col < width; ++col) {
                    array->as.array.values[offset + row * stride + col]
                        = obj->as.bitmap.pixels[(y + row) * obj->as.bitmap.width + col];
                }
            }
            break;
        }
        default: break;
    }
    va_end(ap);
}

static jfloat fake_CallFloatMethod(JNIEnv *env, jobject obj, jmethodID mid, ...) {
    (void)env;
    va_list ap;
    va_start(ap, mid);
    jfloat result = 0.0f;
    if ((FakeMethod)(uintptr_t)mid == FM_PAINT_MEASURE_TEXT) {
        FakeObject *string = va_arg(ap, FakeObject *);
        g_width_calls++;
        // Real Android Paint.measureText rounds the total advance up.
        result = ceilf(fake_measure(obj, string));
    } else if ((FakeMethod)(uintptr_t)mid == FM_PAINT_GET_FONT_METRICS) {
        g_metrics_calls++;
        FakeObject *metrics = va_arg(ap, FakeObject *);
        metrics->as.metrics.ascent = -obj->as.paint.size * 0.8f;
        metrics->as.metrics.descent = obj->as.paint.size * 0.2f;
        metrics->as.metrics.leading = 0.0f;
    }
    va_end(ap);
    return result;
}

static jfloat fake_GetFloatField(JNIEnv *env, jobject obj, jfieldID fid) {
    (void)env;
    switch ((FakeField)(uintptr_t)fid) {
        case FF_ASCENT: return obj->as.metrics.ascent;
        case FF_DESCENT: return obj->as.metrics.descent;
        case FF_LEADING: return obj->as.metrics.leading;
        default: return 0.0f;
    }
}

static jint fake_GetIntField(JNIEnv *env, jobject obj, jfieldID fid) {
    (void)env;
    switch ((FakeField)(uintptr_t)fid) {
        case FF_RECT_LEFT: return obj->as.rect.left;
        case FF_RECT_TOP: return obj->as.rect.top;
        case FF_RECT_RIGHT: return obj->as.rect.right;
        case FF_RECT_BOTTOM: return obj->as.rect.bottom;
        default: return 0;
    }
}

static jintArray fake_NewIntArray(JNIEnv *env, jsize len) {
    (void)env;
    FakeObject *array = fake_new(FK_INT_ARRAY);
    if (array == NULL) return NULL;
    g_int_array_creates++;
    array->as.array.len = len;
    array->as.array.values = (jint *)calloc((size_t)len, sizeof(jint));
    if (array->as.array.values == NULL) {
        fake_delete(env, array);
        return NULL;
    }
    return array;
}

static void fake_GetIntArrayRegion(
    JNIEnv *env, jintArray array, jsize start, jsize len, jint *out) {
    (void)env;
    memcpy(out, array->as.array.values + start, (size_t)len * sizeof(jint));
}

static jint fake_CallIntMethod(JNIEnv *env, jobject obj, jmethodID mid, ...) {
    (void)env;
    if (g_pending_exc) g_call_with_exc++;
    if ((FakeMethod)(uintptr_t)mid == FM_LL_SIZE) {
        return (obj != NULL && obj->kind == FK_LOCALE_LIST) ? obj->as.locales.size : 0;
    }
    if ((FakeMethod)(uintptr_t)mid != FM_PAINT_GET_TEXT_WIDTHS) return 0;
    va_list ap;
    va_start(ap, mid);
    FakeObject *string = va_arg(ap, FakeObject *);
    FakeObject *array = va_arg(ap, FakeObject *);
    va_end(ap);
    g_width_calls++;
    jsize len = string->as.string.len;
    if (len > array->as.farray.len) len = array->as.farray.len;
    float per_glyph = len > 0 ? fake_measure(obj, string) / (float)string->as.string.len : 0.0f;
    for (jsize i = 0; i < len; ++i) array->as.farray.values[i] = per_glyph;
    return len;
}

static jfloatArray fake_NewFloatArray(JNIEnv *env, jsize len) {
    (void)env;
    FakeObject *array = fake_new(FK_FLOAT_ARRAY);
    if (array == NULL) return NULL;
    array->as.farray.len = len;
    array->as.farray.values = (jfloat *)calloc((size_t)len, sizeof(jfloat));
    if (array->as.farray.values == NULL) {
        fake_delete(env, array);
        return NULL;
    }
    return array;
}

static void fake_GetFloatArrayRegion(
    JNIEnv *env, jfloatArray array, jsize start, jsize len, jfloat *out) {
    (void)env;
    memcpy(out, array->as.farray.values + start, (size_t)len * sizeof(jfloat));
}

static jint fake_GetEnv(JavaVM *vm, void **out, jint version) {
    (void)vm;
    (void)version;
    *out = &g_fake_env;
    return JNI_OK;
}

static jint fake_AttachCurrentThread(JavaVM *vm, JNIEnv **out, void *args) {
    (void)vm;
    (void)args;
    *out = &g_fake_env;
    return JNI_OK;
}

static jint fake_DetachCurrentThread(JavaVM *vm) {
    (void)vm;
    return JNI_OK;
}

static const struct JNINativeInterface_ g_fake_env_table = {
    .ExceptionCheck = fake_ExceptionCheck,
    .ExceptionClear = fake_ExceptionClear,
    .DeleteLocalRef = fake_delete,
    .DeleteGlobalRef = fake_delete,
    .NewGlobalRef = fake_NewGlobalRef,
    .PushLocalFrame = reject_frame,
    .FindClass = fake_FindClass,
    .NewString = fake_NewString,
    .GetMethodID = fake_GetMethodID,
    .GetStaticMethodID = fake_GetStaticMethodID,
    .GetFieldID = fake_GetFieldID,
    .GetStaticFieldID = fake_GetStaticFieldID,
    .NewObject = fake_NewObject,
    .CallVoidMethod = fake_CallVoidMethod,
    .CallObjectMethod = fake_CallObjectMethod,
    .CallStaticObjectMethod = fake_CallStaticObjectMethod,
    .CallIntMethod = fake_CallIntMethod,
    .CallFloatMethod = fake_CallFloatMethod,
    .GetStaticObjectField = fake_GetStaticObjectField,
    .IsSameObject = fake_IsSameObject,
    .GetFloatField = fake_GetFloatField,
    .GetIntField = fake_GetIntField,
    .NewIntArray = fake_NewIntArray,
    .GetIntArrayRegion = fake_GetIntArrayRegion,
    .NewFloatArray = fake_NewFloatArray,
    .GetFloatArrayRegion = fake_GetFloatArrayRegion,
};
static const struct JNIInvokeInterface_ g_fake_vm_table = {
    .GetEnv = fake_GetEnv,
    .AttachCurrentThread = fake_AttachCurrentThread,
    .DetachCurrentThread = fake_DetachCurrentThread,
};
static JavaVM g_fake_vm = &g_fake_vm_table;

static bool nearf(float a, float b) {
    return fabsf(a - b) <= 0.0002f;
}

static int run_android_text_tests(void) {
    static const uint8_t sample[] = "Row number 3";
    g_fake_env = &g_fake_env_table;
    BloodAndroidText *text = blood_android_text_create(&g_fake_vm);
    CHECK(text != NULL);
    CHECK(g_created_paint_flags
        == (BLOOD_PAINT_ANTI_ALIAS_FLAG | BLOOD_PAINT_LINEAR_TEXT_FLAG | BLOOD_PAINT_SUBPIXEL_TEXT_FLAG));

    // The fake's hinted mode reproduces the original mismatch at 420 dpi (2.625x).
    g_fake_paint->as.paint.flags &= ~BLOOD_PAINT_LINEAR_TEXT_FLAG;
    float old_measure = blood_android_text_measure(text, sample, sizeof(sample) - 1u, 19.5f, 0u, NULL, 0u);
    BloodAndroidTextBitmap old_bmp;
    CHECK(blood_android_text_rasterize(
        text, sample, sizeof(sample) - 1u, 19.5f, 0u, NULL, 0u, 2.625f, UINT32_MAX, &old_bmp));
    CHECK(old_bmp.advance_dp * 2.625f > old_measure * 2.625f + 1.0f);
    blood_android_text_free_bitmap(&old_bmp);
    /* Discard measurements made with deliberately different Paint flags. */
    blood_android_text_destroy(text);
    text = blood_android_text_create(&g_fake_vm);
    CHECK(text != NULL);
    CHECK((g_fake_paint->as.paint.flags & BLOOD_PAINT_LINEAR_TEXT_FLAG) != 0);

    // A second frame reuses the quantized width. Changing the face, size,
    // or even one byte must go back to Paint.
    int calls = g_width_calls;
    const uint8_t word[] = "one";
    CHECK(blood_android_text_measure(text, word, 3, 14, 0, NULL, 0) > 0);
    CHECK(blood_android_text_measure(text, word, 3, 14.005f, 0, NULL, 0) > 0);
    CHECK(g_width_calls == calls + 1);
    CHECK(blood_android_text_measure(text, word, 3, 14.01f, 0, NULL, 0) > 0);
    CHECK(g_width_calls == calls + 2 && g_fake_paint->as.paint.size == 897.0f / 64.0f);
    calls = g_width_calls - 1;
    CHECK(blood_android_text_measure(text, word, 3, 14, 1, NULL, 0) > 0);
    CHECK(blood_android_text_measure(text, word, 3, 15, 1, NULL, 0) > 0);
    CHECK(blood_android_text_measure(text, (const uint8_t *)"ony", 3, 15, 1, NULL, 0) > 0);
    CHECK(g_width_calls == calls + 4);
    uint32_t tight = (1024u | 64u) << 8;
    CHECK(blood_android_text_measure(text, word, 3, 14, tight, NULL, 0) > 0);
    CHECK(g_width_calls == calls + 5 && nearf(g_spacing, -1.0f / 64.0f));
    BloodAndroidTextBitmap tracked;
    CHECK(blood_android_text_rasterize(text, word, 3, 14, tight, NULL, 0, 2, UINT32_MAX, &tracked));
    CHECK(nearf(g_spacing, -1.0f / 64.0f));
    blood_android_text_free_bitmap(&tracked);
    CHECK(blood_android_text_measure(text, word, 3, 18, 0, NULL, 0) > 0);
    CHECK(g_spacing == 0.0f && !g_features);
    uint32_t digits = tight | (512u << 8);
    calls = g_width_calls;
    CHECK(blood_android_text_measure(text, word, 3, 14, digits, NULL, 0) > 0);
    CHECK(g_width_calls == calls + 1 && g_features == text->tnum_str);
    CHECK(blood_android_text_rasterize(text, word, 3, 14, digits, NULL, 0, 2, UINT32_MAX, &tracked));
    CHECK(g_features == text->tnum_str && nearf(g_spacing, -1.0f / 64.0f));
    blood_android_text_free_bitmap(&tracked);
    CHECK(blood_android_text_rasterize(text, word, 3, 14, tight, NULL, 0, 2, UINT32_MAX, &tracked));
    CHECK(!g_features);
    blood_android_text_free_bitmap(&tracked);
    CHECK(blood_android_text_measure(text, word, 3, 14, 384u << 8, NULL, 0) > 0);
    CHECK(!g_features && nearf(g_spacing, 640.0f / 4096.0f));

    // Encoded handles receive pre-quantized dp * scale (physical px): do not
    // re-quantize across an integer-px boundary and clamp at 4096 px, not 1023.98.
    BloodAndroidText *enc_text = blood_android_text_create_for_target(&g_fake_vm, true);
    CHECK(enc_text != NULL);
    CHECK(blood_android_text_measure(enc_text, word, 3, 52.996f, 0, NULL, 0) > 0);
    CHECK(g_fake_paint->as.paint.size == 52.996f);
    CHECK(blood_android_text_measure(enc_text, word, 3, 1312.5f, 0, NULL, 0) > 0);
    CHECK(g_fake_paint->as.paint.size == 1312.5f);
    CHECK(blood_android_text_measure(enc_text, word, 3, 9000.0f, 0, NULL, 0) > 0);
    CHECK(g_fake_paint->as.paint.size == (float)BLOOD_TEXT_MAX_PX_SIZE);
    CHECK(blood_android_text_measure(enc_text, word, 3, NAN, 0, NULL, 0) == 0.0f);
    CHECK(blood_android_text_measure(enc_text, word, 3, INFINITY, 0, NULL, 0) == 0.0f);
    CHECK(blood_android_text_measure(enc_text, word, 3, -1.0f, 0, NULL, 0) == 0.0f);
    blood_android_text_destroy(enc_text);

    // Fractional word and space advances are not rounded up to whole pixels/dp,
    // so summing words matches measuring the whole phrase (including >256 UTF-16 units).
    float w_one = blood_android_text_measure(text, (const uint8_t *)"one", 3, 14, 0, NULL, 0);
    float w_sp = blood_android_text_measure(text, (const uint8_t *)" ", 1, 14, 0, NULL, 0);
    float w_two = blood_android_text_measure(text, (const uint8_t *)"two", 3, 14, 0, NULL, 0);
    float w_all = blood_android_text_measure(text, (const uint8_t *)"one two", 7, 14, 0, NULL, 0);
    CHECK(nearf(w_one, 3.0f * 14.0f * 0.52f));
    CHECK(nearf(w_one + w_sp + w_two, w_all));
    uint8_t long_text[300];
    memset(long_text, 'a', sizeof(long_text));
    float w_long = blood_android_text_measure(text, long_text, sizeof(long_text), 14, 0, NULL, 0);
    CHECK(fabsf(w_long - 300.0f * 14.0f * 0.52f) <= 0.01f);

    const float scales[] = { 1.0f, 2.0f, 2.625f, 2.75f, 3.0f };
    for (size_t i = 0; i < sizeof(scales) / sizeof(scales[0]); ++i) {
        float scale = scales[i];
        float measured = blood_android_text_measure(text, sample, sizeof(sample) - 1u, 19.5f, 0u, NULL, 0u);
        BloodAndroidTextBitmap bmp;
        CHECK(blood_android_text_rasterize(
            text, sample, sizeof(sample) - 1u, 19.5f, 0u, NULL, 0u, scale, UINT32_MAX, &bmp));
        CHECK(bmp.alpha && !bmp.argb);
        CHECK(nearf(measured, bmp.advance_dp));
        CHECK(g_last_ink_x >= 0 && (uint32_t)g_last_ink_x < bmp.width);
        // A TextRun using the measured advance as its tight right clip contains all ink.
        float tight_clip_right = ceilf(measured * scale);
        CHECK((float)g_last_ink_x < tight_clip_right);
        CHECK(bmp.alpha[(size_t)(bmp.height / 2u) * bmp.width + bmp.width - 1u] == 0x20u);
        blood_android_text_free_bitmap(&bmp);
    }

    g_ink_rgb = 0xffb520;
    BloodAndroidTextBitmap emoji;
    CHECK(blood_android_text_rasterize(
        text, (const uint8_t *)"😀", 4u, 19.5f, 0u, NULL, 0u, 2.0f, UINT32_MAX, &emoji));
    CHECK(emoji.argb && !emoji.alpha);
    CHECK(emoji.argb[(size_t)(emoji.height / 2u) * emoji.width] == 0x40ffb520u);
    blood_android_text_free_bitmap(&emoji);
    g_ink_rgb = 0xffffff;

    // Italic-style negative left and positive right bearings must not trim either edge.
    g_bounds_left = -1;
    g_bounds_right_overhang = 2;
    float measured = blood_android_text_measure(text, sample, sizeof(sample) - 1u, 19.5f, 0u, NULL, 0u);
    BloodAndroidTextBitmap overhang;
    CHECK(blood_android_text_rasterize(
        text, sample, sizeof(sample) - 1u, 19.5f, 0u, NULL, 0u, 2.625f, UINT32_MAX, &overhang));
    CHECK(nearf(measured, overhang.advance_dp));
    CHECK(overhang.offset_x == -1);
    CHECK((uint32_t)g_last_ink_x == overhang.width - 1u);
    CHECK(overhang.alpha[(size_t)(overhang.height / 2u) * overhang.width] != 0u);
    CHECK(overhang.alpha[(size_t)(overhang.height / 2u) * overhang.width + overhang.width - 1u] == 0x20u);
    blood_android_text_free_bitmap(&overhang);
    g_bounds_left = 0;
    g_bounds_right_overhang = 0;

    // One failed resolve per asset. An unused slot must not enter JNI.
    BloodAndroidFonts fonts = {0};
    blood_android_text_set_fonts(text, &fonts);
    CHECK(blood_android_font_asset(&fonts, &g_default_typeface, 16, sample, sizeof sample - 1, 1024 + 530));
    CHECK(!blood_android_font_asset(&fonts, &g_default_typeface, 16, sample, sizeof sample - 1, 0));
    CHECK(!blood_android_font_asset(&fonts, &g_default_typeface, 256, sample, sizeof sample - 1, 0));
    CHECK(fonts.slots[16]->weight == 530 && fonts.slots[16]->italic);
    CHECK(!blood_android_typeface(&g_fake_env, &fonts, 17) && attempts == 0);
    float metrics[4];
    int before = g_metrics_calls;
    CHECK(blood_android_text_font_metrics(text, 14, 0, metrics));
    float again[4];
    CHECK(blood_android_text_font_metrics(text, 14, 0, again));
    CHECK(g_metrics_calls == before + 1 && memcmp(metrics, again, sizeof metrics) == 0);
    CHECK(blood_android_text_font_metrics(text, 15, 0, metrics));
    CHECK(blood_android_text_font_metrics(text, 14, 16, metrics));
    CHECK(g_metrics_calls == before + 3);
    CHECK(applied == text->typefaces[0] && attempts == 1);
    CHECK(!blood_android_typeface(&g_fake_env, &fonts, 16) && attempts == 1);

    // Simulate a loaded asset. All three operations must select the same object.
    jobject loaded = fake_new(FK_TYPEFACE);
    fonts.slots[16]->typeface = loaded;
    CHECK(blood_android_typeface(&g_fake_env, &fonts, 16) == loaded);
    CHECK(blood_android_text_measure(text, sample, sizeof sample - 1, 14, 16, NULL, 0) > 0);
    CHECK(applied == loaded);
    applied = NULL;
    // Use an uncached size after changing the simulated typeface.
    CHECK(blood_android_text_font_metrics(text, 15, 16, metrics));
    CHECK(applied == loaded);
    applied = NULL;
    CHECK(blood_android_text_rasterize(text, sample, sizeof sample - 1, 14, 16, NULL, 0, 1, UINT32_MAX, &overhang));
    CHECK(applied == loaded);
    blood_android_text_free_bitmap(&overhang);
    blood_android_text_destroy(text);
    blood_android_fonts_close(&fonts, &g_fake_env);
    CHECK(g_live_objects == 0);
    return 0;
}

typedef struct AtlasFakeCtx {
    uint32_t raster_calls;
    uint32_t locale_raster_calls;
    uint32_t metrics_calls;
    uint32_t w, h;
    int32_t baseline_y;
    bool color;
    char last_locale[80];
} AtlasFakeCtx;

static bool atlas_fake_rasterize(
    void *ctx, const uint8_t *text, uint64_t text_len, float size_pt,
    uint32_t face, float scale, uint32_t ink, BloodAndroidTextBitmap *out) {
    (void)text; (void)text_len; (void)size_pt; (void)face; (void)scale;
    AtlasFakeCtx *fc = (AtlasFakeCtx *)ctx;
    fc->raster_calls++;
    out->width = fc->w;
    out->height = fc->h;
    out->offset_x = 0;
    out->baseline_y = fc->baseline_y != 0 ? fc->baseline_y : (int32_t)fc->h - 2;
    out->advance_dp = (float)fc->w;
    size_t n = (size_t)fc->w * (size_t)fc->h;
    if (fc->color) {
        out->argb = (uint32_t *)malloc(n * sizeof(uint32_t));
        if (!out->argb) return false;
        for (size_t i = 0; i < n; ++i) out->argb[i] = ink;
        out->alpha = NULL;
    } else {
        out->alpha = (uint8_t *)malloc(n);
        if (!out->alpha) return false;
        memset(out->alpha, 0xAA, n);
        out->argb = NULL;
    }
    return true;
}

static bool atlas_fake_rasterize_locale(
    void *ctx, const uint8_t *text, uint64_t text_len, float size_pt,
    uint32_t face, const uint8_t *locale, uint64_t locale_len,
    float scale, uint32_t ink, BloodAndroidTextBitmap *out) {
    AtlasFakeCtx *fc = (AtlasFakeCtx *)ctx;
    fc->locale_raster_calls++;
    size_t n = locale_len < sizeof(fc->last_locale) - 1u
        ? (size_t)locale_len : sizeof(fc->last_locale) - 1u;
    memcpy(fc->last_locale, locale, n);
    fc->last_locale[n] = '\0';
    return atlas_fake_rasterize(ctx, text, text_len, size_pt, face, scale, ink, out);
}

static TextRun make_locale_marker(uint32_t text_off, uint32_t text_len,
                                  uint32_t loc_off, uint32_t loc_len) {
    TextRun tr;
    memset(&tr, 0, sizeof(tr));
    uint32_t meta[4] = { BLOOD_ATLAS_LOCALE_MAGIC, text_off, text_len, 0u };
    memcpy(&tr.clip, meta, sizeof(meta));
    tr.byte_off = loc_off;
    tr.byte_len = loc_len;
    return tr;
}

static bool atlas_fake_metrics(void *ctx, float size_pt, uint32_t face, float out[4]) {
    (void)face;
    AtlasFakeCtx *fc = (AtlasFakeCtx *)ctx;
    fc->metrics_calls++;
    out[0] = size_pt * 0.8f;
    out[1] = size_pt * 0.2f;
    out[2] = 0.0f;
    out[3] = size_pt * 0.7f;
    return true;
}

static TextRun make_test_run(uint32_t off, uint32_t len, uint16_t size_milli,
                             uint8_t r, uint8_t g, uint8_t b) {
    TextRun tr;
    memset(&tr, 0, sizeof(tr));
    tr.rect = (blood_f32x4){ 0.0f, 0.0f, 200.0f, 40.0f };
    tr.byte_off = off;
    tr.byte_len = len;
    tr.size_milli = size_milli;
    tr.rgba[0] = r;
    tr.rgba[1] = g;
    tr.rgba[2] = b;
    tr.rgba[3] = 255u;
    return tr;
}

static int run_text_scratch_tests(void) {
    BloodAndroidText *t1 = blood_android_text_create(&g_fake_vm);
    BloodAndroidText *t2 = blood_android_text_create(&g_fake_vm);
    CHECK(t1 != NULL && t2 != NULL);

    int bmp0 = g_bitmap_creates;
    int cnv0 = g_canvas_creates;
    int arr0 = g_int_array_creates;
    int clr0 = g_draw_rect_clears;

    // First run (fits 256x64 scratch) creates one Bitmap, Canvas, and int[].
    g_ink_rgb = 0xffb520;
    BloodAndroidTextBitmap b1;
    CHECK(blood_android_text_rasterize(
        t1, (const uint8_t *)"wide col😀", 12u, 16.0f, 0u, NULL, 0u, 2.0f, UINT32_MAX, &b1));
    CHECK(b1.argb != NULL && b1.alpha == NULL);
    CHECK(g_bitmap_creates == bmp0 + 1);
    CHECK(g_canvas_creates == cnv0 + 1);
    CHECK(g_int_array_creates == arr0 + 1);
    CHECK(g_draw_rect_clears == clr0);
    blood_android_text_free_bitmap(&b1);

    // Smaller non-ASCII run with positive left bearing reuses scratch and sees zero stale color pixels.
    g_ink_rgb = 0xffffff;
    g_bounds_left = 4;
    BloodAndroidTextBitmap b2;
    CHECK(blood_android_text_rasterize(
        t1, (const uint8_t *)"h\xc3\xad", 3u, 12.0f, 0u, NULL, 0u, 2.0f, UINT32_MAX, &b2));
    CHECK(b2.alpha != NULL && b2.argb == NULL);
    CHECK(g_bitmap_creates == bmp0 + 1);
    CHECK(g_canvas_creates == cnv0 + 1);
    CHECK(g_int_array_creates == arr0 + 1);
    CHECK(g_draw_rect_clears == clr0 + 1);
    for (uint32_t y = 0; y < b2.height; ++y) {
        for (uint32_t x = 0; x < 4u && x < b2.width; ++x) {
            CHECK(b2.alpha[(size_t)y * b2.width + x] == 0u);
        }
    }
    blood_android_text_free_bitmap(&b2);
    g_bounds_left = 0;

    // Growing scratch replaces & recycles the old Bitmap while keeping the same Canvas.
    int rec_before = g_bitmap_recycles;
    jobject prev_canvas = t1->scratch_canvas;
    uint8_t med[60];
    memset(med, 'm', sizeof(med));
    BloodAndroidTextBitmap b3;
    CHECK(blood_android_text_rasterize(
        t1, med, sizeof(med), 16.0f, 0u, NULL, 0u, 1.0f, UINT32_MAX, &b3));
    CHECK(b3.width > 256u && b3.width <= (uint32_t)BLOOD_TEXT_SCRATCH_MAX_W);
    CHECK(g_bitmap_creates == bmp0 + 2);
    CHECK(g_canvas_creates == cnv0 + 1);
    CHECK(t1->scratch_canvas == prev_canvas);
    CHECK(g_bitmap_recycles == rec_before + 1);
    blood_android_text_free_bitmap(&b3);

    // Oversized run (height > BLOOD_TEXT_SCRATCH_MAX_H) uses a one-shot Bitmap and recycles it.
    jobject kept_bmp = t1->scratch_bmp;
    int bmp_before_big = g_bitmap_creates;
    int rec_before_big = g_bitmap_recycles;
    BloodAndroidTextBitmap big;
    CHECK(blood_android_text_rasterize(
        t1, (const uint8_t *)"X", 1u, 300.0f, 0u, NULL, 0u, 1.0f, UINT32_MAX, &big));
    CHECK(big.height > (uint32_t)BLOOD_TEXT_SCRATCH_MAX_H);
    CHECK(g_bitmap_creates == bmp_before_big + 1);
    CHECK(g_bitmap_recycles == rec_before_big + 1);
    CHECK(t1->scratch_bmp == kept_bmp);
    blood_android_text_free_bitmap(&big);

    // Second handle keeps its own independent scratch objects (multi-surface isolation).
    BloodAndroidTextBitmap b_other;
    CHECK(blood_android_text_rasterize(
        t2, (const uint8_t *)"ok", 2u, 12.0f, 0u, NULL, 0u, 1.0f, UINT32_MAX, &b_other));
    CHECK(t2->scratch_bmp != NULL && t2->scratch_bmp != t1->scratch_bmp);
    CHECK(t2->scratch_canvas != NULL && t2->scratch_canvas != t1->scratch_canvas);
    CHECK(t2->scratch_arr != NULL && t2->scratch_arr != t1->scratch_arr);
    blood_android_text_free_bitmap(&b_other);

    // Normal destroy recycles t1's scratch bitmap.
    int rec_t1 = g_bitmap_recycles;
    blood_android_text_destroy(t1);
    CHECK(g_bitmap_recycles == rec_t1 + 1);

    // Destroy with a pending JNI exception preserves it and skips CallVoidMethod(recycle).
    int rec_t2 = g_bitmap_recycles;
    g_pending_exc = true;
    blood_android_text_destroy(t2);
    CHECK(g_pending_exc == true);
    CHECK(g_bitmap_recycles == rec_t2);
    CHECK(g_call_with_exc == 0);
    g_pending_exc = false;

    CHECK(g_recycled_use == 0);
    CHECK(g_live_objects == 0);
    return 0;
}

static int run_text_atlas_perf_tests(void) {
    AtlasFakeCtx fc = { .w = 10u, .h = 12u };
    BloodAndroidTextSource src = {
        .ctx = &fc,
        .rasterize = atlas_fake_rasterize,
        .font_metrics = atlas_fake_metrics,
        .free_bitmap = blood_android_text_free_bitmap,
        .encoded = true,
    };

    // 1. hash_run_key mixes 24-bit ink.
    const uint8_t word[] = "hello";
    uint64_t h0 = hash_run_key(0u, 224u, 0x3f800000u, word, 5u, 0u, NULL, 0u);
    uint64_t hr = hash_run_key(0u, 224u, 0x3f800000u, word, 5u, 0xffff0000u, NULL, 0u);
    uint64_t hg = hash_run_key(0u, 224u, 0x3f800000u, word, 5u, 0xff00ff00u, NULL, 0u);
    uint64_t hb = hash_run_key(0u, 224u, 0x3f800000u, word, 5u, 0xff0000ffu, NULL, 0u);
    CHECK(h0 != hr && hr != hg && hg != hb && hr != hb);

    // 2. Tight dirty rect: initial, single insert, second insert on same shelf, union, clear_plane.
    BloodAndroidTextAtlas *a = blood_android_text_atlas_create(256u, 1.0f, &src);
    CHECK(a != NULL);
    uint32_t x0 = 9u, y0 = 9u, x1 = 9u, y1 = 9u;
    CHECK(blood_android_text_atlas_take_dirty_rect(a, &x0, &y0, &x1, &y1));
    CHECK(x0 == 0u && y0 == 0u && x1 == 1u && y1 == 1u);
    CHECK(!blood_android_text_atlas_take_dirty_rect(a, &x0, &y0, &x1, &y1));

    const uint8_t buf[] = "abcdef";
    TextRun r1 = make_test_run(0u, 2u, 224u, 255u, 0u, 0u);
    TextRun r2 = make_test_run(2u, 2u, 224u, 0u, 255u, 0u);
    TextRun r3 = make_test_run(4u, 2u, 224u, 0u, 0u, 255u);
    BloodAndroidTextQuad q[3];
    uint32_t bn = 0u, on = 0u;

    CHECK(blood_android_text_atlas_shape(a, &r1, 1u, buf, 6u, NULL, 0u, q, 3u, &bn, &on) && bn == 1u);
    CHECK(blood_android_text_atlas_take_dirty_rect(a, &x0, &y0, &x1, &y1));
    // Packed at (1, 1) size 10x12 -> with 1 px border: [0, 12) x [0, 14).
    CHECK(x0 == 0u && y0 == 0u && x1 == 12u && y1 == 14u);

    // Next two runs packed at (12, 1) and (23, 1) -> union [11, 34) x [0, 14).
    TextRun pair[2] = { r2, r3 };
    CHECK(blood_android_text_atlas_shape(a, pair, 2u, buf, 6u, NULL, 0u, q, 3u, &bn, &on) && bn == 2u);
    CHECK(blood_android_text_atlas_take_dirty_rect(a, &x0, &y0, &x1, &y1));
    CHECK(x0 == 11u && y0 == 0u && x1 == 34u && y1 == 14u);

    // Encoded same-text different-color runs store distinct hashes and UVs.
    TextRun cr = make_test_run(0u, 2u, 224u, 255u, 0u, 0u);
    TextRun cg = make_test_run(0u, 2u, 224u, 0u, 255u, 0u);
    TextRun cpair[2] = { cr, cg };
    CHECK(blood_android_text_atlas_shape(a, cpair, 2u, buf, 6u, NULL, 0u, q, 3u, &bn, &on) && bn == 2u);
    CHECK(q[0].uv[0] != q[1].uv[0]);
    const AtlasEntry *er = find_slot(a, hash_run_key(0u, 224u, a->scale_bits, buf, 2u, 0xffff0000u, NULL, 0u),
                                     0u, 224u, buf, 2u, 0xffff0000u, NULL, 0u);
    const AtlasEntry *eg = find_slot(a, hash_run_key(0u, 224u, a->scale_bits, buf, 2u, 0xff00ff00u, NULL, 0u),
                                     0u, 224u, buf, 2u, 0xff00ff00u, NULL, 0u);
    CHECK(er && er->used && eg && eg->used && er->hash != eg->hash);
    (void)blood_android_text_atlas_take_dirty_rect(a, NULL, NULL, NULL, NULL);

    // 3. Pre-check: full entry table and full key arena skip rasterize before LOOKUP_FULL.
    uint32_t saved_count = a->entry_count;
    uint32_t raster_before = fc.raster_calls;
    const AtlasEntry *out_e = NULL;
    BloodAndroidTextAtlas *out_p = a;
    const uint8_t white[4] = { 255u, 255u, 255u, 255u };
    a->entry_count = BLOOD_ATLAS_MAX_LOAD;
    CHECK(atlas_get_or_insert(a, 0u, 224u, (const uint8_t *)"zz", 2u, NULL, 0u, white, &out_e, &out_p) == LOOKUP_FULL);
    CHECK(fc.raster_calls == raster_before);
    a->entry_count = saved_count;

    uint32_t saved_key_used = a->key_used;
    a->key_used = a->key_cap - 5u; // encoded key needs 2 + 4 = 6 bytes
    CHECK(atlas_get_or_insert(a, 0u, 224u, (const uint8_t *)"zz", 2u, NULL, 0u, white, &out_e, &out_p) == LOOKUP_FULL);
    CHECK(fc.raster_calls == raster_before);

    // 4. In shape(), LOOKUP_FULL compacts the two live entries from the previous
    //    frame plus the new run, rasterizes only once, keeps metrics cache, and
    //    marks only the repacked bounding box dirty (3 x 10x12 -> [0, 34) x [0, 14)).
    uint32_t metrics_before = fc.metrics_calls;
    uint64_t gen_before = blood_android_text_atlas_generation(a);
    TextRun rnew = make_test_run(0u, 2u, 224u, 12u, 34u, 56u);
    CHECK(blood_android_text_atlas_shape(a, &rnew, 1u, (const uint8_t *)"zz", 2u, NULL, 0u, q, 3u, &bn, &on));
    CHECK(bn == 1u);
    CHECK(blood_android_text_atlas_generation(a) == gen_before + 1u);
    CHECK(fc.raster_calls == raster_before + 1u);
    CHECK(fc.metrics_calls == metrics_before);
    CHECK(blood_android_text_atlas_take_dirty_rect(a, &x0, &y0, &x1, &y1));
    CHECK(x0 == 0u && x1 == 34u && y0 == 0u && y1 == 14u);
    // 1 px outer border remains zeroed after clear_plane.
    const uint8_t *px = blood_android_text_atlas_pixels(a, NULL);
    CHECK(px[0] == 0u && px[256u] == 0u && px[256u + 11u] == 0u && px[13u * 256u + 1u] == 0u);
    (void)saved_key_used;

    // Explicit clear and set_scale DO invalidate the metrics cache.
    blood_android_text_atlas_clear(a);
    CHECK(blood_android_text_atlas_take_dirty_rect(a, &x0, &y0, &x1, &y1));
    CHECK(x0 == 0u && x1 == 256u && y0 == 0u && y1 == 1u);
    CHECK(blood_android_text_atlas_shape(a, &rnew, 1u, (const uint8_t *)"zz", 2u, NULL, 0u, q, 3u, &bn, &on));
    CHECK(fc.metrics_calls == metrics_before + 1u);
    CHECK(blood_android_text_atlas_set_scale(a, 2.0f));
    CHECK(blood_android_text_atlas_shape(a, &rnew, 1u, (const uint8_t *)"zz", 2u, NULL, 0u, q, 3u, &bn, &on));
    CHECK(fc.metrics_calls == metrics_before + 2u);

    // 5. Non-encoded color plane: distinct ink hashes, tight dirty rect, and pre-check skips 2nd rasterize.
    blood_android_text_atlas_set_encoded(a, false);
    fc.color = true;
    TextRun e1 = make_test_run(0u, 2u, 224u, 200u, 10u, 10u);
    TextRun e2 = make_test_run(0u, 2u, 224u, 10u, 200u, 10u);
    CHECK(blood_android_text_atlas_shape(a, &e1, 1u, buf, 6u, NULL, 0u, q, 3u, &bn, &on) && bn == 1u);
    BloodAndroidTextAtlas *cp = blood_android_text_atlas_color(a, NULL);
    CHECK(cp != NULL);
    CHECK(blood_android_text_atlas_take_dirty_rect(cp, &x0, &y0, &x1, &y1));
    CHECK(x0 == 0u && y0 == 0u && x1 == 12u && y1 == 14u);
    CHECK(blood_android_text_atlas_shape(a, &e2, 1u, buf, 6u, NULL, 0u, q, 3u, &bn, &on) && bn == 1u);
    CHECK(blood_android_text_atlas_take_dirty_rect(cp, &x0, &y0, &x1, &y1));
    CHECK(x0 == 11u && y0 == 0u && x1 == 23u && y1 == 14u);
    // Repeat lookup hits without rasterizing.
    raster_before = fc.raster_calls;
    CHECK(blood_android_text_atlas_shape(a, &e1, 1u, buf, 6u, NULL, 0u, q, 3u, &bn, &on) && bn == 1u);
    CHECK(fc.raster_calls == raster_before);
    // Full color plane skips the second (ink-colored) rasterize.
    cp->entry_count = BLOOD_ATLAS_MAX_LOAD;
    const uint8_t blue[4] = { 10u, 10u, 200u, 255u };
    out_p = a;
    CHECK(atlas_get_or_insert(a, 0u, 224u, buf, 2u, NULL, 0u, blue, &out_e, &out_p) == LOOKUP_FULL);
    CHECK(out_p == cp && fc.raster_calls == raster_before + 1u);
    // Clearing color plane leaves it non-dirty until the next insert, which is full-width.
    clear_plane(cp);
    CHECK(!blood_android_text_atlas_take_dirty_rect(cp, &x0, &y0, &x1, &y1));
    CHECK(blood_android_text_atlas_shape(a, &e1, 1u, buf, 6u, NULL, 0u, q, 3u, &bn, &on) && bn == 1u);
    CHECK(blood_android_text_atlas_take_dirty_rect(cp, &x0, &y0, &x1, &y1));
    CHECK(x0 == 0u && x1 == 256u && y0 == 0u && y1 == 14u);

    blood_android_text_atlas_destroy(a);
    return 0;
}
static int run_text_locale_tests(void) {
    // 1. All prior tests were untagged: zero LocaleList / setTextLocales JNI calls.
    CHECK(g_ll_find_calls == 0);
    CHECK(g_ll_for_tags_calls == 0);
    CHECK(g_ll_get_default_calls == 0);
    CHECK(g_set_locales_calls == 0);

    BloodAndroidText *t = blood_android_text_create(&g_fake_vm);
    CHECK(t != NULL);
    BloodAndroidTextBitmap bmp = {0};
    const uint8_t cjk[] = "\xe8\xaa\x9e"; // U+8A9E
    float fm[4] = {0};

    // Untagged create/measure/metrics/rasterize stay at zero locale JNI calls.
    CHECK(blood_android_text_measure(t, cjk, 3u, 16.0f, 0u, NULL, 0u) > 0.0f);
    CHECK(blood_android_text_font_metrics(t, 16.0f, 0u, fm));
    CHECK(blood_android_text_rasterize(t, cjk, 3u, 16.0f, 0u, NULL, 0u, 1.0f, UINT32_MAX, &bmp));
    blood_android_text_free_bitmap(&bmp);
    CHECK(g_ll_find_calls == 0 && g_set_locales_calls == 0);

    // NULL locale with non-zero length fails closed.
    CHECK(!blood_android_text_rasterize_locale(
        t, cjk, 3u, 16.0f, 0u, NULL, 0u, NULL, 2u, 1.0f, UINT32_MAX, &bmp));

    // 2. First "ja" run resolves IDs once, creates LocaleList once, and sets it.
    CHECK(blood_android_text_rasterize_locale(
        t, cjk, 3u, 16.0f, 0u, NULL, 0u, (const uint8_t *)"ja", 2u, 1.0f, UINT32_MAX, &bmp));
    blood_android_text_free_bitmap(&bmp);
    CHECK(g_ll_find_calls == 1 && g_ll_for_tags_calls == 1 && g_set_locales_calls == 1);
    CHECK(strcmp(g_active_locale, "ja") == 0);

    // Repeat "ja" run hits active slot with zero extra JNI calls.
    CHECK(blood_android_text_rasterize_locale(
        t, cjk, 3u, 16.0f, 0u, NULL, 0u, (const uint8_t *)"ja", 2u, 1.0f, UINT32_MAX, &bmp));
    blood_android_text_free_bitmap(&bmp);
    CHECK(g_ll_for_tags_calls == 1 && g_set_locales_calls == 1);

    // 3. Switch to "zh-Hans", then back to cached "ja".
    CHECK(blood_android_text_rasterize_locale(
        t, cjk, 3u, 16.0f, 0u, NULL, 0u, (const uint8_t *)"zh-Hans", 7u, 1.0f, UINT32_MAX, &bmp));
    blood_android_text_free_bitmap(&bmp);
    CHECK(g_ll_for_tags_calls == 2 && g_set_locales_calls == 2);
    CHECK(strcmp(g_active_locale, "zh-Hans") == 0);

    CHECK(blood_android_text_rasterize_locale(
        t, cjk, 3u, 16.0f, 0u, NULL, 0u, (const uint8_t *)"ja", 2u, 1.0f, UINT32_MAX, &bmp));
    blood_android_text_free_bitmap(&bmp);
    CHECK(g_ll_for_tags_calls == 2 && g_set_locales_calls == 3);
    CHECK(strcmp(g_active_locale, "ja") == 0);

    // 4. Subsequent uncached measure restores default once; following default calls do zero.
    CHECK(blood_android_text_measure(t, (const uint8_t *)"hi", 2u, 16.0f, 0u, NULL, 0u) > 0.0f);
    CHECK(g_ll_get_default_calls == 1 && g_set_locales_calls == 4);
    CHECK(strcmp(g_active_locale, "default") == 0);
    CHECK(blood_android_text_font_metrics(t, 18.0f, 0u, fm));
    CHECK(blood_android_text_rasterize(t, cjk, 3u, 16.0f, 0u, NULL, 0u, 1.0f, UINT32_MAX, &bmp));
    blood_android_text_free_bitmap(&bmp);
    CHECK(g_ll_get_default_calls == 1 && g_set_locales_calls == 4);

    // 5. Throwing or empty forLanguageTags, NUL, and overlong tags clear exceptions and restore default.
    CHECK(blood_android_text_rasterize_locale(
        t, cjk, 3u, 16.0f, 0u, NULL, 0u, (const uint8_t *)"ja", 2u, 1.0f, UINT32_MAX, &bmp));
    blood_android_text_free_bitmap(&bmp);
    g_ll_throw_next = true;
    CHECK(blood_android_text_rasterize_locale(
        t, cjk, 3u, 16.0f, 0u, NULL, 0u, (const uint8_t *)"bad-1", 5u, 1.0f, UINT32_MAX, &bmp));
    blood_android_text_free_bitmap(&bmp);
    CHECK(!g_pending_exc && strcmp(g_active_locale, "default") == 0);

    CHECK(blood_android_text_rasterize_locale(
        t, cjk, 3u, 16.0f, 0u, NULL, 0u, (const uint8_t *)"ja", 2u, 1.0f, UINT32_MAX, &bmp));
    blood_android_text_free_bitmap(&bmp);
    g_ll_empty_next = true;
    CHECK(blood_android_text_rasterize_locale(
        t, cjk, 3u, 16.0f, 0u, NULL, 0u, (const uint8_t *)"bad-2", 5u, 1.0f, UINT32_MAX, &bmp));
    blood_android_text_free_bitmap(&bmp);
    CHECK(!g_pending_exc && strcmp(g_active_locale, "default") == 0);

    uint8_t long_tag[BLOOD_TEXT_MAX_LOCALE_BYTES + 1u];
    memset(long_tag, 'a', sizeof(long_tag));
    int tags_before = g_ll_for_tags_calls;
    CHECK(blood_android_text_rasterize_locale(
        t, cjk, 3u, 16.0f, 0u, NULL, 0u, (const uint8_t *)"ja\0x", 4u, 1.0f, UINT32_MAX, &bmp));
    blood_android_text_free_bitmap(&bmp);
    CHECK(blood_android_text_rasterize_locale(
        t, cjk, 3u, 16.0f, 0u, NULL, 0u, long_tag, sizeof(long_tag), 1.0f, UINT32_MAX, &bmp));
    blood_android_text_free_bitmap(&bmp);
    const char *const bad_tags[] = { "ja\xc3\xa9", "en_US", "ja JP", "-ja", "ja-", ",ja", "ja," };
    for (size_t i = 0u; i < sizeof(bad_tags) / sizeof(bad_tags[0]); ++i) {
        CHECK(blood_android_text_rasterize_locale(
            t, cjk, 3u, 16.0f, 0u, NULL, 0u, (const uint8_t *)"ja", 2u, 1.0f, UINT32_MAX, &bmp));
        blood_android_text_free_bitmap(&bmp);
        CHECK(blood_android_text_rasterize_locale(
            t, cjk, 3u, 16.0f, 0u, NULL, 0u,
            (const uint8_t *)bad_tags[i], (uint64_t)strlen(bad_tags[i]),
            1.0f, UINT32_MAX, &bmp));
        blood_android_text_free_bitmap(&bmp);
        CHECK(strcmp(g_active_locale, "default") == 0);
    }
    CHECK(g_ll_for_tags_calls == tags_before);

    // 6. Evict past BLOOD_TEXT_LOCALE_SLOTS and verify destroy with pending exception releases all refs.
    for (uint32_t i = 0u; i < BLOOD_TEXT_LOCALE_SLOTS + 6u; ++i) {
        char tag[16];
        int n = snprintf(tag, sizeof(tag), "en-x-%u", i);
        CHECK(blood_android_text_rasterize_locale(
            t, cjk, 3u, 16.0f, 0u, NULL, 0u, (const uint8_t *)tag, (uint64_t)n, 1.0f, UINT32_MAX, &bmp));
        blood_android_text_free_bitmap(&bmp);
    }
    g_pending_exc = true;
    blood_android_text_destroy(t);
    CHECK(g_pending_exc == true);
    CHECK(g_call_with_exc == 0);
    g_pending_exc = false;
    CHECK(g_live_objects == 0);

    // 7. Atlas keys same text separately for ja, zh-Hans, and default (mask + color planes),
    //    and matches wrapped sub-runs inside a marker's byte span without emitting marker quads.
    AtlasFakeCtx fc = { .w = 10u, .h = 12u };
    BloodAndroidTextSource src = {
        .ctx = &fc,
        .rasterize = atlas_fake_rasterize,
        .font_metrics = atlas_fake_metrics,
        .free_bitmap = blood_android_text_free_bitmap,
        .encoded = true,
        .rasterize_locale = atlas_fake_rasterize_locale,
    };
    BloodAndroidTextAtlas *a = blood_android_text_atlas_create(256u, 1.0f, &src);
    CHECK(a != NULL);
    // [0..3) "語" (ja), [3..6) "語" (zh-Hans), [6..9) "語" (default), [9..11) "ja", [11..18) "zh-Hans", [18..24) "本語" (ja)
    const uint8_t buf[] = "\xe8\xaa\x9e\xe8\xaa\x9e\xe8\xaa\x9e" "ja" "zh-Hans" "\xe6\x9c\xac\xe8\xaa\x9e";
    const uint64_t blen = sizeof(buf) - 1u;
    TextRun runs[5] = {
        make_locale_marker(0u, 3u, 9u, 2u),
        make_test_run(0u, 3u, 256u, 0u, 0u, 0u),
        make_locale_marker(3u, 3u, 11u, 7u),
        make_test_run(3u, 3u, 256u, 0u, 0u, 0u),
        make_test_run(6u, 3u, 256u, 0u, 0u, 0u),
    };
    BloodAndroidTextQuad q[5];
    uint32_t bn = 0u, on = 0u;
    CHECK(blood_android_text_atlas_shape(a, runs, 5u, buf, blen, NULL, 0u, q, 5u, &bn, &on));
    CHECK(bn == 3u && on == 0u);
    CHECK(fc.raster_calls == 3u && fc.locale_raster_calls == 2u);
    CHECK(q[0].uv[0] != q[1].uv[0] && q[1].uv[0] != q[2].uv[0] && q[0].uv[0] != q[2].uv[0]);

    // Repeat frame hits all 3 entries with zero new rasterizations.
    CHECK(blood_android_text_atlas_shape(a, runs, 5u, buf, blen, NULL, 0u, q, 5u, &bn, &on));
    CHECK(bn == 3u && fc.raster_calls == 3u);

    // Wrapped sub-run [21..24) ("語") inside marker [18..24) ("ja") inherits "ja" and hits q[0]'s slot.
    TextRun sub[2] = {
        make_locale_marker(18u, 6u, 9u, 2u),
        make_test_run(21u, 3u, 256u, 0u, 0u, 0u),
    };
    BloodAndroidTextQuad sq[2];
    CHECK(blood_android_text_atlas_shape(a, sub, 2u, buf, blen, NULL, 0u, sq, 2u, &bn, &on));
    CHECK(bn == 1u && fc.raster_calls == 3u && sq[0].uv[0] == q[0].uv[0]);

    // Out-of-bounds marker is ignored (falls back to default, hits q[2]).
    TextRun oob[2] = {
        make_locale_marker(6u, 3u, 99u, 2u),
        make_test_run(6u, 3u, 256u, 0u, 0u, 0u),
    };
    CHECK(blood_android_text_atlas_shape(a, oob, 2u, buf, blen, NULL, 0u, sq, 2u, &bn, &on));
    CHECK(bn == 1u && fc.raster_calls == 3u && sq[0].uv[0] == q[2].uv[0]);

    // Non-encoded color plane also separates ja vs zh-Hans and forwards locale on re-rasterize.
    blood_android_text_atlas_set_encoded(a, false);
    fc.color = true;
    fc.raster_calls = 0u;
    fc.locale_raster_calls = 0u;
    fc.last_locale[0] = '\0';
    TextRun cruns[4] = {
        make_locale_marker(0u, 3u, 9u, 2u),
        make_test_run(0u, 3u, 256u, 200u, 10u, 10u),
        make_locale_marker(3u, 3u, 11u, 7u),
        make_test_run(3u, 3u, 256u, 200u, 10u, 10u),
    };
    CHECK(blood_android_text_atlas_shape(a, cruns, 4u, buf, blen, NULL, 0u, q, 4u, &bn, &on));
    CHECK(bn == 2u && q[0].uv[0] != q[1].uv[0]);
    CHECK(fc.raster_calls == 4u && fc.locale_raster_calls == 4u);
    CHECK(strcmp(fc.last_locale, "zh-Hans") == 0);
    // Repeat hits color plane cache.
    CHECK(blood_android_text_atlas_shape(a, cruns, 4u, buf, blen, NULL, 0u, q, 4u, &bn, &on));
    CHECK(bn == 2u && fc.raster_calls == 4u);

    blood_android_text_atlas_destroy(a);
    return 0;
}

static int run_text_atlas_descender_clip_tests(void) {
    // At 15 pt (size_milli 960), fake primary metrics are asc=12, desc=3 (h=15).
    // At scale 2.0, simulate a fallback glyph bitmap extending to asc=13 dp and
    // desc=9 dp (h=44 px, baseline_y=26 px), overhanging both edges of rh=15.
    AtlasFakeCtx fc = { .w = 40u, .h = 44u, .baseline_y = 26 };
    BloodAndroidTextSource src = {
        .ctx = &fc,
        .rasterize = atlas_fake_rasterize,
        .font_metrics = atlas_fake_metrics,
        .free_bitmap = blood_android_text_free_bitmap,
        .encoded = true,
    };
    BloodAndroidTextAtlas *a = blood_android_text_atlas_create(256u, 2.0f, &src);
    CHECK(a != NULL);

    const uint8_t word[] = "\xd8\xaa\xd8\xac\xd8\xb1\xd9\x8a\xd8\xa8\xd9\x8a";
    const uint32_t wlen = (uint32_t)(sizeof(word) - 1u);
    BloodAndroidTextQuad q[1];
    uint32_t bn = 0u, on = 0u;

    // 1. No parent clip: vertical clip expands to cover the full quad while
    //    horizontal [rx, rx + rw] stays exact.
    TextRun tr = make_test_run(0u, wlen, 960u, 0u, 0u, 0u);
    tr.rect = (blood_f32x4){ 10.0f, 50.0f, 100.0f, 15.0f };
    CHECK(blood_android_text_atlas_shape(a, &tr, 1u, word, wlen, NULL, 0u, q, 1u, &bn, &on));
    CHECK(bn == 1u && on == 0u);
    CHECK(q[0].rect[1] < 50.0f && q[0].rect[1] + q[0].rect[3] > 65.0f);
    CHECK(nearf(q[0].clip[0], 10.0f) && nearf(q[0].clip[2], 100.0f));
    CHECK(nearf(q[0].clip[1], q[0].rect[1]));
    CHECK(nearf(q[0].clip[1] + q[0].clip[3], q[0].rect[1] + q[0].rect[3]));

    // 2. Tall inline parent clip (scroll view / row): full overhang remains visible.
    tr.clip = (blood_f32x4){ 0.0f, 0.0f, 300.0f, 200.0f };
    CHECK(blood_android_text_atlas_shape(a, &tr, 1u, word, wlen, NULL, 0u, q, 1u, &bn, &on));
    CHECK(bn == 1u);
    CHECK(nearf(q[0].clip[0], 10.0f) && nearf(q[0].clip[2], 100.0f));
    CHECK(nearf(q[0].clip[1], q[0].rect[1]));
    CHECK(nearf(q[0].clip[1] + q[0].clip[3], q[0].rect[1] + q[0].rect[3]));

    // 3. Tight inline parent clip (field / clip_children): strictly clamped to parent.
    tr.clip = (blood_f32x4){ 10.0f, 50.0f, 100.0f, 15.0f };
    CHECK(blood_android_text_atlas_shape(a, &tr, 1u, word, wlen, NULL, 0u, q, 1u, &bn, &on));
    CHECK(bn == 1u);
    CHECK(nearf(q[0].clip[0], 10.0f) && nearf(q[0].clip[1], 50.0f));
    CHECK(nearf(q[0].clip[2], 100.0f) && nearf(q[0].clip[3], 15.0f));

    // 4. Indexed rounded parent clip partially cutting the descender: clamped to parent.
    ClipRect parent = {
        .rect = { 10.0f, 40.0f, 80.0f, 28.0f },
        .radii = { 4.0f, 4.0f, 4.0f, 4.0f },
    };
    TextRun itr = make_test_run(0u, wlen, 960u, 0u, 0u, 0u);
    itr.rect = (blood_f32x4){ 10.0f, 50.0f, 100.0f, 15.0f };
    itr.align = UI_RUN_CLIP_INDEX | UI_RUN_BANDED;
    uint32_t ref_ix = 0u;
    memcpy(&itr.clip, &ref_ix, sizeof(ref_ix));
    CHECK(blood_android_text_atlas_shape(a, &itr, 1u, word, wlen, &parent, 1u, q, 1u, &bn, &on));
    CHECK(bn == 1u);
    CHECK(nearf(q[0].clip[0], 10.0f) && nearf(q[0].clip[2], 80.0f));
    CHECK(nearf(q[0].clip[1], q[0].rect[1]));
    CHECK(nearf(q[0].clip[1] + q[0].clip[3], 68.0f));
    CHECK(nearf(q[0].clip_radii[0], 0.0f) && nearf(q[0].clip_radii[1], 0.0f));
    CHECK(nearf(q[0].clip_radii[2], 4.0f) && nearf(q[0].clip_radii[3], 4.0f));

    // 5. Run fitting inside rh stays at [ry, ry + rh].
    TextRun fit = make_test_run(0u, wlen, 960u, 0u, 0u, 0u);
    fit.rect = (blood_f32x4){ 10.0f, 50.0f, 100.0f, 40.0f };
    CHECK(blood_android_text_atlas_shape(a, &fit, 1u, word, wlen, NULL, 0u, q, 1u, &bn, &on));
    CHECK(bn == 1u);
    CHECK(nearf(q[0].clip[1], 50.0f) && nearf(q[0].clip[3], 40.0f));

    // 6. fade_y preserves original parent vertical bounds.
    tr.clip = (blood_f32x4){ 0.0f, 20.0f, 300.0f, 100.0f };
    tr.fade_y = 12.0f;
    CHECK(blood_android_text_atlas_shape(a, &tr, 1u, word, wlen, NULL, 0u, q, 1u, &bn, &on));
    CHECK(bn == 1u);
    CHECK(nearf(q[0].fade_y, 12.0f));
    CHECK(nearf(q[0].fade_clip_y[0], 20.0f) && nearf(q[0].fade_clip_y[1], 100.0f));
    CHECK(nearf(q[0].clip[1], 20.0f) && nearf(q[0].clip[3], 100.0f));

    // All 6 shapes reused the single cached atlas entry.
    CHECK(fc.raster_calls == 1u);
    blood_android_text_atlas_destroy(a);
    return 0;
}

static void sim_gpu_upload(uint8_t *gpu, const BloodAndroidTextAtlas *p,
                           uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    if (p->stride == 1u) {
        x0 &= ~3u;
        uint32_t ax1 = (x1 + 3u) & ~3u;
        x1 = ax1 > p->dim ? p->dim : ax1;
    }
    size_t row_bytes = (size_t)p->dim * p->stride;
    size_t copy_bytes = (size_t)(x1 - x0) * p->stride;
    for (uint32_t y = y0; y < y1; ++y) {
        memcpy(gpu + (size_t)y * row_bytes + (size_t)x0 * p->stride,
               p->pixels + (size_t)y * row_bytes + (size_t)x0 * p->stride,
               copy_bytes);
    }
}

static bool sim_gpu_border_zero(const uint8_t *gpu, const BloodAndroidTextAtlas *p,
                                uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (x == 0u || y == 0u || x + w >= p->dim || y + h >= p->height) return false;
    size_t row_bytes = (size_t)p->dim * p->stride;
    for (uint32_t cx = x - 1u; cx <= x + w; ++cx) {
        for (uint32_t c = 0u; c < p->stride; ++c) {
            if (gpu[(size_t)(y - 1u) * row_bytes + (size_t)cx * p->stride + c] != 0u) return false;
            if (gpu[(size_t)(y + h) * row_bytes + (size_t)cx * p->stride + c] != 0u) return false;
        }
    }
    for (uint32_t cy = y; cy < y + h; ++cy) {
        for (uint32_t c = 0u; c < p->stride; ++c) {
            if (gpu[(size_t)cy * row_bytes + (size_t)(x - 1u) * p->stride + c] != 0u) return false;
            if (gpu[(size_t)cy * row_bytes + (size_t)(x + w) * p->stride + c] != 0u) return false;
        }
    }
    return true;
}

static int run_text_atlas_compact_tests(void) {
    const uint8_t keys[] = "s0s1s2s3s4l0n0n1";
    const uint32_t klen = (uint32_t)(sizeof(keys) - 1u);
    BloodAndroidTextQuad q[2];
    uint32_t bn = 0u, on = 0u;

    for (uint32_t is_color = 0u; is_color < 2u; ++is_color) {
        AtlasFakeCtx fc = { .w = 200u, .h = 20u, .color = is_color != 0u };
        BloodAndroidTextSource src = {
            .ctx = &fc,
            .rasterize = atlas_fake_rasterize,
            .font_metrics = atlas_fake_metrics,
            .free_bitmap = blood_android_text_free_bitmap,
            .encoded = is_color == 0u,
        };
        BloodAndroidTextAtlas *a = blood_android_text_atlas_create(256u, 1.0f, &src);
        CHECK(a != NULL);

        // Fill 5 stale shelves (each 200x20 occupies its own shelf in 256-wide atlas).
        for (uint32_t i = 0u; i < 5u; ++i) {
            TextRun tr = make_test_run(i * 2u, 2u, 224u, 200u, 50u, (uint8_t)(10u + i));
            CHECK(blood_android_text_atlas_shape(a, &tr, 1u, keys, klen, NULL, 0u, q, 2u, &bn, &on));
            CHECK(bn == 1u);
        }
        BloodAndroidTextAtlas *p = is_color ? blood_android_text_atlas_color(a, NULL) : a;
        CHECK(p != NULL);
        CHECK(p->stride == (is_color ? 4u : 1u));

        // Advance frame_seq past the 5 stale entries, then insert one narrow live entry.
        a->frame_seq += 5u;
        if (a->color) a->color->frame_seq = a->frame_seq;
        fc.w = 24u;
        fc.h = 12u;
        TextRun live = make_test_run(10u, 2u, 224u, 30u, 180u, 90u);
        CHECK(blood_android_text_atlas_shape(a, &live, 1u, keys, klen, NULL, 0u, q, 2u, &bn, &on));
        CHECK(bn == 1u);
        uint32_t old_used = p->shelf_y + p->shelf_h + 1u;
        CHECK(old_used > 100u);
        (void)blood_android_text_atlas_take_dirty_rect(p, NULL, NULL, NULL, NULL);

        // Simulate a GPU image holding stale 0xFF texels everywhere before compaction.
        size_t gpu_bytes = (size_t)p->dim * p->height * p->stride;
        uint8_t *gpu = (uint8_t *)malloc(gpu_bytes);
        CHECK(gpu != NULL);
        memset(gpu, 0xFF, gpu_bytes);

        // 1. Compaction keeps only the live 24x12 entry at (1, 1) and marks only
        //    [0, 26) x [0, 14) dirty instead of [0, 256) x [0, old_used).
        uint64_t gen0 = p->generation;
        CHECK(compact_plane(p, a->frame_seq));
        CHECK(p->generation == gen0 + 1u);
        CHECK(p->entry_count == 1u);
        uint32_t x0 = 0u, y0 = 0u, x1 = 0u, y1 = 0u;
        CHECK(blood_android_text_atlas_take_dirty_rect(p, &x0, &y0, &x1, &y1));
        CHECK(x0 == 0u && x1 == 26u && y0 == 0u && y1 == 14u);
        CHECK(y1 < old_used && x1 < p->dim);
        sim_gpu_upload(gpu, p, x0, y0, x1, y1);
        CHECK(sim_gpu_border_zero(gpu, p, 1u, 1u, 24u, 12u));
        // Rows >= new_used were not uploaded and still hold stale 0xFF in the simulated GPU.
        CHECK(gpu[(size_t)20u * p->dim * p->stride + 4u * p->stride] == 0xFFu);

        // 2. Next allocation on the same shelf past dirty_right (x=26) and a wide
        //    allocation on a new shelf past new_used (y=14) both upload their full
        //    1 px zero gutter over the stale GPU texels.
        fc.w = 16u;
        fc.h = 10u;
        TextRun n0 = make_test_run(12u, 2u, 224u, 90u, 40u, 210u);
        CHECK(blood_android_text_atlas_shape(a, &n0, 1u, keys, klen, NULL, 0u, q, 2u, &bn, &on));
        CHECK(bn == 1u);
        CHECK(blood_android_text_atlas_take_dirty_rect(p, &x0, &y0, &x1, &y1));
        CHECK(x0 == 25u && x1 == 43u && y0 == 0u && y1 == 12u);
        sim_gpu_upload(gpu, p, x0, y0, x1, y1);
        CHECK(sim_gpu_border_zero(gpu, p, 26u, 1u, 16u, 10u));

        fc.w = 220u;
        fc.h = 16u;
        TextRun n1 = make_test_run(14u, 2u, 224u, 120u, 120u, 10u);
        CHECK(blood_android_text_atlas_shape(a, &n1, 1u, keys, klen, NULL, 0u, q, 2u, &bn, &on));
        CHECK(bn == 1u);
        CHECK(blood_android_text_atlas_take_dirty_rect(p, &x0, &y0, &x1, &y1));
        CHECK(x0 == 0u && x1 == 222u && y0 == 13u && y1 == 31u);
        sim_gpu_upload(gpu, p, x0, y0, x1, y1);
        CHECK(sim_gpu_border_zero(gpu, p, 1u, 14u, 220u, 16u));
        free(gpu);

        // 3. OOM fallback clears the plane with clear_plane's dirty-rect contract.
        uint64_t gen_oom = p->generation;
        g_fail_atlas_malloc = true;
        CHECK(!compact_plane(p, a->frame_seq));
        g_fail_atlas_malloc = false;
        CHECK(p->generation == gen_oom + 1u && p->entry_count == 0u);
        if (is_color) {
            CHECK(!blood_android_text_atlas_take_dirty_rect(p, &x0, &y0, &x1, &y1));
        } else {
            CHECK(blood_android_text_atlas_take_dirty_rect(p, &x0, &y0, &x1, &y1));
            CHECK(x0 == 0u && x1 == 256u && y0 == 0u && y1 == 1u);
        }

        // 4. Empty repack (all entries stale, new_used == 0) clears cleanly.
        fc.w = 12u;
        fc.h = 8u;
        CHECK(blood_android_text_atlas_shape(a, &live, 1u, keys, klen, NULL, 0u, q, 2u, &bn, &on));
        (void)blood_android_text_atlas_take_dirty_rect(p, NULL, NULL, NULL, NULL);
        uint64_t gen_empty = p->generation;
        CHECK(!compact_plane(p, a->frame_seq + 10u));
        CHECK(p->generation == gen_empty + 1u && p->entry_count == 0u);
        if (is_color) {
            CHECK(!blood_android_text_atlas_take_dirty_rect(p, &x0, &y0, &x1, &y1));
        } else {
            CHECK(blood_android_text_atlas_take_dirty_rect(p, &x0, &y0, &x1, &y1));
            CHECK(x0 == 0u && x1 == 256u && y0 == 0u && y1 == 1u);
        }

        blood_android_text_atlas_destroy(a);
    }
    return 0;
}

static int run_text_color_probe_tests(void) {
    // Pure-ASCII detection (keycap sequences include U+FE0F/U+20E3 >= 0x80).
    CHECK(text_is_ascii((const uint8_t *)"", 0u));
    CHECK(text_is_ascii((const uint8_t *)"hello, world! 0-9 #*", 20u));
    for (unsigned b = 0u; b < 256u; ++b) {
        uint8_t byte = (uint8_t)b;
        CHECK(text_is_ascii(&byte, 1u) == (b < 0x80u));
    }
    const uint8_t keycap[] = "1\xef\xb8\x8f\xe2\x83\xa3";
    const uint8_t keycap_bare[] = "1\xe2\x83\xa3";
    const uint8_t grin[] = "\xf0\x9f\x98\x80";
    const uint8_t cafe[] = "caf\xc3\xa9";
    CHECK(!text_is_ascii(keycap, sizeof(keycap) - 1u));
    CHECK(!text_is_ascii(keycap_bare, sizeof(keycap_bare) - 1u));
    CHECK(!text_is_ascii(grin, sizeof(grin) - 1u));
    CHECK(!text_is_ascii(cafe, sizeof(cafe) - 1u));

    // Transparent pixels are never treated as color regardless of RGB.
    CHECK(!text_pixel_is_color(0x00ff0000u, 0xff161616u, true));
    CHECK(!text_pixel_is_color(0x0000ff00u, 0xffedededu, true));
    CHECK(!text_pixel_is_color(0x00000000u, 0xffffffffu, false));

    // Exhaustive 256 x 255 check: zero false positives across SkAlpha255To256
    // and c * a / 255 premultiply paired with rounded or truncated un-premultiply.
    for (uint32_t c = 0u; c < 256u; ++c) {
        uint32_t ink = 0xff000000u | (c << 16) | (c << 8) | c;
        for (uint32_t a = 1u; a < 256u; ++a) {
            uint32_t premul[3] = {
                (c * (a + 1u)) >> 8,
                (c * a) / 255u,
                (c * a + 127u) / 255u,
            };
            for (size_t m = 0u; m < 3u; ++m) {
                uint32_t pm = premul[m];
                uint32_t unpremul[2] = {
                    (pm * 255u + a / 2u) / a,
                    (pm * 255u) / a,
                };
                for (size_t r = 0u; r < 2u; ++r) {
                    uint32_t u = unpremul[r] > 255u ? 255u : unpremul[r];
                    uint32_t gray = (a << 24) | (u << 16) | (u << 8) | u;
                    CHECK(!text_pixel_is_color(gray, ink, true));
                    for (unsigned shift = 0u; shift < 24u; shift += 8u) {
                        uint32_t rgb = (ink & 0xffffffu) & ~(0xffu << shift);
                        uint32_t px = (a << 24) | rgb | (u << shift);
                        CHECK(!text_pixel_is_color(px, ink, true));
                    }
                }
            }
        }
    }

    // Regression case: default light text 0x161616 at a=150 -> p=12 -> u=20 (|d|*a = 300).
    CHECK(!text_pixel_is_color(0x96141414u, 0xff161616u, true));
    // Exact 510 boundary (2 * 255).
    CHECK(!text_pixel_is_color(0xff181616u, 0xff161616u, true));
    CHECK(text_pixel_is_color(0xff191616u, 0xff161616u, true));
    CHECK(!text_pixel_is_color(0x661b1616u, 0xff161616u, true));
    CHECK(text_pixel_is_color(0x661c1616u, 0xff161616u, true));
    // Linear probe (!encoded) stays exact against white.
    CHECK(text_pixel_is_color(0xfffeffffu, 0xffffffffu, false));

    // Real color and monochrome-ish emoji pixels stay classified as color.
    const uint32_t inks[2] = { 0xff161616u, 0xffedededu };
    const uint32_t emoji_px[] = {
        0xffe53935u, 0xffffb520u, 0xff1e88e5u, 0xff43a047u,
        0xffffffffu, 0xff000000u, 0xff212121u, 0xff424242u,
        0xffe0e0e0u, 0xff9e9e9eu, 0x40ffb520u,
    };
    for (size_t i = 0u; i < 2u; ++i) {
        for (size_t j = 0u; j < sizeof(emoji_px) / sizeof(emoji_px[0]); ++j) {
            CHECK(text_pixel_is_color(emoji_px[j], inks[i], true));
        }
    }

    // End-to-end rasterize on an encoded handle.
    BloodAndroidText *enc = blood_android_text_create_for_target(&g_fake_vm, true);
    CHECK(enc != NULL);
    BloodAndroidTextBitmap bmp;

    // Pure-ASCII skips the color probe even if fake pixels differ from ink.
    g_ink_rgb = 0xffb520;
    CHECK(blood_android_text_rasterize(
        enc, (const uint8_t *)"hello", 5u, 16.0f, 0u, NULL, 0u, 2.0f, 0xff161616u, &bmp));
    CHECK(bmp.alpha != NULL && bmp.argb == NULL);
    blood_android_text_free_bitmap(&bmp);

    // Non-ASCII within Skia rounding (|0x11 - 0x16| * 0x40 = 320, in (255, 510]) stays alpha-only.
    g_ink_rgb = 0x111111;
    CHECK(blood_android_text_rasterize(
        enc, cafe, sizeof(cafe) - 1u, 16.0f, 0u, NULL, 0u, 2.0f, 0xff161616u, &bmp));
    CHECK(bmp.alpha != NULL && bmp.argb == NULL);
    blood_android_text_free_bitmap(&bmp);

    // Keycap and color emoji runs produce ARGB.
    g_ink_rgb = 0x1e88e5;
    CHECK(blood_android_text_rasterize(
        enc, keycap, sizeof(keycap) - 1u, 16.0f, 0u, NULL, 0u, 2.0f, 0xff161616u, &bmp));
    CHECK(bmp.argb != NULL && bmp.alpha == NULL);
    blood_android_text_free_bitmap(&bmp);

    g_ink_rgb = 0xffb520;
    CHECK(blood_android_text_rasterize(
        enc, grin, sizeof(grin) - 1u, 16.0f, 0u, NULL, 0u, 2.0f, 0xff161616u, &bmp));
    CHECK(bmp.argb != NULL && bmp.alpha == NULL);
    blood_android_text_free_bitmap(&bmp);

    g_ink_rgb = 0xffffff;
    blood_android_text_destroy(enc);
    return 0;
}

#include "a11y_announce.h"

static int run_a11y_announce_tests(void) {
    BloodAndroidAnnouncements q = { 0 };
    const uint8_t hi[] = "Hi";
    CHECK(!blood_android_announce_push(NULL, hi, 2u, true));
    CHECK(!blood_android_announce_push(&q, NULL, 0u, true));
    CHECK(!blood_android_announce_push(&q, NULL, 4u, true));
    CHECK(!blood_android_announce_push(&q, hi, 0u, true));
    CHECK(!blood_android_announce_push(&q, hi, UINT64_MAX, true));
    CHECK(!blood_android_announce_push(&q, hi, BLOOD_ANDROID_MAX_ANNOUNCE_BYTES + 1u, true));
    CHECK(q.len == 0u && q.count == 0u && q.buf == NULL);

    // Reject ill-formed RFC 3629 UTF-8 (stray, overlong, surrogate, > U+10FFFF, truncated).
    const struct { const uint8_t *bytes; size_t len; } bad[] = {
        { (const uint8_t *)"\x80", 1u },
        { (const uint8_t *)"\xC0\xAF", 2u },
        { (const uint8_t *)"\xC1\xBF", 2u },
        { (const uint8_t *)"\xE0\x9F\xBF", 3u },
        { (const uint8_t *)"\xED\xA0\x80", 3u },
        { (const uint8_t *)"\xED\xBF\xBF", 3u },
        { (const uint8_t *)"\xF0\x8F\xBF\xBF", 4u },
        { (const uint8_t *)"\xF4\x90\x80\x80", 4u },
        { (const uint8_t *)"\xF5\x80\x80\x80", 4u },
        { (const uint8_t *)"\xC2", 1u },
        { (const uint8_t *)"\xE2\x82", 2u },
        { (const uint8_t *)"\xF0\x9F\x98", 3u },
        { (const uint8_t *)"ok\xFF", 3u },
    };
    for (size_t i = 0u; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        CHECK(!blood_android_announce_push(&q, bad[i].bytes, bad[i].len, true));
    }
    CHECK(q.len == 0u && q.count == 0u);

    // Preserve raw UTF-8 (2/3/4-byte scalars, U+10FFFF, embedded NUL) in FIFO wire order.
    const uint8_t multi[] = "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80\xF4\x8F\xBF\xBF";
    const uint8_t with_nul[] = { 'a', 0x00u, 'b' };
    CHECK(blood_android_announce_push(&q, multi, sizeof(multi) - 1u, true));
    CHECK(blood_android_announce_push(&q, with_nul, sizeof(with_nul), false));
    CHECK(q.count == 2u);
    CHECK(q.payload_bytes == (sizeof(multi) - 1u) + sizeof(with_nul));
    CHECK(q.len == 2u * BLOOD_ANDROID_ANNOUNCE_HEADER_BYTES + q.payload_bytes);
    CHECK(q.buf[0] == 1u && q.buf[1] == 13u && q.buf[2] == 0u && q.buf[3] == 0u && q.buf[4] == 0u);
    CHECK(memcmp(q.buf + 5u, multi, 13u) == 0);
    CHECK(q.buf[18] == 0u && q.buf[19] == 3u && q.buf[20] == 0u);
    CHECK(q.buf[21] == 0u && q.buf[22] == 0u);
    CHECK(memcmp(q.buf + 23u, with_nul, 3u) == 0);

    // Clear resets queue and enforces the per-event count cap without corrupting prior items.
    blood_android_announce_clear(&q);
    CHECK(q.len == 0u && q.payload_bytes == 0u && q.count == 0u);
    for (uint32_t i = 0u; i < BLOOD_ANDROID_MAX_ANNOUNCE_QUEUE; ++i) {
        CHECK(blood_android_announce_push(&q, hi, 2u, (i & 1u) != 0u));
    }
    size_t saved_len = q.len;
    CHECK(!blood_android_announce_push(&q, hi, 1u, true));
    CHECK(q.count == BLOOD_ANDROID_MAX_ANNOUNCE_QUEUE && q.len == saved_len);

    // Enforce exact total payload byte cap (64 KiB) and verify LE length encoding.
    blood_android_announce_clear(&q);
    uint8_t *big = malloc(BLOOD_ANDROID_MAX_ANNOUNCE_BYTES);
    CHECK(big != NULL);
    memset(big, 'x', BLOOD_ANDROID_MAX_ANNOUNCE_BYTES);
    CHECK(blood_android_announce_push(&q, big, BLOOD_ANDROID_MAX_ANNOUNCE_BYTES, true));
    CHECK(q.buf[1] == 0x00u && q.buf[2] == 0x00u && q.buf[3] == 0x01u && q.buf[4] == 0x00u);
    CHECK(!blood_android_announce_push(&q, hi, 1u, true));
    CHECK(q.count == 1u && q.payload_bytes == BLOOD_ANDROID_MAX_ANNOUNCE_BYTES);
    free(big);

    blood_android_announce_close(&q);
    CHECK(q.buf == NULL && q.len == 0u && q.cap == 0u && q.payload_bytes == 0u && q.count == 0u);
    return 0;
}

// Host regression probe for the exported blood_ui_a11y_announce symbol and
// BloodView JNI registration/delivery in native_activity.c + view_jni.inc.
#define BLOOD_ANDROID_VIEW
#include "native_activity.c"

// Minimal NDK, Vulkan, and Blood app stubs required to link native_activity.c.
AChoreographer *AChoreographer_getInstance(void) { return NULL; }
void AChoreographer_postFrameCallback(AChoreographer *, AChoreographer_frameCallback, void *) {}
AConfiguration *AConfiguration_new(void) { return NULL; }
void AConfiguration_delete(AConfiguration *) {}
void AConfiguration_fromAssetManager(AConfiguration *, struct AAssetManager *) {}
int32_t AConfiguration_getDensity(AConfiguration *) { return ACONFIGURATION_DENSITY_DEFAULT; }
int32_t AInputEvent_getType(const AInputEvent *) { return 0; }
int32_t AInputQueue_getEvent(AInputQueue *, AInputEvent **) { return -1; }
int32_t AInputQueue_preDispatchEvent(AInputQueue *, AInputEvent *) { return 0; }
void AInputQueue_finishEvent(AInputQueue *, AInputEvent *, int) {}
void AInputQueue_attachLooper(AInputQueue *, ALooper *, int, ALooper_callbackFunc, void *) {}
void AInputQueue_detachLooper(AInputQueue *) {}
int32_t AKeyEvent_getAction(const AInputEvent *) { return 0; }
int32_t AKeyEvent_getFlags(const AInputEvent *) { return 0; }
int32_t AKeyEvent_getKeyCode(const AInputEvent *) { return 0; }
int32_t AKeyEvent_getMetaState(const AInputEvent *) { return 0; }
int32_t AKeyEvent_getScanCode(const AInputEvent *) { return 0; }
int32_t AKeyEvent_getRepeatCount(const AInputEvent *) { return 0; }
int64_t AKeyEvent_getEventTime(const AInputEvent *) { return 0; }
int32_t AMotionEvent_getAction(const AInputEvent *) { return 0; }
int32_t AMotionEvent_getFlags(const AInputEvent *) { return 0; }
size_t AMotionEvent_getPointerCount(const AInputEvent *) { return 0; }
int32_t AMotionEvent_getPointerId(const AInputEvent *, size_t) { return 0; }
float AMotionEvent_getX(const AInputEvent *, size_t) { return 0.0f; }
float AMotionEvent_getY(const AInputEvent *, size_t) { return 0.0f; }
float AMotionEvent_getAxisValue(const AInputEvent *, int32_t, size_t) { return 0.0f; }
int64_t AMotionEvent_getEventTime(const AInputEvent *) { return 0; }
int __android_log_print(int, const char *, const char *, ...) { return 0; }
void __android_log_assert(const char *, const char *, const char *, ...) { abort(); }
ALooper *ALooper_forThread(void) { return NULL; }
void ANativeActivity_showSoftInput(ANativeActivity *, uint32_t) {}
void ANativeActivity_hideSoftInput(ANativeActivity *, uint32_t) {}
int32_t ANativeWindow_getWidth(ANativeWindow *) { return 0; }
int32_t ANativeWindow_getHeight(ANativeWindow *) { return 0; }
void ANativeWindow_acquire(ANativeWindow *) {}
void ANativeWindow_release(ANativeWindow *) {}
ANativeWindow *ANativeWindow_fromSurface(JNIEnv *, jobject) { return NULL; }

static const BloodAndroidRendererOps g_a11y_probe_renderer_ops = { 0 };
const BloodAndroidRendererOps *blood_android_vulkan_renderer_ops(void) {
    return &g_a11y_probe_renderer_ops;
}
BloodAndroidRenderer *blood_android_vulkan_create_view(
    ANativeWindow *, uint32_t, uint32_t, float, bool, bool) {
    return NULL;
}
uint64_t blood_android_vulkan_take_wait_ns(BloodAndroidRenderer *) { return 0uLL; }
void blood_android_vulkan_set_jvm(JavaVM *) {}

static uint32_t (*g_a11y_event_cb)(uint64_t handle, uint32_t kind) = NULL;
static const uint64_t g_a11y_app_handle = 0x100000001uLL;
static int g_a11y_close_calls = 0;
static int g_a11y_cb_failures = 0;

uint64_t blood_android_open(const uint8_t *, size_t) { return g_a11y_app_handle; }
bool blood_android_close(uint64_t handle) {
    if (handle == g_a11y_app_handle) g_a11y_close_calls++;
    return true;
}
uint32_t blood_android_event(uint64_t handle, uint32_t kind, uint32_t, int32_t, int32_t,
                             uint64_t, bool, const uint8_t *, size_t) {
    return g_a11y_event_cb ? g_a11y_event_cb(handle, kind) : 0u;
}
uint64_t blood_android_snapshot(uint64_t, uint8_t *, size_t) { return 0uLL; }
uint64_t blood_android_reader(uint64_t, uint8_t *, uint64_t) { return 0uLL; }
uint64_t blood_android_editor(uint64_t, uint8_t *, uint64_t) { return 0uLL; }
int32_t blood_last_trap_code(void) { return 0; }
const char *blood_last_trap_msg(void) { return ""; }

typedef jlong (*A11yOpenFn)(JNIEnv *, jclass, jobject, jbyteArray, jboolean, jboolean);
typedef void (*A11yCloseFn)(JNIEnv *, jclass, jlong);
typedef jint (*A11yEventFn)(JNIEnv *, jclass, jlong, jint, jint, jint, jint, jlong,
                            jbyteArray, jbooleanArray, jboolean, jboolean);
typedef jbyteArray (*A11yTakeFn)(JNIEnv *, jclass, jlong);

static struct {
    bool exc;
    int exc_clears;
    int fail_new_array; // 0 = ok, 1 = throw + NULL, 2 = throw + non-NULL ref
    bool fail_set_region;
    int live_local;
    int live_global;
    uint8_t *bytes;
    size_t len;
    A11yOpenFn open_fn;
    A11yCloseFn close_fn;
    A11yEventFn event_fn;
    A11yTakeFn take_fn;
} g_a11y_jni;

static FakeObject g_a11y_cls_tag;
static FakeObject g_a11y_ctx_tag;
static FakeObject g_a11y_arr_tag;

static jboolean a11y_ExceptionCheck(JNIEnv *) { return g_a11y_jni.exc ? JNI_TRUE : JNI_FALSE; }
static void a11y_ExceptionClear(JNIEnv *) {
    g_a11y_jni.exc = false;
    g_a11y_jni.exc_clears++;
}
static jobject a11y_NewGlobalRef(JNIEnv *, jobject obj) {
    if (obj) g_a11y_jni.live_global++;
    return obj;
}
static void a11y_DeleteGlobalRef(JNIEnv *, jobject obj) {
    if (obj) g_a11y_jni.live_global--;
}
static void a11y_DeleteLocalRef(JNIEnv *, jobject obj) {
    if (obj == &g_a11y_arr_tag) g_a11y_jni.live_local--;
}
static jclass a11y_FindClass(JNIEnv *, const char *name) {
    return strcmp(name, "org/bloodlang/ui/BloodView") == 0 ? &g_a11y_cls_tag : NULL;
}
static jbyteArray a11y_NewByteArray(JNIEnv *, jsize len) {
    if (g_a11y_jni.fail_new_array == 1) {
        g_a11y_jni.exc = true;
        return NULL;
    }
    if (g_a11y_jni.fail_new_array == 2) {
        g_a11y_jni.exc = true;
        g_a11y_jni.live_local++;
        return &g_a11y_arr_tag;
    }
    free(g_a11y_jni.bytes);
    g_a11y_jni.bytes = calloc(1u, (size_t)len);
    g_a11y_jni.len = (size_t)len;
    if (!g_a11y_jni.bytes) return NULL;
    g_a11y_jni.live_local++;
    return &g_a11y_arr_tag;
}
static void a11y_SetByteArrayRegion(JNIEnv *, jbyteArray arr, jsize start, jsize len,
                                    const jbyte *buf) {
    if (g_a11y_jni.fail_set_region) {
        g_a11y_jni.exc = true;
        return;
    }
    if (arr != &g_a11y_arr_tag || start != 0 || (size_t)len != g_a11y_jni.len) {
        g_a11y_cb_failures++;
        return;
    }
    memcpy(g_a11y_jni.bytes, buf, (size_t)len);
}
static jint a11y_RegisterNatives(JNIEnv *, jclass cls, const JNINativeMethod *methods, jint n) {
    if (cls != &g_a11y_cls_tag) return JNI_ERR;
    for (jint i = 0; i < n; ++i) {
        if (strcmp(methods[i].name, "open") == 0 &&
            strcmp(methods[i].signature, "(Landroid/content/Context;[BZZ)J") == 0) {
            g_a11y_jni.open_fn = (A11yOpenFn)methods[i].fnPtr;
        } else if (strcmp(methods[i].name, "close") == 0 &&
                   strcmp(methods[i].signature, "(J)V") == 0) {
            g_a11y_jni.close_fn = (A11yCloseFn)methods[i].fnPtr;
        } else if (strcmp(methods[i].name, "event") == 0 &&
                   strcmp(methods[i].signature, "(JIIIIJ[B[ZZZ)I") == 0) {
            g_a11y_jni.event_fn = (A11yEventFn)methods[i].fnPtr;
        } else if (strcmp(methods[i].name, "takeAnnouncements") == 0 &&
                   strcmp(methods[i].signature, "(J)[B") == 0) {
            g_a11y_jni.take_fn = (A11yTakeFn)methods[i].fnPtr;
        }
    }
    return JNI_OK;
}

static const struct JNINativeInterface_ g_a11y_env_table = {
    .ExceptionCheck = a11y_ExceptionCheck,
    .ExceptionClear = a11y_ExceptionClear,
    .DeleteLocalRef = a11y_DeleteLocalRef,
    .DeleteGlobalRef = a11y_DeleteGlobalRef,
    .NewGlobalRef = a11y_NewGlobalRef,
    .FindClass = a11y_FindClass,
    .NewByteArray = a11y_NewByteArray,
    .SetByteArrayRegion = a11y_SetByteArrayRegion,
    .RegisterNatives = a11y_RegisterNatives,
};
static JNIEnv g_a11y_env = &g_a11y_env_table;

static jint a11y_GetEnv(JavaVM *, void **out_env, jint version) {
    if (version != JNI_VERSION_1_6) return JNI_ERR;
    *out_env = &g_a11y_env;
    return JNI_OK;
}
static const struct JNIInvokeInterface_ g_a11y_vm_table = {
    .GetEnv = a11y_GetEnv,
};

static uint64_t (*const g_a11y_announce_export)(
    uint64_t, const uint8_t *, uint64_t, uint64_t) = blood_ui_a11y_announce;

static uint32_t a11y_cb_expect_rejected(uint64_t handle, uint32_t) {
    const uint8_t msg[] = "Saved";
    if (g_a11y_announce_export(handle, msg, 5u, 1u) != 0uLL) g_a11y_cb_failures++;
    return 0u;
}

static uint32_t a11y_cb_enqueue_batch(uint64_t handle, uint32_t) {
    const uint8_t first[] = "Ok \xF0\x9F\x98\x80";
    const uint8_t second[] = { 'a', 0x00u, 'b' };
    const uint8_t bad_utf8[] = "\xED\xA0\x80";
    if (g_a11y_announce_export(0uLL, first, 2u, 1u) != 0uLL) g_a11y_cb_failures++;
    if (g_a11y_announce_export(handle + 1uLL, first, 2u, 1u) != 0uLL) g_a11y_cb_failures++;
    if (g_a11y_announce_export(handle, NULL, 2u, 1u) != 0uLL) g_a11y_cb_failures++;
    if (g_a11y_announce_export(handle, first, 0u, 1u) != 0uLL) g_a11y_cb_failures++;
    if (g_a11y_announce_export(handle, first, BLOOD_ANDROID_MAX_ANNOUNCE_BYTES + 1u, 1u) != 0uLL) {
        g_a11y_cb_failures++;
    }
    if (g_a11y_announce_export(handle, bad_utf8, 3u, 1u) != 0uLL) g_a11y_cb_failures++;
    if (g_a11y_announce_export(handle, first, sizeof(first) - 1u, 1u) != 1uLL) {
        g_a11y_cb_failures++;
    }
    if (g_a11y_announce_export(handle, second, sizeof(second), 0u) != 1uLL) {
        g_a11y_cb_failures++;
    }
    return 0u;
}

static uint32_t a11y_cb_enqueue_one(uint64_t handle, uint32_t) {
    const uint8_t msg[] = "Hi";
    if (g_a11y_announce_export(handle, msg, 2u, 1u) != 1uLL) g_a11y_cb_failures++;
    return 0u;
}

static int run_a11y_announce_host_tests(void) {
    memset(&g_a11y_jni, 0, sizeof(g_a11y_jni));
    g_a11y_close_calls = 0;
    g_a11y_cb_failures = 0;
    g_a11y_event_cb = NULL;

    JavaVM vm = &g_a11y_vm_table;
    CHECK(blood_android_register_view((uint64_t)(uintptr_t)&vm) == JNI_VERSION_1_6);
    CHECK(g_a11y_jni.open_fn != NULL && g_a11y_jni.close_fn != NULL);
    CHECK(g_a11y_jni.event_fn != NULL && g_a11y_jni.take_fn != NULL);

    JNIEnv *env = &g_a11y_env;
    jlong token = g_a11y_jni.open_fn(env, &g_a11y_cls_tag, &g_a11y_ctx_tag, NULL,
                                     JNI_FALSE, JNI_FALSE);
    CHECK(token != 0 && g_a11y_jni.live_global == 1);

    // Rejected outside an active event.
    const uint8_t hi[] = "Hi";
    CHECK(g_a11y_announce_export(g_a11y_app_handle, hi, 2u, 1u) == 0uLL);
    CHECK(g_a11y_jni.take_fn(env, &g_a11y_cls_tag, token) == NULL);

    // Rejected while accessibility is disabled (or gated off by BloodView).
    g_a11y_event_cb = a11y_cb_expect_rejected;
    (void)g_a11y_jni.event_fn(env, &g_a11y_cls_tag, token, BLOOD_ANDROID_EV_TICK,
                              0, 0, 0, 1, NULL, NULL, JNI_FALSE, JNI_FALSE);
    CHECK(g_a11y_cb_failures == 0);
    CHECK(g_a11y_jni.take_fn(env, &g_a11y_cls_tag, token) == NULL);

    // Enabled event queues valid UTF-8 in FIFO order, rejects invalid calls, and drains once.
    g_a11y_event_cb = a11y_cb_enqueue_batch;
    (void)g_a11y_jni.event_fn(env, &g_a11y_cls_tag, token, BLOOD_ANDROID_EV_TICK,
                              0, 0, 0, 2, NULL, NULL, JNI_FALSE, JNI_TRUE);
    CHECK(g_a11y_cb_failures == 0);
    CHECK(g_a11y_announce_export(g_a11y_app_handle, hi, 2u, 1u) == 0uLL);

    jbyteArray packed = g_a11y_jni.take_fn(env, &g_a11y_cls_tag, token);
    const uint8_t expected[] = {
        1u, 7u, 0u, 0u, 0u, 'O', 'k', ' ', 0xF0u, 0x9Fu, 0x98u, 0x80u,
        0u, 3u, 0u, 0u, 0u, 'a', 0x00u, 'b',
    };
    CHECK(packed == &g_a11y_arr_tag && g_a11y_jni.live_local == 1);
    CHECK(g_a11y_jni.len == sizeof(expected));
    CHECK(memcmp(g_a11y_jni.bytes, expected, sizeof(expected)) == 0);
    a11y_DeleteLocalRef(env, packed);
    CHECK(g_a11y_jni.take_fn(env, &g_a11y_cls_tag, token) == NULL);

    // Undrained announcements are cleared at the start of the next event.
    g_a11y_event_cb = a11y_cb_enqueue_one;
    (void)g_a11y_jni.event_fn(env, &g_a11y_cls_tag, token, BLOOD_ANDROID_EV_TICK,
                              0, 0, 0, 3, NULL, NULL, JNI_FALSE, JNI_TRUE);
    g_a11y_event_cb = NULL;
    (void)g_a11y_jni.event_fn(env, &g_a11y_cls_tag, token, BLOOD_ANDROID_EV_TICK,
                              0, 0, 0, 4, NULL, NULL, JNI_FALSE, JNI_FALSE);
    CHECK(g_a11y_cb_failures == 0);
    CHECK(g_a11y_jni.take_fn(env, &g_a11y_cls_tag, token) == NULL);

    // JNI exceptions in NewByteArray / SetByteArrayRegion clear the exception,
    // release any local ref, and drop the failed batch without replay.
    g_a11y_event_cb = a11y_cb_enqueue_one;
    for (int mode = 1; mode <= 3; ++mode) {
        g_a11y_jni.fail_new_array = mode <= 2 ? mode : 0;
        g_a11y_jni.fail_set_region = mode == 3;
        g_a11y_jni.exc_clears = 0;
        (void)g_a11y_jni.event_fn(env, &g_a11y_cls_tag, token, BLOOD_ANDROID_EV_TICK,
                                  0, 0, 0, 5, NULL, NULL, JNI_FALSE, JNI_TRUE);
        CHECK(g_a11y_jni.take_fn(env, &g_a11y_cls_tag, token) == NULL);
        CHECK(!g_a11y_jni.exc && g_a11y_jni.exc_clears == 1);
        CHECK(g_a11y_jni.live_local == 0);
        g_a11y_jni.fail_new_array = 0;
        g_a11y_jni.fail_set_region = false;
        CHECK(g_a11y_jni.take_fn(env, &g_a11y_cls_tag, token) == NULL);
    }

    // Stopped and trapped hosts reject announcements even when a11y is enabled.
    BloodAndroidHost *host = blood_android_host_from_token((uint64_t)token);
    CHECK(host != NULL);
    g_a11y_event_cb = a11y_cb_expect_rejected;
    host->stopped = true;
    (void)g_a11y_jni.event_fn(env, &g_a11y_cls_tag, token, BLOOD_ANDROID_EV_TICK,
                              0, 0, 0, 6, NULL, NULL, JNI_FALSE, JNI_TRUE);
    host->stopped = false;
    host->trapped = true;
    (void)g_a11y_jni.event_fn(env, &g_a11y_cls_tag, token, BLOOD_ANDROID_EV_TICK,
                              0, 0, 0, 7, NULL, NULL, JNI_FALSE, JNI_TRUE);
    host->trapped = false;
    CHECK(g_a11y_cb_failures == 0);
    CHECK(g_a11y_jni.take_fn(env, &g_a11y_cls_tag, token) == NULL);

    g_a11y_jni.close_fn(env, &g_a11y_cls_tag, token);
    CHECK(g_a11y_close_calls == 1 && g_a11y_jni.live_global == 0 && g_a11y_jni.live_local == 0);
    free(g_a11y_jni.bytes);
    g_a11y_jni.bytes = NULL;
    g_a11y_event_cb = NULL;
    return 0;
}

int main(void) {
    if (run_android_text_tests() != 0) return 1;
    if (run_text_scratch_tests() != 0) return 1;
    if (run_text_atlas_perf_tests() != 0) return 1;
    if (run_text_atlas_compact_tests() != 0) return 1;
    if (run_text_locale_tests() != 0) return 1;
    if (run_text_atlas_descender_clip_tests() != 0) return 1;
    if (run_text_color_probe_tests() != 0) return 1;
    if (run_a11y_announce_tests() != 0) return 1;
    if (run_a11y_announce_host_tests() != 0) return 1;
    printf("vulkan_android_test[android-text]: ok\n");
    return 0;
}

#elif defined(TEST_VK_TEXT)

static bool g_fail_malloc = false;

static void *test_malloc(size_t size) {
    if (g_fail_malloc) return NULL;
    return malloc(size);
}

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <float.h>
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
static int g_measure_calls = 0;
static float g_measure_last_size = 0.0f;
static int g_font_metrics_calls = 0;
static BloodAndroidText *g_font_metrics_t = NULL;
static float g_font_metrics_size = 0.0f;
static uint32_t g_font_metrics_face = 0u;
static float *g_font_metrics_out = NULL;

static bool g_shape_ok = true;
static uint32_t g_shape_base = 0u;
static uint32_t g_shape_ov = 0u;
static bool g_shape_emit = false;
static BloodAndroidTextAtlas g_color;
static bool g_color_enabled, g_color_dirty;
static uint32_t g_color_x0 = 0u, g_color_y0 = 0u, g_color_x1 = 256u, g_color_y1 = 256u;
static uint64_t g_mask_gen = 0u, g_color_gen = 0u;
static uint8_t g_color_pixels[256u * 256u * 4u];
static int g_shape_calls = 0;
static const TextRun *g_shape_runs = NULL;
static uint32_t g_shape_run_count = 0u;
static const uint8_t *g_shape_bytes = NULL;
static uint64_t g_shape_nb = 0u;
static const ClipRect *g_shape_clips = NULL;
static uint32_t g_shape_nc = 0u;
static uint32_t g_shape_out_cap = 0u;

static bool g_dirty_enabled = false;
static uint32_t g_dirty_x0 = 0u;
static uint32_t g_dirty_x1 = 256u;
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

void blood_android_text_set_fonts(BloodAndroidText *t, struct BloodAndroidFonts *fonts) {
    (void)t; (void)fonts;
}

BloodAndroidText *blood_android_text_create_for_target(JavaVM *vm, bool encoded) {
    (void)encoded;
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
    (void)t; (void)text; (void)text_len; (void)face;
    (void)family; (void)family_len;
    g_measure_calls++;
    g_measure_last_size = size_pt;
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

bool blood_android_text_rasterize_locale(
    BloodAndroidText *t, const uint8_t *text, uint64_t text_len, float size_pt,
    uint32_t face, const uint8_t *family, uint64_t family_len,
    const uint8_t *locale, uint64_t locale_len, float scale,
    uint32_t ink, BloodAndroidTextBitmap *out) {
    (void)locale; (void)locale_len;
    return blood_android_text_rasterize(
        t, text, text_len, size_pt, face, family, family_len, scale, ink, out);
}

bool blood_android_text_rasterize(
    BloodAndroidText *t, const uint8_t *text, uint64_t text_len, float size_pt,
    uint32_t face, const uint8_t *family, uint64_t family_len, float scale,
    uint32_t ink, BloodAndroidTextBitmap *out) {
    (void)ink; (void)family; (void)family_len;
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
    free(bmp->argb);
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

void blood_android_text_atlas_set_encoded(BloodAndroidTextAtlas *a, bool encoded) {
    (void)a; (void)encoded;
}

static bool g_atlas_set_scale_ok = false;
bool blood_android_text_atlas_set_scale(BloodAndroidTextAtlas *a, float scale) {
    (void)a; (void)scale;
    return g_atlas_set_scale_ok;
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
        out[1].colored = g_color_enabled;
        out[1].overlay = 1u; out[1].band = 5u;
    }
    if (out_base_count != NULL) *out_base_count = g_shape_base;
    if (out_overlay_count != NULL) *out_overlay_count = g_shape_ov;
    return true;
}

BloodAndroidTextAtlas *blood_android_text_atlas_color(BloodAndroidTextAtlas *a, uint32_t *height) {
    (void)a;
    *height = g_color_enabled ? 256u : 0u;
    return g_color_enabled ? &g_color : NULL;
}

bool blood_android_text_atlas_take_dirty_rect(
    BloodAndroidTextAtlas *a, uint32_t *out_x0, uint32_t *out_y0,
    uint32_t *out_x1, uint32_t *out_y1) {
    if (a == &g_color) {
        if (!g_color_dirty) return false;
        if (out_x0 != NULL) *out_x0 = g_color_x0;
        if (out_y0 != NULL) *out_y0 = g_color_y0;
        if (out_x1 != NULL) *out_x1 = g_color_x1;
        if (out_y1 != NULL) *out_y1 = g_color_y1;
        g_color_dirty = false;
        return true;
    }
    g_take_dirty_calls++;
    if (!g_dirty_enabled) return false;
    if (out_x0 != NULL) *out_x0 = g_dirty_x0;
    if (out_y0 != NULL) *out_y0 = g_dirty_y0;
    if (out_x1 != NULL) *out_x1 = g_dirty_x1;
    if (out_y1 != NULL) *out_y1 = g_dirty_y1;
    g_dirty_enabled = false;
    return true;
}

bool blood_android_text_atlas_take_dirty(
    BloodAndroidTextAtlas *a, uint32_t *out_y0, uint32_t *out_y1) {
    return blood_android_text_atlas_take_dirty_rect(a, NULL, out_y0, NULL, out_y1);
}

const uint8_t *blood_android_text_atlas_pixels(
    const BloodAndroidTextAtlas *a, uint32_t *out_dim) {
    (void)a;
    if (out_dim != NULL) *out_dim = 256u;
    return a == &g_color ? g_color_pixels : g_pixels_return;
}

uint64_t blood_android_text_atlas_generation(const BloodAndroidTextAtlas *a) {
    return a == &g_color ? g_color_gen : g_mask_gen;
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
    CHECK(g_atlas_create_src.ctx == vt);
    CHECK(g_atlas_create_src.free_bitmap == blood_android_text_free_bitmap);
    CHECK(g_atlas_create_src.rasterize != NULL);
    CHECK(g_atlas_create_src.font_metrics != NULL);

    BloodAndroidTextBitmap bmp;
    memset(&bmp, 0, sizeof(bmp));
    const uint8_t sample_text[2] = { 'h', 'i' };
    CHECK(g_atlas_create_src.rasterize(
        g_atlas_create_src.ctx, sample_text, 2u, 14.0f, 2u, 1.25f, UINT32_MAX, &bmp) == true);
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
    CHECK(vt->mask.atlas_initialized == false);
    CHECK(vt->mask.pending_y0 == vt->dim && vt->mask.pending_y1 == 0u);
    g_shape_base = 1u;
    g_shape_ov = 0u;
    g_dirty_enabled = false;
    dirty_before = g_take_dirty_calls;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_is_zero(&prep));
    CHECK(g_take_dirty_calls == dirty_before + 1);
    CHECK(vt->mask.atlas_initialized == false);
    CHECK(vt->mask.pending_y0 == vt->dim && vt->mask.pending_y1 == 0u);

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
    CHECK(vt->mask.pending_y0 == 10u && vt->mask.pending_y1 == 256u);
    CHECK(vt->mask.atlas_initialized == false);

    g_pixels_return = g_pixels_data;
    g_create_buffer_rc = VK_ERROR_OUT_OF_HOST_MEMORY;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_is_zero(&prep));
    CHECK(g_dirty_enabled == false);
    CHECK(vt->mask.pending_y0 == 10u && vt->mask.pending_y1 == 256u);
    CHECK(vt->mask.staging[0].buf == VK_NULL_HANDLE);
    g_create_buffer_rc = VK_SUCCESS;

    g_alloc_rc = VK_ERROR_DEVICE_LOST;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_only_device_lost(&prep));
    CHECK(g_dirty_enabled == false);
    CHECK(vt->mask.pending_y0 == 10u && vt->mask.pending_y1 == 256u);
    CHECK(vt->mask.staging[0].buf == VK_NULL_HANDLE);
    g_alloc_rc = VK_SUCCESS;

    int buf_calls_before = g_create_buffer_calls;
    g_create_buffer_fail_at = buf_calls_before + 2;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_is_zero(&prep));
    CHECK(g_dirty_enabled == false);
    CHECK(g_create_buffer_calls == buf_calls_before + 2);
    CHECK(vt->mask.staging[0].buf != VK_NULL_HANDLE);
    CHECK(vt->mask.staging[0].mapped != NULL);
    CHECK(vt->frames[0].vb.buf == VK_NULL_HANDLE);
    CHECK(vt->mask.pending_y0 == 10u && vt->mask.pending_y1 == 256u);
    g_create_buffer_fail_at = 0;

    g_map_rc = VK_ERROR_DEVICE_LOST;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vt, 0u, &g_run_zero, 1u, NULL, 0u, NULL, 0u,
                                &prep) == false);
    CHECK(prep_only_device_lost(&prep));
    CHECK(g_dirty_enabled == false);
    CHECK(vt->mask.staging[0].buf != VK_NULL_HANDLE);
    CHECK(vt->frames[0].vb.buf == VK_NULL_HANDLE);
    CHECK(vt->mask.pending_y0 == 10u && vt->mask.pending_y1 == 256u);
    CHECK(vt->mask.atlas_initialized == false);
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
    CHECK(vtup->mask.pending_y0 == 256u && vtup->mask.pending_y1 == 0u);
    CHECK(vtup->mask.atlas_initialized == false);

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
    CHECK(vtup->mask.staging[0].mapped != NULL);
    CHECK(vtup->frames[0].vb.mapped != NULL);
    CHECK(memcmp(vtup->mask.staging[0].mapped,
                 g_pixels_data + 4u * 256u, 4u * 256u) == 0);
    CHECK(((uint8_t *)vtup->mask.staging[0].mapped)[4u * 256u] == 0xCCu);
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
    CHECK(vtup->mask.atlas_initialized == false);
    CHECK(vtup->mask.pending_y0 == 4u && vtup->mask.pending_y1 == 8u);

    // 11. Pending rows union before commit (asymmetric spans); record_upload keeps UNDEFINED.
    blood_vk_text_commit_submit(vtup, false);
    CHECK(vtup->mask.atlas_initialized == false);
    CHECK(vtup->mask.pending_y0 == 4u && vtup->mask.pending_y1 == 8u);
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
    CHECK(vtup->mask.atlas_initialized == false);
    CHECK(vtup->mask.pending_y0 == 2u && vtup->mask.pending_y1 == 8u);
    CHECK(memcmp(vtup->mask.staging[0].mapped,
                 g_pixels_data + 2u * 256u, 6u * 256u) == 0);
    CHECK(((uint8_t *)vtup->mask.staging[0].mapped)[6u * 256u] == 0xCCu);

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
    CHECK(vtup->mask.atlas_initialized == false);
    CHECK(vtup->mask.pending_y0 == 2u && vtup->mask.pending_y1 == 12u);
    CHECK(memcmp(vtup->mask.staging[0].mapped,
                 g_pixels_data + 2u * 256u, 10u * 256u) == 0);
    CHECK(((uint8_t *)vtup->mask.staging[0].mapped)[10u * 256u] == 0xCCu);

    VkCommandBuffer cmd = FAKE_HANDLE(VkCommandBuffer, 77u);
    g_barrier_count = 0;
    g_copy_valid = false;
    blood_vk_text_record_upload(vtup, cmd, 0u, 2u, 12u);
    CHECK(g_barrier_count == 2);
    CHECK(g_copy_valid == true);
    CHECK(g_copy_src == vtup->mask.staging[0].buf);
    CHECK(g_copy_dst == vtup->mask.atlas_img);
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
    CHECK(vtup->mask.atlas_initialized == false);

    // 12. Commit clears pending rows and switches later barriers to read layout.
    blood_vk_text_commit_submit(vtup, true);
    CHECK(vtup->mask.atlas_initialized == true);
    CHECK(vtup->mask.pending_y0 == vtup->dim);
    CHECK(vtup->mask.pending_y1 == 0u);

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
    CHECK(vtup->mask.atlas_initialized == true);
    CHECK(vtup->mask.pending_y0 == vtup->dim && vtup->mask.pending_y1 == 0u);

    g_dirty_enabled = true;
    g_dirty_y0 = 20u;
    g_dirty_y1 = 24u;
    memset(&prep, 0x5A, sizeof(prep));
    CHECK(blood_vk_text_prepare(vtup, 0u, &g_run_zero, 2u, NULL, 0u, NULL, 0u,
                                &prep) == true);
    CHECK(prep.has_upload == true);
    CHECK(prep.upload_y0 == 20u && prep.upload_y1 == 24u);
    CHECK(g_dirty_enabled == false);
    CHECK(vtup->mask.atlas_initialized == true);
    CHECK(vtup->mask.pending_y0 == 20u && vtup->mask.pending_y1 == 24u);
    CHECK(memcmp(vtup->mask.staging[0].mapped,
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

    // Lazily attach the second plane. Color-only uploads survive a missed
    // submit and keep mask and color quads in their original bands.
    blood_vk_text_commit_submit(vtup, true);
    CHECK(!vtup->color.atlas_img && !vtup->mixed_set && !vtup->color.staging[0].buf);
    CHECK(g_live_host_allocs == 2);
    g_color_enabled = g_color_dirty = true;
    g_color_pixels[0] = 0x91;
    g_create_buffer_fail_at = g_create_buffer_calls + 1;
    CHECK(blood_vk_text_prepare(vtup, 0u, &g_run_zero, 2u, NULL, 0u, NULL, 0u, &prep));
    CHECK(!prep.has_upload && gpu[0].color[3] > 0 && gpu[1].color[3] == 0);
    g_create_buffer_fail_at = 0;
    for (int attempt = 0; attempt < 2; ++attempt) {
        CHECK(blood_vk_text_prepare(vtup, 0u, &g_run_zero, 2u, NULL, 0u, NULL, 0u, &prep));
        CHECK(prep.has_upload && prep.upload_y0 == 0 && prep.upload_y1 == 0);
        CHECK(prep.band_counts[3] == 1 && prep.band_counts[261] == 1);
        CHECK(vtup->mixed_set && vtup->mixed_set != vtup->desc_set);
        CHECK(vtup->mask.atlas_initialized && !vtup->color.atlas_initialized);
        CHECK(((uint8_t *)vtup->color.staging[0].mapped)[0] == 0x91);
        CHECK(gpu[0].color[3] > 0 && gpu[1].color[3] == -0.8f);
        g_barrier_count = 0;
        blood_vk_text_record_upload(vtup, cmd, 0u, prep.upload_y0, prep.upload_y1);
        CHECK(g_barrier_count == 2 && g_barriers[0].image == vtup->color.atlas_img);
        CHECK(g_copy_region.imageExtent.height == 256u);
    }
    blood_vk_text_commit_submit(vtup, true);
    CHECK(vtup->color.atlas_initialized && !vtup->color.pending_y1);
    g_color_enabled = false;

    // Tight dirty-rect uploads: R8 4-byte alignment, skipped-frame union across
    // both frame slots, generation-change reset, and RGBA8 tight packing.
    CHECK(g_live_host_allocs == 3);
    memset(vtup->mask.staging[0].mapped, 0xCC, vtup->mask.staging[0].cap);
    g_dirty_enabled = true;
    g_dirty_x0 = 13u; g_dirty_x1 = 30u;
    g_dirty_y0 = 30u; g_dirty_y1 = 34u;
    CHECK(blood_vk_text_prepare(vtup, 0u, &g_run_zero, 2u, NULL, 0u, NULL, 0u, &prep));
    CHECK(prep.has_upload && prep.upload_y0 == 30u && prep.upload_y1 == 34u);
    CHECK(vtup->mask.pending_x0 == 12u && vtup->mask.pending_x1 == 32u);
    for (uint32_t row = 0u; row < 4u; ++row) {
        CHECK(memcmp((const uint8_t *)vtup->mask.staging[0].mapped + row * 20u,
                     g_pixels_data + (30u + row) * 256u + 12u, 20u) == 0);
    }
    CHECK(((const uint8_t *)vtup->mask.staging[0].mapped)[4u * 20u] == 0xCCu);
    g_copy_valid = false;
    blood_vk_text_record_upload(vtup, cmd, 0u, prep.upload_y0, prep.upload_y1);
    CHECK(g_copy_valid && g_copy_region.bufferOffset == 0u && g_copy_region.bufferRowLength == 0u);
    CHECK(g_copy_region.imageOffset.x == 12 && g_copy_region.imageOffset.y == 30);
    CHECK(g_copy_region.imageExtent.width == 20u && g_copy_region.imageExtent.height == 4u);

    // Skip commit_submit on frame 0; frame 1 unions the new rect into [12, 64) x [30, 36).
    g_dirty_enabled = true;
    g_dirty_x0 = 50u; g_dirty_x1 = 61u;
    g_dirty_y0 = 32u; g_dirty_y1 = 36u;
    CHECK(blood_vk_text_prepare(vtup, 1u, &g_run_zero, 2u, NULL, 0u, NULL, 0u, &prep));
    CHECK(vtup->mask.pending_x0 == 12u && vtup->mask.pending_x1 == 64u);
    CHECK(vtup->mask.pending_y0 == 30u && vtup->mask.pending_y1 == 36u);
    for (uint32_t row = 0u; row < 6u; ++row) {
        CHECK(memcmp((const uint8_t *)vtup->mask.staging[1].mapped + row * 52u,
                     g_pixels_data + (30u + row) * 256u + 12u, 52u) == 0);
    }
    g_copy_valid = false;
    blood_vk_text_record_upload(vtup, cmd, 1u, prep.upload_y0, prep.upload_y1);
    CHECK(g_copy_valid && g_copy_src == vtup->mask.staging[1].buf);
    CHECK(g_copy_region.imageOffset.x == 12 && g_copy_region.imageOffset.y == 30);
    CHECK(g_copy_region.imageExtent.width == 52u && g_copy_region.imageExtent.height == 6u);

    // Skip commit_submit again, then bump generation (clear_plane): stale rect is dropped.
    g_mask_gen = 1u;
    g_dirty_enabled = true;
    g_dirty_x0 = 0u; g_dirty_x1 = 256u;
    g_dirty_y0 = 0u; g_dirty_y1 = 8u;
    CHECK(blood_vk_text_prepare(vtup, 0u, &g_run_zero, 2u, NULL, 0u, NULL, 0u, &prep));
    CHECK(vtup->mask.pending_x0 == 0u && vtup->mask.pending_x1 == 256u);
    CHECK(vtup->mask.pending_y0 == 0u && vtup->mask.pending_y1 == 8u);
    blood_vk_text_commit_submit(vtup, true);
    CHECK(vtup->mask.pending_x0 == 256u && vtup->mask.pending_x1 == 0u);

    // Tight RGBA8 color-plane upload (already 4 bytes/texel, no extra x padding).
    g_color_enabled = true;
    g_color_dirty = true;
    g_color_x0 = 5u; g_color_x1 = 11u;
    g_color_y0 = 10u; g_color_y1 = 13u;
    for (uint32_t row = 0u; row < 3u; ++row) {
        for (uint32_t col = 0u; col < 6u; ++col) {
            uint8_t *cp = g_color_pixels + ((10u + row) * 256u + (5u + col)) * 4u;
            cp[0] = (uint8_t)(row + 1u);
            cp[1] = (uint8_t)(col + 2u);
            cp[2] = 0x55u;
            cp[3] = 0xFFu;
        }
    }
    memset(vtup->color.staging[0].mapped, 0xEE, vtup->color.staging[0].cap);
    CHECK(blood_vk_text_prepare(vtup, 0u, &g_run_zero, 2u, NULL, 0u, NULL, 0u, &prep));
    CHECK(prep.has_upload && prep.upload_y0 == 0u && prep.upload_y1 == 0u);
    for (uint32_t row = 0u; row < 3u; ++row) {
        CHECK(memcmp((const uint8_t *)vtup->color.staging[0].mapped + row * 24u,
                     g_color_pixels + ((10u + row) * 256u + 5u) * 4u, 24u) == 0);
    }
    CHECK(((const uint8_t *)vtup->color.staging[0].mapped)[3u * 24u] == 0xEEu);
    g_copy_valid = false;
    blood_vk_text_record_upload(vtup, cmd, 0u, prep.upload_y0, prep.upload_y1);
    CHECK(g_copy_valid && g_copy_dst == vtup->color.atlas_img);
    CHECK(g_copy_region.bufferOffset == 0u && g_copy_region.bufferRowLength == 0u);
    CHECK(g_copy_region.imageOffset.x == 5 && g_copy_region.imageOffset.y == 10);
    CHECK(g_copy_region.imageExtent.width == 6u && g_copy_region.imageExtent.height == 3u);
    blood_vk_text_commit_submit(vtup, true);
    CHECK(vtup->color.pending_x0 == 256u && vtup->color.pending_x1 == 0u);
    g_color_enabled = false;
    g_dirty_x0 = 0u; g_dirty_x1 = 256u;
    g_color_x0 = 0u; g_color_x1 = 256u; g_color_y0 = 0u; g_color_y1 = 256u;
    g_mask_gen = 0u;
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
    CHECK(blood_vk_text_rebuild_pipeline(vtup, rp, false, &pdl) == false);
    CHECK(pdl == true);
    CHECK(vtup->pipeline == VK_NULL_HANDLE);
    CHECK(g_destroy_pipeline_calls == 1);
    CHECK(g_destroy_shader_module_calls == 2);
    g_create_graphics_rc = VK_SUCCESS;

    CHECK(g_live_host_allocs == 5);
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

    // blood_vk_text_measure quantizes finite positive pt to 1/64 pt before
    // multiplying by measure_scale, matching TextRun's size_pt_to_milli.
    BloodVkTextVk vk_enc = vk;
    vk_enc.encoded = true;
    bool dl_enc = true;
    BloodVkText *vt_enc = blood_vk_text_create(
        vm, 2.625f, 256u, &vk_enc, rp, &dl_enc);
    CHECK(vt_enc != NULL && dl_enc == false);
    const uint8_t mword[] = "abc";
    g_measure_calls = 0;
    float mw = blood_vk_text_measure(vt_enc, mword, 3u, 12.0f * 1.3f, 0u, NULL, 0u);
    CHECK(g_measure_calls == 1 && g_measure_last_size == (998.0f / 64.0f) * 2.625f);
    CHECK(fabsf(mw - 11.0f / 2.625f) < 1e-6f);
    (void)blood_vk_text_measure(vt_enc, mword, 3u, 998.0f / 64.0f, 0u, NULL, 0u);
    CHECK(g_measure_last_size == (998.0f / 64.0f) * 2.625f);
    // 16 sp at 1.3x (20.2 dp) stays above 53.0 px at 420 dpi (2.625 px/dp).
    (void)blood_vk_text_measure(vt_enc, mword, 3u, 20.2f, 0u, NULL, 0u);
    CHECK(g_measure_last_size == (1293.0f / 64.0f) * 2.625f && g_measure_last_size > 53.0f);
    float enc_fm[4] = { 0 };
    CHECK(blood_vk_text_font_metrics(vt_enc, 20.2f, 0u, enc_fm));
    CHECK(g_font_metrics_size == (1293.0f / 64.0f) * 2.625f);
    // Exact 1/64 pt sizes (including 1.0x UI sizes) do not shift.
    const float exact_pts[] = { 11.0f, 12.0f, 12.5f, 14.0f, 15.0f, 16.0f, 19.5f, 28.0f };
    for (size_t i = 0u; i < sizeof(exact_pts) / sizeof(exact_pts[0]); ++i) {
        (void)blood_vk_text_measure(vt_enc, mword, 3u, exact_pts[i], 0u, NULL, 0u);
        CHECK(g_measure_last_size == exact_pts[i] * 2.625f);
    }
    // Clamp boundaries match size_pt_to_milli ([1, 65535] / 64).
    (void)blood_vk_text_measure(vt_enc, mword, 3u, FLT_TRUE_MIN, 0u, NULL, 0u);
    CHECK(g_measure_last_size == (1.0f / 64.0f) * 2.625f);
    (void)blood_vk_text_measure(vt_enc, mword, 3u, 0.001f, 0u, NULL, 0u);
    CHECK(g_measure_last_size == (1.0f / 64.0f) * 2.625f);
    (void)blood_vk_text_measure(vt_enc, mword, 3u, 1023.984375f, 0u, NULL, 0u);
    CHECK(g_measure_last_size == (65535.0f / 64.0f) * 2.625f);
    (void)blood_vk_text_measure(vt_enc, mword, 3u, 5000.0f, 0u, NULL, 0u);
    CHECK(g_measure_last_size == (65535.0f / 64.0f) * 2.625f);
    // Non-positive and non-finite sizes pass through unquantized.
    (void)blood_vk_text_measure(vt_enc, mword, 3u, 0.0f, 0u, NULL, 0u);
    CHECK(g_measure_last_size == 0.0f);
    (void)blood_vk_text_measure(vt_enc, mword, 3u, -4.0f, 0u, NULL, 0u);
    CHECK(g_measure_last_size == -4.0f * 2.625f);
    (void)blood_vk_text_measure(vt_enc, mword, 3u, NAN, 0u, NULL, 0u);
    CHECK(isnan(g_measure_last_size));
    (void)blood_vk_text_measure(vt_enc, mword, 3u, INFINITY, 0u, NULL, 0u);
    CHECK(isinf(g_measure_last_size) && g_measure_last_size > 0.0f);
    (void)blood_vk_text_measure(vt_enc, mword, 3u, -INFINITY, 0u, NULL, 0u);
    CHECK(isinf(g_measure_last_size) && g_measure_last_size < 0.0f);
    // Scale updates preserve pre-scale quantization.
    g_atlas_set_scale_ok = true;
    blood_vk_text_set_scale(vt_enc, 3.0f);
    g_atlas_set_scale_ok = false;
    (void)blood_vk_text_measure(vt_enc, mword, 3u, 12.0f * 1.3f, 0u, NULL, 0u);
    CHECK(g_measure_last_size == (998.0f / 64.0f) * 3.0f);
    blood_vk_text_destroy(vt_enc, false);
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
static VkQuadGpu g_vb_storage[2][9];
static uint32_t draw_first[8], draw_vertices[8];
static bool saw_icon;
static TextRun g_last_runs[4];
static uint32_t g_last_run_count;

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
    BloodVkText *vt, VkRenderPass render_pass, bool encoded, bool *out_device_lost) {
    (void)encoded;
    (void)vt; (void)render_pass;
    g_text_rebuild_calls++;
    if (out_device_lost != NULL) *out_device_lost = false;
    return false;
}

void blood_vk_text_set_fonts(BloodVkText *vt, struct BloodAndroidFonts *fonts) {
    (void)vt; (void)fonts;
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
    g_last_run_count = nr;
    if (runs != NULL && nr > 0u) {
        uint32_t keep = nr < 4u ? nr : 4u;
        memcpy(g_last_runs, runs, (size_t)keep * sizeof(TextRun));
    }
    if (nr == 2 && runs[0].byte_len == 3 && runs[0].byte_off + 3 <= nb) {
        saw_icon = !memcmp(bytes + runs[0].byte_off, "★", 3) && runs[1].byte_off == 0 &&
            ui_run_band(runs) == 2 && nc == 2 && clips[1].rect[2] == 40;
    }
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

static VkResult g_wait_fences_rc = VK_SUCCESS;
static VKAPI_ATTR VkResult VKAPI_CALL stub_WaitForFences(
    VkDevice device, uint32_t count, const VkFence *fences, VkBool32 wait_all,
    uint64_t timeout) {
    (void)device; (void)count; (void)fences; (void)wait_all; (void)timeout;
    g_wait_fences_calls++;
    return g_wait_fences_rc;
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

static VkClearValue g_clear;
static VkExtent2D g_rp_areas[8];
static VkExtent2D g_rp_scissors[8];
static VkViewport g_rp_viewports[8];
static uint32_t g_rp_count = 0u, g_vp_count = 0u, g_sc_count = 0u;
static VKAPI_ATTR void VKAPI_CALL stub_CmdBeginRenderPass(
    VkCommandBuffer cmd, const VkRenderPassBeginInfo *info,
    VkSubpassContents contents) {
    (void)cmd; (void)contents;
    g_clear = info->pClearValues[0];
    if (g_rp_count < 8u) g_rp_areas[g_rp_count] = info->renderArea.extent;
    g_rp_count++;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdEndRenderPass(VkCommandBuffer cmd) {
    (void)cmd;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdSetViewport(
    VkCommandBuffer cmd, uint32_t first, uint32_t count,
    const VkViewport *viewports) {
    (void)cmd; (void)first;
    if (count > 0u && g_vp_count < 8u) g_rp_viewports[g_vp_count] = viewports[0];
    g_vp_count++;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdSetScissor(
    VkCommandBuffer cmd, uint32_t first, uint32_t count,
    const VkRect2D *scissors) {
    (void)cmd; (void)first;
    if (count > 0u && g_sc_count < 8u) g_rp_scissors[g_sc_count] = scissors[0].extent;
    g_sc_count++;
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

static VKAPI_ATTR void VKAPI_CALL stub_CmdBindDescriptorSets(
    VkCommandBuffer cmd, VkPipelineBindPoint bind_point, VkPipelineLayout layout,
    uint32_t first_set, uint32_t count, const VkDescriptorSet *sets,
    uint32_t dyn_count, const uint32_t *dyn_offsets) {
    (void)cmd; (void)bind_point; (void)layout; (void)first_set; (void)count;
    (void)sets; (void)dyn_count; (void)dyn_offsets;
}

static VKAPI_ATTR void VKAPI_CALL stub_CmdDraw(
    VkCommandBuffer cmd, uint32_t vertex_count, uint32_t instance_count,
    uint32_t first_vertex, uint32_t first_instance) {
    (void)cmd; (void)first_vertex; (void)first_instance;
    if (g_cmd_draw_calls < 8) {
        draw_first[g_cmd_draw_calls] = first_instance;
        draw_vertices[g_cmd_draw_calls] = vertex_count;
    }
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
        f->vb_capacity = 8u;
        f->pixel_capacity = sizeof(VkQuadGpu);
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
    r->vk.CmdBindDescriptorSets = stub_CmdBindDescriptorSets;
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

static bool supports_unorm;
static bool lists_unorm;

static VkResult VKAPI_CALL trial_formats(VkPhysicalDevice d, VkSurfaceKHR s, uint32_t *count, VkSurfaceFormatKHR *list) {
    (void)d; (void)s;
    *count = lists_unorm ? 2 : 1;
    if (list) {
        list[0] = (VkSurfaceFormatKHR){ VK_FORMAT_R8G8B8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
        if (lists_unorm) list[1] = (VkSurfaceFormatKHR){ VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
    }
    return VK_SUCCESS;
}

static void VKAPI_CALL trial_properties(VkPhysicalDevice d, VkFormat fmt, VkFormatProperties *props) {
    (void)d;
    *props = (VkFormatProperties){0};
    if (supports_unorm || fmt == VK_FORMAT_R8G8B8A8_SRGB)
        props->optimalTilingFeatures = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
}

static VkExtent2D g_card_create_extents[4];
static int g_card_create_calls = 0;
static int g_card_destroy_calls = 0;

static VkResult VKAPI_CALL no_card_memory(VkDevice d, const VkImageCreateInfo *info,
    const VkAllocationCallbacks *alloc, VkImage *out) {
    (void)d; (void)alloc; (void)out;
    if (info && g_card_create_calls < 4) {
        g_card_create_extents[g_card_create_calls] = (VkExtent2D){ info->extent.width, info->extent.height };
    }
    g_card_create_calls++;
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

static void VKAPI_CALL sampled_format(VkPhysicalDevice d, VkFormat fmt, VkFormatProperties *props) {
    (void)d; (void)fmt;
    *props = (VkFormatProperties){ .optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT };
}

static VKAPI_ATTR void VKAPI_CALL free_card_image(VkDevice d, VkImage image, const VkAllocationCallbacks *alloc) {
    (void)d; (void)image; (void)alloc;
    g_card_destroy_calls++;
}

static void set_f16_lane0(void *dst, uint16_t h) {
    const uint16_t v[4] = { h, 0u, 0u, 0u };
    memcpy(dst, v, sizeof(v));
}

static bool card_prepare_one(BloodAndroidRenderer *r, const BloodVkFrame *f, VkDraws *draws,
    const BloodVkTextFramePrep *text, float s, CardRange *range) {
    CardRange ranges[VK_MAX_CARDS] = {0};
    uint32_t n = card_prepare_all(r, f, draws, text, s, ranges);
    if (n == 0u) return false;
    *range = ranges[0];
    return true;
}

static uint32_t g_card_pool_max_sets = 0u;
static uint32_t g_card_set_seq = 500u;
static VKAPI_ATTR VkResult VKAPI_CALL card_stub_CreateSampler(
    VkDevice d, const VkSamplerCreateInfo *ci, const VkAllocationCallbacks *a, VkSampler *out) {
    (void)d; (void)ci; (void)a; *out = FAKE_HANDLE(VkSampler, 1u); return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL card_stub_DestroySampler(
    VkDevice d, VkSampler s, const VkAllocationCallbacks *a) { (void)d; (void)s; (void)a; }
static VKAPI_ATTR VkResult VKAPI_CALL card_stub_CreateDescriptorSetLayout(
    VkDevice d, const VkDescriptorSetLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorSetLayout *out) {
    (void)d; (void)ci; (void)a; *out = FAKE_HANDLE(VkDescriptorSetLayout, 1u); return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL card_stub_DestroyDescriptorSetLayout(
    VkDevice d, VkDescriptorSetLayout l, const VkAllocationCallbacks *a) { (void)d; (void)l; (void)a; }
static VKAPI_ATTR VkResult VKAPI_CALL card_stub_CreateDescriptorPool(
    VkDevice d, const VkDescriptorPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorPool *out) {
    (void)d; (void)a;
    g_card_pool_max_sets = ci->maxSets;
    *out = FAKE_HANDLE(VkDescriptorPool, 1u);
    return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL card_stub_DestroyDescriptorPool(
    VkDevice d, VkDescriptorPool p, const VkAllocationCallbacks *a) { (void)d; (void)p; (void)a; }
static VKAPI_ATTR VkResult VKAPI_CALL card_stub_AllocateDescriptorSets(
    VkDevice d, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *out) {
    (void)d; (void)ai;
    *out = FAKE_HANDLE(VkDescriptorSet, ++g_card_set_seq);
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL card_stub_CreatePipelineLayout(
    VkDevice d, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineLayout *out) {
    (void)d; (void)ci; (void)a; *out = FAKE_HANDLE(VkPipelineLayout, 1u); return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL card_stub_DestroyPipelineLayout(
    VkDevice d, VkPipelineLayout l, const VkAllocationCallbacks *a) { (void)d; (void)l; (void)a; }
static VKAPI_ATTR void VKAPI_CALL card_stub_CmdPipelineBarrier(
    VkCommandBuffer cmd, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags dep,
    uint32_t mc, const VkMemoryBarrier *mb, uint32_t bc, const VkBufferMemoryBarrier *bb,
    uint32_t ic, const VkImageMemoryBarrier *ib) {
    (void)cmd; (void)src; (void)dst; (void)dep; (void)mc; (void)mb; (void)bc; (void)bb; (void)ic; (void)ib;
}

static QuadInst make_card_marker(uint32_t kind, uint32_t first_band, uint32_t last_band,
    bool overlay, uint16_t key_tag, uint16_t alpha_f16) {
    QuadInst m = make_valid_quad();
    m.kind = kind;
    m.flags = (first_band << UI_FLAG_DRAW_BAND_SHIFT) | (overlay ? UI_FLAG_OVERLAY : 0u);
    m.clip = (blood_f32x4){ 0.0f, 0.5f, 0.5f, (float)last_band };
    set_f16_lane0(&m.radii, key_tag);
    set_f16_lane0(&m.border, alpha_f16);
    return m;
}

static int test_card(void) {
    BloodAndroidRenderer r = {
        .max_image_dim_2d = 2048,
        .max_fb_width = 2048,
        .max_fb_height = 2048,
        .card = { .pass = FAKE_HANDLE(VkRenderPass, 9), .pipeline = FAKE_HANDLE(VkPipeline, 10) },
    };
    r.vk.GetPhysicalDeviceFormatProperties = sampled_format;
    r.vk.CreateImage = no_card_memory;
    QuadInst marker = make_valid_quad();
    marker.kind = 0x524f5400u;
    marker.clip = (blood_f32x4){ 3, .5f, .5f, 1 };
    VkDraws draws = { .cards = { .items = { marker }, .count = 1u } };
    draws.counts[RECT][1] = 1;
    VkQuadGpu rect = { .rect = {4,5,16,12} };
    BloodVkFrame f = { .vb_mapped = &rect };
    VkTextQuadGpu glyph = { .rect = {7,8,5,6} };
    BloodVkTextFramePrep text = { .vertices = &glyph };
    text.band_counts[1] = 1;
    CardRange range;
    CHECK(!card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    CHECK(rect.rect[0] == 4 && glyph.rect[0] == 7 && !r.card.slots[0].image && r.card.pipeline && r.card.pass);
    r.card.slots[0].image = FAKE_HANDLE(VkImage, 1);
    r.card.slots[0].size = (VkExtent2D){58,48};
    CHECK(card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    CHECK(range.pose.pivot[0] == 12 && range.pose.pivot[1] == 11);
    uint64_t key = r.card.slots[0].pending;
    marker.rect[0] += 13.375f;
    marker.clip[0] = 8;
    draws.cards.items[0] = marker;
    rect.rect[0] = 17.375f;
    rect.rect[1] = 5;
    glyph.rect[0] = 20.375f;
    glyph.rect[1] = 8;
    CHECK(card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    CHECK(r.card.slots[0].pending == key && range.pose.pivot[0] == 25.375f);
    rect.rect[0] = 17.375f;
    rect.rect[1] = 5;
    glyph.rect[0] = 20.375f;
    glyph.rect[1] = 8;
    glyph.uv[0] = .75f;
    CHECK(card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    CHECK(r.card.slots[0].pending != key);
    r.vk.WaitForFences = stub_WaitForFences;
    r.vk.DestroyImage = free_card_image;
    draws.cards.count = 0u;
    r.card.slots[0].content = key;
    CHECK(!card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    CHECK(!r.card.slots[0].image && !r.card.slots[0].pending && !r.card.slots[0].content);

    // Stretch marker: zero gutter (ceil(16 * 2.625) = 42, ceil(12 * 2.625) = 32),
    // exact uv_scale, sanitized rounded clip, and cache hit across stretch changes.
    QuadInst sm = make_valid_quad();
    sm.kind = 0x53545200u;
    sm.clip = (blood_f32x4){ 0.025f, -0.01f, 0.0f, 1.0f };
    CardMarkers unpacked = {0};
    VkQuadGpu tmp_dst[1];
    uint32_t tmp_counts[BLOOD_VK_TEXT_BUCKETS] = {0};
    CHECK(vk_unpack_quads(tmp_dst, &sm, 1u, NULL, 0u, tmp_counts, &unpacked) == 0u);
    CHECK(unpacked.count == 1u && unpacked.items[0].kind == 0x53545200u);
    draws.cards.items[0] = sm;
    draws.cards.count = 1u;
    draws.cards.clips[0] = (ClipRect){
        .rect = { 4.0f, 5.0f, 14.0f, 12.0f },
        .radii = { 6.0f, -2.0f, NAN, 4.0f },
    };
    r.card.slots[0].image = FAKE_HANDLE(VkImage, 2);
    r.card.slots[0].size = (VkExtent2D){ 42u, 32u };
    rect.rect[0] = 4.0f; rect.rect[1] = 5.0f;
    glyph.rect[0] = 7.0f; glyph.rect[1] = 8.0f;
    CHECK(card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    CHECK(range.pose.angle == 0.0f);
    CHECK(range.pose.stretch[0] == 0.025f && range.pose.stretch[1] == -0.01f);
    CHECK(range.pose.rect[0] == 4.0f && range.pose.rect[2] == 16.0f);
    CHECK(fabsf(range.pose.uv_scale[0] - 1.0f) < 1e-6f);
    CHECK(fabsf(range.pose.uv_scale[1] - (31.5f / 32.0f)) < 1e-6f);
    CHECK(range.pose.clip[2] == 14.0f && range.pose.clip_radii[0] == 6.0f &&
          range.pose.clip_radii[1] == 0.0f && range.pose.clip_radii[2] == 0.0f &&
          range.pose.clip_radii[3] == 4.0f);
    CHECK(rect.rect[0] == 0.0f && rect.rect[1] == 0.0f);
    uint64_t skey = r.card.slots[0].pending;
    draws.cards.items[0].clip = (blood_f32x4){ 0.012f, 0.0f, 0.0f, 1.0f };
    rect.rect[0] = 4.0f; rect.rect[1] = 5.0f;
    glyph.rect[0] = 7.0f; glyph.rect[1] = 8.0f;
    CHECK(card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    CHECK(r.card.slots[0].pending == skey && range.pose.stretch[0] == 0.012f);
    // Top fade passes through data[2] (<= 1e-3 pt clamped to 0) without invalidating card cache.
    draws.cards.items[0].clip = (blood_f32x4){ 0.0f, 0.0f, 18.5f, 1.0f };
    rect.rect[0] = 4.0f; rect.rect[1] = 5.0f;
    glyph.rect[0] = 7.0f; glyph.rect[1] = 8.0f;
    CHECK(card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    CHECK(r.card.slots[0].pending == skey && range.pose.fade_top == 18.5f);
    const float clamped_fades[3] = { -4.0f, 1e-40f, 1e-3f };
    for (size_t i = 0; i < 3; i++) {
        draws.cards.items[0].clip = (blood_f32x4){ 0.0f, 0.0f, clamped_fades[i], 1.0f };
        rect.rect[0] = 4.0f; rect.rect[1] = 5.0f;
        glyph.rect[0] = 7.0f; glyph.rect[1] = 8.0f;
        CHECK(card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
        CHECK(range.pose.fade_top == 0.0f);
    }
    // Reject non-finite/non-positive scale, framebuffer limit overflow, and > 16 Mi px cards;
    // unused slot textures are freed so their pixels return to the aggregate budget.
    CHECK(!card_prepare_one(&r, &f, &draws, &text, NAN, &range));
    CHECK(!r.card.slots[0].image);
    CHECK(!card_prepare_one(&r, &f, &draws, &text, INFINITY, &range));
    CHECK(!card_prepare_one(&r, &f, &draws, &text, 0.0f, &range));
    r.max_fb_width = 41u;
    CHECK(!card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    r.max_fb_width = 2048u;
    r.max_fb_height = 31u;
    CHECK(!card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    r.max_image_dim_2d = 8192u;
    r.max_fb_width = 8192u;
    r.max_fb_height = 8192u;
    draws.cards.items[0].rect = (blood_f32x4){ 0.0f, 0.0f, 4097.0f, 4096.0f };
    CHECK(!card_prepare_one(&r, &f, &draws, &text, 1.0f, &range));
    r.card.slots[0].image = FAKE_HANDLE(VkImage, 2);
    r.card.slots[0].size = (VkExtent2D){ 42u, 32u };
    draws.cards.count = 0u;
    CHECK(!card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    CHECK(!r.card.slots[0].image);

    // Group opacity: CardPose size, border[0] alpha unpack/clamp/NaN safety,
    // cache hit across alpha changes, and stretch keeping alpha == 1.
    CHECK(sizeof(CardPose) == 112u && sizeof(CardPose) <= 128u);
    r.max_image_dim_2d = r.max_fb_width = r.max_fb_height = 2048u;
    r.card.slots[0].image = FAKE_HANDLE(VkImage, 3);
    r.card.slots[0].size = (VkExtent2D){ 120u, 100u };
    QuadInst gm = make_valid_quad();
    gm.kind = 0x524f5400u;
    gm.clip = (blood_f32x4){ 0.0f, 0.5f, 0.5f, 1.0f };
    set_f16_lane0(&gm.border, 0x3800u); // 0.5
    draws.cards.items[0] = gm;
    draws.cards.count = 1u;
    rect = (VkQuadGpu){ .rect = { 4.0f, 5.0f, 16.0f, 12.0f }, .fill = { 0.8f, 0.4f, 0.2f, 1.0f } };
    glyph = (VkTextQuadGpu){ .rect = { 7.0f, 8.0f, 5.0f, 6.0f }, .color = { 1.0f, 1.0f, 1.0f, 1.0f } };
    int waits_before = g_wait_fences_calls;
    g_card_destroy_calls = 0;
    CHECK(card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    // Reuses larger 120x100 texture for snapped 59x48 card (x: floor(10.5)=10..ceil(52.5)=53 + 2*8)
    // without waiting or freeing.
    CHECK(g_wait_fences_calls == waits_before && g_card_destroy_calls == 0);
    CHECK(range.size.width == 59u && range.size.height == 48u);
    CHECK(fabsf(range.pose.uv_scale[0] - (59.0f / 120.0f)) < 1e-6f);
    CHECK(fabsf(range.pose.uv_scale[1] - (48.0f / 100.0f)) < 1e-6f);
    CHECK(range.pose.alpha == 0.5f);
    uint64_t gkey = r.card.slots[0].pending;
    // Changing alpha alone reuses the cached offscreen pixels.
    set_f16_lane0(&draws.cards.items[0].border, 0x3400u); // 0.25
    rect.rect[0] = 4.0f; rect.rect[1] = 5.0f;
    glyph.rect[0] = 7.0f; glyph.rect[1] = 8.0f;
    CHECK(card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    CHECK(range.pose.alpha == 0.25f && r.card.slots[0].pending == gkey);
    // Out-of-range and non-finite f16 alphas clamp cleanly to [0, 1].
    const uint16_t alpha_bits[4] = { 0x4000u, 0xB800u, 0x7E00u, 0x7C00u }; // 2.0, -0.5, NaN, +Inf
    const float alpha_want[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
    for (int i = 0; i < 4; i++) {
        set_f16_lane0(&draws.cards.items[0].border, alpha_bits[i]);
        rect.rect[0] = 4.0f; rect.rect[1] = 5.0f;
        glyph.rect[0] = 7.0f; glyph.rect[1] = 8.0f;
        CHECK(card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
        CHECK(range.pose.alpha == alpha_want[i]);
    }
    // Changing active card extent within the same backing image invalidates the cache key.
    set_f16_lane0(&draws.cards.items[0].border, 0x3800u);
    draws.cards.items[0].rect = (blood_f32x4){ 4.0f, 5.0f, 20.0f, 12.0f };
    rect.rect[0] = 4.0f; rect.rect[1] = 5.0f;
    glyph.rect[0] = 7.0f; glyph.rect[1] = 8.0f;
    CHECK(card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    CHECK(g_wait_fences_calls == waits_before && g_card_destroy_calls == 0);
    CHECK(range.size.width == 69u && range.size.height == 48u && r.card.slots[0].pending != gkey);
    // Stretch card also reuses the larger backing image and ignores border[0] == 0.
    draws.cards.items[0] = sm;
    set_f16_lane0(&draws.cards.items[0].border, 0x0000u);
    rect.rect[0] = 4.0f; rect.rect[1] = 5.0f;
    glyph.rect[0] = 7.0f; glyph.rect[1] = 8.0f;
    CHECK(card_prepare_one(&r, &f, &draws, &text, 2.625f, &range));
    CHECK(g_wait_fences_calls == waits_before && g_card_destroy_calls == 0);
    CHECK(range.pose.alpha == 1.0f);
    CHECK(fabsf(range.pose.uv_scale[0] - (42.0f / 120.0f)) < 1e-6f);
    CHECK(fabsf(range.pose.uv_scale[1] - (31.5f / 100.0f)) < 1e-6f);

    // Growth beyond backing image requests 1.5x headroom, then retries exact size on OOM,
    // and scales premultiplied draws in [first, last] by alpha instead of popping opaque.
    VkQuadGpu fb_quads[3] = {
        { .rect = { 0, 0, 10, 10 }, .fill = { 0.8f, 0.4f, 0.2f, 1.0f }, .second_ink = { 0.6f, 0.0f, 0.0f, 0.6f }, .shadow = { 0, 0, 0, 0.4f }, .meta = { 0u, 0u } },
        { .rect = { 0, 0, 10, 10 }, .fill = { 1.0f, 0.0f, 0.0f, 1.0f }, .second_ink = { 0.0f, 1.0f, 0.0f, 1.0f }, .shadow = { 1.0f, 0.8f, 0, 0 }, .meta = { 5u, 0u } },
        { .rect = { 0, 0, 10, 10 }, .fill = { 0.4f, 0.4f, 0.4f, 0.4f }, .second_ink = { 0.8f, 0.8f, 0.8f, 0.8f }, .shadow = { 1.0f, 0.2f, 0.0f, 1.0f }, .meta = { VK_TRI, 0u } },
    };
    VkTextQuadGpu fb_glyphs[2] = {
        { .rect = { 1, 1, 4, 4 }, .color = { 0.6f, 0.2f, 0.0f, 0.8f } },
        { .rect = { 2, 2, 4, 4 }, .color = { 0.0f, 0.0f, 0.0f, -0.8f } },
    };
    BloodVkFrame fb_frame = { .vb_mapped = fb_quads };
    BloodVkTextFramePrep fb_text = { .vertices = fb_glyphs };
    fb_text.band_counts[1] = 2u;
    VkDraws fb_draws = { .cards = { .items = { gm }, .count = 1u } };
    fb_draws.cards.items[0].rect = (blood_f32x4){ 0.0f, 0.0f, 120.0f, 40.0f }; // pad=4 at s=1 -> 128x48
    fb_draws.counts[RECT][1] = 2u;
    fb_draws.first[TRIANGLE] = 2u;
    fb_draws.counts[TRIANGLE][1] = 1u;
    r.card.slots[0].key = card_marker_key(&gm);
    g_card_create_calls = 0;
    CHECK(!card_prepare_one(&r, &fb_frame, &fb_draws, &fb_text, 1.0f, &range));
    CHECK(g_wait_fences_calls == waits_before + 1 && g_card_destroy_calls == 1);
    CHECK(g_card_create_calls == 2);
    CHECK(g_card_create_extents[0].width == 180u && g_card_create_extents[0].height == 100u);
    CHECK(g_card_create_extents[1].width == 128u && g_card_create_extents[1].height == 48u);
    CHECK(fabsf(fb_quads[0].fill[0] - 0.4f) < 1e-6f && fabsf(fb_quads[0].fill[3] - 0.5f) < 1e-6f);
    CHECK(fabsf(fb_quads[0].second_ink[3] - 0.3f) < 1e-6f && fabsf(fb_quads[0].shadow[3] - 0.2f) < 1e-6f);
    CHECK(fabsf(fb_quads[1].shadow[1] - 0.4f) < 1e-6f && fb_quads[1].shadow[0] == 1.0f);
    CHECK(fabsf(fb_quads[2].shadow[3] - 0.5f) < 1e-6f && fabsf(fb_quads[2].second_ink[0] - 0.4f) < 1e-6f);
    CHECK(fabsf(fb_glyphs[0].color[3] - 0.4f) < 1e-6f && fabsf(fb_glyphs[1].color[3] - (-0.4f)) < 1e-6f);
    // Growth headroom stays within VK_CARD_MAX_PIXELS.
    r.max_image_dim_2d = r.max_fb_width = r.max_fb_height = 16384u;
    r.card.slots[0].image = FAKE_HANDLE(VkImage, 4);
    r.card.slots[0].size = (VkExtent2D){ 4000u, 4000u };
    r.card.slots[0].key = card_marker_key(&gm);
    fb_draws.cards.items[0].rect = (blood_f32x4){ 0.0f, 0.0f, 4050.0f, 4000.0f }; // pad=4 -> 4058x4008 <= 2^24, 6000x6000 > 2^24
    g_card_create_calls = 0;
    CHECK(!card_prepare_one(&r, &fb_frame, &fb_draws, &fb_text, 1.0f, &range));
    CHECK(g_card_create_calls == 1);
    CHECK(g_card_create_extents[0].width == 4058u && g_card_create_extents[0].height == 4008u);
    CHECK(!r.card.slots[0].image);

    // vk_destroy_swapchain frees all 4 card slot textures while keeping pass/pipeline alive;
    // vk_ensure_pipeline keeps them on the same format and destroys them on format change.
    for (uint32_t i = 0u; i < VK_MAX_CARDS; i++) {
        r.card.slots[i].image = FAKE_HANDLE(VkImage, 10u + i);
        r.card.slots[i].size = (VkExtent2D){ 42u, 32u };
    }
    g_card_destroy_calls = 0;
    vk_destroy_swapchain(&r);
    CHECK(g_card_destroy_calls == (int)VK_MAX_CARDS && r.card.pass && r.card.pipeline);
    for (uint32_t i = 0u; i < VK_MAX_CARDS; i++) {
        CHECK(!r.card.slots[i].image && r.card.slots[i].size.width == 0u && r.card.slots[i].size.height == 0u);
    }
    struct BloodAndroidRenderer rf;
    init_renderer(&rf);
    rf.text_disabled = true;
    rf.vk.GetPhysicalDeviceFormatProperties = trial_properties;
    rf.card.pass = FAKE_HANDLE(VkRenderPass, 91u);
    rf.card.pipeline = FAKE_HANDLE(VkPipeline, 92u);
    g_destroy_pipeline_calls = 0;
    g_destroy_render_pass_calls = 0;
    CHECK(vk_ensure_pipeline(&rf, rf.view_format) == true);
    CHECK(rf.card.pass && rf.card.pipeline && g_destroy_pipeline_calls == 0);
    CHECK(vk_ensure_pipeline(&rf, VK_FORMAT_B8G8R8A8_SRGB) == true);
    CHECK(!rf.card.pass && !rf.card.pipeline);
    CHECK(g_destroy_pipeline_calls == 2 && g_destroy_render_pass_calls == 2);
    return 0;
}

static int test_multi_card(void) {
    CHECK(VK_MAX_CARDS == 4u);
    // 1. card_ensure_pipeline allocates 1 pool with maxSets == VK_MAX_CARDS and 4 distinct sets.
    struct BloodAndroidRenderer rp;
    init_renderer(&rp);
    rp.vk.GetPhysicalDeviceFormatProperties = sampled_format;
    rp.vk.CreateSampler = card_stub_CreateSampler;
    rp.vk.DestroySampler = card_stub_DestroySampler;
    rp.vk.CreateDescriptorSetLayout = card_stub_CreateDescriptorSetLayout;
    rp.vk.DestroyDescriptorSetLayout = card_stub_DestroyDescriptorSetLayout;
    rp.vk.CreateDescriptorPool = card_stub_CreateDescriptorPool;
    rp.vk.DestroyDescriptorPool = card_stub_DestroyDescriptorPool;
    rp.vk.AllocateDescriptorSets = card_stub_AllocateDescriptorSets;
    rp.vk.CreatePipelineLayout = card_stub_CreatePipelineLayout;
    rp.vk.DestroyPipelineLayout = card_stub_DestroyPipelineLayout;
    rp.vk.DestroyImage = free_card_image;
    g_card_pool_max_sets = 0u;
    CHECK(card_ensure_pipeline(&rp));
    CHECK(g_card_pool_max_sets == VK_MAX_CARDS);
    for (uint32_t i = 0u; i < VK_MAX_CARDS; i++) {
        CHECK(rp.card.slots[i].set != VK_NULL_HANDLE);
        for (uint32_t j = i + 1u; j < VK_MAX_CARDS; j++) {
            CHECK(rp.card.slots[i].set != rp.card.slots[j].set);
        }
        rp.card.slots[i].image = FAKE_HANDLE(VkImage, 100u + i);
    }
    g_card_destroy_calls = 0;
    card_destroy(&rp);
    CHECK(g_card_destroy_calls == (int)VK_MAX_CARDS && !rp.card.pipeline && !rp.card.pass);

    // 2. Four disjoint slots + stable key-based slot affinity across reorder & drop.
    BloodAndroidRenderer r = {
        .max_image_dim_2d = 16384u, .max_fb_width = 16384u, .max_fb_height = 16384u,
        .card = { .pass = FAKE_HANDLE(VkRenderPass, 9), .pipeline = FAKE_HANDLE(VkPipeline, 10) },
    };
    r.vk.GetPhysicalDeviceFormatProperties = sampled_format;
    r.vk.CreateImage = no_card_memory;
    r.vk.DestroyImage = free_card_image;
    r.vk.WaitForFences = stub_WaitForFences;
    QuadInst ms[4] = {
        make_card_marker(VK_CARD_STRETCH, 1u, 1u, false, 0x3C00u, 0x0000u),
        make_card_marker(VK_CARD_ROTATE,  3u, 3u, false, 0x4000u, 0x3800u),
        make_card_marker(VK_CARD_ROTATE,  5u, 5u, false, 0x4200u, 0x3400u),
        make_card_marker(VK_CARD_ROTATE,  1u, 1u, true,  0x4400u, 0x3800u),
    };
    for (uint32_t i = 0u; i < 4u; i++) {
        r.card.slots[i].image = FAKE_HANDLE(VkImage, 200u + i);
        r.card.slots[i].size = (VkExtent2D){ 64u, 64u };
        r.card.slots[i].key = card_marker_key(&ms[i]);
    }
    VkQuadGpu qs[4];
    const uint32_t bands[4] = { 1u, 3u, 5u, 257u };
    VkDraws draws = {0};
    for (uint32_t i = 0u; i < 4u; i++) {
        qs[i] = (VkQuadGpu){ .rect = { 4.0f, 5.0f, 10.0f + (float)i, 8.0f }, .fill = { 1, 1, 1, 1 } };
        draws.cards.items[i] = ms[i];
        draws.counts[RECT][bands[i]] = 1u;
    }
    draws.cards.count = 4u;
    BloodVkFrame f = { .vb_mapped = qs };
    BloodVkTextFramePrep text = {0};
    CardRange ranges[VK_MAX_CARDS] = {0};
    int waits0 = g_wait_fences_calls;
    g_card_destroy_calls = 0;
    CHECK(card_prepare_all(&r, &f, &draws, &text, 1.0f, ranges) == 4u);
    CHECK(g_wait_fences_calls == waits0 && g_card_destroy_calls == 0);
    for (uint32_t i = 0u; i < 4u; i++) {
        CHECK(ranges[i].slot == i);
        r.card.slots[i].content = r.card.slots[i].pending; // simulate QueueSubmit success
    }
    // Reorder [3, 0, 2] and drop card 1: surviving cards keep exact slots & cache hits;
    // only slot 1 is freed after a single fence wait.
    for (uint32_t i = 0u; i < 4u; i++) {
        qs[i] = (VkQuadGpu){ .rect = { 4.0f, 5.0f, 10.0f + (float)i, 8.0f }, .fill = { 1, 1, 1, 1 } };
    }
    draws.cards.items[0] = ms[3];
    draws.cards.items[1] = ms[0];
    draws.cards.items[2] = ms[2];
    set_f16_lane0(&draws.cards.items[0].border, 0x3400u); // alpha change keeps cache hit
    draws.cards.count = 3u;
    CHECK(card_prepare_all(&r, &f, &draws, &text, 1.0f, ranges) == 3u);
    CHECK(ranges[0].slot == 3u && ranges[1].slot == 0u && ranges[2].slot == 2u);
    CHECK(r.card.slots[3].pending == r.card.slots[3].content);
    CHECK(r.card.slots[0].pending == r.card.slots[0].content);
    CHECK(r.card.slots[2].pending == r.card.slots[2].content);
    CHECK(!r.card.slots[1].image && g_card_destroy_calls == 1 && g_wait_fences_calls == waits0 + 1);

    // 3. 5th+ card overflow via vk_unpack_quads scales fallback alpha cleanly.
    QuadInst six[6] = {
        ms[0], ms[1], ms[2], ms[3],
        make_card_marker(VK_CARD_ROTATE, 7u, 7u, false, 0x4500u, 0x3800u), // 0.5
        make_card_marker(VK_CARD_ROTATE, 9u, 9u, false, 0x4600u, 0x3400u), // 0.25
    };
    VkDraws ov_draws = {0};
    VkQuadGpu ov_dst[1];
    CHECK(vk_unpack_quads(ov_dst, six, 6u, NULL, 0u, ov_draws.counts[RECT], &ov_draws.cards) == 0u);
    CHECK(ov_draws.cards.count == 4u && ov_draws.cards.has_overflow);
    VkQuadGpu ov_q[2] = {
        { .rect = { 0, 0, 8, 8 }, .fill = { 0.8f, 0.4f, 0.2f, 1.0f } },
        { .rect = { 0, 0, 8, 8 }, .fill = { 0.8f, 0.4f, 0.2f, 1.0f } },
    };
    VkTextQuadGpu ov_g[1] = { { .rect = { 0, 0, 4, 4 }, .color = { 1, 1, 1, 1 } } };
    ov_draws.counts[RECT][7] = 1u;
    ov_draws.counts[RECT][9] = 1u;
    BloodVkFrame ov_f = { .vb_mapped = ov_q };
    BloodVkTextFramePrep ov_t = { .vertices = ov_g };
    ov_t.band_counts[7] = 1u;
    r.card.slots[1].image = FAKE_HANDLE(VkImage, 201u);
    r.card.slots[1].size = (VkExtent2D){ 64u, 64u };
    r.card.slots[1].key = card_marker_key(&ms[1]);
    CHECK(card_prepare_all(&r, &ov_f, &ov_draws, &ov_t, 1.0f, ranges) == 4u);
    CHECK(fabsf(ov_q[0].fill[3] - 0.5f) < 1e-6f && fabsf(ov_g[0].color[3] - 0.5f) < 1e-6f);
    CHECK(fabsf(ov_q[1].fill[3] - 0.25f) < 1e-6f);

    // 4. Nested/overlapping marker is rejected and falls back via alpha scaling.
    VkQuadGpu nq[2] = {
        { .rect = { 4, 5, 10, 10 }, .fill = { 1, 1, 1, 1 } },
        { .rect = { 4, 5, 6, 6 },   .fill = { 1, 1, 1, 1 } },
    };
    VkDraws nd = {0};
    nd.cards.items[0] = make_card_marker(VK_CARD_ROTATE, 1u, 3u, false, 0x4000u, 0x3C00u); // 1.0
    nd.cards.items[1] = make_card_marker(VK_CARD_ROTATE, 2u, 2u, false, 0x4200u, 0x3800u); // 0.5 nested
    nd.cards.count = 2u;
    nd.counts[RECT][1] = 1u;
    nd.counts[RECT][2] = 1u;
    BloodVkFrame nf = { .vb_mapped = nq };
    CHECK(card_prepare_all(&r, &nf, &nd, &text, 1.0f, ranges) == 1u);
    CHECK(ranges[0].first == 1u && ranges[0].last == 3u);
    CHECK(fabsf(nq[0].fill[3] - 1.0f) < 1e-6f && fabsf(nq[1].fill[3] - 0.5f) < 1e-6f);

    // 5. Non-finite marker (anchor_x NaN / anchor_y Inf / box NaN) routes to alpha fallback.
    for (int case_i = 0; case_i < 3; case_i++) {
        VkQuadGpu bq = { .rect = { 0, 0, 10, 10 }, .fill = { 1, 1, 1, 1 } };
        BloodVkFrame bf = { .vb_mapped = &bq };
        VkDraws bd = {0};
        bd.cards.items[0] = make_card_marker(VK_CARD_ROTATE, 1u, 1u, false, 0x4000u, 0x3800u);
        if (case_i == 0) bd.cards.items[0].clip[1] = NAN;
        else if (case_i == 1) bd.cards.items[0].clip[2] = INFINITY;
        else bd.cards.items[0].rect[0] = NAN;
        bd.cards.count = 1u;
        bd.counts[RECT][1] = 1u;
        CHECK(card_prepare_all(&r, &bf, &bd, &text, 1.0f, ranges) == 0u);
        CHECK(fabsf(bq.fill[3] - 0.5f) < 1e-6f);
    }

    // 6. Strict aggregate pixel cap across slots + overflow-safe card_other_pixels.
    Card ov_cap = {0};
    ov_cap.slots[0].image = FAKE_HANDLE(VkImage, 1u);
    ov_cap.slots[0].size = (VkExtent2D){ UINT32_MAX, UINT32_MAX };
    ov_cap.slots[1].image = FAKE_HANDLE(VkImage, 2u);
    ov_cap.slots[1].size = (VkExtent2D){ UINT32_MAX, UINT32_MAX };
    CHECK(card_other_pixels(&ov_cap, 2u) == UINT64_MAX);

    card_free_all_textures(&r);
    QuadInst big0 = make_card_marker(VK_CARD_STRETCH, 1u, 1u, false, 0x3C00u, 0x0000u);
    big0.rect = (blood_f32x4){ 0, 0, 3000.0f, 3000.0f }; // 9,000,000 px
    QuadInst big1 = make_card_marker(VK_CARD_ROTATE, 3u, 3u, false, 0x4000u, 0x3800u);
    big1.rect = (blood_f32x4){ 0, 0, 3000.0f, 3000.0f }; // 3008*3008 > remaining 7,777,216 px
    r.card.slots[0].image = FAKE_HANDLE(VkImage, 300u);
    r.card.slots[0].size = (VkExtent2D){ 3000u, 3000u };
    r.card.slots[0].key = card_marker_key(&big0);
    VkQuadGpu cq[2] = {
        { .rect = { 0, 0, 10, 10 }, .fill = { 1, 1, 1, 1 } },
        { .rect = { 0, 0, 10, 10 }, .fill = { 1, 1, 1, 1 } },
    };
    BloodVkFrame cf = { .vb_mapped = cq };
    VkDraws cd = { .cards = { .items = { big0, big1 }, .count = 2u } };
    cd.counts[RECT][1] = 1u;
    cd.counts[RECT][3] = 1u;
    g_card_create_calls = 0;
    CHECK(card_prepare_all(&r, &cf, &cd, &text, 1.0f, ranges) == 1u);
    CHECK(ranges[0].slot == 0u && g_card_create_calls == 0);
    CHECK(fabsf(cq[1].fill[3] - 0.5f) < 1e-6f);

    // 7. Fence wait failure skips freeing both unused and growing slots, and resets stale pending.
    r.card.slots[0].content = 11u;
    r.card.slots[0].pending = 99u; // unsubmitted stale pending
    r.card.slots[1].image = FAKE_HANDLE(VkImage, 301u);
    r.card.slots[1].size = (VkExtent2D){ 32u, 32u };
    QuadInst grow = make_card_marker(VK_CARD_ROTATE, 1u, 1u, false, 0x4200u, 0x3800u);
    grow.rect = (blood_f32x4){ 0, 0, 100.0f, 100.0f };
    r.card.slots[1].key = card_marker_key(&grow);
    VkQuadGpu fq = { .rect = { 0, 0, 10, 10 }, .fill = { 1, 1, 1, 1 } };
    BloodVkFrame ff = { .vb_mapped = &fq };
    VkDraws fd = { .cards = { .items = { grow }, .count = 1u } };
    fd.counts[RECT][1] = 1u;
    g_card_destroy_calls = 0;
    g_wait_fences_rc = VK_ERROR_OUT_OF_HOST_MEMORY;
    CHECK(card_prepare_all(&r, &ff, &fd, &text, 1.0f, ranges) == 0u);
    g_wait_fences_rc = VK_SUCCESS;
    CHECK(g_card_destroy_calls == 0 && r.card.slots[0].image && r.card.slots[1].image);
    CHECK(r.card.slots[0].pending == 11u);
    CHECK(fabsf(fq.fill[3] - 0.5f) < 1e-6f);
    card_free_all_textures(&r);

    // 8. vk_record_frame widens offscreen renderArea by 1 px (clamped to slot size) while
    // keeping viewport and scissor at range.size.
    struct BloodAndroidRenderer rr;
    init_renderer(&rr);
    rr.max_image_dim_2d = rr.max_fb_width = rr.max_fb_height = 2048u;
    rr.scale = 2.625f;
    rr.vk.CmdPipelineBarrier = card_stub_CmdPipelineBarrier;
    rr.card.pass = FAKE_HANDLE(VkRenderPass, 9u);
    rr.card.pipeline = FAKE_HANDLE(VkPipeline, 10u);
    rr.card.layout = FAKE_HANDLE(VkPipelineLayout, 11u);
    rr.card.slots[0].image = FAKE_HANDLE(VkImage, 400u);
    rr.card.slots[0].framebuffer = FAKE_HANDLE(VkFramebuffer, 401u);
    rr.card.slots[0].set = FAKE_HANDLE(VkDescriptorSet, 402u);
    rr.card.slots[0].size = (VkExtent2D){ 120u, 100u };
    VkDraws rd = {0};
    rd.cards.items[0] = make_card_marker(VK_CARD_ROTATE, 1u, 1u, false, 0x3C00u, 0x3800u);
    rd.cards.count = 1u;
    g_rp_count = g_vp_count = g_sc_count = 0u;
    CHECK(vk_record_frame(&rr, &rr.frames[0], 0u, 0u, &rd, &text));
    CHECK(g_rp_count == 2u && g_vp_count == 2u && g_sc_count == 2u);
    CHECK(g_rp_areas[0].width == 60u && g_rp_areas[0].height == 49u);
    CHECK(g_rp_viewports[0].width == 59.0f && g_rp_viewports[0].height == 48.0f);
    CHECK(g_rp_scissors[0].width == 59u && g_rp_scissors[0].height == 48u);
    // Exact-fit backing image clamps renderArea to slot size (no out-of-bounds +1).
    rr.card.slots[0].size = (VkExtent2D){ 59u, 48u };
    rr.card.slots[0].content = 0u;
    g_rp_count = g_vp_count = g_sc_count = 0u;
    CHECK(vk_record_frame(&rr, &rr.frames[0], 0u, 0u, &rd, &text));
    CHECK(g_rp_areas[0].width == 59u && g_rp_areas[0].height == 48u);
    return 0;
}

static TextRun make_banded_run(float x, float y, float sx, float sy, uint32_t band, bool overlay) {
    TextRun tr = {
        .rect = { x, y, 40.0f, 12.0f },
        .shift = { sx, sy },
        .align = (uint8_t)(UI_RUN_BANDED | UI_RUN_CLIP_INDEX | (overlay ? 0x80u : 0u)),
        .size_milli = 16u * 64u,
        .byte_len = 9u,
    };
    uint32_t lanes[4] = { UI_NO_CLIP, band, 0u, 0u };
    memcpy(&tr.clip, lanes, sizeof(lanes));
    return tr;
}

static int test_card_pixel_snap(void) {
    const float s = 2.625f;
    BloodAndroidRenderer r = {
        .scale = s,
        .max_image_dim_2d = 2048u,
        .max_fb_width = 2048u,
        .max_fb_height = 2048u,
        .card = { .pass = FAKE_HANDLE(VkRenderPass, 9u), .pipeline = FAKE_HANDLE(VkPipeline, 10u) },
    };
    r.vk.GetPhysicalDeviceFormatProperties = sampled_format;
    r.vk.CreateImage = no_card_memory;
    r.vk.WaitForFences = stub_WaitForFences;
    r.vk.DestroyImage = free_card_image;
    r.card.slots[0].image = FAKE_HANDLE(VkImage, 1u);
    r.card.slots[0].size = (VkExtent2D){ 300u, 200u };

    // 1. Fractional axis-aligned VK_CARD_ROTATE (angle == 0) snaps to integer physical pixels:
    //    box = {10.0, 20.3, 100.0, 50.0} at s = 2.625, pad = ceil(2 * 2.625) + 2 = 8.
    //    x: floor(26.25) = 26, ceil(288.75) = 289 -> ox = 18 px, w = 263 + 16 = 279 px.
    //    y: floor(53.2875) = 53, ceil(184.5375) = 185 -> oy = 45 px, h = 132 + 16 = 148 px.
    QuadInst m = make_card_marker(VK_CARD_ROTATE, 2u, 3u, false, 0x4000u, 0x3800u); // alpha 0.5
    m.rect = (blood_f32x4){ 10.0f, 20.3f, 100.0f, 50.0f };
    VkQuadGpu rect = { .rect = { 10.0f, 20.3f, 100.0f, 50.0f }, .fill = { 1, 1, 1, 1 } };
    VkTextQuadGpu glyph = { .rect = { 68.0f / s, 90.0f / s, 10.0f, 10.0f }, .color = { 0, 0, 0, 1 } };
    BloodVkFrame f = { .vb_mapped = &rect };
    BloodVkTextFramePrep text = { .vertices = &glyph };
    text.band_counts[2] = 1u;
    VkDraws draws = { .cards = { .items = { m }, .count = 1u } };
    draws.counts[RECT][2] = 1u;
    CardRange range = {0};
    CHECK(card_prepare_one(&r, &f, &draws, &text, s, &range));
    CHECK(fabsf(range.pose.rect[0] * s - 18.0f) < 1e-4f);
    CHECK(fabsf(range.pose.rect[1] * s - 45.0f) < 1e-4f);
    CHECK(range.size.width == 279u && range.size.height == 148u);
    CHECK(fabsf(range.pose.rect[2] * s - 279.0f) < 1e-4f);
    CHECK(fabsf(range.pose.rect[3] * s - 148.0f) < 1e-4f);
    CHECK(fabsf(range.pose.uv_scale[0] - (279.0f / 300.0f)) < 1e-6f);
    CHECK(fabsf(range.pose.uv_scale[1] - (148.0f / 200.0f)) < 1e-6f);
    // Screen-pixel-snapped glyph (68, 90) lands on exact local texel (50, 45) within card_point eps.
    CHECK(fabsf(glyph.rect[0] * s - 50.0f) < 0.002f);
    CHECK(fabsf(glyph.rect[1] * s - 45.0f) < 0.002f);
    uint64_t key = r.card.slots[0].pending;

    // 2. Stationary card hits the cache across alpha changes and -0.0f angle.
    set_f16_lane0(&draws.cards.items[0].border, 0x3400u); // 0.25
    draws.cards.items[0].clip[0] = -0.0f;
    rect.rect[0] = 10.0f; rect.rect[1] = 20.3f;
    glyph.rect[0] = 68.0f / s; glyph.rect[1] = 90.0f / s;
    CHECK(card_prepare_one(&r, &f, &draws, &text, s, &range));
    CHECK(range.pose.alpha == 0.25f && r.card.slots[0].pending == key);

    // 3. Negative fractional origin floors toward -infinity.
    draws.cards.items[0].rect = (blood_f32x4){ -10.0f, -20.3f, 30.0f, 20.0f };
    rect.rect[0] = -10.0f; rect.rect[1] = -20.3f;
    glyph.rect[0] = 0.0f; glyph.rect[1] = 0.0f;
    CHECK(card_prepare_one(&r, &f, &draws, &text, s, &range));
    CHECK(fabsf(range.pose.rect[0] * s - (-35.0f)) < 1e-4f); // floor(-26.25) - 8
    CHECK(fabsf(range.pose.rect[1] * s - (-62.0f)) < 1e-4f); // floor(-53.2875) - 8
    CHECK(range.size.width == (uint32_t)(53 - (-27) + 16)); // ceil(52.5) = 53
    CHECK(range.size.height == (uint32_t)(0 - (-54) + 16)); // ceil(-0.7875) = 0

    // 4. vk_prepare_text shifts icons and re-bases encode.blood-shifted TextRuns to the
    //    same snapped origin (26/s, 53/s), matching direct-draw glyph pixel snapping.
    int saved_calls = g_text_prepare_calls;
    bool saved_ok = g_text_ok, saved_lost = g_text_device_lost, saved_saw = saw_icon;
    g_text_ok = true;
    g_text_device_lost = false;
    const float want_sx = (float)(26.0 / (double)s);
    const float want_sy = (float)(53.0 / (double)s);
    const uint8_t *label = (const uint8_t *)"star.fill";
    CardMarkers cm = { .items = { m }, .count = 1u };
    IconRun ic = { .rect = { 26.0f, 30.0f, 20.0f, 20.0f }, .kind = 2u << UI_ICON_BAND_LO_SHIFT,
        .byte_len = 9u, .rgba = { 1, 2, 3, 255 } };
    TextRun runs[3] = {
        make_banded_run(26.0f - 10.0f, 30.0f - 20.3f, 10.0f, 20.3f, 2u, false),
        make_banded_run(26.0f - 10.0f, 30.0f - 20.3f, 10.0f, 20.3f, 2u, true),  // overlay mismatch
        make_banded_run(50.0f, 60.0f, 0.0f, 0.0f, 5u, false),                   // outside card
    };
    BloodVkTextFramePrep prep = {0};
    CHECK(vk_prepare_text(&r, &ic, 1u, runs, 3u, label, 9u, NULL, 0u, &cm, &prep));
    CHECK(g_last_run_count == 4u);
    CHECK(fabsf(g_last_runs[0].shift[0] - want_sx) < 1e-6f && fabsf(g_last_runs[0].shift[1] - want_sy) < 1e-6f);
    CHECK(fabsf((g_last_runs[0].rect[0] + g_last_runs[0].shift[0]) - 26.0f) < 1e-5f);
    CHECK(fabsf(g_last_runs[1].shift[0] - want_sx) < 1e-6f && fabsf(g_last_runs[1].shift[1] - want_sy) < 1e-6f);
    CHECK(fabsf((g_last_runs[1].rect[0] + g_last_runs[1].shift[0]) - 26.0f) < 1e-5f);
    CHECK(fabsf((floorf(g_last_runs[1].rect[0] * s + 2e-3f) + g_last_runs[1].shift[0] * s) - 68.0f) < 1e-4f);
    CHECK(g_last_runs[2].shift[0] == 10.0f && g_last_runs[2].shift[1] == 20.3f);
    CHECK(g_last_runs[3].rect[0] == 50.0f && g_last_runs[3].shift[0] == 0.0f);

    // Text-only frame (ni == 0) also snaps and reuses text_run_scratch in place.
    // r0 = 26.3 dp -> 69.0375 px (direct draw 69 px, vs un-snapped 68.25 px).
    TextRun *prev_scratch = r.text_run_scratch;
    TextRun tr_only = make_banded_run(26.3f - 10.0f, 30.0f - 20.3f, 10.0f, 20.3f, 3u, false);
    CHECK(vk_prepare_text(&r, NULL, 0u, &tr_only, 1u, label, 9u, NULL, 0u, &cm, &prep));
    CHECK(g_last_run_count == 1u && r.text_run_scratch == prev_scratch);
    CHECK(fabsf(g_last_runs[0].shift[0] - want_sx) < 1e-6f);
    CHECK(fabsf((floorf(g_last_runs[0].rect[0] * s + 2e-3f) + g_last_runs[0].shift[0] * s) - 69.0f) < 1e-4f);

    // Hardening: clamp cards->count to VK_MAX_CARDS and reject invalid clip[3] via card_marker_bands.
    CardMarkers bad_cm = {0};
    bad_cm.count = 99u;
    bad_cm.items[0] = m; bad_cm.items[0].clip[3] = NAN;
    bad_cm.items[1] = m; bad_cm.items[1].clip[3] = -1.0f;
    bad_cm.items[2] = m; bad_cm.items[2].clip[3] = 300.0f;
    bad_cm.items[3] = m; bad_cm.items[3].clip[3] = 1.0f; // last < first (2)
    CHECK(vk_prepare_text(&r, &ic, 1u, &tr_only, 1u, label, 9u, NULL, 0u, &bad_cm, &prep));
    CHECK(g_last_runs[0].shift[0] == 0.0f && g_last_runs[1].shift[0] == 10.0f);

    // Invalid box/data markers do not shadow a later valid marker, and overlapping markers
    // are skipped for icons just like text runs.
    CardMarkers ov_cm = {0};
    ov_cm.count = 3u;
    ov_cm.items[0] = m; ov_cm.items[0].rect[2] = 0.0f;
    ov_cm.items[1] = m; // bands [2, 3]
    ov_cm.items[2] = make_card_marker(VK_CARD_ROTATE, 3u, 5u, false, 0x4100u, 0x3800u);
    ov_cm.items[2].rect = (blood_f32x4){ 12.0f, 14.0f, 50.0f, 50.0f };
    IconRun ics[2] = { ic, ic };
    ics[1].kind = 4u << UI_ICON_BAND_LO_SHIFT; // only inside rejected overlapping marker
    CHECK(vk_prepare_text(&r, ics, 2u, &tr_only, 1u, label, 9u, NULL, 0u, &ov_cm, &prep));
    CHECK(g_last_run_count == 3u);
    CHECK(fabsf(g_last_runs[0].shift[0] - want_sx) < 1e-6f);
    CHECK(g_last_runs[1].shift[0] == 0.0f && g_last_runs[1].shift[1] == 0.0f);
    CHECK(fabsf(g_last_runs[2].shift[0] - want_sx) < 1e-6f);

    // Rotated VK_CARD_ROTATE (angle != 0) keeps raw origin shift and leaves TextRun untouched.
    cm.items[0].clip[0] = 5.0f;
    CHECK(vk_prepare_text(&r, &ic, 1u, &tr_only, 1u, label, 9u, NULL, 0u, &cm, &prep));
    CHECK(g_last_runs[0].shift[0] == 10.0f && g_last_runs[0].shift[1] == 20.3f);
    CHECK(g_last_runs[1].shift[0] == 10.0f && g_last_runs[1].shift[1] == 20.3f);

    // 5. NaN / Inf / huge-coord / 2^24 edge / tiny-scale / VK_CARD_MAX_PIXELS fall back cleanly
    //    with alpha scaling, without hitting CreateImage (no_card_memory).
    const float bad_x[6] = { NAN, INFINITY, -INFINITY, 1e8f, -1e8f, 1e38f };
    for (int i = 0; i < 6; i++) {
        r.card.slots[0].image = FAKE_HANDLE(VkImage, 1u);
        r.card.slots[0].size = (VkExtent2D){ 300u, 200u };
        g_card_create_calls = 0;
        draws.cards.items[0] = m;
        draws.cards.items[0].rect[0] = bad_x[i];
        rect.fill[3] = 1.0f;
        glyph.color[3] = 1.0f;
        CHECK(!card_prepare_one(&r, &f, &draws, &text, s, &range));
        CHECK(g_card_create_calls == 0);
        CHECK(fabsf(rect.fill[3] - 0.5f) < 1e-6f && fabsf(glyph.color[3] - 0.5f) < 1e-6f);
    }
    // x0 = 2^24 + 4 with pad = 4 (ox_px = 2^24) is rejected by both origin and bounds checks.
    float dummy_sx = 0.0f, dummy_sy = 0.0f;
    CHECK(!card_snap_origin(16777220.0f, 0.0f, 1.0f, &dummy_sx, &dummy_sy));
    CHECK(!card_snap_origin(-1.0f, 0.0f, 1e-40f, &dummy_sx, &dummy_sy));
    r.card.slots[0].image = FAKE_HANDLE(VkImage, 1u);
    r.card.slots[0].size = (VkExtent2D){ 300u, 200u };
    g_card_create_calls = 0;
    draws.cards.items[0] = m;
    draws.cards.items[0].rect[0] = 16777220.0f;
    rect.fill[3] = 1.0f;
    CHECK(!card_prepare_one(&r, &f, &draws, &text, 1.0f, &range));
    CHECK(g_card_create_calls == 0 && fabsf(rect.fill[3] - 0.5f) < 1e-6f);

    r.card.slots[0].image = FAKE_HANDLE(VkImage, 1u);
    r.card.slots[0].size = (VkExtent2D){ 300u, 200u };
    g_card_create_calls = 0;
    draws.cards.items[0] = m;
    rect.fill[3] = 1.0f;
    CHECK(!card_prepare_one(&r, &f, &draws, &text, 1e-38f, &range));
    CHECK(g_card_create_calls == 0 && fabsf(rect.fill[3] - 0.5f) < 1e-6f);

    r.max_image_dim_2d = r.max_fb_width = r.max_fb_height = 16384u;
    r.card.slots[0].image = FAKE_HANDLE(VkImage, 1u);
    r.card.slots[0].size = (VkExtent2D){ 300u, 200u };
    g_card_create_calls = 0;
    draws.cards.items[0].rect = (blood_f32x4){ 0.5f, 0.0f, 4096.0f, 4096.0f };
    rect.fill[3] = 1.0f;
    CHECK(!card_prepare_one(&r, &f, &draws, &text, 1.0f, &range));
    CHECK(g_card_create_calls == 0 && fabsf(rect.fill[3] - 0.5f) < 1e-6f);

    // 6. VK_CARD_STRETCH is untouched (raw fractional origin, zero gutter, raw text shift).
    r.card.slots[0].image = FAKE_HANDLE(VkImage, 2u);
    r.card.slots[0].size = (VkExtent2D){ 300u, 200u };
    QuadInst sm = make_card_marker(VK_CARD_STRETCH, 2u, 3u, false, 0x4200u, 0x0000u);
    sm.rect = (blood_f32x4){ 10.0f, 20.3f, 16.0f, 12.0f };
    sm.clip = (blood_f32x4){ 0.02f, 0.0f, 0.0f, 3.0f };
    draws.cards.items[0] = sm;
    rect.rect[0] = 10.0f; rect.rect[1] = 20.3f;
    glyph.rect[0] = 12.0f; glyph.rect[1] = 22.3f;
    CHECK(card_prepare_one(&r, &f, &draws, &text, s, &range));
    CHECK(range.pose.rect[0] == 10.0f && range.pose.rect[1] == 20.3f);
    CHECK(range.pose.rect[2] == 16.0f && range.pose.rect[3] == 12.0f);
    CHECK(range.size.width == 42u && range.size.height == 32u);
    CHECK(fabsf(range.pose.uv_scale[0] - (42.0f / 300.0f)) < 1e-6f);
    CHECK(fabsf(range.pose.uv_scale[1] - (31.5f / 200.0f)) < 1e-6f);
    CHECK(rect.rect[0] == 0.0f && rect.rect[1] == 0.0f);
    cm.items[0] = sm;
    CHECK(vk_prepare_text(&r, &ic, 1u, &tr_only, 1u, label, 9u, NULL, 0u, &cm, &prep));
    CHECK(g_last_runs[0].shift[0] == 10.0f && g_last_runs[0].shift[1] == 20.3f);
    CHECK(g_last_runs[1].shift[0] == 10.0f && g_last_runs[1].shift[1] == 20.3f);

    free(r.text_clip_scratch);
    free(r.text_byte_scratch);
    free(r.text_run_scratch);
    g_text_prepare_calls = saved_calls;
    g_text_ok = saved_ok;
    g_text_device_lost = saved_lost;
    saw_icon = saved_saw;
    return 0;
}

static int test_blending(void) {
    BloodAndroidRenderer r = {0};
    r.vk.GetPhysicalDeviceSurfaceFormatsKHR = trial_formats;
    r.vk.GetPhysicalDeviceFormatProperties = trial_properties;
    VkChosenFormat fmt;
    lists_unorm = supports_unorm = true;
    CHECK(vk_choose_format(&r, &fmt) && fmt.view_format == VK_FORMAT_R8G8B8A8_SRGB);
    r.prefer_encoded = true;
    CHECK(vk_choose_format(&r, &fmt) && fmt.view_format == VK_FORMAT_R8G8B8A8_UNORM);
    supports_unorm = false;
    CHECK(vk_choose_format(&r, &fmt) && fmt.view_format == VK_FORMAT_R8G8B8A8_SRGB);
    lists_unorm = false;
    CHECK(vk_choose_format(&r, &fmt) && fmt.view_format == VK_FORMAT_R8G8B8A8_SRGB);
    return 0;
}

static int run_renderer_tests(void) {
    if (test_blending()) return 1;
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

    // 7. Three consecutive failures latch geometry-only fallthrough on the third;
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

    // The surface still reports the previous square size during a window resize.
    VkSurfaceCapabilitiesKHR caps = {
        .currentExtent = {64u, 64u},
        .minImageExtent = {1u, 1u},
        .maxImageExtent = {4096u, 4096u},
    };
    VkExtent2D size = vk_pick_extent(&caps, VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
                                     r_on.width_px, r_on.height_px);
    CHECK(size.width == 96u && size.height == 48u);
    size = vk_pick_extent(&caps, VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR,
                          r_on.width_px, r_on.height_px);
    CHECK(size.width == 48u && size.height == 96u);

    // Swapchain image count keeps triple-buffering for min < 3 and avoids an extra buffer for min >= 3.
    caps.minImageCount = 2u; caps.maxImageCount = 0u;
    CHECK(vk_pick_image_count(&caps) == 3u);
    caps.minImageCount = 2u; caps.maxImageCount = 2u;
    CHECK(vk_pick_image_count(&caps) == 2u);
    caps.minImageCount = 3u; caps.maxImageCount = 8u;
    CHECK(vk_pick_image_count(&caps) == 3u);
    caps.minImageCount = 4u; caps.maxImageCount = 8u;
    CHECK(vk_pick_image_count(&caps) == 4u);
    caps.minImageCount = 4u; caps.maxImageCount = 0u;
    CHECK(vk_pick_image_count(&caps) == 4u);
    caps.minImageCount = 4u; caps.maxImageCount = 3u;
    CHECK(vk_pick_image_count(&caps) == 4u);

    // Vertex buffer memory selection prefers HOST_COHERENT | HOST_CACHED and never drops HOST_COHERENT.
    VkPhysicalDeviceMemoryProperties mp = { .memoryTypeCount = 4u };
    mp.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    mp.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    mp.memoryTypes[2].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    mp.memoryTypes[3].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                      VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    CHECK(vk_pick_vb_memory_type(&mp, 0xFu) == 3u);
    CHECK(vk_pick_vb_memory_type(&mp, 0x7u) == 1u);
    CHECK(vk_pick_vb_memory_type(&mp, 0x5u) == UINT32_MAX);

    // Exhaustive binary16 -> binary32 unpack check (signed zero, subnormals, normals, inf, NaN).
    uint32_t f16_mismatches = 0u;
    for (uint32_t base_h = 0u; base_h < 65536u; base_h += 4u) {
        uint16_t in[4] = {
            (uint16_t)base_h, (uint16_t)(base_h + 1u),
            (uint16_t)(base_h + 2u), (uint16_t)(base_h + 3u),
        };
        blood_f16x4 packed;
        memcpy(&packed, in, sizeof(packed));
        float got[4];
        vk_unpack_f16x4(got, &packed);
        for (uint32_t k = 0u; k < 4u; k++) {
            uint16_t h = in[k];
            uint32_t sign = (uint32_t)(h & 0x8000u) << 16u;
            uint32_t exp = (uint32_t)(h >> 10u) & 0x1Fu;
            uint32_t mant = (uint32_t)(h & 0x03FFu);
            uint32_t want_bits = 0u;
            if (exp == 0u) {
                if (mant == 0u) {
                    want_bits = sign;
                } else {
                    uint32_t fexp = 127u - 14u;
                    while ((mant & 0x0400u) == 0u) { mant <<= 1u; fexp--; }
                    want_bits = sign | (fexp << 23u) | ((mant & 0x03FFu) << 13u);
                }
            } else if (exp != 0x1Fu) {
                want_bits = sign | ((exp + (127u - 15u)) << 23u) | (mant << 13u);
            }
            uint32_t got_bits = 0u;
            memcpy(&got_bits, &got[k], sizeof(got_bits));
            if (got_bits != want_bits) f16_mismatches++;
        }
    }
    CHECK(f16_mismatches == 0u);

    // Grow-only scratch rejects overflow without discarding the existing buffer.
    size_t sc_cap = 0u;
    void *sc = vk_grow_scratch(NULL, &sc_cap, 4u, 8u, 128u);
    CHECK(sc != NULL && sc_cap == 32u);
    CHECK(vk_grow_scratch(sc, &sc_cap, 3u, 8u, 128u) == sc && sc_cap == 32u);
    CHECK(vk_grow_scratch(sc, &sc_cap, SIZE_MAX, 8u, 128u) == NULL && sc_cap == 32u);
    CHECK(vk_grow_scratch(sc, &sc_cap, 17u, 8u, 128u) == NULL && sc_cap == 32u);
    void *sc2 = vk_grow_scratch(sc, &sc_cap, 12u, 8u, 128u);
    CHECK(sc2 != NULL && sc_cap == 128u);
    free(sc2);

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
    rd->text_run_scratch = calloc(1u, sizeof(TextRun));
    rd->text_byte_scratch = calloc(1u, 16u);
    rd->text_clip_scratch = calloc(1u, sizeof(ClipRect));
    CHECK(rd->quad_scratch && rd->text_run_scratch && rd->text_byte_scratch && rd->text_clip_scratch);
    rd->vk.DestroyDevice = stub_DestroyDevice;
    rd->vk.DeviceWaitIdle = stub_DeviceWaitIdle;
    rd->vk.DestroyPipeline = stub_DestroyPipeline;
    rd->vk.DestroyRenderPass = stub_DestroyRenderPass;
    rd->card.pass = FAKE_HANDLE(VkRenderPass, 93u);
    rd->card.pipeline = FAKE_HANDLE(VkPipeline, 94u);
    g_device_wait_idle_rc = VK_SUCCESS;
    g_text_destroy_calls = 0;
    g_text_destroy_last_safe = false;
    g_destroy_device_calls = 0;
    g_device_wait_idle_calls = 0;
    g_destroy_pipeline_calls = 0;
    g_destroy_render_pass_calls = 0;
    blood_vk_destroy(rd);
    CHECK(g_device_wait_idle_calls == 1);
    CHECK(g_text_destroy_calls == 1);
    CHECK(g_text_destroy_last_safe == true);
    CHECK(g_destroy_pipeline_calls == 1);
    CHECK(g_destroy_render_pass_calls == 1);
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

static int run_scene_tests(void) {
    AndroidImages store = {0};
    uint8_t rgba[4] = { 250, 140, 20, 255 };
    CHECK(!android_image_put(&store, 0, rgba, 3, 1, 1));
    CHECK(!android_image_put(&store, 0, rgba, 4, UINT64_MAX, 1));
    CHECK(android_image_put(&store, 0, rgba, 4, 1, 1) == 1);
    CHECK(!android_image_put(&store, 1, rgba, 4096 * 4096 * 4, 4096, 4096));
    rgba[0] = 4;
    CHECK(store.slots[0].rgba[0] == 250);
    QuadInst q = make_valid_quad();
    q.kind = VK_IMAGE; // A custom quad material must not access the image buffer.
    TriInst tri[2] = { { .meta = {0, UI_FLAG_OVERLAY} }, { .meta = {UI_NO_CLIP, 0} } };
    tri[1].c = (blood_f32x2){ 12, 20 };
    set_f16_ones(&tri[1].ink_c);
    ClipRect clip = { .rect = {0, 0, 20, 20}, .radii = {3, 4, 5, 6} };
    ImageInst image = { .image = 1, .rect = {0, 0, 20, 20}, .uv = {0.25f, 0, 0.75f, 1}, .flags = UI_FLAG_CLIP_INDEX };
    set_f16_ones(&image.tint);
    StrokeInst lines[2] = { { .meta = {0, 120, 16, 2} }, { .meta = {1} } };
    IconRun icon = { .rect = {0, 0, 50, 50}, .kind = 2 << UI_ICON_BAND_LO_SHIFT,
        .clip = {0, 0, 40, 40}, .byte_len = 9, .rgba = {1, 2, 3, 255} };
    TextRun text = { .byte_len = 9 };
    g_text_ok = true;
    g_text_device_lost = false;
    g_text_total_quads = g_text_band0 = 0;
    g_acquire_rc = VK_SUCCESS;
    for (int mode = 0; mode < 4; mode++) {
        BloodAndroidRenderer r;
        init_renderer(&r);
        r.prefer_encoded = (mode & 1) != 0;
        r.translucent = (mode & 2) != 0;
        CHECK(present_frame(&r, NULL, 0));
        const float *rgba = g_clear.color.float32;
        CHECK(rgba[0] == 0 && rgba[1] == 0 && rgba[2] == 0);
        CHECK(rgba[3] == (r.translucent ? 0 : 1));
    }
    for (int pass = 0; pass < 2; pass++) {
        BloodAndroidRenderer r;
        init_renderer(&r);
        blood_vk_set_images(&r, &store);
        memset(g_vb_storage, 0, sizeof(g_vb_storage));
        g_cmd_draw_calls = 0;
        CHECK(blood_vk_present(&r, &q, 1, tri, 2, &icon, 1, &text, 1, (const uint8_t *)"star.fill", 9,
                               lines, 2, &image, 1, &clip, 1, false));
        CHECK(g_cmd_draw_calls == 5 && saw_icon);
        CHECK(draw_first[0] == 0 && draw_first[1] == 1 && draw_first[2] == 3);
        CHECK(draw_first[3] == 4 && draw_first[4] == 2 && draw_vertices[1] == 3 && draw_vertices[4] == 3);
        CHECK(*(uint8_t *)g_vb_storage[0] == (pass ? 4 : 250));
        VkQuadGpu *g = g_vb_storage[0] + 1;
        CHECK(g[0].meta[0] == 0);
        CHECK(g[1].meta[0] == VK_TRI && g[1].radii[1] == 20 && g[1].shadow[3] == 1);
        CHECK(g[3].meta[0] == VK_IMAGE && g[3].radii[0] == 0.25f && g[3].fill[3] == 1);
        CHECK(g[3].clip_radii[3] == 6 && g[4].clip_radii[1] == 4);
        CHECK(g[4].meta[0] == VK_STROKE && g[4].shadow[0] == 120 && g[4].shadow[1] == 2);
        CHECK(android_image_put(&store, 1, rgba, 4, 1, 1) == 1);
        vk_upload_images(&r.frames[0], &store);
        CHECK(*(uint8_t *)g_vb_storage[0] == 4);
        // Second frame with the same icon/text load reuses the scratch buffers in place.
        TextRun *prev_runs = r.text_run_scratch;
        uint8_t *prev_bytes = r.text_byte_scratch;
        ClipRect *prev_clips = r.text_clip_scratch;
        CHECK(prev_runs && prev_bytes && prev_clips);
        saw_icon = false;
        CHECK(blood_vk_present(&r, &q, 1, tri, 2, &icon, 1, &text, 1, (const uint8_t *)"star.fill", 9,
                               lines, 2, &image, 1, &clip, 1, false));
        CHECK(saw_icon);
        CHECK(r.text_run_scratch == prev_runs && r.text_byte_scratch == prev_bytes &&
              r.text_clip_scratch == prev_clips);
        free(r.text_clip_scratch);
        free(r.text_byte_scratch);
        free(r.text_run_scratch);
        free(r.quad_scratch);
    }
    CHECK(android_image_release(&store, 1) && !android_image_release(&store, 1));
    CHECK(!store.bytes);
    for (uint32_t i = 1; i <= ANDROID_IMAGE_SLOTS; i++) CHECK(android_image_put(&store, 0, rgba, 4, 1, 1) == i);
    CHECK(!android_image_put(&store, 0, rgba, 4, 1, 1));
    for (uint32_t i = 1; i <= ANDROID_IMAGE_SLOTS; i++) CHECK(android_image_release(&store, i));
    printf("vulkan_android_test[scene]: ok\n");
    return 0;
}

int main(void) {
    if (test_card()) return 1;
    if (test_multi_card()) return 1;
    if (test_card_pixel_snap()) return 1;
    if (run_renderer_tests()) return 1;
    return run_scene_tests();
}

#else
#error "define TEST_ANDROID_TEXT, TEST_VK_TEXT, or TEST_VK_RENDERER"
#endif
