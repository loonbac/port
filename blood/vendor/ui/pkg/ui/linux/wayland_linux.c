// Wayland backend for the Linux ui host (pkg/ui/linux/wayland_linux.c):
// registry binding, seat/keyboard/pointer listeners, wl_output geometry & buffer_scale,
// xdg-shell + xdg-decoration, wlr-layer-shell, and optional zwp_text_input_v3 IME.
#include "shell_linux.h"

#if UI_LINUX_HAS_SHELL
#ifndef UI_LINUX_SHELL_UNITY
UI_LINUX_DEP_LIB("wayland-client");
#endif

#include <signal.h>

#include "protocols/wlr-layer-shell-unstable-v1-client-protocol.h"
// The host and its standalone smoke driver both build this backend via shell_linux.c.
#include "protocols/wlr-layer-shell-unstable-v1-protocol.c"
#undef WL_PRIVATE

// Matches ui.LayerRequest. Window.open_layer scopes this copy to one synchronous
// Window.open, clearing it even if the host never tries Wayland.
typedef struct {
    uint32_t layer, anchors;
    int32_t top, right, bottom, left, zone;
    uint32_t keyboard, output;
} LayerRequest;
static _Thread_local LayerRequest staged_layer;
static _Thread_local bool has_staged_layer;

void blood_linux_stage_layer(const LayerRequest *request, uint64_t count) {
    has_staged_layer = request && count == 1;
    if (has_staged_layer) staged_layer = *request;
}

// One registry per window. Keep the role and its remap state with that registry.
typedef struct {
    LinuxShell *shell;
    struct zwlr_layer_shell_v1 *manager;
    struct zwlr_layer_surface_v1 *surface;
    LayerRequest request;
    uint32_t requested_w, requested_h;
    bool closed;
    char app_id[256]; // from the opening title: later titles do not rename the app
} WaylandRegistry;

static WaylandRegistry *wayland_registry(const LinuxShell *s) {
    return s->wl_reg ? wl_registry_get_user_data(s->wl_reg) : NULL;
}

#ifdef UI_LINUX_SHELL_UNITY
uint64_t blood_linux_layer_active(uint64_t handle) {
    BORROW_SHELL(s, handle);
    if (!s || s->dead || s->kind != UI_SURFACE_WAYLAND) return 0;
    WaylandRegistry *reg = wayland_registry(s);
    return reg && reg->surface;
}
#endif

#define WL_CLIP_MAX                   (4u * 1024u * 1024u)
#define WL_CLIP_TIMEOUT_NS            100000000uLL
#define WL_CLIP_HARD_TIMEOUT_NS       500000000uLL
#define WL_CLIP_WRITE_TIMEOUT_NS      500000000uLL
#define WL_CLIP_WRITE_HARD_TIMEOUT_NS 2000000000uLL
#define WL_CLIP_POLL_SLICE_MS         50uLL
#define WL_CLIP_PEND_TTL_NS           1000000000uLL
#define WL_CLIP_MIME_CAP         128u
#define WL_CLIP_PENDING_CAP      8u

typedef struct WlClipOffer {
    struct wl_data_offer *offer;
    char                  mime[WL_CLIP_MIME_CAP];
    int                   rank;
} WlClipOffer;

typedef struct WlClipState {
    const LinuxShell              *owner;
    struct wl_data_device_manager *mgr;
    uint32_t                       mgr_ver;
    struct wl_data_device         *dev;
    struct wl_data_source         *src;
    struct wl_data_offer          *sel_offer;
    char                           sel_mime[WL_CLIP_MIME_CAP];
    int                            sel_rank;
    struct wl_data_offer          *dnd_offer;
    WlClipOffer                    pending_offers[WL_CLIP_PENDING_CAP];
    uint32_t                       last_serial;
    bool                           has_serial;
    uint8_t                       *buf;
    size_t                         len;
    bool                           owns_sel;
    bool                           has_local;
    uint8_t                       *pend;
    size_t                         pend_len;
    uint64_t                       pend_ns;
} WlClipState;

static pthread_mutex_t g_wl_clip_mu = PTHREAD_MUTEX_INITIALIZER;
static WlClipState     g_wl_clip[UI_MAX_WINDOWS];

UI_LINUX_INTERNAL uint64_t wayland_clipboard_read(LinuxShell *s, uint8_t *out, uint64_t cap);
UI_LINUX_INTERNAL uint64_t wayland_clipboard_write(LinuxShell *s, const uint8_t *text, size_t len);

static WlClipState *wl_clip_find(const LinuxShell *s) {
    if (!s) return NULL;
    pthread_mutex_lock(&g_wl_clip_mu);
    WlClipState *found = NULL;
    for (uint32_t i = 0u; i < UI_MAX_WINDOWS; i++) {
        if (g_wl_clip[i].owner == s) { found = &g_wl_clip[i]; break; }
    }
    pthread_mutex_unlock(&g_wl_clip_mu);
    return found;
}

static void wl_clip_clear_pend(WlClipState *cs) {
    free(cs->pend);
    cs->pend = NULL;
    cs->pend_len = 0u;
    cs->pend_ns = 0uLL;
}

static void wl_clip_destroy_slot(WlClipState *cs) {
    if (cs->src) { wl_data_source_destroy(cs->src); cs->src = NULL; }
    if (cs->sel_offer) { wl_data_offer_destroy(cs->sel_offer); cs->sel_offer = NULL; }
    if (cs->dnd_offer) { wl_data_offer_destroy(cs->dnd_offer); cs->dnd_offer = NULL; }
    for (uint32_t i = 0u; i < WL_CLIP_PENDING_CAP; i++) {
        if (cs->pending_offers[i].offer) {
            wl_data_offer_destroy(cs->pending_offers[i].offer);
            cs->pending_offers[i].offer = NULL;
        }
    }
    if (cs->dev) {
        if (cs->mgr_ver >= 2u) wl_data_device_release(cs->dev);
        else wl_data_device_destroy(cs->dev);
        cs->dev = NULL;
    }
    if (cs->mgr) { wl_data_device_manager_destroy(cs->mgr); cs->mgr = NULL; }
    free(cs->buf);
    free(cs->pend);
    memset(cs, 0, sizeof(*cs));
}

static WlClipState *wl_clip_acquire(const LinuxShell *s) {
    if (!s) return NULL;
    pthread_mutex_lock(&g_wl_clip_mu);
    WlClipState *slot = NULL;
    for (uint32_t i = 0u; i < UI_MAX_WINDOWS; i++) {
        if (g_wl_clip[i].owner == s) { slot = &g_wl_clip[i]; break; }
        if (!slot && g_wl_clip[i].owner == NULL) slot = &g_wl_clip[i];
    }
    if (slot) {
        wl_clip_destroy_slot(slot);
        slot->owner = s;
    }
    pthread_mutex_unlock(&g_wl_clip_mu);
    return slot;
}

static void wl_clip_release(const LinuxShell *s) {
    if (!s) return;
    pthread_mutex_lock(&g_wl_clip_mu);
    for (uint32_t i = 0u; i < UI_MAX_WINDOWS; i++) {
        if (g_wl_clip[i].owner == s) {
            wl_clip_destroy_slot(&g_wl_clip[i]);
            break;
        }
    }
    pthread_mutex_unlock(&g_wl_clip_mu);
}

static void wl_clip_set_serial(const LinuxShell *s, uint32_t ser) {
    WlClipState *cs = wl_clip_find(s);
    if (!cs) return;
    cs->last_serial = ser;
    cs->has_serial = true;
}

static int wl_clip_mime_rank(const char *mime) {
    if (!mime) return 0;
    if (strcmp(mime, "text/plain;charset=utf-8") == 0) return 3;
    if (strcmp(mime, "UTF8_STRING") == 0) return 2;
    if (strcmp(mime, "text/plain") == 0) return 1;
    return 0;
}

static uint64_t wl_clip_copy_out(const uint8_t *src, size_t slen, uint8_t *out, uint64_t cap) {
    if (!src || slen == 0u) return 0uLL;
    if (!out || cap == 0uLL) return (uint64_t)slen;
    if ((uint64_t)slen > cap) return 0uLL;
    memcpy(out, src, slen);
    if ((uint64_t)slen < cap) out[slen] = 0u;
    return (uint64_t)slen;
}

static void wl_clip_record_mime(char *dst, size_t dst_cap, int *rank_io, const char *mime) {
    int rk = wl_clip_mime_rank(mime);
    if (rk <= *rank_io) return;
    size_t ml = strlen(mime);
    if (ml == 0u || ml >= dst_cap) return;
    memcpy(dst, mime, ml + 1u);
    *rank_io = rk;
}

static void wl_clip_offer_ev(void *d, struct wl_data_offer *offer, const char *mime) {
    WlClipState *cs = (WlClipState *)d;
    if (!cs || !offer || !mime) return;
    for (uint32_t i = 0u; i < WL_CLIP_PENDING_CAP; i++) {
        if (cs->pending_offers[i].offer == offer) {
            wl_clip_record_mime(cs->pending_offers[i].mime, WL_CLIP_MIME_CAP, &cs->pending_offers[i].rank, mime);
            return;
        }
    }
    if (cs->sel_offer == offer) {
        wl_clip_record_mime(cs->sel_mime, WL_CLIP_MIME_CAP, &cs->sel_rank, mime);
    }
}
static void wl_clip_offer_src_actions(void *d, struct wl_data_offer *o, uint32_t a) { (void)d; (void)o; (void)a; }
static void wl_clip_offer_action(void *d, struct wl_data_offer *o, uint32_t a) { (void)d; (void)o; (void)a; }
static const struct wl_data_offer_listener wl_clip_offer_l = {
    .offer = wl_clip_offer_ev,
    .source_actions = wl_clip_offer_src_actions,
    .action = wl_clip_offer_action,
};

