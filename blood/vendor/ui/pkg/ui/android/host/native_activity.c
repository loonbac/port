// C23 Android ANativeActivity host shell driving `ui.android.Surface<Msg>`.
//
// Each activity owns a `BloodAndroidHost` stored in `activity->instance` (no global
// singleton surface). Every host callback entrypoint pins `pin_depth` so re-entrant
// `onDestroy` or window replacement never frees the host or destroys a renderer while a
// caller is on the stack; retired renderers, deferred host teardown, and deferred window
// configures drain in FIFO order when the outermost pin unwinds. Monotonic non-zero
// `window_gen` and `input_queue_gen` counters guard against stale pointers and ABA reuse.
// Blood `WindowHost` callbacks are resolved only while an event dispatch is actively in
// flight on the host's UI thread through a bounded, handle-keyed borrow table
// (`UI_MAX_WINDOWS` slots). Queued `AChoreographer` and `ALooper` callbacks hold a
// generation-tagged slot token rather than a raw pointer so callbacks arriving after
// `onDestroy` are ignored without dereferencing freed memory.
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <android/choreographer.h>
#include <android/configuration.h>
#include <android/input.h>
#include <android/keycodes.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>

#include "../AndroidApp.h"
#include "android_renderer.h"

#define BLOOD_ANDROID_LOG_TAG            "BloodAndroid"
// Keep instance-state snapshots safely below Android's shared ~1 MiB per-process Binder
// transaction buffer (TransactionTooLargeException); persist larger state externally under
// `activity->internalDataPath`.
#define BLOOD_ANDROID_MAX_SNAPSHOT_BYTES    (512u * 1024u)
#define BLOOD_ANDROID_MAX_CONFIGURE_REPLAYS 4u
#define BLOOD_ANDROID_DRAG_SLOP_DP          7.0f
#define BLOOD_ANDROID_WHEEL_NOTCH_DP        24.0f
#define BLOOD_ANDROID_MIN_SCALE             0.5f
#define BLOOD_ANDROID_MAX_SCALE             8.0f

#ifndef AMOTION_EVENT_FLAG_CANCELED
#define AMOTION_EVENT_FLAG_CANCELED 0x20
#endif

#ifndef AKEY_EVENT_FLAG_CANCELED
#define AKEY_EVENT_FLAG_CANCELED 0x20
#endif

#ifndef BLOOD_ANDROID_EXPORT
#if defined(__GNUC__) || defined(__clang__)
#define BLOOD_ANDROID_EXPORT __attribute__((visibility("default")))
#else
#define BLOOD_ANDROID_EXPORT
#endif
#endif

_Static_assert(sizeof(uintptr_t) >= sizeof(uint64_t), "frame token requires 64-bit uintptr_t");
_Static_assert(UI_MAX_WINDOWS >= 1u, "UI_MAX_WINDOWS must be >= 1");
_Static_assert(UI_MAX_WINDOWS <= 0xFFFFu, "UI_MAX_WINDOWS must be <= 0xFFFF");

typedef struct BloodAndroidRetiredNode {
    BloodAndroidRenderer           *renderer;
    ANativeWindow                  *window;
    BloodAndroidRendererOps         ops;
    struct BloodAndroidRetiredNode *next;
} BloodAndroidRetiredNode;

typedef struct BloodAndroidHost {
    ANativeActivity            *activity;
    ANativeWindow              *window;
    AInputQueue                *input_queue;
    AInputEvent                *pending_input_event;
    ALooper                    *looper;
    AChoreographer             *choreographer;
    AConfiguration             *config;
    pthread_t                   ui_thread;
    uint64_t                    handle;
    uint64_t                    frame_token;
    uint64_t                    window_gen;
    uint64_t                    input_queue_gen;
    uint64_t                    last_now_ns;
    uint32_t                    pin_depth;
    BloodAndroidRenderer       *renderer;
    BloodAndroidRendererOps     renderer_ops;
    BloodAndroidRetiredNode    *renderer_retire_node;
    BloodAndroidRetiredNode    *retired_head;
    BloodAndroidRetiredNode    *retired_tail;
    uint8_t                    *saved_state;
    size_t                      saved_state_len;
    uint32_t                    width_px;
    uint32_t                    height_px;
    float                       scale;
    int32_t                     active_pointer_id;
    float                       origin_x_dp;
    float                       origin_y_dp;
    float                       previous_y_dp;
    bool                        has_renderer;
    bool                        dragging;
    bool                        configured;
    bool                        configure_pending;
    bool                        blur_pending;
    bool                        configure_force_resize;
    bool                        configure_in_flight;
    bool                        draining_retired;
    bool                        paused;
    bool                        stopped;
    bool                        destroyed;
    bool                        destroy_pending;
    bool                        trapped;
    bool                        event_in_flight;
    bool                        wants_frame;
    bool                        frame_posted;
    bool                        retry;
    bool                        window_focused;
    bool                        wants_keyboard;
    bool                        keyboard_open;
    bool                        keyboard_dismissed;
    bool                        keyboard_shown_in_tap;
    bool                        keyboard_retry_show;
    bool                        keyboard_sync_in_flight;
    uint64_t                    keyboard_dismiss_seq;
    // Snapshotted at AMOTION_EVENT_ACTION_DOWN; deliberately not reset by blood_android_reset_pointer (which runs right before EV_UP).
    uint64_t                    tap_keyboard_dismiss_seq;
} BloodAndroidHost;

static void blood_android_pin(BloodAndroidHost *host);

typedef struct BloodAndroidBorrow {
    uint64_t          handle;
    BloodAndroidHost *host;
    pthread_t         thread;
} BloodAndroidBorrow;

typedef struct BloodAndroidHostSlot {
    BloodAndroidHost *host;
    uint32_t          gen;
    pthread_t         ui_thread;
} BloodAndroidHostSlot;

static pthread_mutex_t         g_ops_mu = PTHREAD_MUTEX_INITIALIZER;
static BloodAndroidRendererOps g_renderer_ops;
static bool                    g_has_renderer_ops = false;

static pthread_mutex_t    g_borrow_mu = PTHREAD_MUTEX_INITIALIZER;
static BloodAndroidBorrow g_borrows[UI_MAX_WINDOWS];

static pthread_mutex_t      g_slot_mu = PTHREAD_MUTEX_INITIALIZER;
static BloodAndroidHostSlot g_host_slots[UI_MAX_WINDOWS];
static uint32_t             g_host_next_gen = 1u;

BLOOD_ANDROID_EXPORT void blood_android_set_renderer_ops(const BloodAndroidRendererOps *ops) {
    pthread_mutex_lock(&g_ops_mu);
    if (ops != NULL) {
        g_renderer_ops = *ops;
        g_has_renderer_ops = true;
    } else {
        memset(&g_renderer_ops, 0, sizeof(g_renderer_ops));
        g_has_renderer_ops = false;
    }
    pthread_mutex_unlock(&g_ops_mu);
}

static bool blood_android_copy_renderer_ops(BloodAndroidRendererOps *out) {
    pthread_mutex_lock(&g_ops_mu);
    bool has = g_has_renderer_ops;
    if (has) {
        *out = g_renderer_ops;
    } else {
        memset(out, 0, sizeof(*out));
    }
    pthread_mutex_unlock(&g_ops_mu);
    return has;
}

static uint64_t blood_android_slot_alloc(BloodAndroidHost *host) {
    uint64_t token = 0uLL;
    pthread_mutex_lock(&g_slot_mu);
    for (uint32_t i = 0u; i < UI_MAX_WINDOWS; i++) {
        if (g_host_slots[i].host == NULL) {
            uint32_t gen = g_host_next_gen++;
            if (gen == 0u) gen = g_host_next_gen++;
            g_host_slots[i].host = host;
            g_host_slots[i].gen = gen;
            g_host_slots[i].ui_thread = pthread_self();
            token = ((uint64_t)gen << 32) | (uint64_t)(i + 1u);
            break;
        }
    }
    pthread_mutex_unlock(&g_slot_mu);
    return token;
}

static void blood_android_slot_release(uint64_t token) {
    uint32_t gen = (uint32_t)(token >> 32);
    uint32_t low = (uint32_t)(token & 0xFFFFFFFFuLL);
    if (gen == 0u || low == 0u || low > UI_MAX_WINDOWS) return;
    pthread_mutex_lock(&g_slot_mu);
    BloodAndroidHostSlot *slot = &g_host_slots[low - 1u];
    if (slot->gen == gen) {
        slot->host = NULL;
        slot->gen = 0u;
    }
    pthread_mutex_unlock(&g_slot_mu);
}

static BloodAndroidHost *blood_android_host_from_token(uint64_t token) {
    uint32_t gen = (uint32_t)(token >> 32);
    uint32_t low = (uint32_t)(token & 0xFFFFFFFFuLL);
    if (gen == 0u || low == 0u || low > UI_MAX_WINDOWS) return NULL;
    BloodAndroidHost *host = NULL;
    pthread_mutex_lock(&g_slot_mu);
    BloodAndroidHostSlot *slot = &g_host_slots[low - 1u];
    if (slot->host != NULL && slot->gen == gen && pthread_equal(slot->ui_thread, pthread_self()) != 0) {
        host = slot->host;
    }
    pthread_mutex_unlock(&g_slot_mu);
    return host;
}

