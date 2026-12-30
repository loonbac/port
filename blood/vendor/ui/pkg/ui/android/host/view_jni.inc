// Loaded only by View apps. Each view serializes all calls on its render thread.
// Reuse the NativeActivity host's handles, image storage and WindowHost callbacks.
#include <android/native_window_jni.h>
#include "vulkan_android.h"

// A trap invalidates the app. Preserve its diagnostic in Android's crash record.
static void view_check_trap(void) {
    if (!blood_last_trap_code()) return;
    const char *message = blood_last_trap_msg();
    __android_log_assert(NULL, BLOOD_ANDROID_LOG_TAG, "%s", message ? message : "Blood trap");
}

static _Thread_local jobject g_view_open_context = NULL;
jobject blood_android_open_context(void) { return g_view_open_context; }

static jlong view_open(JNIEnv *env, jclass cls, jobject context, jbyteArray state,
                       jboolean encoded, jboolean translucent) {
    (void)cls;
    BloodAndroidHost *s = calloc(1, sizeof(*s));
    if (!s) return 0;
    s->ui_thread = pthread_self();
    s->renderer_ops = *blood_android_vulkan_renderer_ops();
    s->encoded = encoded;
    s->translucent = translucent;
    s->next_wake_delay_ns = -2;
    s->frame_rate_hint = -1;
    s->frame_token = blood_android_slot_alloc(s);
    if (!s->frame_token) {
        free(s);
        return 0;
    }
    jsize len = state ? (*env)->GetArrayLength(env, state) : 0;
    jbyte *bytes = len ? (*env)->GetByteArrayElements(env, state, NULL) : NULL;
    if (bytes || !len) {
        g_view_open_context = context;
        s->handle = blood_android_open((const uint8_t *)bytes, len);
        g_view_open_context = NULL;
        view_check_trap();
    }
    if (bytes) (*env)->ReleaseByteArrayElements(env, state, bytes, JNI_ABORT);
    if (!s->handle) {
        blood_android_slot_release(s->frame_token);
        free(s);
        return 0;
    }
    s->fonts.context = (*env)->NewGlobalRef(env, context);
    return (jlong)s->frame_token;
}

static void view_release_window(BloodAndroidHost *s) {
    if (s->renderer) s->renderer_ops.destroy(s->renderer);
    if (s->window) ANativeWindow_release(s->window);
    s->renderer = NULL;
    s->window = NULL;
    s->has_renderer = false;
    s->configured = false;
    s->retry = false;
    s->view_presented = false;
}

static void view_close(JNIEnv *env, jclass cls, jlong token) {
    (void)cls;
    BloodAndroidHost *s = blood_android_host_from_token(token);
    if (!s) return;
    blood_android_slot_release(token);
    view_release_window(s);
    blood_android_fonts_close(&s->fonts, env);
    (*env)->DeleteGlobalRef(env, s->fonts.context);
    blood_android_pin(s);
    s->destroy_pending = true;
    (void)blood_android_unpin(s);
    view_check_trap();
}

static jboolean view_window(JNIEnv *env, jclass cls, jlong token, jobject surface,
                            jint width, jint height, jfloat density) {
    (void)cls;
    BloodAndroidHost *s = blood_android_host_from_token(token);
    if (!s) return JNI_FALSE;
    if (!surface || width <= 0 || height <= 0 || !(density > 0)) {
        view_release_window(s);
        return JNI_FALSE;
    }
    ANativeWindow *window = ANativeWindow_fromSurface(env, surface);
    if (!window) return JNI_FALSE;
    if (window == s->window) {
        ANativeWindow_release(window);
        s->renderer_ops.resize(s->renderer, width, height, density);
    } else {
        view_release_window(s);
        s->window = window;
        s->renderer = blood_android_vulkan_create_view(window, width, height, density, s->encoded, s->translucent);
        if (!s->renderer) {
            view_release_window(s);
            return JNI_FALSE;
        }
        if (s->renderer_ops.set_fonts) s->renderer_ops.set_fonts(s->renderer, &s->fonts);
        s->renderer_ops.set_images(s->renderer, &s->images);
    }
    s->width_px = width;
    s->height_px = height;
    s->scale = density;
    s->configured = true;
    s->has_renderer = true;
    return JNI_TRUE;
}