static bool wl_clip_take_pending(WlClipState *cs, struct wl_data_offer *id, char *mime_out, int *rank_out) {
    for (uint32_t i = 0u; i < WL_CLIP_PENDING_CAP; i++) {
        if (cs->pending_offers[i].offer == id) {
            if (mime_out) memcpy(mime_out, cs->pending_offers[i].mime, WL_CLIP_MIME_CAP);
            if (rank_out) *rank_out = cs->pending_offers[i].rank;
            memset(&cs->pending_offers[i], 0, sizeof(cs->pending_offers[i]));
            return true;
        }
    }
    return false;
}

static void wl_clip_dd_offer(void *d, struct wl_data_device *dev, struct wl_data_offer *id) {
    (void)dev;
    if (!id) return;
    WlClipState *cs = (WlClipState *)d;
    if (!cs) { wl_data_offer_destroy(id); return; }
    uint32_t slot = WL_CLIP_PENDING_CAP;
    for (uint32_t i = 0u; i < WL_CLIP_PENDING_CAP; i++) {
        if (!cs->pending_offers[i].offer) { slot = i; break; }
    }
    if (slot == WL_CLIP_PENDING_CAP) {
        if (cs->pending_offers[0].offer) wl_data_offer_destroy(cs->pending_offers[0].offer);
        memmove(&cs->pending_offers[0], &cs->pending_offers[1], (WL_CLIP_PENDING_CAP - 1u) * sizeof(WlClipOffer));
        slot = WL_CLIP_PENDING_CAP - 1u;
        memset(&cs->pending_offers[slot], 0, sizeof(WlClipOffer));
    }
    cs->pending_offers[slot].offer = id;
    wl_data_offer_add_listener(id, &wl_clip_offer_l, cs);
}

static void wl_clip_dd_enter(void *d, struct wl_data_device *dev, uint32_t ser, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *id) {
    (void)dev; (void)sf; (void)x; (void)y;
    WlClipState *cs = (WlClipState *)d;
    if (!cs) { if (id) wl_data_offer_destroy(id); return; }
    if (cs->dnd_offer && cs->dnd_offer != id) wl_data_offer_destroy(cs->dnd_offer);
    cs->dnd_offer = id;
    if (id) {
        (void)wl_clip_take_pending(cs, id, NULL, NULL);
        wl_data_offer_accept(id, ser, NULL);
    }
}

static void wl_clip_dd_leave(void *d, struct wl_data_device *dev) {
    (void)dev;
    WlClipState *cs = (WlClipState *)d;
    if (cs && cs->dnd_offer) {
        wl_data_offer_destroy(cs->dnd_offer);
        cs->dnd_offer = NULL;
    }
}
static void wl_clip_dd_motion(void *d, struct wl_data_device *dev, uint32_t tm, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)dev; (void)tm; (void)x; (void)y;
}
static void wl_clip_dd_drop(void *d, struct wl_data_device *dev) { (void)d; (void)dev; }

static void wl_clip_dd_selection(void *d, struct wl_data_device *dev, struct wl_data_offer *id) {
    (void)dev;
    WlClipState *cs = (WlClipState *)d;
    if (!cs) { if (id) wl_data_offer_destroy(id); return; }
    if (cs->sel_offer && cs->sel_offer != id) wl_data_offer_destroy(cs->sel_offer);
    cs->sel_offer = NULL;
    cs->sel_mime[0] = '\0';
    cs->sel_rank = 0;
    wl_clip_clear_pend(cs);
    if (id) {
        cs->sel_offer = id;
        (void)wl_clip_take_pending(cs, id, cs->sel_mime, &cs->sel_rank);
    }
    if (!cs->owns_sel) {
        cs->has_local = false;
        free(cs->buf);
        cs->buf = NULL;
        cs->len = 0u;
    }
}

static const struct wl_data_device_listener wl_clip_dd_l = {
    .data_offer = wl_clip_dd_offer,
    .enter = wl_clip_dd_enter,
    .leave = wl_clip_dd_leave,
    .motion = wl_clip_dd_motion,
    .drop = wl_clip_dd_drop,
    .selection = wl_clip_dd_selection,
};

static inline uint64_t wl_clip_add_ns(uint64_t base, uint64_t delta) {
    return base <= UINT64_MAX - delta ? base + delta : UINT64_MAX;
}

// Waits for fd readiness in bounded slices until deadline (CLOCK_MONOTONIC ns).
// Returns 1 with *revents_out set when ready, 0 on deadline, or -1 on poll error.
static int wl_clip_poll_fd(int fd, short events, uint64_t deadline, short *revents_out) {
    if (revents_out) *revents_out = 0;
    for (;;) {
        uint64_t now = mono_ns();
        if (now >= deadline) return 0;
        uint64_t rem_ns = deadline - now;
        uint64_t rem_ms = rem_ns / 1000000uLL + ((rem_ns % 1000000uLL) != 0uLL ? 1uLL : 0uLL);
        int rem = rem_ms > WL_CLIP_POLL_SLICE_MS ? (int)WL_CLIP_POLL_SLICE_MS : (int)rem_ms;
        struct pollfd pfd = { .fd = fd, .events = events };
        int pr = poll(&pfd, 1, rem);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (pr == 0 || pfd.revents == 0) continue;
        if (revents_out) *revents_out = pfd.revents;
        return 1;
    }
}

static void wl_clip_write_fd(int fd, const uint8_t *data, size_t nbytes) {
    if (fd < 0 || !data || nbytes == 0u) return;
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    sigset_t pset, old_set, pend_before;
    sigemptyset(&pset);
    sigaddset(&pset, SIGPIPE);
    sigemptyset(&old_set);
    sigemptyset(&pend_before);
    bool masked = pthread_sigmask(SIG_BLOCK, &pset, &old_set) == 0;
    bool had_pend = masked && sigpending(&pend_before) == 0 && sigismember(&pend_before, SIGPIPE) == 1;
    bool got_epipe = false;
    uint64_t start_ns = mono_ns();
    uint64_t deadline = wl_clip_add_ns(start_ns, WL_CLIP_WRITE_TIMEOUT_NS);
    uint64_t hard_end = wl_clip_add_ns(start_ns, WL_CLIP_WRITE_HARD_TIMEOUT_NS);
    bool progressed = false;
    size_t off = 0u;
    while (off < nbytes) {
        if (mono_ns() >= hard_end) break;
        ssize_t wr = write(fd, data + off, nbytes - off);
        if (wr > 0) {
            off += (size_t)wr;
            progressed = true;
            continue;
        }
        if (wr < 0 && errno == EINTR) continue;
        if (wr < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (progressed) {
                uint64_t ext = wl_clip_add_ns(mono_ns(), WL_CLIP_WRITE_TIMEOUT_NS);
                deadline = ext < hard_end ? ext : hard_end;
                progressed = false;
            }
            short revents = 0;
            if (wl_clip_poll_fd(fd, POLLOUT, deadline, &revents) <= 0
                || (revents & (POLLERR | POLLHUP | POLLNVAL))) {
                break;
            }
            continue;
        }
        if (wr < 0 && errno == EPIPE) got_epipe = true;
        break;
    }
    if (masked) {
        if (got_epipe && !had_pend) {
            struct timespec zero = { 0, 0 };
            while (sigtimedwait(&pset, NULL, &zero) < 0 && errno == EINTR) {}
        }
        (void)pthread_sigmask(SIG_SETMASK, &old_set, NULL);
    }
}

static uint8_t *wl_clip_read_fd(int fd, size_t *out_len) {
    if (out_len) *out_len = 0u;
    if (fd < 0 || !out_len) return NULL;
    uint8_t *tmp = NULL;
    size_t got_len = 0u, got_cap = 0u;
    bool eof = false, failed = false;
    uint64_t start_ns = mono_ns();
    uint64_t deadline = wl_clip_add_ns(start_ns, WL_CLIP_TIMEOUT_NS);
    uint64_t hard_end = wl_clip_add_ns(start_ns, WL_CLIP_HARD_TIMEOUT_NS);
    while (!eof && !failed) {
        short revents = 0;
        if (wl_clip_poll_fd(fd, POLLIN, deadline, &revents) <= 0) break;
        if (revents & (POLLERR | POLLNVAL)) { failed = true; break; }
        if (revents & (POLLIN | POLLHUP)) {
            bool grew = false;
            for (;;) {
                if (mono_ns() >= hard_end) break;
                if (got_len == WL_CLIP_MAX) {
                    uint8_t extra = 0u;
                    ssize_t er = read(fd, &extra, 1u);
                    if (er == 0) { eof = true; break; }
                    if (er > 0) { failed = true; break; }
                    if (errno == EINTR) continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    failed = true;
                    break;
                }
                if (got_cap < WL_CLIP_MAX && got_cap - got_len < 4096u) {
                    size_t ncap = got_cap > 0u ? got_cap * 2u : 4096u;
                    if (ncap > WL_CLIP_MAX) ncap = WL_CLIP_MAX;
                    uint8_t *nbuf = realloc(tmp, ncap);
                    if (!nbuf) { failed = true; break; }
                    tmp = nbuf;
                    got_cap = ncap;
                }
                ssize_t rd = read(fd, tmp + got_len, got_cap - got_len);
                if (rd > 0) {
                    got_len += (size_t)rd;
                    grew = true;
                    continue;
                }
                if (rd == 0) { eof = true; break; }
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                failed = true;
                break;
            }
            if (grew) {
                uint64_t ext = wl_clip_add_ns(mono_ns(), WL_CLIP_TIMEOUT_NS);
                deadline = ext < hard_end ? ext : hard_end;
            }
        }
    }
    if (failed || !eof || !tmp || got_len == 0u) {
        free(tmp);
        return NULL;
    }
    *out_len = got_len;
    return tmp;
}