static BloodAndroidHost *blood_android_borrow_lookup_pinned(uint64_t h) {
    if (h == 0uLL) return NULL;
    pthread_t self = pthread_self();
    BloodAndroidHost *found = NULL;
    pthread_mutex_lock(&g_borrow_mu);
    for (uint32_t i = 0u; i < UI_MAX_WINDOWS; i++) {
        if (g_borrows[i].handle == h &&
            g_borrows[i].host != NULL &&
            pthread_equal(g_borrows[i].thread, self) != 0) {
            BloodAndroidHost *cand = g_borrows[i].host;
            if (cand->event_in_flight && cand->handle == h && !cand->destroyed) {
                blood_android_pin(cand);
                found = cand;
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_borrow_mu);
    return found;
}

static bool blood_android_borrow_insert(uint64_t h, BloodAndroidHost *host, pthread_t self, uint32_t *slot_out) {
    uint32_t free_idx = UI_MAX_WINDOWS;
    pthread_mutex_lock(&g_borrow_mu);
    for (uint32_t i = 0u; i < UI_MAX_WINDOWS; i++) {
        if (g_borrows[i].host == NULL) {
            if (free_idx == UI_MAX_WINDOWS) free_idx = i;
        } else if (g_borrows[i].handle == h || g_borrows[i].host == host) {
            pthread_mutex_unlock(&g_borrow_mu);
            return false;
        }
    }
    if (free_idx == UI_MAX_WINDOWS) {
        pthread_mutex_unlock(&g_borrow_mu);
        return false;
    }
    g_borrows[free_idx].handle = h;
    g_borrows[free_idx].host = host;
    g_borrows[free_idx].thread = self;
    pthread_mutex_unlock(&g_borrow_mu);
    *slot_out = free_idx;
    return true;
}

static void blood_android_borrow_remove(uint32_t slot, uint64_t h, BloodAndroidHost *host) {
    if (slot >= UI_MAX_WINDOWS) return;
    pthread_mutex_lock(&g_borrow_mu);
    if (g_borrows[slot].host == host && g_borrows[slot].handle == h) {
        g_borrows[slot].handle = 0uLL;
        g_borrows[slot].host = NULL;
    }
    pthread_mutex_unlock(&g_borrow_mu);
}

static void blood_android_borrow_purge_host(BloodAndroidHost *host) {
    pthread_mutex_lock(&g_borrow_mu);
    for (uint32_t i = 0u; i < UI_MAX_WINDOWS; i++) {
        if (g_borrows[i].host == host) {
            g_borrows[i].handle = 0uLL;
            g_borrows[i].host = NULL;
        }
    }
    pthread_mutex_unlock(&g_borrow_mu);
}

static uint64_t blood_android_mono_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0 || ts.tv_sec < 0 || ts.tv_nsec < 0) {
        return 0uLL;
    }
    return (uint64_t)ts.tv_sec * 1000000000uLL + (uint64_t)ts.tv_nsec;
}

static uint64_t blood_android_event_ns(int64_t raw_ns) {
    return raw_ns > 0 ? (uint64_t)raw_ns : blood_android_mono_ns();
}

static float blood_android_read_scale(AConfiguration *config) {
    if (config == NULL) return 1.0f;
    int32_t density = AConfiguration_getDensity(config);
    if (density <= 0 ||
        density == ACONFIGURATION_DENSITY_DEFAULT ||
        density == ACONFIGURATION_DENSITY_ANY ||
        density == ACONFIGURATION_DENSITY_NONE) {
        return 1.0f;
    }
    float scale = (float)density / 160.0f;
    if (scale < BLOOD_ANDROID_MIN_SCALE) return BLOOD_ANDROID_MIN_SCALE;
    if (scale > BLOOD_ANDROID_MAX_SCALE) return BLOOD_ANDROID_MAX_SCALE;
    return scale;
}

static int32_t blood_android_fixed16_dp(float dp) {
    if (!isfinite(dp)) return 0;
    double scaled = (double)dp * 16.0;
    if (scaled >= (double)INT32_MAX) return INT32_MAX;
    if (scaled <= (double)INT32_MIN) return INT32_MIN;
    return (int32_t)llround(scaled);
}

static int32_t blood_android_fixed16_px(float px, float scale) {
    if (!isfinite(px) || !isfinite(scale) || scale <= 0.0f) return 0;
    return blood_android_fixed16_dp(px / scale);
}

static void blood_android_on_frame_ns(int64_t frame_time_ns, void *data);

#if defined(__ANDROID_API__) && __ANDROID_API__ >= 29
static void blood_android_frame_cb64(int64_t frame_time_ns, void *data) {
    blood_android_on_frame_ns(frame_time_ns, data);
}
#else
static void blood_android_frame_cb(long frame_time_ns, void *data) {
    blood_android_on_frame_ns((int64_t)frame_time_ns, data);
}
#endif

static void blood_android_post_frame(BloodAndroidHost *host) {
    if (!host || host->frame_posted || host->stopped || host->destroyed ||
        host->trapped || host->window == NULL || host->frame_token == 0uLL) {
        return;
    }
    if (host->choreographer == NULL) {
        host->choreographer = AChoreographer_getInstance();
        if (host->choreographer == NULL) return;
    }
    host->frame_posted = true;
    void *token_ptr = (void *)(uintptr_t)host->frame_token;
#if defined(__ANDROID_API__) && __ANDROID_API__ >= 29
    AChoreographer_postFrameCallback64(host->choreographer, blood_android_frame_cb64, token_ptr);
#else
    AChoreographer_postFrameCallback(host->choreographer, blood_android_frame_cb, token_ptr);
#endif
}

static void blood_android_schedule_frame(BloodAndroidHost *host) {
    if (!host || !host->wants_frame || !host->configured || host->paused) {
        return;
    }
    blood_android_post_frame(host);
}

static uint64_t blood_android_next_gen(uint64_t *gen) {
    uint64_t next = *gen + 1uLL;
    if (next == 0uLL) next = 1uLL;
    *gen = next;
    return next;
}

static void blood_android_push_retired_node(
    BloodAndroidHost *host, BloodAndroidRetiredNode *node) {
    if (host == NULL || node == NULL) return;
    node->next = NULL;
    if (host->retired_tail != NULL) {
        host->retired_tail->next = node;
    } else {
        host->retired_head = node;
    }
    host->retired_tail = node;
}

static void blood_android_retire_renderer(BloodAndroidHost *host) {
    if (host == NULL || host->renderer == NULL) return;
    BloodAndroidRenderer *r = host->renderer;
    BloodAndroidRendererOps ops = host->renderer_ops;
    BloodAndroidRetiredNode *node = host->renderer_retire_node;
    host->renderer = NULL;
    host->has_renderer = false;
    host->renderer_retire_node = NULL;
    memset(&host->renderer_ops, 0, sizeof(host->renderer_ops));
    if (node == NULL) return;
    node->renderer = r;
    node->ops = ops;
    blood_android_push_retired_node(host, node);
}

static BloodAndroidRetiredNode *blood_android_pop_retired(BloodAndroidHost *host) {
    BloodAndroidRetiredNode *node = host->retired_head;
    if (node == NULL) return NULL;
    host->retired_head = node->next;
    if (host->retired_head == NULL) {
        host->retired_tail = NULL;
    }
    node->next = NULL;
    return node;
}

static void blood_android_configure_window_pinned(BloodAndroidHost *host, bool force_resize);
static bool blood_android_dispatch_pinned(
    BloodAndroidHost *host, uint32_t kind, uint32_t mods, int32_t a, int32_t b,
    uint64_t now_ns, const uint8_t *text, size_t text_len, bool allow_paused);
static bool blood_android_sync_keyboard(BloodAndroidHost *host);
static int blood_android_pending_keyboard_action(const BloodAndroidHost *host);

static void blood_android_pin(BloodAndroidHost *host) {
    host->pin_depth++;
}

// Releases one lifetime pin on `host`. Returns true if `host` is still alive and not
// destroyed after unpinning; returns false if `host` is destroyed (deferred under an
// outer pin) or was just freed by this outermost unpin. Callers must not touch `host`
// after this returns false.
static bool blood_android_unpin(BloodAndroidHost *host) {
    if (host == NULL) return false;
    if (host->pin_depth > 1u) {
        host->pin_depth--;
        return !host->destroyed;
    }
    // Keep pin_depth == 1 while draining so nested callbacks triggered by renderer
    // destruction, surface close, or deferred configure defer their own teardown.
    uint32_t configure_replays = 0u;
    uint32_t keyboard_sync_replays = 0u;
    bool blur_dispatched = false;
    for (;;) {
        BloodAndroidRetiredNode *node = blood_android_pop_retired(host);
        if (node != NULL) {
            BloodAndroidRenderer *r = node->renderer;
            ANativeWindow *win = node->window;
            BloodAndroidRendererOps ops = node->ops;
            free(node);
            host->draining_retired = true;
            if (ops.destroy != NULL && r != NULL) {
                ops.destroy(r);
            }
            if (win != NULL) {
                ANativeWindow_release(win);
            }
            host->draining_retired = false;
            continue;
        }
        if (host->destroy_pending) {
            if (host->renderer != NULL) {
                blood_android_retire_renderer(host);
                continue;
            }
            blood_android_borrow_purge_host(host);
            if (host->handle != 0uLL) {
                uint64_t h = host->handle;
                host->handle = 0uLL;
                (void)blood_android_close(h);
                continue;
            }
            if (host->config != NULL) {
                AConfiguration_delete(host->config);
                host->config = NULL;
            }
            free(host->saved_state);
            host->saved_state = NULL;
            host->saved_state_len = 0;
            free(host);
            return false;
        }
        if (host->configure_pending && !host->stopped && !host->destroyed &&
            !host->event_in_flight && !host->configure_in_flight &&
            !host->draining_retired && !host->trapped && host->window != NULL) {
            if (configure_replays >= BLOOD_ANDROID_MAX_CONFIGURE_REPLAYS) {
                __android_log_print(
                    ANDROID_LOG_WARN,
                    BLOOD_ANDROID_LOG_TAG,
                    "Deferring window configure after %u consecutive replays",
                    configure_replays);
                blood_android_post_frame(host);
                break;
            }
            configure_replays++;
            bool force = host->configure_force_resize;
            host->configure_pending = false;
            host->configure_force_resize = false;
            blood_android_configure_window_pinned(host, force);
            continue;
        }
        if (host->blur_pending && !blur_dispatched && !host->stopped && !host->destroyed &&
            !host->trapped && host->configured && !host->event_in_flight &&
            !host->configure_in_flight && !host->draining_retired &&
            host->retired_head == NULL && host->window != NULL) {
            blur_dispatched = true;
            host->blur_pending = false;
            (void)blood_android_dispatch_pinned(
                host, BLOOD_ANDROID_EV_BLUR, 0u, 0, 0, blood_android_mono_ns(), NULL, 0, true);
            continue;
        }
        if (keyboard_sync_replays < BLOOD_ANDROID_MAX_CONFIGURE_REPLAYS &&
            blood_android_sync_keyboard(host)) {
            keyboard_sync_replays++;
            continue;
        }
        break;
    }
    bool pending_keyboard = keyboard_sync_replays >= BLOOD_ANDROID_MAX_CONFIGURE_REPLAYS &&
                            blood_android_pending_keyboard_action(host) != 0;
    if (!host->paused && !host->stopped && !host->destroyed && !host->trapped &&
        host->configured && host->window != NULL &&
        ((host->blur_pending && blur_dispatched) || pending_keyboard)) {
        blood_android_post_frame(host);
    }
    host->pin_depth = 0u;
    return true;
}