static jint view_event(JNIEnv *env, jclass cls, jlong token, jint kind, jint mods,
                       jint a, jint b, jlong time_ns, jbyteArray text,
                       jbooleanArray live, jboolean reduced, jboolean a11y) {
    (void)cls;
    BloodAndroidHost *s = blood_android_host_from_token(token);
    if (!s) return 0;
    s->next_wake_delay_ns = -2;
    s->frame_rate_hint = -1;
    blood_android_announce_clear(&s->announcements);
    jsize len = text ? (*env)->GetArrayLength(env, text) : 0;
    jbyte *bytes = len ? (*env)->GetByteArrayElements(env, text, NULL) : NULL;
    if (len && !bytes) return 0;
    uint32_t slot;
    uint32_t flags = 0;
    if (blood_android_borrow_insert(s->handle, s, pthread_self(), &slot)) {
        blood_android_pin(s);
        s->event_in_flight = true;
        s->view_env = env;
        s->surface_live = live;
        s->a11y_enabled = a11y == JNI_TRUE;
        if (kind == BLOOD_ANDROID_EV_TICK) {
            s->view_presented = false;
            (void)blood_android_vulkan_take_wait_ns(s->renderer);
        }
        if (kind == BLOOD_ANDROID_EV_TICK && s->retry) {
            s->retry = false;
            blood_android_event(s->handle, BLOOD_ANDROID_EV_RESIZE, 0,
                blood_android_fixed16_px(s->width_px, s->scale),
                blood_android_fixed16_px(s->height_px, s->scale), time_ns, reduced, NULL, 0);
            view_check_trap();
        }
        s->next_wake_delay_ns = -2;
        s->frame_rate_hint = -1;
        flags = blood_android_event(s->handle, kind, mods, a, b, time_ns, reduced,
                                    (const uint8_t *)bytes, len);
        s->a11y_enabled = false;
        s->surface_live = NULL;
        s->view_env = NULL;
        s->event_in_flight = false;
        blood_android_borrow_remove(slot, s->handle, s);
        view_check_trap();
        if (s->retry) flags |= BLOOD_ANDROID_REQ_WANTS_FRAME;
        (void)blood_android_unpin(s);
    }
    if (bytes) (*env)->ReleaseByteArrayElements(env, text, bytes, JNI_ABORT);
    return (jint)flags;
}

extern uint64_t blood_android_reader(uint64_t, uint8_t *, uint64_t) __attribute__((weak));
extern uint64_t blood_android_editor(uint64_t, uint8_t *, uint64_t) __attribute__((weak));

static uint64_t view_read_snapshot(uint64_t handle, uint8_t *out, uint64_t cap) {
    return blood_android_snapshot(handle, out, (size_t)cap);
}

static jbyteArray view_bytes(JNIEnv *env, jlong token, uint64_t (*read)(uint64_t, uint8_t *, uint64_t)) {
    if (!read) return NULL;
    BloodAndroidHost *s = blood_android_host_from_token(token);
    if (!s) return NULL;
    uint64_t size = read(s->handle, NULL, 0);
    view_check_trap();
    if (!size || size > (read == view_read_snapshot ? BLOOD_ANDROID_MAX_SNAPSHOT_BYTES : INT32_MAX)) return NULL;
    uint8_t *data = malloc(size);
    if (!data) return NULL;
    jbyteArray state = NULL;
    uint64_t written = read(s->handle, data, size);
    view_check_trap();
    if (written == size) {
        state = (*env)->NewByteArray(env, (jsize)size);
        if (state) (*env)->SetByteArrayRegion(env, state, 0, (jsize)size, (const jbyte *)data);
    }
    free(data);
    return state;
}

// Returns accumulated blocking Vulkan wait ns for the last TICK that presented,
// or -1 if the last TICK did not present a frame.
static jlong view_last_frame_wait_ns(JNIEnv *env, jclass cls, jlong token) {
    (void)env;
    (void)cls;
    BloodAndroidHost *s = blood_android_host_from_token(token);
    if (!s || !s->renderer || !s->view_presented) return -1;
    s->view_presented = false;
    uint64_t wait_ns = blood_android_vulkan_take_wait_ns(s->renderer);
    if (wait_ns > (uint64_t)INT64_MAX) return (jlong)INT64_MAX;
    return (jlong)wait_ns;
}