static bool wl_clip_flush_receive(LinuxShell *s, int read_fd) {
    uint64_t flush_deadline = 0uLL;
    bool has_flush_deadline = false;
    while (wl_display_flush(s->wl_dpy) < 0) {
        if (errno != EAGAIN) {
            close(read_fd);
            shell_die(s);
            return false;
        }
        if (!has_flush_deadline) {
            flush_deadline = wl_clip_add_ns(mono_ns(), WL_CLIP_TIMEOUT_NS);
            has_flush_deadline = true;
        }
        short revents = 0;
        if (wl_clip_poll_fd(wl_display_get_fd(s->wl_dpy), POLLOUT, flush_deadline, &revents) <= 0
            || (revents & (POLLERR | POLLHUP | POLLNVAL))) {
            close(read_fd);
            if (revents & (POLLERR | POLLHUP | POLLNVAL)) shell_die(s);
            return false;
        }
    }
    return true;
}

static void wl_clip_ds_target(void *d, struct wl_data_source *src, const char *mime) { (void)d; (void)src; (void)mime; }
static void wl_clip_ds_send(void *d, struct wl_data_source *src, const char *mime, int32_t fd) {
    WlClipState *cs = (WlClipState *)d;
    if (cs && cs->src == src && cs->buf && cs->len > 0u && wl_clip_mime_rank(mime) > 0) {
        wl_clip_write_fd(fd, cs->buf, cs->len);
    }
    if (fd >= 0) close(fd);
}
static void wl_clip_ds_cancelled(void *d, struct wl_data_source *src) {
    WlClipState *cs = (WlClipState *)d;
    if (cs && cs->src == src) {
        cs->src = NULL;
        cs->owns_sel = false;
        cs->has_local = false;
        free(cs->buf);
        cs->buf = NULL;
        cs->len = 0u;
    }
    if (src) wl_data_source_destroy(src);
}
static void wl_clip_ds_dnd_drop(void *d, struct wl_data_source *src) { (void)d; (void)src; }
static void wl_clip_ds_dnd_fin(void *d, struct wl_data_source *src) { (void)d; (void)src; }
static void wl_clip_ds_action(void *d, struct wl_data_source *src, uint32_t a) { (void)d; (void)src; (void)a; }
static const struct wl_data_source_listener wl_clip_ds_l = {
    .target = wl_clip_ds_target,
    .send = wl_clip_ds_send,
    .cancelled = wl_clip_ds_cancelled,
    .dnd_drop_performed = wl_clip_ds_dnd_drop,
    .dnd_finished = wl_clip_ds_dnd_fin,
    .action = wl_clip_ds_action,
};

static void wl_clip_ensure_device(LinuxShell *s) {
    if (!s || !s->wl_seat) return;
    WlClipState *cs = wl_clip_find(s);
    if (!cs || cs->dev || !cs->mgr) return;
    cs->dev = wl_data_device_manager_get_data_device(cs->mgr, s->wl_seat);
    if (cs->dev) wl_data_device_add_listener(cs->dev, &wl_clip_dd_l, cs);
}

static void toplevel_min_size(LinuxShell *s) {
    float ui_sc = ui_scale_of(s);
    int32_t mw = s->min_w_pt > 0.0f ? (int32_t)lroundf(s->min_w_pt * ui_sc) : 0;
    int32_t mh = s->min_h_pt > 0.0f ? (int32_t)lroundf(s->min_h_pt * ui_sc) : 0;
    xdg_toplevel_set_min_size(s->xdg_top, mw, mh);
}

UI_LINUX_INTERNAL void sync_wayland_min_size(LinuxShell *s) {
    if (!s || s->kind != UI_SURFACE_WAYLAND || !s->xdg_top) return;
    toplevel_min_size(s);
    // The shown buffer may not divide by a pending scale, a fatal error to commit: the next frame commits both.
    if (s->wl_surf && !s->wl_scale_pending) wl_surface_commit(s->wl_surf);
    if (s->wl_dpy) (void)wl_display_flush(s->wl_dpy);
}

// A keymap is `size` bytes and its trailing NUL is optional: niri sends none. NULs that pad the end
// are dropped; one inside the text is refused.
static struct xkb_keymap *parse_keymap(struct xkb_context *ctx, const char *text, size_t size) {
    size_t len = strnlen(text, size);
    for (size_t i = len; i < size; i++) {
        if (text[i] != '\0') return NULL;
    }
    if (len == 0u) return NULL;
    return xkb_keymap_new_from_buffer(ctx, text, len, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
}

static void kbd_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t size) {
    (void)k;
    LinuxShell *s = d;
    if (fmt == WL_KEYBOARD_KEYMAP_FORMAT_NO_KEYMAP) {
        compose_reset(s);
        if (s->xkb_st) { xkb_state_unref(s->xkb_st); s->xkb_st = NULL; }
        if (s->xkb_map) { xkb_keymap_unref(s->xkb_map); s->xkb_map = NULL; }
        if (fd >= 0) close(fd);
        return;
    }
    if (fmt == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && fd >= 0 && size > 0u && s->xkb_ctx) {
        struct stat st;
        if (fstat(fd, &st) == 0 && st.st_size > 0 && (uint64_t)st.st_size >= (uint64_t)size) {
            char *str = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (str != MAP_FAILED) {
                struct xkb_keymap *map = parse_keymap(s->xkb_ctx, str, (size_t)size);
                munmap(str, size);
                if (map) {
                    struct xkb_state *nst = xkb_state_new(map);
                    if (nst) {
                        compose_reset(s);
                        if (s->xkb_st) xkb_state_unref(s->xkb_st);
                        if (s->xkb_map) xkb_keymap_unref(s->xkb_map);
                        s->xkb_map = map;
                        s->xkb_st = nst;
                    } else {
                        xkb_keymap_unref(map);
                    }
                }
            }
        }
    }
    if (fd >= 0) close(fd);
}
static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t ser, struct wl_surface *sf, struct wl_array *keys) {
    (void)k; (void)sf; (void)keys;
    LinuxShell *s = d;
    if (s->no_key) return;
    wl_clip_set_serial(s, ser);
    set_focus(s, true);
}
// The pointer may stay over the surface after the keyboard stops reporting modifiers.
static void reset_keyboard_state(LinuxShell *s) {
    s->rep_active = false;
    compose_reset(s);
    if (s->xkb_st) xkb_state_update_mask(s->xkb_st, 0, 0, 0, 0, 0, 0);
}
static void kbd_leave(void *d, struct wl_keyboard *k, uint32_t ser, struct wl_surface *sf) {
    (void)k; (void)ser; (void)sf;
    LinuxShell *s = d;
    reset_keyboard_state(s);
    set_focus(s, false);
}
static void kbd_key(void *d, struct wl_keyboard *k, uint32_t ser, uint32_t t, uint32_t key, uint32_t state) {
    (void)k; (void)t;
    LinuxShell *s = d;
    if (s->no_key) return;
    uint32_t kc = key + 8u;
    if (state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        wl_clip_set_serial(s, ser);
        key_down(s, kc);
        if (s->xkb_map && s->rep_rate > 0 && xkb_keymap_key_repeats(s->xkb_map, kc)) {
            s->rep_active = true;
            s->rep_key = kc;
            s->rep_next_ns = mono_ns() + (uint64_t)s->rep_delay_ms * 1000000uLL;
        }
    } else if (s->rep_active && s->rep_key == kc) {
        s->rep_active = false;
    }
}
static void kbd_mods(void *d, struct wl_keyboard *k, uint32_t ser, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
    (void)k; (void)ser;
    LinuxShell *s = d;
    if (s->no_key) return;
    if (s->xkb_st) {
        xkb_state_update_mask(s->xkb_st, dep, lat, lock, 0, 0, grp);
        ui_linux_push(s, (HostEvent){ .kind = EV_MODS, .mods = xkb_mods(s->xkb_st), .t_ns = mono_ns() });
    }
}
static void kbd_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay) {
    (void)k;
    LinuxShell *s = d;
    if (rate <= 0) {
        s->rep_rate = 0;
        s->rep_active = false;
    } else {
        s->rep_rate = rate > 1000 ? 1000 : rate;
    }
    s->rep_delay_ms = delay > 0 ? delay : 400;
}
static const struct wl_keyboard_listener kbd_l = {
    .keymap = kbd_keymap, .enter = kbd_enter, .leave = kbd_leave,
    .key = kbd_key, .modifiers = kbd_mods, .repeat_info = kbd_repeat,
};

// The compositor accepts only the latest enter serial, even for the default arrow.
static bool apply_cursor(LinuxShell *s, uint32_t kind) {
    static const uint32_t shapes[] = {
        [UI_CURSOR_DEFAULT]   = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT,
        [UI_CURSOR_POINTER]   = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER,
        [UI_CURSOR_TEXT]      = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT,
        [UI_CURSOR_RESIZE_EW] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE,
        [UI_CURSOR_RESIZE_NS] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NS_RESIZE,
    };
    if (!s->cur_mgr || !s->wl_ptr || !s->ptr_inside) return true;
    if (!s->cur_dev) {
        s->cur_dev = wp_cursor_shape_manager_v1_get_pointer(s->cur_mgr, s->wl_ptr);
        if (!s->cur_dev) return false;
    }
    wp_cursor_shape_device_v1_set_shape(s->cur_dev, s->ptr_serial, shapes[kind]);
    if (wl_display_flush(s->wl_dpy) < 0 && errno != EAGAIN) { shell_die(s); return false; }
    return true;
}