static void blood_android_reset_pointer(BloodAndroidHost *host) {
    host->active_pointer_id = -1;
    host->dragging = false;
}

// Returns +1 to call showSoftInput, -1 to call hideSoftInput, or 0 for no-op.
// Defers showing until focused, resumed, and not user-dismissed; re-shows when
// keyboard_retry_show is set; always permits hide while keyboard_open is true.
static inline int blood_android_keyboard_action(
    bool wants_keyboard,
    bool keyboard_open,
    bool keyboard_dismissed,
    bool keyboard_retry_show,
    bool window_focused,
    bool paused,
    bool stopped) {
    if (wants_keyboard) {
        if (window_focused && !paused && !stopped && !keyboard_dismissed &&
            (!keyboard_open || keyboard_retry_show)) {
            return 1;
        }
        return 0;
    }
    return keyboard_open ? -1 : 0;
}

static inline bool blood_android_can_sync_keyboard(const BloodAndroidHost *host) {
    return !host->event_in_flight && !host->configure_in_flight &&
           !host->draining_retired && !host->configure_pending &&
           !host->blur_pending && host->retired_head == NULL &&
           !host->keyboard_sync_in_flight;
}

static void blood_android_reset_surface_keyboard(BloodAndroidHost *host) {
    host->wants_keyboard = false;
    host->keyboard_shown_in_tap = false;
    host->keyboard_retry_show = host->keyboard_open;
}

static void blood_android_note_back_dismiss(BloodAndroidHost *host) {
    if (host->window_focused && host->configured &&
        !host->paused && !host->stopped && !host->trapped &&
        host->keyboard_open) {
        host->keyboard_open = false;
        host->keyboard_retry_show = false;
        host->keyboard_dismissed = host->wants_keyboard;
        host->keyboard_shown_in_tap = false;
        host->keyboard_dismiss_seq++;
    }
}

static int blood_android_pending_keyboard_action(const BloodAndroidHost *host) {
    if (host == NULL || host->destroyed || host->trapped || host->activity == NULL) return 0;
    if (!host->configured || host->window == NULL) return 0;
    if (!blood_android_can_sync_keyboard(host)) return 0;
    return blood_android_keyboard_action(
        host->wants_keyboard,
        host->keyboard_open,
        host->keyboard_dismissed,
        host->keyboard_retry_show,
        host->window_focused,
        host->paused,
        host->stopped);
}

// Caller must hold a pin on `host`. Returns true if showSoftInput or hideSoftInput ran.
static bool blood_android_sync_keyboard(BloodAndroidHost *host) {
    int act = blood_android_pending_keyboard_action(host);
    if (act == 0) return false;
    host->keyboard_open = (act > 0);
    host->keyboard_retry_show = false;
    if (act > 0) {
        host->keyboard_shown_in_tap = true;
    }
    ANativeActivity *activity = host->activity;
    host->keyboard_sync_in_flight = true;
    if (act > 0) {
        ANativeActivity_showSoftInput(activity, ANATIVEACTIVITY_SHOW_SOFT_INPUT_IMPLICIT);
    } else {
        ANativeActivity_hideSoftInput(activity, ANATIVEACTIVITY_HIDE_SOFT_INPUT_IMPLICIT_ONLY);
    }
    host->keyboard_sync_in_flight = false;
    return true;
}

// Caller must hold a pin on `host`. Returns true if `host` is not destroyed after
// dispatch or skip, and false if `host` is NULL or was marked destroyed during dispatch.
static bool blood_android_dispatch_pinned(
    BloodAndroidHost *host,
    uint32_t kind,
    uint32_t mods,
    int32_t a,
    int32_t b,
    uint64_t now_ns,
    const uint8_t *text,
    size_t text_len,
    bool allow_paused) {
    if (host == NULL || host->destroyed) return false;
    pthread_t self = pthread_self();
    if (host->stopped || host->trapped || !host->configured ||
        (host->paused && !allow_paused) || host->window == NULL ||
        host->handle == 0uLL || host->event_in_flight ||
        host->configure_in_flight || host->draining_retired ||
        pthread_equal(host->ui_thread, self) == 0) {
        return true;
    }
    uint64_t handle = host->handle;
    uint64_t wgen = host->window_gen;
    uint32_t slot = 0u;
    if (!blood_android_borrow_insert(handle, host, self, &slot)) {
        return true;
    }
    if (now_ns < host->last_now_ns) {
        now_ns = host->last_now_ns;
    }
    host->last_now_ns = now_ns;
    uint64_t tap_dismiss_seq = host->tap_keyboard_dismiss_seq;
    host->event_in_flight = true;
    uint32_t req = blood_android_event(handle, kind, mods, a, b, now_ns, false, text, text_len);
    blood_android_borrow_remove(slot, handle, host);
    host->event_in_flight = false;

    if (host->destroyed) {
        return false;
    }

    if (blood_last_trap_code() != 0) {
        const char *msg = blood_last_trap_msg();
        __android_log_print(
            ANDROID_LOG_ERROR,
            BLOOD_ANDROID_LOG_TAG,
            "Blood frame failed: %s",
            msg != NULL ? msg : "");
        host->trapped = true;
        host->wants_frame = false;
        host->retry = false;
        host->configure_pending = false;
        host->configure_force_resize = false;
        host->blur_pending = false;
        host->wants_keyboard = false;
        host->keyboard_open = false;
        host->keyboard_dismissed = false;
        host->keyboard_shown_in_tap = false;
        host->keyboard_retry_show = false;
        return true;
    }

    if (host->stopped || !host->configured ||
        host->window == NULL || host->window_gen != wgen) {
        host->wants_frame = false;
        host->retry = false;
        return true;
    }

    bool new_wants_keyboard = (req & BLOOD_ANDROID_REQ_WANTS_KEYBOARD) != 0u;
    host->wants_keyboard = new_wants_keyboard;
    if (!new_wants_keyboard) {
        host->keyboard_dismissed = false;
        if (!host->keyboard_open) {
            host->keyboard_retry_show = false;
        }
    } else if (kind == BLOOD_ANDROID_EV_UP && host->window_focused &&
               !host->paused && !host->stopped && !host->keyboard_shown_in_tap &&
               host->keyboard_dismiss_seq == tap_dismiss_seq) {
        // Explicit non-drag tap while an editor still wants the keyboard retries
        // showSoftInput so Back (or API 33+ predictive back / IME collapse buttons
        // that never deliver AKEYCODE_BACK) cannot permanently latch it shut.
        // Keep keyboard_open intact until sync runs so a deferred/re-entrant
        // blur, resize, or Back dismiss still observes it.
        host->keyboard_dismissed = false;
        host->keyboard_retry_show = true;
    }
    if (kind == BLOOD_ANDROID_EV_UP) {
        host->keyboard_shown_in_tap = false;
    }

    if (host->paused) {
        host->wants_frame = false;
        host->retry = false;
        (void)blood_android_sync_keyboard(host);
        return !host->destroyed;
    }

    host->wants_frame = host->retry || ((req & BLOOD_ANDROID_REQ_WANTS_FRAME) != 0u);
    if (host->wants_frame && !host->frame_posted) {
        blood_android_schedule_frame(host);
        if (host->destroyed || host->stopped ||
            !host->configured || host->window_gen != wgen) {
            return !host->destroyed;
        }
        if (host->paused) {
            host->wants_frame = false;
            host->retry = false;
        }
    }

    (void)blood_android_sync_keyboard(host);
    // BLOOD_ANDROID_REQ_SNAPSHOT is fulfilled synchronously in onSaveInstanceState.
    return !host->destroyed;
}

static void blood_android_on_frame_ns(int64_t frame_time_ns, void *data) {
    BloodAndroidHost *host = blood_android_host_from_token((uint64_t)(uintptr_t)data);
    if (host == NULL) return;
    blood_android_pin(host);
    host->frame_posted = false;
    if (!host->configure_in_flight && !host->draining_retired && !host->trapped &&
        !host->event_in_flight && host->retired_head == NULL) {
        if (host->configure_pending && !host->stopped && !host->destroyed &&
            host->window != NULL && host->retired_head == NULL) {
            bool force = host->configure_force_resize;
            host->configure_pending = false;
            host->configure_force_resize = false;
            blood_android_configure_window_pinned(host, force);
        }
        if (!host->paused && !host->stopped && !host->destroyed && !host->trapped &&
            host->configured && host->window != NULL && host->handle != 0uLL &&
            host->wants_frame && !host->event_in_flight &&
            !host->configure_in_flight && !host->draining_retired) {
            bool retry = host->retry;
            host->retry = false;
            uint32_t kind = retry ? BLOOD_ANDROID_EV_RESIZE : BLOOD_ANDROID_EV_TICK;
            int32_t w = blood_android_fixed16_px((float)host->width_px, host->scale);
            int32_t h = blood_android_fixed16_px((float)host->height_px, host->scale);
            (void)blood_android_dispatch_pinned(
                host, kind, 0u, w, h, blood_android_event_ns(frame_time_ns), NULL, 0, false);
        }
    }
    (void)blood_android_unpin(host);
}