// Consumes the wake delay reported by the last event: -2 = not reported,
// -1 = no pending timer, 0 = immediate, > 0 = relative delay in ns.
static jlong view_next_wake_delay_ns(JNIEnv *env, jclass cls, jlong token) {
    (void)env;
    (void)cls;
    BloodAndroidHost *s = blood_android_host_from_token((uint64_t)token);
    if (!s) return -2;
    int64_t delay_ns = s->next_wake_delay_ns;
    s->next_wake_delay_ns = -2;
    return (jlong)delay_ns;
}

// Consumes the frame-rate hint reported by the last event: -1 = not reported,
// otherwise (hz_milli << 32) | kind (kind 0..4, hz_milli 0..1000000).
static jlong view_frame_rate_hint(JNIEnv *env, jclass cls, jlong token) {
    (void)env;
    (void)cls;
    BloodAndroidHost *s = blood_android_host_from_token((uint64_t)token);
    if (!s) return -1;
    int64_t hint = s->frame_rate_hint;
    s->frame_rate_hint = -1;
    return (jlong)hint;
}

// Consumes packed UTF-8 announcements queued during the last event:
// repeated [polite: u8][len: u32 LE][utf8: len bytes], or NULL when empty.
static jbyteArray view_take_announcements(JNIEnv *env, jclass cls, jlong token) {
    (void)cls;
    BloodAndroidHost *s = blood_android_host_from_token((uint64_t)token);
    if (!s || s->announcements.len == 0u) return NULL;
    size_t len = s->announcements.len;
    jbyteArray out = NULL;
    if (len <= (size_t)INT32_MAX) {
        out = (*env)->NewByteArray(env, (jsize)len);
        if (blood_android_jni_clear_exception(env) || out == NULL) {
            blood_android_jni_delete_local(env, out);
            out = NULL;
        } else {
            (*env)->SetByteArrayRegion(
                env, out, 0, (jsize)len, (const jbyte *)s->announcements.buf);
            if (blood_android_jni_clear_exception(env)) {
                blood_android_jni_delete_local(env, out);
                out = NULL;
            }
        }
    }
    blood_android_announce_clear(&s->announcements);
    return out;
}

static jbyteArray view_save(JNIEnv *env, jclass cls, jlong token) {
    (void)cls;
    return view_bytes(env, token, view_read_snapshot);
}

static jbyteArray view_reader(JNIEnv *env, jclass cls, jlong token) {
    (void)cls;
    return view_bytes(env, token, blood_android_reader);
}

static jbyteArray view_editor(JNIEnv *env, jclass cls, jlong token) {
    (void)cls;
    return view_bytes(env, token, blood_android_editor);
}

static jobject view_typeface(JNIEnv *env, jclass cls, jlong token, jint face) {
    (void)cls;
    BloodAndroidHost *s = blood_android_host_from_token(token);
    if (!s || face < 0 || face > 255 || !s->fonts.slots[face]) return NULL;
    return (*env)->NewLocalRef(env, s->fonts.slots[face]->typeface);
}

int32_t blood_android_register_view(uint64_t java_vm) {
    JavaVM *vm = (JavaVM *)(uintptr_t)java_vm;
    JNIEnv *env = NULL;
    if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
    jclass cls = (*env)->FindClass(env, "org/bloodlang/ui/BloodView");
    if (!cls) return JNI_ERR;
    const JNINativeMethod methods[] = {
        {"open", "(Landroid/content/Context;[BZZ)J", view_open},
        {"typeface", "(JI)Landroid/graphics/Typeface;", view_typeface},
        {"close", "(J)V", view_close},
        {"window", "(JLandroid/view/Surface;IIF)Z", view_window},
        {"event", "(JIIIIJ[B[ZZZ)I", view_event},
        {"takeAnnouncements", "(J)[B", view_take_announcements},
        {"readerState", "(J)[B", view_reader},
        {"editorState", "(J)[B", view_editor},
        {"save", "(J)[B", view_save},
        {"lastFrameWaitNs", "(J)J", view_last_frame_wait_ns},
        {"nextWakeDelayNs", "(J)J", view_next_wake_delay_ns},
        {"frameRateHint", "(J)J", view_frame_rate_hint},
    };
    if ((*env)->RegisterNatives(env, cls, methods, sizeof(methods) / sizeof(methods[0])) != JNI_OK)
        return JNI_ERR;
    blood_android_vulkan_set_jvm(vm);
    return JNI_VERSION_1_6;
}