UI_LINUX_INTERNAL uint64_t wayland_set_cursor(LinuxShell *s, uint32_t kind) {
    if (!s || !s->cur_mgr || !s->wl_dpy || !apply_cursor(s, kind)) return 0uLL;
    s->cur_kind = kind;
    return 1uLL;
}

static void ptr_enter(void *d, struct wl_pointer *p, uint32_t ser, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y) {
    (void)p;
    LinuxShell *s = d;
    if (!sf || sf != s->wl_surf || !ui_shell_core_is_visible(&s->core)) return;
    s->ptr_serial = ser;
    s->ptr_inside = true;
    (void)apply_cursor(s, s->cur_kind);
    double us = (double)ui_scale_of(s);
    s->ptr_x = wl_fixed_to_double(x) / us;
    s->ptr_y = wl_fixed_to_double(y) / us;
    // Report the entry point so hover and a wheel before motion hit what is under the pointer.
    push_point(s, EV_MOVE, xkb_mods(s->xkb_st), s->ptr_x, s->ptr_y);
}
// Nothing is under a pointer that has left: the scene sees it move outside the window. As on macOS,
// not while the button is down, when the move would drag what it holds there.
static void pointer_left(LinuxShell *s) {
    bool dragging = s->ptr_buttons != 0u;
    s->ptr_inside = false;
    s->ptr_buttons = 0u;
    if (!dragging) push_point(s, EV_MOVE, xkb_mods(s->xkb_st), -1.0, -1.0);
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t ser, struct wl_surface *sf) {
    (void)p; (void)ser;
    LinuxShell *s = d;
    if (sf && sf != s->wl_surf) return;
    pointer_left(s);
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)p; (void)t;
    LinuxShell *s = d;
    double us = (double)ui_scale_of(s);
    s->ptr_x = wl_fixed_to_double(x) / us;
    s->ptr_y = wl_fixed_to_double(y) / us;
    push_point(s, EV_MOVE, xkb_mods(s->xkb_st), s->ptr_x, s->ptr_y);
}
static inline bool wayland_button_code(uint32_t button, uint32_t *out) {
    switch (button) {
        case 0x110u: *out = UI_BUTTON_LEFT; return true;
        case 0x111u: *out = UI_BUTTON_RIGHT; return true;
        case 0x112u: *out = UI_BUTTON_MIDDLE; return true;
        default: return false;
    }
}
// A press and a release carry the point they happened at, so the host can tell a click from a drag.
static void ptr_button(void *d, struct wl_pointer *p, uint32_t ser, uint32_t t, uint32_t button, uint32_t state) {
    (void)p; (void)t;
    LinuxShell *s = d;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) wl_clip_set_serial(s, ser);
    uint32_t btn = 0u;
    if (wayland_button_code(button, &btn)) {
        bool pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
        uint8_t bit = (uint8_t)(1u << btn);
        if (pressed) s->ptr_buttons |= bit; else s->ptr_buttons &= (uint8_t)~bit;
        push_point(s, pressed ? EV_DOWN : EV_UP, xkb_mods(s->xkb_st) | (btn << UI_BUTTON_SHIFT), s->ptr_x, s->ptr_y);
    }
}
// Wayland scrolls down by positive points; the Mac's deltas run the other way, a wheel notch at 24.
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t v) {
    (void)p; (void)t;
    LinuxShell *s = d;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    double dy = -wl_fixed_to_double(v) * (s->axis_fine ? 1.0 : 2.4);
    ui_linux_push(s, (HostEvent){ .kind = EV_SCROLL, .mods = xkb_mods(s->xkb_st), .b = clamp_fp16(dy), .t_ns = mono_ns() });
}
static void ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void ptr_source(void *d, struct wl_pointer *p, uint32_t source) {
    (void)p;
    ((LinuxShell *)d)->axis_fine = source == WL_POINTER_AXIS_SOURCE_FINGER || source == WL_POINTER_AXIS_SOURCE_CONTINUOUS;
}
static void ptr_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis) { (void)d; (void)p; (void)t; (void)axis; }
static void ptr_discrete(void *d, struct wl_pointer *p, uint32_t axis, int32_t v) { (void)d; (void)p; (void)axis; (void)v; }
static const struct wl_pointer_listener ptr_l = {
    .enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion, .button = ptr_button, .axis = ptr_axis,
    .frame = ptr_frame, .axis_source = ptr_source, .axis_stop = ptr_stop, .axis_discrete = ptr_discrete,
};

static void release_wl_keyboard(LinuxShell *s) {
    if (!s->wl_kbd) return;
    if (s->wl_seat_ver >= 3u) wl_keyboard_release(s->wl_kbd);
    else wl_keyboard_destroy(s->wl_kbd);
    s->wl_kbd = NULL;
    reset_keyboard_state(s);
}

static void release_wl_pointer(LinuxShell *s) {
    // An unplugged mouse sends no leave.
    if (s->ptr_inside) pointer_left(s);
    if (s->cur_dev) { wp_cursor_shape_device_v1_destroy(s->cur_dev); s->cur_dev = NULL; }
    if (!s->wl_ptr) return;
    if (s->wl_seat_ver >= 3u) wl_pointer_release(s->wl_ptr);
    else wl_pointer_destroy(s->wl_ptr);
    s->wl_ptr = NULL;
}

static void seat_caps(void *d, struct wl_seat *seat, uint32_t caps) {
    LinuxShell *s = d;
    if (!s->no_key && (caps & WL_SEAT_CAPABILITY_KEYBOARD)) {
        if (!s->wl_kbd) {
            s->wl_kbd = wl_seat_get_keyboard(seat);
            if (s->wl_kbd) wl_keyboard_add_listener(s->wl_kbd, &kbd_l, s);
        }
    } else if (s->wl_kbd) {
        release_wl_keyboard(s);
    }
    if (!s->ignores_mouse && (caps & WL_SEAT_CAPABILITY_POINTER)) {
        if (!s->wl_ptr) {
            s->wl_ptr = wl_seat_get_pointer(seat);
            if (s->wl_ptr) wl_pointer_add_listener(s->wl_ptr, &ptr_l, s);
        }
    } else if (s->wl_ptr) {
        release_wl_pointer(s);
    }
}
static void seat_name(void *d, struct wl_seat *seat, const char *name) { (void)d; (void)seat; (void)name; }
static const struct wl_seat_listener seat_l = { .capabilities = seat_caps, .name = seat_name };

static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sub, const char *make, const char *model, int32_t tr) {
    (void)pw; (void)ph; (void)sub; (void)make; (void)model;
    LinuxShell *s = d;
    for (uint32_t i = 0; i < s->out_n; i++) {
        if (s->wl_out[i] == o) {
            s->out_x[i] = x;
            s->out_y[i] = y;
            s->out_transform[i] = tr;
        }
    }
}
static void out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    (void)refresh;
    LinuxShell *s = d;
    for (uint32_t i = 0; i < s->out_n; i++) {
        if (s->wl_out[i] == o && ((flags & WL_OUTPUT_MODE_CURRENT) != 0u || s->out_w_px[i] == 0)) {
            s->out_w_px[i] = w;
            s->out_h_px[i] = h;
        }
    }
}
// As sharp as the sharpest output the window is on; on none, it keeps the scale it has.
static void follow_output_scale(LinuxShell *s) {
    if (s->wl_comp_ver < 3u) return;
    int32_t sc = 0;
    for (uint32_t i = 0; i < s->out_n; i++) if (s->out_shows[i] && s->out_scale[i] > sc) sc = s->out_scale[i];
    if (sc > 4) sc = 4;
    if (sc < 1 || (float)sc == s->scale) return;
    s->scale = (float)sc;
    if (!s->gpu) return;
    resize_gpu_for_shell(s);
    ui_linux_request_repaint(s);
}
static void out_done(void *d, struct wl_output *o) { (void)o; follow_output_scale(d); }
static void out_scale(void *d, struct wl_output *o, int32_t factor) {
    LinuxShell *s = d;
    for (uint32_t i = 0; i < s->out_n; i++) {
        if (s->wl_out[i] == o) s->out_scale[i] = factor;
    }
}
static const struct wl_output_listener out_l = { .geometry = out_geometry, .mode = out_mode, .done = out_done, .scale = out_scale };

static void output_left(LinuxShell *s, uint32_t out) {
    s->out_shows[out] = false;
    if (s->has_active_out && s->active_out == out) {
        s->has_active_out = false;
        for (uint32_t i = 0; i < s->out_n && !s->has_active_out; i++) {
            if (s->out_shows[i]) { s->active_out = i; s->has_active_out = true; }
        }
    }
    follow_output_scale(s);
}
// libwayland passes NULL for an output already destroyed here, and a removed output's slot is NULL too.
static void wl_surf_enter(void *d, struct wl_surface *surf, struct wl_output *o) {
    (void)surf;
    LinuxShell *s = d;
    for (uint32_t i = 0; o && i < s->out_n; i++) {
        if (s->wl_out[i] == o) {
            s->out_shows[i] = true;
            s->active_out = i;
            s->has_active_out = true;
            follow_output_scale(s);
            break;
        }
    }
}
static void wl_surf_leave(void *d, struct wl_surface *surf, struct wl_output *o) {
    (void)surf;
    LinuxShell *s = d;
    for (uint32_t i = 0; o && i < s->out_n; i++) {
        if (s->wl_out[i] == o) { output_left(s, i); break; }
    }
}
static const struct wl_surface_listener wl_surf_l = { .enter = wl_surf_enter, .leave = wl_surf_leave };

static void wm_ping(void *d, struct xdg_wm_base *b, uint32_t ser) { (void)d; xdg_wm_base_pong(b, ser); }
static const struct xdg_wm_base_listener wm_l = { .ping = wm_ping };