static void blood_android_configure_window_pinned(BloodAndroidHost *host, bool force_resize) {
    if (host == NULL) return;
    if (host->destroyed || host->window == NULL) {
        host->configured = false;
        host->wants_frame = false;
        host->retry = false;
        return;
    }
    if (host->trapped) {
        return;
    }
    if (host->stopped) {
        host->configure_pending = true;
        if (force_resize) host->configure_force_resize = true;
        return;
    }
    if (host->event_in_flight || host->configure_in_flight || host->draining_retired ||
        host->retired_head != NULL) {
        host->configure_pending = true;
        if (force_resize) host->configure_force_resize = true;
        return;
    }
    host->configure_in_flight = true;

    ANativeWindow *win = host->window;
    uint64_t wgen = host->window_gen;
    ANativeWindow_acquire(win);
    int32_t w_i = ANativeWindow_getWidth(win);
    int32_t h_i = ANativeWindow_getHeight(win);
    if (host->destroyed || host->window_gen != wgen || host->window != win) {
        goto done;
    }
    if (host->trapped) {
        host->configured = false;
        host->wants_frame = false;
        host->retry = false;
        host->configure_pending = false;
        host->configure_force_resize = false;
        goto done;
    }
    if (host->stopped) {
        host->configure_pending = true;
        if (force_resize) host->configure_force_resize = true;
        goto done;
    }
    if (w_i <= 0 || h_i <= 0) {
        host->configured = false;
        host->wants_frame = false;
        host->retry = false;
        goto done;
    }

    uint32_t w_px = (uint32_t)w_i;
    uint32_t h_px = (uint32_t)h_i;
    float scale = blood_android_read_scale(host->config);

    if (host->handle == 0uLL) {
        uint8_t *ss = host->saved_state;
        size_t ss_len = host->saved_state_len;
        host->saved_state = NULL;
        host->saved_state_len = 0;
        uint64_t h = blood_android_open(ss, ss_len);
        if (host->destroyed) {
            free(ss);
            if (h != 0uLL) {
                (void)blood_android_close(h);
            }
            goto done;
        }
        if (h == 0uLL || blood_last_trap_code() != 0) {
            const char *msg = blood_last_trap_msg();
            __android_log_print(
                ANDROID_LOG_ERROR,
                BLOOD_ANDROID_LOG_TAG,
                "Cannot open Blood surface: %s",
                msg != NULL ? msg : "");
            if (h != 0uLL) {
                (void)blood_android_close(h);
            }
            if (host->saved_state == NULL && ss != NULL) {
                host->saved_state = ss;
                host->saved_state_len = ss_len;
            } else {
                free(ss);
            }
            host->trapped = true;
            host->configured = false;
            host->wants_frame = false;
            host->retry = false;
            host->configure_pending = false;
            host->configure_force_resize = false;
            goto done;
        }
        free(ss);
        if (host->handle == 0uLL) {
            host->handle = h;
        } else {
            (void)blood_android_close(h);
        }
        if (host->trapped) {
            host->configured = false;
            host->wants_frame = false;
            host->retry = false;
            host->configure_pending = false;
            host->configure_force_resize = false;
            goto done;
        }
        if (host->window_gen != wgen || host->window != win) {
            if (host->window != NULL) {
                host->configure_pending = true;
                host->configure_force_resize = true;
            }
            goto done;
        }
        if (host->stopped) {
            host->configure_pending = true;
            if (force_resize) host->configure_force_resize = true;
            goto done;
        }
    }

    BloodAndroidRendererOps ops;
    bool has_ops = blood_android_copy_renderer_ops(&ops) && ops.create != NULL;

    if (has_ops && host->renderer == NULL) {
        BloodAndroidRetiredNode *node = (BloodAndroidRetiredNode *)calloc(1, sizeof(*node));
        if (node == NULL) {
            __android_log_print(
                ANDROID_LOG_ERROR,
                BLOOD_ANDROID_LOG_TAG,
                "Out of memory allocating Android renderer retirement node");
            host->configured = false;
            host->wants_frame = false;
            host->retry = false;
            goto done;
        }
        BloodAndroidRenderer *r = ops.create(win, w_px, h_px, scale);
        if (host->destroyed || host->trapped || host->window_gen != wgen || host->window != win ||
            host->renderer != NULL) {
            if (r != NULL) {
                ANativeWindow_acquire(win);
                node->renderer = r;
                node->window = win;
                node->ops = ops;
                blood_android_push_retired_node(host, node);
            } else {
                free(node);
            }
            if (host->trapped) {
                host->configured = false;
                host->wants_frame = false;
                host->retry = false;
                host->configure_pending = false;
                host->configure_force_resize = false;
            } else if (!host->destroyed && host->window != NULL && host->renderer == NULL) {
                host->configure_pending = true;
                host->configure_force_resize = true;
            }
            goto done;
        }
        if (r == NULL) {
            free(node);
            __android_log_print(
                ANDROID_LOG_ERROR,
                BLOOD_ANDROID_LOG_TAG,
                "Cannot initialize Android renderer (%ux%u, scale=%.2f)",
                w_px,
                h_px,
                (double)scale);
            host->configured = false;
            host->wants_frame = false;
            host->retry = false;
            goto done;
        }
        ANativeWindow_acquire(win);
        node->renderer = r;
        node->window = win;
        node->ops = ops;
        host->renderer = r;
        host->renderer_ops = ops;
        host->renderer_retire_node = node;
        host->has_renderer = true;
    } else if (host->renderer != NULL) {
        if (!host->configured || host->width_px != w_px || host->height_px != h_px ||
            host->scale != scale || force_resize) {
            BloodAndroidRenderer *r = host->renderer;
            BloodAndroidRendererOps r_ops = host->renderer_ops;
            if (r_ops.resize != NULL) {
                r_ops.resize(r, w_px, h_px, scale);
            }
            if (host->destroyed) {
                goto done;
            }
            if (host->trapped) {
                host->configured = false;
                host->wants_frame = false;
                host->retry = false;
                host->configure_pending = false;
                host->configure_force_resize = false;
                goto done;
            }
            if (host->window_gen != wgen || host->window != win ||
                host->renderer != r) {
                if (host->window != NULL) {
                    host->configure_pending = true;
                    host->configure_force_resize = true;
                }
                goto done;
            }
        }
    }

    if (host->destroyed || host->trapped || host->window_gen != wgen || host->window != win ||
        (has_ops && host->renderer == NULL)) {
        host->configured = false;
        host->wants_frame = false;
        host->retry = false;
        if (host->trapped) {
            host->configure_pending = false;
            host->configure_force_resize = false;
        }
        goto done;
    }
    if (host->stopped) {
        host->configured = false;
        host->wants_frame = false;
        host->retry = false;
        host->configure_pending = true;
        host->configure_force_resize = true;
        goto done;
    }

    bool changed = !host->configured ||
                   host->width_px != w_px ||
                   host->height_px != h_px ||
                   host->scale != scale;
    if (!changed && !force_resize) {
        goto done;
    }

    host->width_px = w_px;
    host->height_px = h_px;
    host->scale = scale;
    host->configured = true;
    blood_android_reset_pointer(host);
    host->configure_in_flight = false;
    if (!host->destroyed && !host->trapped && !host->stopped &&
        host->window_gen == wgen && host->window == win) {
        (void)blood_android_dispatch_pinned(
            host,
            BLOOD_ANDROID_EV_RESIZE,
            0u,
            blood_android_fixed16_px((float)w_px, scale),
            blood_android_fixed16_px((float)h_px, scale),
            blood_android_mono_ns(),
            NULL,
            0,
            true);
    }
    ANativeWindow_release(win);
    return;

done:
    host->configure_in_flight = false;
    ANativeWindow_release(win);
}

// --- WindowHost ABI bridge (matching pkg/ui/ios/BloodViewController.m) ---

BLOOD_ANDROID_EXPORT float blood_ui_measure_text(
    uint64_t host,
    const uint8_t *text_ptr,
    uint64_t text_len,
    float size_pt,
    uint64_t weight,
    const uint8_t *family_ptr,
    uint64_t family_len) {
    BloodAndroidHost *s = blood_android_borrow_lookup_pinned(host);
    if (s == NULL) return 0.0f;
    float width = 0.0f;
    if (s->has_renderer && s->renderer != NULL && s->renderer_ops.measure_text != NULL &&
        weight <= UINT32_MAX &&
        (text_len == 0uLL || text_ptr != NULL) &&
        (family_len == 0uLL || family_ptr != NULL)) {
        BloodAndroidRenderer *r = s->renderer;
        BloodAndroidRendererOps r_ops = s->renderer_ops;
        width = r_ops.measure_text(
            r, text_ptr, text_len, size_pt, (uint32_t)weight, family_ptr, family_len);
    }
    (void)blood_android_unpin(s);
    return width;
}

BLOOD_ANDROID_EXPORT uint64_t blood_ui_font_metrics(
    uint64_t host,
    float size_pt,
    uint64_t face,
    float *out_ptr,
    uint64_t out_len) {
    BloodAndroidHost *s = blood_android_borrow_lookup_pinned(host);
    if (s == NULL) return 0uLL;
    uint64_t written = 0uLL;
    if (s->has_renderer && s->renderer != NULL && s->renderer_ops.font_metrics != NULL &&
        out_ptr != NULL && out_len >= 4uLL && face <= UINT32_MAX) {
        BloodAndroidRenderer *r = s->renderer;
        BloodAndroidRendererOps r_ops = s->renderer_ops;
        float m[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        if (r_ops.font_metrics(r, size_pt, (uint32_t)face, m)) {
            memcpy(out_ptr, m, sizeof(m));
            written = 4uLL;
        }
    }
    (void)blood_android_unpin(s);
    return written;
}

BLOOD_ANDROID_EXPORT uint64_t blood_ui_toggle_fullscreen(uint64_t host) {
    (void)host;
    return 0uLL;
}

BLOOD_ANDROID_EXPORT uint64_t blood_ui_present_frame(
    uint64_t host,
    const QuadInst *quads_ptr,
    uint64_t quads_len,
    const TriInst *tris_ptr,
    uint64_t tris_len,
    const IconRun *icons_ptr,
    uint64_t icons_len,
    const TextRun *runs_ptr,
    uint64_t runs_len,
    const uint8_t *text_bytes_ptr,
    uint64_t text_bytes_len,
    const StrokeInst *strokes_ptr,
    uint64_t strokes_len,
    const ImageInst *images_ptr,
    uint64_t images_len,
    const ClipRect *clips_ptr,
    uint64_t clips_len,
    uint64_t flags,
    uint64_t sidebar_w_milli) {
    BloodAndroidHost *s = blood_android_borrow_lookup_pinned(host);
    if (s == NULL) return 0uLL;
    uint64_t us = 0uLL;
    const uint64_t known_flags =
        1uLL | 6uLL | (uint64_t)UI_PRESENT_OFFSCREEN | (uint64_t)UI_PRESENT_SYNC_TX;
    if ((flags & ~known_flags) != 0uLL || sidebar_w_milli != 0uLL) goto done;
    if ((quads_len | tris_len | icons_len | runs_len | strokes_len | images_len | clips_len) >
        UINT32_MAX) {
        goto done;
    }
    if ((quads_len > 0uLL && quads_ptr == NULL) ||
        (tris_len > 0uLL && tris_ptr == NULL) ||
        (icons_len > 0uLL && icons_ptr == NULL) ||
        (runs_len > 0uLL && runs_ptr == NULL) ||
        (text_bytes_len > 0uLL && text_bytes_ptr == NULL) ||
        (strokes_len > 0uLL && strokes_ptr == NULL) ||
        (images_len > 0uLL && images_ptr == NULL) ||
        (clips_len > 0uLL && clips_ptr == NULL)) {
        goto done;
    }
    if (!s->has_renderer || s->renderer == NULL || s->renderer_ops.present == NULL ||
        s->stopped || s->trapped || !s->configured) {
        goto done;
    }

    uint64_t wgen = s->window_gen;
    BloodAndroidRenderer *r = s->renderer;
    BloodAndroidRendererOps r_ops = s->renderer_ops;
    bool offscreen = (flags & (uint64_t)UI_PRESENT_OFFSCREEN) != 0uLL;
    uint64_t dropped_before = 0uLL;
    if (r_ops.dropped_frames != NULL) {
        dropped_before = r_ops.dropped_frames(r);
        if (s->destroyed || s->stopped || s->trapped || !s->configured ||
            s->window_gen != wgen || s->renderer != r) {
            goto done;
        }
    }
    us = r_ops.present(
        r,
        quads_ptr,
        (uint32_t)quads_len,
        tris_ptr,
        (uint32_t)tris_len,
        icons_ptr,
        (uint32_t)icons_len,
        runs_ptr,
        (uint32_t)runs_len,
        text_bytes_ptr,
        text_bytes_len,
        strokes_ptr,
        (uint32_t)strokes_len,
        images_ptr,
        (uint32_t)images_len,
        clips_ptr,
        (uint32_t)clips_len,
        offscreen);
    if (!s->destroyed && !s->stopped && !s->trapped && s->configured &&
        s->window_gen == wgen && s->renderer == r &&
        r_ops.dropped_frames != NULL) {
        uint64_t dropped_after = r_ops.dropped_frames(r);
        if (!s->destroyed && !s->stopped && !s->trapped && s->configured &&
            s->window_gen == wgen && s->renderer == r) {
            s->retry = dropped_after != dropped_before;
        }
    }

done:
    (void)blood_android_unpin(s);
    return us;
}

BLOOD_ANDROID_EXPORT uint64_t blood_ui_a11y_update(
    uint64_t host,
    const A11yNode *nodes_ptr,
    uint64_t nodes_len,
    const uint64_t *removed_ptr,
    uint64_t removed_len,
    const uint8_t *text_bytes_ptr,
    uint64_t text_bytes_len,
    uint64_t focus_id,
    uint64_t focus_changed) {
    (void)host;
    (void)nodes_ptr;
    (void)nodes_len;
    (void)removed_ptr;
    (void)removed_len;
    (void)text_bytes_ptr;
    (void)text_bytes_len;
    (void)focus_id;
    (void)focus_changed;
    return 0uLL;
}

// --- Input translation ---

static bool blood_android_find_pointer(
    const AInputEvent *ev, size_t count, int32_t pointer_id, size_t *idx_out) {
    for (size_t i = 0; i < count; i++) {
        if (AMotionEvent_getPointerId(ev, i) == pointer_id) {
            *idx_out = i;
            return true;
        }
    }
    return false;
}

static BloodAndroidHost *blood_android_input_valid(
    uint64_t token, AInputQueue *queue, uint64_t qgen) {
    BloodAndroidHost *host = blood_android_host_from_token(token);
    if (host == NULL || host->destroyed ||
        host->input_queue != queue || host->input_queue_gen != qgen) {
        return NULL;
    }
    return host;
}

static bool blood_android_track_touch(
    BloodAndroidHost *host,
    uint64_t token,
    AInputQueue *queue,
    uint64_t qgen,
    float x_dp,
    float y_dp,
    uint64_t now_ns,
    bool emit_move) {
    if (!isfinite(x_dp) || !isfinite(y_dp)) return true;
    int32_t ptr_id = host->active_pointer_id;
    uint64_t wgen = host->window_gen;
    if (!host->dragging &&
        hypotf(x_dp - host->origin_x_dp, y_dp - host->origin_y_dp) > BLOOD_ANDROID_DRAG_SLOP_DP) {
        host->dragging = true;
        if (!blood_android_dispatch_pinned(
                host,
                BLOOD_ANDROID_EV_BLUR,
                0u,
                blood_android_fixed16_dp(host->origin_x_dp),
                blood_android_fixed16_dp(host->origin_y_dp),
                now_ns,
                NULL,
                0,
                false)) {
            return false;
        }
        if (blood_android_input_valid(token, queue, qgen) == NULL ||
            host->active_pointer_id != ptr_id || host->window_gen != wgen) {
            return false;
        }
    }
    if (host->dragging) {
        // EV_SCROLL uses content-motion sign (+b moves content down, matching BloodViewController.m).
        int32_t dy = blood_android_fixed16_dp(y_dp - host->previous_y_dp);
        host->previous_y_dp = y_dp;
        if (dy != 0) {
            if (!blood_android_dispatch_pinned(
                    host, BLOOD_ANDROID_EV_SCROLL, 0u, 0, dy, now_ns, NULL, 0, false)) {
                return false;
            }
        }
    } else if (emit_move) {
        if (blood_android_input_valid(token, queue, qgen) == NULL ||
            host->active_pointer_id != ptr_id || host->window_gen != wgen) {
            return false;
        }
        if (!blood_android_dispatch_pinned(
                host,
                BLOOD_ANDROID_EV_MOVE,
                0u,
                blood_android_fixed16_dp(x_dp),
                blood_android_fixed16_dp(y_dp),
                now_ns,
                NULL,
                0,
                false)) {
            return false;
        }
    }
    return true;
}

static int blood_android_handle_scroll(
    BloodAndroidHost *host,
    uint64_t token,
    AInputQueue *queue,
    uint64_t qgen,
    const AInputEvent *ev,
    float scale,
    uint64_t now_ns) {
    float x_dp = AMotionEvent_getX(ev, 0) / scale;
    float y_dp = AMotionEvent_getY(ev, 0) / scale;
    float h = AMotionEvent_getAxisValue(ev, AMOTION_EVENT_AXIS_HSCROLL, 0);
    float v = AMotionEvent_getAxisValue(ev, AMOTION_EVENT_AXIS_VSCROLL, 0);
    uint64_t wgen = host->window_gen;
    if (!blood_android_dispatch_pinned(
            host,
            BLOOD_ANDROID_EV_MOVE,
            0u,
            blood_android_fixed16_dp(x_dp),
            blood_android_fixed16_dp(y_dp),
            now_ns,
            NULL,
            0,
            false)) {
        return 1;
    }
    if (blood_android_input_valid(token, queue, qgen) == NULL ||
        !host->configured || host->window_gen != wgen) {
        return 1;
    }
    // Android reports VSCROLL +1 up / -1 down and HSCROLL +1 right / -1 left.
    // EV_SCROLL uses content-motion sign (+a content right, +b content down).
    int32_t a = blood_android_fixed16_dp((isfinite(h) ? -h : 0.0f) * BLOOD_ANDROID_WHEEL_NOTCH_DP);
    int32_t b = blood_android_fixed16_dp((isfinite(v) ? v : 0.0f) * BLOOD_ANDROID_WHEEL_NOTCH_DP);
    if (a != 0 || b != 0) {
        (void)blood_android_dispatch_pinned(
            host, BLOOD_ANDROID_EV_SCROLL, 0u, a, b, now_ns, NULL, 0, false);
    }
    return 1;
}

static int blood_android_handle_motion(
    BloodAndroidHost *host,
    uint64_t token,
    AInputQueue *queue,
    uint64_t qgen,
    const AInputEvent *ev) {
    int32_t raw_action = AMotionEvent_getAction(ev);
    int32_t action = raw_action & AMOTION_EVENT_ACTION_MASK;
    size_t count = AMotionEvent_getPointerCount(ev);
    uint64_t now_ns = blood_android_event_ns(AMotionEvent_getEventTime(ev));
    float scale = host->scale > 0.0f ? host->scale : 1.0f;

    switch (action) {
        case AMOTION_EVENT_ACTION_DOWN: {
            if (count == 0) return 0;
            float x_dp = AMotionEvent_getX(ev, 0) / scale;
            float y_dp = AMotionEvent_getY(ev, 0) / scale;
            host->active_pointer_id = AMotionEvent_getPointerId(ev, 0);
            host->origin_x_dp = x_dp;
            host->origin_y_dp = y_dp;
            host->previous_y_dp = y_dp;
            host->dragging = false;
            host->keyboard_shown_in_tap = false;
            host->tap_keyboard_dismiss_seq = host->keyboard_dismiss_seq;
            if (!blood_android_dispatch_pinned(
                    host,
                    BLOOD_ANDROID_EV_DOWN,
                    0u,
                    blood_android_fixed16_dp(x_dp),
                    blood_android_fixed16_dp(y_dp),
                    now_ns,
                    NULL,
                    0,
                    false)) {
                return 1;
            }
            return 1;
        }
        case AMOTION_EVENT_ACTION_MOVE: {
            int32_t ptr_id = host->active_pointer_id;
            if (ptr_id < 0) return 0;
            size_t idx = 0;
            if (!blood_android_find_pointer(ev, count, ptr_id, &idx)) return 0;
            float x_dp = AMotionEvent_getX(ev, idx) / scale;
            float y_dp = AMotionEvent_getY(ev, idx) / scale;
            (void)blood_android_track_touch(host, token, queue, qgen, x_dp, y_dp, now_ns, true);
            return 1;
        }
        case AMOTION_EVENT_ACTION_UP:
        case AMOTION_EVENT_ACTION_POINTER_UP: {
            size_t idx = (size_t)((raw_action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
                                  AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
            if (idx >= count) {
                if (action == AMOTION_EVENT_ACTION_UP) blood_android_reset_pointer(host);
                return 0;
            }
            int32_t ptr_id = host->active_pointer_id;
            if (ptr_id < 0 || AMotionEvent_getPointerId(ev, idx) != ptr_id) {
                if (action == AMOTION_EVENT_ACTION_UP) blood_android_reset_pointer(host);
                return 0;
            }
            if ((AMotionEvent_getFlags(ev) & AMOTION_EVENT_FLAG_CANCELED) != 0) {
                int32_t ox = blood_android_fixed16_dp(host->origin_x_dp);
                int32_t oy = blood_android_fixed16_dp(host->origin_y_dp);
                blood_android_reset_pointer(host);
                if (!blood_android_dispatch_pinned(
                        host, BLOOD_ANDROID_EV_BLUR, 0u, ox, oy, now_ns, NULL, 0, false)) {
                    return 1;
                }
                return 1;
            }
            uint64_t wgen = host->window_gen;
            float x_dp = AMotionEvent_getX(ev, idx) / scale;
            float y_dp = AMotionEvent_getY(ev, idx) / scale;
            if (!blood_android_track_touch(host, token, queue, qgen, x_dp, y_dp, now_ns, false)) {
                return 1;
            }
            if (blood_android_input_valid(token, queue, qgen) == NULL ||
                host->active_pointer_id != ptr_id || host->window_gen != wgen) {
                return 1;
            }
            bool was_dragging = host->dragging;
            blood_android_reset_pointer(host);
            if (!was_dragging) {
                if (!blood_android_dispatch_pinned(
                        host,
                        BLOOD_ANDROID_EV_UP,
                        0u,
                        blood_android_fixed16_dp(x_dp),
                        blood_android_fixed16_dp(y_dp),
                        now_ns,
                        NULL,
                        0,
                        false)) {
                    return 1;
                }
            }
            return 1;
        }
        case AMOTION_EVENT_ACTION_CANCEL: {
            int32_t ox = blood_android_fixed16_dp(host->origin_x_dp);
            int32_t oy = blood_android_fixed16_dp(host->origin_y_dp);
            blood_android_reset_pointer(host);
            if (!blood_android_dispatch_pinned(
                    host, BLOOD_ANDROID_EV_BLUR, 0u, ox, oy, now_ns, NULL, 0, false)) {
                return 1;
            }
            return 1;
        }
        case AMOTION_EVENT_ACTION_SCROLL: {
            if (count == 0) return 0;
            return blood_android_handle_scroll(host, token, queue, qgen, ev, scale, now_ns);
        }
        case AMOTION_EVENT_ACTION_HOVER_MOVE: {
            if (host->active_pointer_id >= 0 || count == 0) return 0;
            float x_dp = AMotionEvent_getX(ev, 0) / scale;
            float y_dp = AMotionEvent_getY(ev, 0) / scale;
            if (!blood_android_dispatch_pinned(
                    host,
                    BLOOD_ANDROID_EV_MOVE,
                    0u,
                    blood_android_fixed16_dp(x_dp),
                    blood_android_fixed16_dp(y_dp),
                    now_ns,
                    NULL,
                    0,
                    false)) {
                return 1;
            }
            return 1;
        }
        case AMOTION_EVENT_ACTION_HOVER_EXIT: {
            if (host->active_pointer_id >= 0) return 0;
            if (!blood_android_dispatch_pinned(
                    host, BLOOD_ANDROID_EV_MOVE, 0u, -16, -16, now_ns, NULL, 0, false)) {
                return 1;
            }
            return 1;
        }
        default:
            return 0;
    }
}

static uint32_t blood_android_map_mods(int32_t meta) {
    uint32_t mods = 0u;
    // Match pkg/ui/window/core.blood (Ctrl -> UI_MOD_CMD, Meta -> UI_MOD_CTRL on non-Apple hosts).
    if ((meta & AMETA_CTRL_ON) != 0)  mods |= UI_MOD_CMD;
    if ((meta & AMETA_SHIFT_ON) != 0) mods |= UI_MOD_SHIFT;
    if ((meta & AMETA_ALT_ON) != 0)   mods |= UI_MOD_OPT;
    if ((meta & AMETA_META_ON) != 0)  mods |= UI_MOD_CTRL;
    return mods;
}

static int blood_android_handle_key(BloodAndroidHost *host, const AInputEvent *ev) {
    int32_t action = AKeyEvent_getAction(ev);
    uint32_t kind = 0u;
    if (action == AKEY_EVENT_ACTION_DOWN) {
        kind = BLOOD_ANDROID_EV_KEY;
    } else if (action == AKEY_EVENT_ACTION_UP) {
        kind = BLOOD_ANDROID_EV_KEY_UP;
    } else {
        return 0;
    }

    int32_t wire_key = 0;
    switch (AKeyEvent_getKeyCode(ev)) {
        case AKEYCODE_ENTER:
        case AKEYCODE_NUMPAD_ENTER: wire_key = UI_KEY_ENTER; break;
        case AKEYCODE_TAB:          wire_key = UI_KEY_TAB; break;
        case AKEYCODE_ESCAPE:       wire_key = UI_KEY_ESCAPE; break;
        case AKEYCODE_DEL:          wire_key = UI_KEY_BACKSPACE; break;
        case AKEYCODE_DPAD_UP:      wire_key = UI_KEY_UP; break;
        case AKEYCODE_DPAD_DOWN:    wire_key = UI_KEY_DOWN; break;
        case AKEYCODE_DPAD_LEFT:    wire_key = UI_KEY_LEFT; break;
        case AKEYCODE_DPAD_RIGHT:   wire_key = UI_KEY_RIGHT; break;
        case AKEYCODE_BACK:
            // System Back may dismiss the IME while focus remains (API 33+ predictive
            // back and the IME collapse button bypass AInputQueue without a JNI
            // WindowInsets.Type.ime() observer, and are recovered by tapping the editor).
            if (action == AKEY_EVENT_ACTION_UP &&
                (AKeyEvent_getFlags(ev) & AKEY_EVENT_FLAG_CANCELED) == 0) {
                blood_android_note_back_dismiss(host);
            }
            return 0;
        default:
            // Leave system keys (Home, Volume, etc.) unhandled for Android.
            return 0;
    }

    uint32_t mods = blood_android_map_mods(AKeyEvent_getMetaState(ev));
    int32_t scan_code = AKeyEvent_getScanCode(ev);
    uint64_t now_ns = blood_android_event_ns(AKeyEvent_getEventTime(ev));
    if (!blood_android_dispatch_pinned(host, kind, mods, wire_key, scan_code, now_ns, NULL, 0, false)) {
        return 1;
    }
    return 1;
}

static int blood_android_handle_input_pinned(
    BloodAndroidHost *host,
    uint64_t token,
    AInputQueue *queue,
    uint64_t qgen,
    const AInputEvent *ev) {
    int32_t type = AInputEvent_getType(ev);
    if (type == AINPUT_EVENT_TYPE_MOTION) {
        return blood_android_handle_motion(host, token, queue, qgen, ev);
    }
    if (type == AINPUT_EVENT_TYPE_KEY) {
        return blood_android_handle_key(host, ev);
    }
    return 0;
}

static int blood_android_on_input(int fd, int events, void *data) {
    (void)fd;
    (void)events;
    uint64_t token = (uint64_t)(uintptr_t)data;
    BloodAndroidHost *host = blood_android_host_from_token(token);
    if (host == NULL || host->destroyed || host->input_queue == NULL) return 0;

    AInputQueue *queue = host->input_queue;
    uint64_t qgen = host->input_queue_gen;
    AInputEvent *ev = NULL;
    while (AInputQueue_getEvent(queue, &ev) >= 0) {
        host = blood_android_input_valid(token, queue, qgen);
        if (host == NULL) return 0;
        if (ev == NULL) continue;

        bool is_back_up = AInputEvent_getType(ev) == AINPUT_EVENT_TYPE_KEY &&
                          AKeyEvent_getKeyCode(ev) == AKEYCODE_BACK &&
                          AKeyEvent_getAction(ev) == AKEY_EVENT_ACTION_UP &&
                          (AKeyEvent_getFlags(ev) & AKEY_EVENT_FLAG_CANCELED) == 0;

        int32_t pre = AInputQueue_preDispatchEvent(queue, ev);
        host = blood_android_input_valid(token, queue, qgen);
        if (host == NULL) return 0;
        if (pre != 0) {
            if (is_back_up) {
                blood_android_note_back_dismiss(host);
            }
            ev = NULL;
            continue;
        }

        if (host->paused || host->stopped || host->trapped ||
            host->event_in_flight || host->configure_in_flight ||
            host->draining_retired || !host->configured ||
            host->pending_input_event != NULL) {
            if (is_back_up) {
                blood_android_note_back_dismiss(host);
            }
            AInputQueue_finishEvent(queue, ev, 0);
            ev = NULL;
            if (blood_android_input_valid(token, queue, qgen) == NULL) return 0;
            continue;
        }

        host->pending_input_event = ev;
        blood_android_pin(host);
        int handled = blood_android_handle_input_pinned(host, token, queue, qgen, ev);
        bool alive = blood_android_unpin(host);
        if (!alive) return 0;
        host = blood_android_input_valid(token, queue, qgen);
        if (host == NULL) return 0;

        if (host->pending_input_event == ev) {
            host->pending_input_event = NULL;
            AInputQueue_finishEvent(queue, ev, handled);
        }
        ev = NULL;
        if (blood_android_input_valid(token, queue, qgen) == NULL) return 0;
    }
    return 1;
}

// --- ANativeActivity lifecycle callbacks ---

static void blood_android_finish_pending_input(BloodAndroidHost *host, AInputQueue *queue) {
    if (host != NULL && queue != NULL && host->pending_input_event != NULL) {
        AInputEvent *pev = host->pending_input_event;
        host->pending_input_event = NULL;
        AInputQueue_finishEvent(queue, pev, 0);
    }
}

static BloodAndroidHost *blood_android_host(ANativeActivity *activity) {
    return activity != NULL ? (BloodAndroidHost *)activity->instance : NULL;
}

static void blood_android_on_start(ANativeActivity *activity) {
    BloodAndroidHost *host = blood_android_host(activity);
    if (host == NULL || host->destroyed) return;
    blood_android_pin(host);
    host->stopped = false;
    if (host->window != NULL) {
        bool force = host->configure_pending && host->configure_force_resize;
        host->configure_pending = false;
        host->configure_force_resize = false;
        blood_android_configure_window_pinned(host, force);
    }
    (void)blood_android_unpin(host);
}

static void blood_android_on_resume(ANativeActivity *activity) {
    BloodAndroidHost *host = blood_android_host(activity);
    if (host == NULL || host->destroyed) return;
    blood_android_pin(host);
    host->paused = false;
    if (!host->stopped && host->window != NULL) {
        blood_android_configure_window_pinned(host, true);
    }
    (void)blood_android_sync_keyboard(host);
    (void)blood_android_unpin(host);
}

static void *blood_android_on_save_instance_state(ANativeActivity *activity, size_t *out_size) {
    if (out_size != NULL) *out_size = 0;
    BloodAndroidHost *host = blood_android_host(activity);
    if (host == NULL || out_size == NULL ||
        pthread_equal(host->ui_thread, pthread_self()) == 0) {
        return NULL;
    }
    blood_android_pin(host);
    void *result = NULL;
    if (host->destroyed || host->event_in_flight) {
        goto done;
    }
    if (host->handle == 0uLL) {
        if (host->saved_state == NULL || host->saved_state_len == 0) {
            goto done;
        }
        if (host->saved_state_len > BLOOD_ANDROID_MAX_SNAPSHOT_BYTES) {
            __android_log_print(
                ANDROID_LOG_ERROR,
                BLOOD_ANDROID_LOG_TAG,
                "Saved state exceeds snapshot limit (%zu > %u bytes)",
                host->saved_state_len,
                BLOOD_ANDROID_MAX_SNAPSHOT_BYTES);
            goto done;
        }
        uint8_t *copy = (uint8_t *)malloc(host->saved_state_len);
        if (copy == NULL) {
            __android_log_print(
                ANDROID_LOG_ERROR,
                BLOOD_ANDROID_LOG_TAG,
                "Out of memory copying saved state (%zu bytes)",
                host->saved_state_len);
            goto done;
        }
        memcpy(copy, host->saved_state, host->saved_state_len);
        *out_size = host->saved_state_len;
        result = copy;
        goto done;
    }
    if (host->trapped) {
        goto done;
    }
    uint64_t h = host->handle;
    uint64_t n = blood_android_snapshot(h, NULL, 0);
    if (host->destroyed || host->trapped || host->handle != h) {
        goto done;
    }
    if (blood_last_trap_code() != 0) {
        const char *msg = blood_last_trap_msg();
        __android_log_print(
            ANDROID_LOG_ERROR,
            BLOOD_ANDROID_LOG_TAG,
            "Snapshot size query failed: %s",
            msg != NULL ? msg : "");
        goto done;
    }
    if (n == 0uLL) {
        goto done;
    }
    if (n > BLOOD_ANDROID_MAX_SNAPSHOT_BYTES) {
        __android_log_print(
            ANDROID_LOG_ERROR,
            BLOOD_ANDROID_LOG_TAG,
            "Snapshot exceeds Binder limit (%llu > %u bytes); store larger state externally",
            (unsigned long long)n,
            BLOOD_ANDROID_MAX_SNAPSHOT_BYTES);
        goto done;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)n);
    if (buf == NULL) {
        __android_log_print(
            ANDROID_LOG_ERROR,
            BLOOD_ANDROID_LOG_TAG,
            "Out of memory allocating snapshot (%llu bytes)",
            (unsigned long long)n);
        goto done;
    }
    uint64_t got = blood_android_snapshot(h, buf, (size_t)n);
    if (host->destroyed || host->trapped || host->handle != h) {
        free(buf);
        goto done;
    }
    if (blood_last_trap_code() != 0) {
        const char *msg = blood_last_trap_msg();
        __android_log_print(
            ANDROID_LOG_ERROR,
            BLOOD_ANDROID_LOG_TAG,
            "Snapshot serialization failed: %s",
            msg != NULL ? msg : "");
        free(buf);
        goto done;
    }
    if (got != n) {
        __android_log_print(
            ANDROID_LOG_ERROR,
            BLOOD_ANDROID_LOG_TAG,
            "Snapshot size mismatch (got %llu bytes, expected %llu)",
            (unsigned long long)got,
            (unsigned long long)n);
        free(buf);
        goto done;
    }
    *out_size = (size_t)got;
    result = buf;
done:
    (void)blood_android_unpin(host);
    return result;
}

static void blood_android_on_pause(ANativeActivity *activity) {
    BloodAndroidHost *host = blood_android_host(activity);
    if (host == NULL || host->destroyed) return;
    blood_android_pin(host);
    host->paused = true;
    host->wants_frame = false;
    host->retry = false;
    host->keyboard_open = false;
    host->keyboard_dismissed = false;
    host->keyboard_shown_in_tap = false;
    host->keyboard_retry_show = false;
    blood_android_reset_pointer(host);
    (void)blood_android_unpin(host);
}

static void blood_android_on_stop(ANativeActivity *activity) {
    BloodAndroidHost *host = blood_android_host(activity);
    if (host == NULL || host->destroyed) return;
    blood_android_pin(host);
    host->stopped = true;
    host->wants_frame = false;
    host->retry = false;
    host->blur_pending = false;
    host->window_focused = false;
    host->wants_keyboard = false;
    host->keyboard_open = false;
    host->keyboard_dismissed = false;
    host->keyboard_shown_in_tap = false;
    host->keyboard_retry_show = false;
    blood_android_reset_pointer(host);
    (void)blood_android_unpin(host);
}

static void blood_android_on_destroy(ANativeActivity *activity) {
    BloodAndroidHost *host = blood_android_host(activity);
    if (host == NULL) return;
    blood_android_pin(host);
    activity->instance = NULL;
    host->activity = NULL;
    blood_android_slot_release(host->frame_token);
    host->frame_token = 0uLL;
    blood_android_borrow_purge_host(host);
    host->destroyed = true;
    host->destroy_pending = true;
    host->stopped = true;
    host->paused = true;
    host->wants_frame = false;
    host->retry = false;
    host->configured = false;
    host->configure_pending = false;
    host->configure_force_resize = false;
    host->blur_pending = false;
    host->window_focused = false;
    host->wants_keyboard = false;
    host->keyboard_open = false;
    host->keyboard_dismissed = false;
    host->keyboard_shown_in_tap = false;
    host->keyboard_retry_show = false;
    ANativeWindow *old_win = host->window;
    host->window = NULL;
    blood_android_next_gen(&host->window_gen);
    blood_android_reset_pointer(host);
    blood_android_retire_renderer(host);
    if (old_win != NULL) {
        ANativeWindow_release(old_win);
    }
    AInputQueue *queue = host->input_queue;
    if (queue != NULL) {
        host->input_queue = NULL;
        blood_android_next_gen(&host->input_queue_gen);
        blood_android_finish_pending_input(host, queue);
        AInputQueue_detachLooper(queue);
    }
    (void)blood_android_unpin(host);
}

static void blood_android_on_window_focus_changed(ANativeActivity *activity, int has_focus) {
    BloodAndroidHost *host = blood_android_host(activity);
    if (host == NULL || host->destroyed) return;
    blood_android_pin(host);
    if (has_focus == 0) {
        host->window_focused = false;
        host->keyboard_dismissed = false;
        host->keyboard_retry_show = false;
        host->keyboard_shown_in_tap = false;
        blood_android_reset_pointer(host);
        if (host->event_in_flight || host->configure_in_flight || host->draining_retired) {
            host->blur_pending = true;
        } else {
            host->blur_pending = false;
            (void)blood_android_dispatch_pinned(
                host, BLOOD_ANDROID_EV_BLUR, 0u, 0, 0, blood_android_mono_ns(), NULL, 0, true);
        }
    } else {
        bool was_focused = host->window_focused;
        host->window_focused = true;
        host->blur_pending = false;
        if (!was_focused) {
            host->keyboard_dismissed = false;
            if (host->keyboard_open) {
                host->keyboard_retry_show = true;
            }
        }
        (void)blood_android_dispatch_pinned(
            host, BLOOD_ANDROID_EV_FOCUS, 0u, 0, 0, blood_android_mono_ns(), NULL, 0, false);
        (void)blood_android_sync_keyboard(host);
    }
    (void)blood_android_unpin(host);
}

static void blood_android_on_native_window_created(ANativeActivity *activity, ANativeWindow *window) {
    BloodAndroidHost *host = blood_android_host(activity);
    if (host == NULL || host->destroyed || window == NULL) return;
    blood_android_pin(host);
    ANativeWindow *old_win = host->window;
    host->window = NULL;
    blood_android_next_gen(&host->window_gen);
    blood_android_retire_renderer(host);
    ANativeWindow_acquire(window);
    host->window = window;
    host->configured = false;
    host->wants_frame = false;
    host->retry = false;
    host->blur_pending = false;
    if (!host->trapped) {
        // Defer through unpin so any retired renderer for the previous window finishes
        // destroying before the new renderer is created.
        host->configure_pending = true;
        host->configure_force_resize = true;
    }
    if (old_win != NULL) {
        blood_android_reset_surface_keyboard(host);
        ANativeWindow_release(old_win);
    }
    (void)blood_android_unpin(host);
}

static void blood_android_on_native_window_resized(ANativeActivity *activity, ANativeWindow *window) {
    BloodAndroidHost *host = blood_android_host(activity);
    if (host == NULL || host->destroyed || host->window != window) return;
    blood_android_pin(host);
    blood_android_configure_window_pinned(host, false);
    (void)blood_android_unpin(host);
}

static void blood_android_on_native_window_redraw_needed(ANativeActivity *activity, ANativeWindow *window) {
    BloodAndroidHost *host = blood_android_host(activity);
    if (host == NULL || host->destroyed || host->window != window) return;
    blood_android_pin(host);
    blood_android_configure_window_pinned(host, true);
    (void)blood_android_unpin(host);
}

static void blood_android_on_native_window_destroyed(ANativeActivity *activity, ANativeWindow *window) {
    BloodAndroidHost *host = blood_android_host(activity);
    if (host == NULL || host->window != window || window == NULL) return;
    blood_android_pin(host);
    ANativeWindow *old_win = host->window;
    blood_android_next_gen(&host->window_gen);
    host->window = NULL;
    host->configured = false;
    host->blur_pending = false;
    host->configure_pending = false;
    host->configure_force_resize = false;
    host->wants_frame = false;
    host->retry = false;
    blood_android_reset_surface_keyboard(host);
    blood_android_reset_pointer(host);
    blood_android_retire_renderer(host);
    if (old_win != NULL) {
        ANativeWindow_release(old_win);
    }
    (void)blood_android_unpin(host);
}

static void blood_android_on_input_queue_created(ANativeActivity *activity, AInputQueue *queue) {
    BloodAndroidHost *host = blood_android_host(activity);
    if (host == NULL || host->destroyed || queue == NULL) return;
    if (host->input_queue == queue) return;
    blood_android_pin(host);
    if (host->input_queue != NULL && host->input_queue != queue) {
        AInputQueue *old_queue = host->input_queue;
        host->input_queue = NULL;
        blood_android_next_gen(&host->input_queue_gen);
        blood_android_finish_pending_input(host, old_queue);
        AInputQueue_detachLooper(old_queue);
        if (host->destroyed || host->input_queue != NULL) {
            (void)blood_android_unpin(host);
            return;
        }
    }
    blood_android_next_gen(&host->input_queue_gen);
    host->input_queue = queue;
    if (host->looper == NULL) {
        host->looper = ALooper_forThread();
    }
    if (host->looper != NULL) {
        ALooper *looper = host->looper;
        uint64_t token = host->frame_token;
        AInputQueue_attachLooper(
            queue,
            looper,
            ALOOPER_POLL_CALLBACK,
            blood_android_on_input,
            (void *)(uintptr_t)token);
    }
    (void)blood_android_unpin(host);
}

static void blood_android_on_input_queue_destroyed(ANativeActivity *activity, AInputQueue *queue) {
    BloodAndroidHost *host = blood_android_host(activity);
    if (host != NULL) {
        blood_android_pin(host);
        if (queue != NULL && host->input_queue == queue) {
            host->input_queue = NULL;
            blood_android_next_gen(&host->input_queue_gen);
            blood_android_finish_pending_input(host, queue);
        }
    }
    if (queue != NULL) {
        AInputQueue_detachLooper(queue);
    }
    if (host != NULL) {
        (void)blood_android_unpin(host);
    }
}

static void blood_android_on_content_rect_changed(ANativeActivity *activity, const ARect *rect) {
    (void)activity;
    (void)rect;
}

static void blood_android_on_configuration_changed(ANativeActivity *activity) {
    BloodAndroidHost *host = blood_android_host(activity);
    if (host == NULL || host->destroyed) return;
    blood_android_pin(host);
    if (host->config != NULL && activity->assetManager != NULL) {
        AConfiguration_fromAssetManager(host->config, activity->assetManager);
    }
    if (!host->destroyed) {
        blood_android_configure_window_pinned(host, false);
    }
    (void)blood_android_unpin(host);
}

static void blood_android_on_low_memory(ANativeActivity *activity) {
    (void)activity;
}

BLOOD_ANDROID_EXPORT void ANativeActivity_onCreate(
    ANativeActivity *activity, void *saved_state, size_t saved_state_size) {
    if (activity == NULL || activity->callbacks == NULL) return;

    BloodAndroidHost *host = (BloodAndroidHost *)calloc(1, sizeof(*host));
    if (host == NULL) {
        __android_log_print(ANDROID_LOG_ERROR, BLOOD_ANDROID_LOG_TAG, "Out of memory allocating host");
        return;
    }

    host->frame_token = blood_android_slot_alloc(host);
    if (host->frame_token == 0uLL) {
        __android_log_print(ANDROID_LOG_ERROR, BLOOD_ANDROID_LOG_TAG, "Active host table full");
        free(host);
        return;
    }

    if (saved_state != NULL && saved_state_size > 0) {
        if (saved_state_size <= BLOOD_ANDROID_MAX_SNAPSHOT_BYTES) {
            host->saved_state = (uint8_t *)malloc(saved_state_size);
            if (host->saved_state != NULL) {
                memcpy(host->saved_state, saved_state, saved_state_size);
                host->saved_state_len = saved_state_size;
            } else {
                __android_log_print(
                    ANDROID_LOG_ERROR,
                    BLOOD_ANDROID_LOG_TAG,
                    "Out of memory copying initial saved state (%zu bytes)",
                    saved_state_size);
            }
        } else {
            __android_log_print(
                ANDROID_LOG_ERROR,
                BLOOD_ANDROID_LOG_TAG,
                "Ignoring oversized saved state (%zu > %u bytes)",
                saved_state_size,
                BLOOD_ANDROID_MAX_SNAPSHOT_BYTES);
        }
    }

    host->config = AConfiguration_new();
    if (host->config != NULL && activity->assetManager != NULL) {
        AConfiguration_fromAssetManager(host->config, activity->assetManager);
    }

    host->activity = activity;
    host->ui_thread = pthread_self();
    host->looper = ALooper_forThread();
    host->choreographer = AChoreographer_getInstance();
    host->window_gen = 1uLL;
    host->input_queue_gen = 1uLL;
    host->stopped = true;
    host->paused = true;
    host->active_pointer_id = -1;
    host->scale = blood_android_read_scale(host->config);

    activity->instance = host;
    activity->callbacks->onStart = blood_android_on_start;
    activity->callbacks->onResume = blood_android_on_resume;
    activity->callbacks->onSaveInstanceState = blood_android_on_save_instance_state;
    activity->callbacks->onPause = blood_android_on_pause;
    activity->callbacks->onStop = blood_android_on_stop;
    activity->callbacks->onDestroy = blood_android_on_destroy;
    activity->callbacks->onWindowFocusChanged = blood_android_on_window_focus_changed;
    activity->callbacks->onNativeWindowCreated = blood_android_on_native_window_created;
    activity->callbacks->onNativeWindowResized = blood_android_on_native_window_resized;
    activity->callbacks->onNativeWindowRedrawNeeded = blood_android_on_native_window_redraw_needed;
    activity->callbacks->onNativeWindowDestroyed = blood_android_on_native_window_destroyed;
    activity->callbacks->onInputQueueCreated = blood_android_on_input_queue_created;
    activity->callbacks->onInputQueueDestroyed = blood_android_on_input_queue_destroyed;
    activity->callbacks->onContentRectChanged = blood_android_on_content_rect_changed;
    activity->callbacks->onConfigurationChanged = blood_android_on_configuration_changed;
    activity->callbacks->onLowMemory = blood_android_on_low_memory;

    BloodAndroidRendererOps ops;
    if (blood_android_copy_renderer_ops(&ops) &&
        ops.on_activity_create != NULL &&
        activity->vm != NULL) {
        ops.on_activity_create(activity->vm);
    }
}