// A configure names the size and states the compositor wants; they take effect when it is acked.
static void top_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states) {
    (void)t;
    LinuxShell *s = d;
    s->pending_w = w;
    s->pending_h = h;
    s->pending_full = false;
    const uint32_t *st;
    wl_array_for_each(st, states) {
        if (*st == XDG_TOPLEVEL_STATE_FULLSCREEN) s->pending_full = true;
    }
}
static void top_close(void *d, struct xdg_toplevel *t) {
    (void)t;
    ui_linux_push((LinuxShell *)d, (HostEvent){ .kind = EV_QUIT, .t_ns = mono_ns() });
}
static const struct xdg_toplevel_listener top_l = { .configure = top_configure, .close = top_close };

static uint32_t wayland_points(const LinuxShell *s, uint32_t size) {
    long pt = lroundf((float)size / ui_scale_of(s));
    return pt < 1L ? 1u : (pt > 16384L ? 16384u : (uint32_t)pt);
}

static void surf_configure(void *d, struct xdg_surface *xs, uint32_t ser) {
    LinuxShell *s = d;
    xdg_surface_ack_configure(xs, ser);
    // Only a change is news: a configure sent before a fullscreen request repeats the old state.
    if (s->acked_full != s->pending_full) s->fullscreen = s->acked_full = s->pending_full;
    s->configured = true;
    if (s->pending_w > 0 && s->pending_h > 0) {
        set_size(s, wayland_points(s, s->pending_w), wayland_points(s, s->pending_h));
    }
}
static const struct xdg_surface_listener surf_l = { .configure = surf_configure };

#if UI_LINUX_HAS_TEXT_INPUT
static void ti_copy_str(char *dst, uint32_t *len_out, const char *src) {
    if (!src) {
        dst[0] = '\0';
        *len_out = 0u;
        return;
    }
    size_t n = ui_utf8_clamp((const uint8_t *)src, strlen(src), UI_IME_BUF_CAP - 1u);
    if (n > 0u) memcpy(dst, src, n);
    dst[n] = '\0';
    *len_out = (uint32_t)n;
}

static void ti_enter(void *d, struct zwp_text_input_v3 *ti, struct wl_surface *surf) {
    (void)d; (void)ti; (void)surf;
}
static void ti_leave(void *d, struct zwp_text_input_v3 *ti, struct wl_surface *surf) {
    (void)ti; (void)surf;
    LinuxShell *s = d;
    s->ti_pending_preedit = false;
    s->ti_preedit_pend_len = 0u;
    s->ti_pending_commit = false;
    s->ti_commit_pend_len = 0u;
    pthread_mutex_lock(&s->mu);
    bool had = s->ime_preedit_len > 0u;
    s->ime_preedit_len = 0u;
    s->ime_preedit[0] = '\0';
    if (had) (void)ui_linux_push_locked(s, (HostEvent){ .kind = UI_EV_PREEDIT, .mods = 0u, .a = 0, .b = 0, .t_ns = mono_ns() });
    pthread_mutex_unlock(&s->mu);
}
static void ti_preedit(void *d, struct zwp_text_input_v3 *ti, const char *text, int32_t cb, int32_t ce) {
    (void)ti;
    LinuxShell *s = d;
    ti_copy_str(s->ti_preedit_pend, &s->ti_preedit_pend_len, text);
    s->ti_preedit_pend_begin = cb < 0 ? 0 : cb;
    s->ti_preedit_pend_end = ce < 0 ? s->ti_preedit_pend_begin : ce;
    s->ti_pending_preedit = true;
}
static void ti_commit(void *d, struct zwp_text_input_v3 *ti, const char *text) {
    (void)ti;
    LinuxShell *s = d;
    ti_copy_str(s->ti_commit_pend, &s->ti_commit_pend_len, text);
    s->ti_pending_commit = true;
}
static void ti_delete_surrounding(void *d, struct zwp_text_input_v3 *ti, uint32_t before, uint32_t after) {
    (void)d; (void)ti; (void)before; (void)after;
}
static void ti_done(void *d, struct zwp_text_input_v3 *ti, uint32_t serial) {
    (void)ti; (void)serial;
    LinuxShell *s = d;
    uint64_t ts = mono_ns();
    pthread_mutex_lock(&s->mu);
    if (s->ti_pending_commit) {
        if (s->ti_commit_pend_len > 0u) {
            ui_linux_ime_queue_commit_locked(s, (const uint8_t *)s->ti_commit_pend, s->ti_commit_pend_len, s->ime_preedit_len > 0u, ts);
        }
        if (!s->ti_pending_preedit && s->ime_preedit_len > 0u) {
            s->ime_preedit_len = 0u;
            s->ime_preedit[0] = '\0';
            (void)ui_linux_push_locked(s, (HostEvent){ .kind = UI_EV_PREEDIT, .mods = 0u, .a = 0, .b = 0, .t_ns = ts });
        }
        s->ti_pending_commit = false;
        s->ti_commit_pend_len = 0u;
    }
    if (s->ti_pending_preedit) {
        uint32_t plen = s->ti_preedit_pend_len;
        if (plen > 0u) memcpy(s->ime_preedit, s->ti_preedit_pend, plen);
        s->ime_preedit[plen] = '\0';
        s->ime_preedit_len = plen;
        size_t raw_cb = s->ti_preedit_pend_begin > 0 ? (size_t)s->ti_preedit_pend_begin : 0u;
        size_t raw_ce = s->ti_preedit_pend_end > 0 ? (size_t)s->ti_preedit_pend_end : 0u;
        int32_t cb = (int32_t)ui_utf8_clamp((const uint8_t *)s->ime_preedit, plen, raw_cb);
        int32_t ce = (int32_t)ui_utf8_clamp((const uint8_t *)s->ime_preedit, plen, raw_ce);
        if (cb > ce) { int32_t tmp = cb; cb = ce; ce = tmp; }
        (void)ui_linux_push_locked(s, (HostEvent){ .kind = UI_EV_PREEDIT, .mods = plen, .a = cb, .b = ce, .t_ns = ts });
        s->ti_pending_preedit = false;
    }
    pthread_mutex_unlock(&s->mu);
}
static const struct zwp_text_input_v3_listener ti_l = {
    .enter = ti_enter,
    .leave = ti_leave,
    .preedit_string = ti_preedit,
    .commit_string = ti_commit,
    .delete_surrounding_text = ti_delete_surrounding,
    .done = ti_done,
};
#endif

static void deco_configure(void *d, struct zxdg_toplevel_decoration_v1 *deco, uint32_t mode) { (void)d; (void)deco; (void)mode; }
static const struct zxdg_toplevel_decoration_v1_listener deco_l = { .configure = deco_configure };

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *surface,
                            uint32_t serial, uint32_t width, uint32_t height) {
    LinuxShell *s = data;
    zwlr_layer_surface_v1_ack_configure(surface, serial);
    s->configured = true;
    // Each zero dimension independently leaves the size up to the client.
    set_size(s, width ? wayland_points(s, width) : s->w_pt,
                height ? wayland_points(s, height) : s->h_pt);
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *surface) {
    (void)surface;
    LinuxShell *s = data;
    wayland_registry(s)->closed = true;
    if (s->gpu) shell_die(s);
}
static const struct zwlr_layer_surface_v1_listener layer_l = {
    .configure = layer_configure, .closed = layer_closed
};

static void layer_size(LinuxShell *s, WaylandRegistry *reg, bool initial) {
    uint32_t horizontal = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    uint32_t vertical = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
    uint32_t edges = reg->request.anchors;
    float scale = ui_scale_of(s);
    // Only opposite anchors permit a compositor-assigned dimension.
    uint32_t w = (edges & horizontal) == horizontal ? 0 : (uint32_t)lroundf(s->w_pt * scale);
    uint32_t h = (edges & vertical) == vertical ? 0 : (uint32_t)lroundf(s->h_pt * scale);
    if (!initial && w == reg->requested_w && h == reg->requested_h) return;
    zwlr_layer_surface_v1_set_size(reg->surface, w, h);
    reg->requested_w = w;
    reg->requested_h = h;
}

static void layer_apply(LinuxShell *s, WaylandRegistry *reg) {
    const LayerRequest *r = &reg->request;
    struct zwlr_layer_surface_v1 *surface = reg->surface;
    zwlr_layer_surface_v1_set_anchor(surface, r->anchors);
    layer_size(s, reg, true);
    zwlr_layer_surface_v1_set_margin(surface, r->top, r->right, r->bottom, r->left);
    zwlr_layer_surface_v1_set_exclusive_zone(surface, r->zone);
    uint32_t keyboard = r->keyboard;
    if (s->no_key || (keyboard == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND &&
        zwlr_layer_surface_v1_get_version(surface) < ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND_SINCE_VERSION))
        keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE;
    zwlr_layer_surface_v1_set_keyboard_interactivity(surface, keyboard);
}

static void reg_global(void *d, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
    WaylandRegistry *state = d;
    LinuxShell *s = state->shell;
    if (s->is_panel && !state->manager && strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        state->manager = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, ver < 4u ? ver : 4u);
    } else if (strcmp(iface, wl_compositor_interface.name) == 0 && !s->wl_comp) {
        uint32_t bind_ver = ver < 4u ? ver : 4u;
        s->wl_comp = wl_registry_bind(reg, name, &wl_compositor_interface, bind_ver);
        if (s->wl_comp) s->wl_comp_ver = bind_ver;
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0 && !s->xdg_base) {
        s->xdg_base = wl_registry_bind(reg, name, &xdg_wm_base_interface, ver < 2u ? ver : 2u);
        if (s->xdg_base) xdg_wm_base_add_listener(s->xdg_base, &wm_l, s);
    } else if (strcmp(iface, zxdg_decoration_manager_v1_interface.name) == 0 && !s->deco_mgr) {
        s->deco_mgr = wl_registry_bind(reg, name, &zxdg_decoration_manager_v1_interface, 1);
    } else if (strcmp(iface, wp_cursor_shape_manager_v1_interface.name) == 0 && !s->cur_mgr) {
        s->cur_mgr = wl_registry_bind(reg, name, &wp_cursor_shape_manager_v1_interface, 1);
#if UI_LINUX_HAS_TEXT_INPUT
    } else if (strcmp(iface, zwp_text_input_manager_v3_interface.name) == 0 && !s->ti_mgr) {
        s->ti_mgr = wl_registry_bind(reg, name, &zwp_text_input_manager_v3_interface, 1);
#endif
    } else if (strcmp(iface, wl_data_device_manager_interface.name) == 0) {
        WlClipState *cs = wl_clip_find(s);
        if (cs && !cs->mgr) {
            uint32_t bind_ver = ver < 2u ? ver : 2u;
            cs->mgr = wl_registry_bind(reg, name, &wl_data_device_manager_interface, bind_ver);
            if (cs->mgr) {
                cs->mgr_ver = bind_ver;
                wl_clip_ensure_device(s);
            }
        }
    } else if (strcmp(iface, wl_seat_interface.name) == 0 && !s->wl_seat) {
        uint32_t bind_ver = ver < 5u ? ver : 5u;
        s->wl_seat = wl_registry_bind(reg, name, &wl_seat_interface, bind_ver);
        if (s->wl_seat) {
            s->wl_seat_ver = bind_ver;
            wl_seat_add_listener(s->wl_seat, &seat_l, s);
            wl_clip_ensure_device(s);
        }
    } else if (strcmp(iface, wl_output_interface.name) == 0 && ver >= 2u) {
        uint32_t i = 0;
        while (i < s->out_n && s->wl_out[i]) i++;
        struct wl_output *out = i < MAX_OUTPUTS ? wl_registry_bind(reg, name, &wl_output_interface, ver < 3u ? ver : 3u) : NULL;
        if (out) {
            if (i == s->out_n) s->out_n++;
            s->out_scale[i] = 1;
            s->out_transform[i] = (int32_t)WL_OUTPUT_TRANSFORM_NORMAL;
            s->out_name[i] = name;
            s->wl_out[i] = out;
            wl_output_add_listener(out, &out_l, s);
        }
    }
}
static void drop_output(LinuxShell *s, uint32_t i) {
    struct wl_output *out = s->wl_out[i];
    if (out && wl_output_get_version(out) >= WL_OUTPUT_RELEASE_SINCE_VERSION) wl_output_release(out);
    else if (out) wl_output_destroy(out);
    s->wl_out[i] = NULL;
    s->out_x[i] = 0;
    s->out_y[i] = 0;
    s->out_w_px[i] = 0;
    s->out_h_px[i] = 0;
    s->out_scale[i] = 0;
    s->out_transform[i] = (int32_t)WL_OUTPUT_TRANSFORM_NORMAL;
    s->out_name[i] = 0u;
    s->out_shows[i] = false;
}
// An unplugged output may be gone before the surface leaves it.
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) {
    (void)r;
    LinuxShell *s = ((WaylandRegistry *)d)->shell;
    for (uint32_t i = 0; i < s->out_n; i++) {
        if (s->wl_out[i] && s->out_name[i] == name) {
            output_left(s, i);
            drop_output(s, i);
            break;
        }
    }
}
static const struct wl_registry_listener reg_l = { .global = reg_global, .global_remove = reg_remove };

// The lowercase, dash-joined title as the window's app id.
static void app_id_of(const char *title, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; title[i] && o + 1 < cap; i++) {
        char c = title[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        out[o++] = (c == ' ') ? '-' : c;
    }
    out[o] = 0;
}

static void destroy_toplevel(LinuxShell *s) {
    if (s->deco) { zxdg_toplevel_decoration_v1_destroy(s->deco); s->deco = NULL; }
    if (s->xdg_top) { xdg_toplevel_destroy(s->xdg_top); s->xdg_top = NULL; }
    if (s->xdg_surf) { xdg_surface_destroy(s->xdg_surf); s->xdg_surf = NULL; }
    s->pending_w = 0;
    s->pending_h = 0;
    s->pending_full = false;
    s->acked_full = false;
}

// Gives the surface its xdg-shell window; the caller commits. On false, destroy_toplevel cleans up.
static bool create_toplevel(LinuxShell *s, const char *app_id) {
    s->xdg_surf = xdg_wm_base_get_xdg_surface(s->xdg_base, s->wl_surf);
    if (!s->xdg_surf) return false;
    xdg_surface_add_listener(s->xdg_surf, &surf_l, s);
    s->xdg_top = xdg_surface_get_toplevel(s->xdg_surf);
    if (!s->xdg_top) return false;
    xdg_toplevel_add_listener(s->xdg_top, &top_l, s);
    xdg_toplevel_set_title(s->xdg_top, s->title);
    xdg_toplevel_set_app_id(s->xdg_top, app_id);
    toplevel_min_size(s);
    if (s->fullscreen) xdg_toplevel_set_fullscreen(s->xdg_top, NULL);
    if (s->deco_mgr) {
        s->deco = zxdg_decoration_manager_v1_get_toplevel_decoration(s->deco_mgr, s->xdg_top);
        if (s->deco) {
            zxdg_toplevel_decoration_v1_add_listener(s->deco, &deco_l, s);
            uint32_t mode = s->is_panel
                ? ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE
                : ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
            zxdg_toplevel_decoration_v1_set_mode(s->deco, mode);
        }
    }
    return true;
}

UI_LINUX_INTERNAL void teardown_wayland(LinuxShell *s) {
    wl_clip_release(s);
#if UI_LINUX_HAS_TEXT_INPUT
    if (s->ti) { zwp_text_input_v3_destroy(s->ti); s->ti = NULL; }
    if (s->ti_mgr) { zwp_text_input_manager_v3_destroy(s->ti_mgr); s->ti_mgr = NULL; }
#endif
    WaylandRegistry *reg = wayland_registry(s);
    if (reg && reg->surface) zwlr_layer_surface_v1_destroy(reg->surface);
    if (reg && reg->manager) {
        if (zwlr_layer_shell_v1_get_version(reg->manager) >= ZWLR_LAYER_SHELL_V1_DESTROY_SINCE_VERSION)
            zwlr_layer_shell_v1_destroy(reg->manager);
        else
            wl_proxy_destroy((struct wl_proxy *)reg->manager);
    }
    destroy_toplevel(s);
    wayland_drop_frame(s);
    if (s->wl_surf) { wl_surface_destroy(s->wl_surf); s->wl_surf = NULL; }
    release_wl_keyboard(s);
    release_wl_pointer(s);
    if (s->cur_mgr) { wp_cursor_shape_manager_v1_destroy(s->cur_mgr); s->cur_mgr = NULL; }
    s->cur_kind = UI_CURSOR_DEFAULT;
    s->ptr_serial = 0u;
    if (s->wl_seat) {
        if (s->wl_seat_ver >= 5u) wl_seat_release(s->wl_seat);
        else wl_seat_destroy(s->wl_seat);
        s->wl_seat = NULL;
    }
    s->wl_seat_ver = 0u;
    for (uint32_t i = 0; i < s->out_n; i++) drop_output(s, i);
    s->out_n = 0;
    s->active_out = 0;
    s->has_active_out = false;
    if (s->deco_mgr) { zxdg_decoration_manager_v1_destroy(s->deco_mgr); s->deco_mgr = NULL; }
    if (s->xdg_base) { xdg_wm_base_destroy(s->xdg_base); s->xdg_base = NULL; }
    if (s->wl_comp) { wl_compositor_destroy(s->wl_comp); s->wl_comp = NULL; }
    s->wl_comp_ver = 0u;
    s->wl_buffer_scale = 0;
    s->wl_scale_pending = false;
    if (s->wl_reg) { wl_registry_destroy(s->wl_reg); s->wl_reg = NULL; }
    free(reg);
    if (s->wl_dpy) { wl_display_disconnect(s->wl_dpy); s->wl_dpy = NULL; }
    if (s->xkb_st) { xkb_state_unref(s->xkb_st); s->xkb_st = NULL; }
    if (s->xkb_map) { xkb_keymap_unref(s->xkb_map); s->xkb_map = NULL; }
    s->configured = false;
    s->rep_active = false;
}

UI_LINUX_INTERNAL bool open_wayland(LinuxShell *s) {
    uint32_t init_w = s->w_pt, init_h = s->h_pt;
    int32_t init_rate = s->rep_rate, init_delay = s->rep_delay_ms;
    s->wl_dpy = wl_display_connect(NULL);
    if (!s->wl_dpy) return false;
    (void)wl_clip_acquire(s);
    s->wl_reg = wl_display_get_registry(s->wl_dpy);
    if (!s->wl_reg) goto fail;
    WaylandRegistry *reg = calloc(1, sizeof(*reg));
    if (!reg) goto fail;
    reg->shell = s;
    if (wl_registry_add_listener(s->wl_reg, &reg_l, reg) < 0) { free(reg); goto fail; }
    if (wl_display_roundtrip(s->wl_dpy) < 0 || wl_display_roundtrip(s->wl_dpy) < 0) goto fail;
    if (!s->wl_comp || (!reg->manager && !s->xdg_base)) goto fail;
    int32_t sc = 1;
    if (s->wl_comp_ver >= 3u) {
        for (uint32_t i = 0; i < s->out_n; i++) if (s->out_scale[i] > sc) sc = s->out_scale[i];
        if (sc > 4) sc = 4;
    }
    s->scale = (float)sc;
    s->wl_buffer_scale = 1;

    s->wl_surf = wl_compositor_create_surface(s->wl_comp);
    if (!s->wl_surf) goto fail;
    wl_surface_add_listener(s->wl_surf, &wl_surf_l, s);
    if (s->wl_comp_ver >= 3u) {
        wl_surface_set_buffer_scale(s->wl_surf, sc);
        s->wl_buffer_scale = sc;
    }
    app_id_of(s->title, reg->app_id, sizeof(reg->app_id));
    if (reg->manager) {
        reg->request = has_staged_layer ? staged_layer : (LayerRequest){
            .layer = s->is_overlay ? ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY : ZWLR_LAYER_SHELL_V1_LAYER_TOP,
            .keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND,
            .output = UINT32_MAX,
        };
        uint32_t index = reg->request.output;
        struct wl_output *output = index < s->out_n ? s->wl_out[index] : NULL;
        reg->surface = zwlr_layer_shell_v1_get_layer_surface(reg->manager, s->wl_surf,
            output, reg->request.layer, reg->app_id);
        if (!reg->surface || zwlr_layer_surface_v1_add_listener(reg->surface, &layer_l, s) < 0) goto fail;
        layer_apply(s, reg);
    } else if (!create_toplevel(s, reg->app_id)) {
        goto fail;
    }
#if UI_LINUX_HAS_TEXT_INPUT
    if (!s->no_key && s->ti_mgr && s->wl_seat) {
        s->ti = zwp_text_input_manager_v3_get_text_input(s->ti_mgr, s->wl_seat);
        if (s->ti) zwp_text_input_v3_add_listener(s->ti, &ti_l, s);
    }
#endif
    if (s->ignores_mouse) {
        struct wl_region *empty = wl_compositor_create_region(s->wl_comp);
        if (empty) {
            wl_surface_set_input_region(s->wl_surf, empty);
            wl_region_destroy(empty);
        }
    }
    wl_surface_commit(s->wl_surf);
    for (int i = 0; i < 50 && !s->configured; i++) {
        if (wl_display_roundtrip(s->wl_dpy) < 0 || reg->closed) goto fail;
    }
    if (!s->configured) goto fail;
    float es = effective_scale(s);
    uint32_t gw = s->w_pt, gh = s->h_pt;
    ui_linux_wayland_gpu_dims(s, es, &gw, &gh, &es);
    UiSurface sd = { .kind = UI_SURFACE_WAYLAND, .display = s->wl_dpy, .wl_surface = s->wl_surf };
    s->gpu = ui_gpu_create(&sd, gw, gh, es);
    if (!s->gpu) goto fail;
    s->kind = UI_SURFACE_WAYLAND;
    // The size above assumed the largest limit; a smaller one can break its fit to buffer_scale.
    // Re-check without eagerly configuring the swapchain when (gw, gh, es) did not change.
    if (ui_gpu_max_dim(s->gpu) < UI_MAX_IMAGE_DIM) {
        float es2 = effective_scale(s);
        uint32_t gw2 = s->w_pt, gh2 = s->h_pt;
        ui_linux_wayland_gpu_dims(s, es2, &gw2, &gh2, &es2);
        if (gw2 != gw || gh2 != gh || es2 != es) ui_gpu_resize(s->gpu, gw2, gh2, es2);
    }
    return true;
fail:
    teardown_wayland(s);
    s->w_pt = init_w;
    s->h_pt = init_h;
    s->fullscreen = false;
    s->focused = false;
    s->rep_rate = init_rate;
    s->rep_delay_ms = init_delay;
    pthread_mutex_lock(&s->mu);
    s->head = 0u;
    s->tail = 0u;
    pthread_mutex_unlock(&s->mu);
    return false;
}

// Waits for compositor input; false when the connection is gone and will never answer again.
UI_LINUX_INTERNAL bool wayland_wait(LinuxShell *s, uint64_t host, int timeout) {
    // Read through prepare_read so no other reader of this display can lose an event.
    int spins = 0;
    while (wl_display_prepare_read(s->wl_dpy) != 0) {
        if (wl_display_dispatch_pending(s->wl_dpy) < 0) return false;
        if (++spins > 32) return true;
    }
    short wl_events = POLLIN;
    if (wl_display_flush(s->wl_dpy) < 0) {
        if (errno != EAGAIN) {
            wl_display_cancel_read(s->wl_dpy);
            return false;
        }
        wl_events |= POLLOUT;
    }
    struct pollfd display = { .fd = wl_display_get_fd(s->wl_dpy), .events = wl_events };
    int n = ui_linux_poll_fds(s, host, &display, timeout);
    if (n < 0) {
        wl_display_cancel_read(s->wl_dpy);
        return errno == EINTR;
    }
    if (n > 0 && (display.revents & POLLIN)) return wl_display_read_events(s->wl_dpy) >= 0;
    wl_display_cancel_read(s->wl_dpy);
    // A hung-up display reports readable forever: the caller quits instead of polling it again.
    return n == 0 || !(display.revents & (POLLHUP | POLLERR | POLLNVAL));
}

UI_LINUX_INTERNAL void wayland_dispatch_pending(LinuxShell *s) {
    if (wl_display_dispatch_pending(s->wl_dpy) < 0 || wl_display_get_error(s->wl_dpy) != 0) shell_die(s);
    else if (wl_display_flush(s->wl_dpy) < 0 && errno != EAGAIN) shell_die(s);
}

static void frame_done(void *d, struct wl_callback *cb, uint32_t t) {
    (void)t;
    LinuxShell *s = d;
    wl_callback_destroy(cb);
    if (s->frame_cb == cb) s->frame_cb = NULL;
    if (!s->frame_skipped) return;
    s->frame_skipped = false;
    // The host counts a skipped frame as shown; only a resize makes it paint again.
    ui_linux_request_repaint(s);
}
static const struct wl_callback_listener frame_l = { .done = frame_done };

// Asks to be told when the compositor has shown the next commit.
UI_LINUX_INTERNAL void wayland_request_frame(LinuxShell *s) {
    if (s->is_panel && !s->xdg_top) {
        WaylandRegistry *reg = wayland_registry(s);
        if (reg && reg->surface) layer_size(s, reg, false);
    }
    s->frame_cb = wl_surface_frame(s->wl_surf);
    if (s->frame_cb) wl_callback_add_listener(s->frame_cb, &frame_l, s);
}

UI_LINUX_INTERNAL void wayland_drop_frame(LinuxShell *s) {
    if (s->frame_cb) wl_callback_destroy(s->frame_cb);
    s->frame_cb = NULL;
    s->frame_skipped = false;
}

// True once the compositor has shown the last frame. A visible window waits here for its next
// refresh. A hidden one is never shown, and acquiring a buffer for it would block without
// answering pings, so its frames are skipped until frame_done.
UI_LINUX_INTERNAL bool wayland_frame_ready(LinuxShell *s) {
    if (atomic_load_explicit(&s->dead, memory_order_acquire) || ui_shell_core_is_closing(&s->core)) return false;
    uint64_t deadline = mono_ns() + WL_FRAME_WAIT_NS;
    while (s->frame_cb && !s->frame_skipped) {
        uint64_t now = mono_ns();
        if (now >= deadline) {
            s->frame_skipped = true;
        } else if (!wayland_wait(s, 0, (int)((deadline - now) / 1000000uLL) + 1)) {
            shell_die(s);
            return false;
        } else if (atomic_load_explicit(&s->dead, memory_order_acquire) || ui_shell_core_is_closing(&s->core)) {
            return false;
        } else {
            wayland_dispatch_pending(s);
            if (atomic_load_explicit(&s->dead, memory_order_acquire) || ui_shell_core_is_closing(&s->core)) return false;
        }
    }
    return !s->frame_cb && !atomic_load_explicit(&s->dead, memory_order_acquire) && !ui_shell_core_is_closing(&s->core);
}

UI_LINUX_INTERNAL uint64_t wayland_set_visible(LinuxShell *s) {
    WaylandRegistry *reg = wayland_registry(s);
    if (!ui_shell_core_is_visible(&s->core)) {
        // Let the last presentation finish before unmapping. Otherwise the
        // Vulkan FIFO can wait forever for its frame callback on remap.
        // A window no output shows gets no callback: its swapchain cannot be used again.
        if (!wayland_frame_ready(s)) ui_gpu_retire_swapchain(s->gpu);
        if (s->dead) return 0;
        wayland_drop_frame(s);
        if (s->ptr_inside) pointer_left(s);
        // Unmapping resets the toplevel and voids any configure still on its way: acking one would
        // be a fatal error, so drop the object it is addressed to. Showing makes a new one.
        destroy_toplevel(s);
        wl_surface_attach(s->wl_surf, NULL, 0, 0);
        wl_surface_commit(s->wl_surf);
        if (wl_display_flush(s->wl_dpy) < 0 && errno != EAGAIN) { shell_die(s); return 0; }
        s->configured = false;
    } else if (!s->configured) {
        // Unmapping resets all layer state and hiding destroyed the toplevel. Replay the one or
        // recreate the other before the empty remap commit.
        if (!reg) goto fail;
        if (reg->surface) layer_apply(s, reg);
        else if (!create_toplevel(s, reg->app_id)) goto fail;
        wl_surface_commit(s->wl_surf);
        for (int i = 0; i < 50 && !s->configured; i++) {
            if (wl_display_roundtrip(s->wl_dpy) < 0 || s->dead) { shell_die(s); goto fail; }
        }
        if (!s->configured) goto fail;
    }
    return 1;
fail:
    ui_shell_core_set_visible(&s->core, false);
    destroy_toplevel(s);
    if (!s->dead && s->wl_dpy && wl_display_flush(s->wl_dpy) < 0 && errno != EAGAIN) shell_die(s);
    return 0;
}

UI_LINUX_INTERNAL void wayland_set_title(LinuxShell *s) {
    if (!s || !s->xdg_top) return;
    xdg_toplevel_set_title(s->xdg_top, s->title);
    if (s->wl_dpy && wl_display_flush(s->wl_dpy) < 0 && errno != EAGAIN) shell_die(s);
}

UI_LINUX_INTERNAL uint64_t wayland_toggle_fullscreen(LinuxShell *s) {
    if (s->dead || !s->xdg_base) return 0;
    // A shown window leaves the state it is in, so a refused request can be made again. A hidden one
    // has no toplevel: showing it asks for the state kept here.
    s->fullscreen = s->xdg_top ? !s->acked_full : !s->fullscreen;
    if (!s->xdg_top) return 1;
    if (s->fullscreen) xdg_toplevel_set_fullscreen(s->xdg_top, NULL);
    else xdg_toplevel_unset_fullscreen(s->xdg_top);
    wl_display_flush(s->wl_dpy);
    return 1;
}

static bool wayland_transform_swaps_axes(int32_t tr) {
    switch (tr) {
        case WL_OUTPUT_TRANSFORM_90:
        case WL_OUTPUT_TRANSFORM_270:
        case WL_OUTPUT_TRANSFORM_FLIPPED_90:
        case WL_OUTPUT_TRANSFORM_FLIPPED_270:
            return true;
        default:
            return false;
    }
}

UI_LINUX_INTERNAL uint64_t fill_wayland_display(const LinuxShell *s, UiDisplayMetrics *out) {
    if (s->out_n == 0) return 0u;
    uint32_t idx = (s->has_active_out && s->active_out < s->out_n) ? s->active_out : 0u;
    if (s->out_w_px[idx] <= 0 || s->out_h_px[idx] <= 0) {
        bool found = false;
        for (uint32_t i = 0; i < s->out_n; i++) {
            if (s->out_w_px[i] > 0 && s->out_h_px[i] > 0) { idx = i; found = true; break; }
        }
        if (!found) return 0u;
    }
    int32_t w_px = s->out_w_px[idx];
    int32_t h_px = s->out_h_px[idx];
    if (wayland_transform_swaps_axes(s->out_transform[idx])) {
        int32_t tmp = w_px;
        w_px = h_px;
        h_px = tmp;
    }
    float sc = s->out_scale[idx] > 0 ? (float)s->out_scale[idx] : 1.0f;
    float w_pt = (float)w_px / sc;
    float h_pt = (float)h_px / sc;
    memset(out, 0, sizeof(*out));
    blood_f32x4 fr = { (float)s->out_x[idx], (float)s->out_y[idx], w_pt, h_pt };
    out->frame = fr;
    out->visible = fr;
    out->safe_insets = (blood_f32x4){ 0.0f, 0.0f, 0.0f, 0.0f };
    out->scale = sc;
    out->flags = UI_DISPLAY_TOP_LEFT_ORIGIN | (idx == 0u ? UI_DISPLAY_IS_PRIMARY : 0u);
    return 1u;
}

#if UI_LINUX_HAS_TEXT_INPUT
UI_LINUX_INTERNAL uint64_t wayland_sync_ime_cursor(LinuxShell *s, UiImeCursor next) {
    if (!s->ti) return 0u;
    if (next.active != 0u) {
        float ui_sc = ui_scale_of(s);
        zwp_text_input_v3_enable(s->ti);
        float cx = isfinite(next.x) ? fminf(fmaxf(next.x * ui_sc, -1000000.0f), 1000000.0f) : 0.0f;
        float cy = isfinite(next.y) ? fminf(fmaxf(next.y * ui_sc, -1000000.0f), 1000000.0f) : 0.0f;
        float cw_in = (isfinite(next.w) && next.w > 0.0f) ? next.w : 1.0f;
        float ch_in = (isfinite(next.h) && next.h > 0.0f) ? next.h : 16.0f;
        float cw = fminf(fmaxf(cw_in * ui_sc, 1.0f), 1000000.0f);
        float ch = fminf(fmaxf(ch_in * ui_sc, 1.0f), 1000000.0f);
        zwp_text_input_v3_set_cursor_rectangle(
            s->ti,
            (int32_t)lroundf(cx), (int32_t)lroundf(cy), (int32_t)lroundf(cw), (int32_t)lroundf(ch)
        );
    } else {
        zwp_text_input_v3_disable(s->ti);
    }
    zwp_text_input_v3_commit(s->ti);
    if (s->wl_dpy) wl_display_flush(s->wl_dpy);
    return 1u;
}
#endif

UI_LINUX_INTERNAL uint64_t wayland_clipboard_write(LinuxShell *s, const uint8_t *text, size_t nbytes) {
    if (!s || !s->wl_dpy || (nbytes > 0u && !text) || nbytes > WL_CLIP_MAX) return 0uLL;
    if (wl_display_get_error(s->wl_dpy) != 0) { shell_die(s); return 0uLL; }
    WlClipState *cs = wl_clip_find(s);
    if (!cs) cs = wl_clip_acquire(s);
    if (!cs) return 0uLL;
    if (nbytes == 0u) {
        ui_linux_scrub(cs->buf, cs->len);
        free(cs->buf);
        cs->buf = NULL;
        cs->len = 0u;
        cs->owns_sel = false;
        cs->has_local = false;
        wl_clip_clear_pend(cs);
        bool submitted = false;
        if (cs->dev && cs->has_serial) {
            wl_data_device_set_selection(cs->dev, NULL, cs->last_serial);
            submitted = true;
        }
        if (cs->src) {
            wl_data_source_destroy(cs->src);
            cs->src = NULL;
            submitted = true;
        }
        if (!submitted) return 0uLL;
        if (wl_display_flush(s->wl_dpy) < 0 && errno != EAGAIN) {
            shell_die(s);
            return 0uLL;
        }
        cs->has_local = true;
        return 1uLL;
    }
    uint8_t *dup = malloc(nbytes);
    if (!dup) return 0uLL;
    memcpy(dup, text, nbytes);
    free(cs->buf);
    cs->buf = dup;
    cs->len = nbytes;
    cs->has_local = true;
    wl_clip_clear_pend(cs);
    if (cs->mgr && cs->dev && cs->has_serial) {
        struct wl_data_source *nsrc = wl_data_device_manager_create_data_source(cs->mgr);
        if (nsrc) {
            wl_data_source_add_listener(nsrc, &wl_clip_ds_l, cs);
            wl_data_source_offer(nsrc, "text/plain;charset=utf-8");
            wl_data_source_offer(nsrc, "UTF8_STRING");
            wl_data_source_offer(nsrc, "text/plain");
            struct wl_data_source *old = cs->src;
            cs->src = nsrc;
            cs->owns_sel = true;
            wl_data_device_set_selection(cs->dev, nsrc, cs->last_serial);
            if (old) wl_data_source_destroy(old);
            if (wl_display_flush(s->wl_dpy) < 0 && errno != EAGAIN) shell_die(s);
        }
    }
    return 1uLL;
}

UI_LINUX_INTERNAL uint64_t wayland_clipboard_read(LinuxShell *s, uint8_t *out, uint64_t cap) {
    if (!s || !s->wl_dpy) return 0uLL;
    if (wl_display_get_error(s->wl_dpy) != 0) { shell_die(s); return 0uLL; }
    WlClipState *cs = wl_clip_find(s);
    if (!cs) return 0uLL;
    if (wl_display_dispatch_pending(s->wl_dpy) < 0 || !wayland_wait(s, 0, 0) || wl_display_dispatch_pending(s->wl_dpy) < 0) {
        shell_die(s);
        return 0uLL;
    }
    if (cs->owns_sel || cs->has_local) return wl_clip_copy_out(cs->buf, cs->len, out, cap);
    if (out && cap > 0uLL && cs->pend && cs->pend_len > 0u) {
        bool fresh = (mono_ns() - cs->pend_ns) <= WL_CLIP_PEND_TTL_NS;
        uint64_t ret = fresh ? wl_clip_copy_out(cs->pend, cs->pend_len, out, cap) : 0uLL;
        wl_clip_clear_pend(cs);
        if (fresh) return ret;
    } else if (cs->pend) {
        wl_clip_clear_pend(cs);
    }
    if (!cs->sel_offer || cs->sel_mime[0] == '\0') return 0uLL;
    int fds[2];
    if (pipe(fds) != 0) return 0uLL;
    int rfl = fcntl(fds[0], F_GETFL, 0);
    if (rfl >= 0) (void)fcntl(fds[0], F_SETFL, rfl | O_NONBLOCK);
    for (int i = 0; i < 2; i++) {
        int fdfl = fcntl(fds[i], F_GETFD, 0);
        if (fdfl >= 0) (void)fcntl(fds[i], F_SETFD, fdfl | FD_CLOEXEC);
    }
    wl_data_offer_receive(cs->sel_offer, cs->sel_mime, fds[1]);
    close(fds[1]);
    if (!wl_clip_flush_receive(s, fds[0])) return 0uLL;
    size_t got_len = 0u;
    uint8_t *tmp = wl_clip_read_fd(fds[0], &got_len);
    close(fds[0]);
    if (!tmp || got_len == 0u) {
        free(tmp);
        return 0uLL;
    }
    if (!out || cap == 0uLL) {
        cs->pend = tmp;
        cs->pend_len = got_len;
        cs->pend_ns = mono_ns();
        return (uint64_t)got_len;
    }
    uint64_t ret = wl_clip_copy_out(tmp, got_len, out, cap);
    free(tmp);
    return ret;
}

#else
typedef int ui_linux_wayland_stub_t;
#endif
