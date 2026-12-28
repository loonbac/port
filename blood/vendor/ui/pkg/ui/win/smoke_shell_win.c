// Live empirical judge for Blood's Windows native shell (pkg/ui/win/shell_win.c + uia_win.c):
// Exercises all 43 blood_ui_* exports, offscreen D3D12 present & readback, DirectWrite text
// measurement, IMM32 cursor, C23 UI Automation COM provider (QueryInterface / GetPropertyValue /
// Navigate / ElementProviderFromPoint / GetFocus / IInvokeProvider::Invoke / SetFocus),
// synthetic VK_* -> UI_KEY_* + WM_CHAR UTF-16 surrogate pairs, Win32 Clipboard UTF-8 round-trip,
// cross-thread zero-polling wake (PostMessageW / wake event), live hidden Win32 + DirectComposition
// + DWM window lifecycle, and zero leaked Win32 handles (d3d12_errs=0).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <windows.h>
#include <dwmapi.h>
#include <objbase.h>
#include <oleauto.h>
#define __UIA_OtherConstants_MODULE_DEFINED__
#include <uiautomationcore.h>
#include <math.h>

#define UI_UIA_InvokePatternId               10000
#define UI_UIA_ControlTypePropertyId         30003
#define UI_UIA_NamePropertyId                30005
#define UI_UIA_HasKeyboardFocusPropertyId    30008
#define UI_UIA_IsKeyboardFocusablePropertyId 30009
#define UI_UIA_PositionInSetPropertyId       30152
#define UI_UIA_SizeOfSetPropertyId           30153
#define UI_UIA_ButtonControlTypeId           50000
#define UI_UIA_WindowControlTypeId           50032
#define UI_UIA_E_ELEMENTNOTENABLED           ((HRESULT)0x80040200L)
#define UI_UIA_E_ELEMENTNOTAVAILABLE         ((HRESULT)0x80040201L)
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "../ui_inbox.h"
#include "ui_win.h"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

static const GUID TEST_IID_IUnknown =
    { 0x00000000u, 0x0000u, 0x0000u, { 0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u } };
static const GUID TEST_IID_Simple =
    { 0xD6DD68D1u, 0x86FDu, 0x4332u, { 0x86u, 0x66u, 0x9Au, 0xBEu, 0xDEu, 0xA2u, 0xD2u, 0x4Cu } };
static const GUID TEST_IID_Fragment =
    { 0xF7063DA8u, 0x8359u, 0x439Cu, { 0x92u, 0x97u, 0xBBu, 0xC5u, 0x29u, 0x9Au, 0x7Du, 0x87u } };
static const GUID TEST_IID_FragmentRoot =
    { 0x620CE2A5u, 0xAB8Fu, 0x40A9u, { 0x86u, 0xCBu, 0xDEu, 0x3Cu, 0x75u, 0x59u, 0x9Bu, 0x58u } };
static const GUID TEST_IID_Invoke =
    { 0x54FCB24Bu, 0xE18Eu, 0x47A2u, { 0xB4u, 0xD3u, 0xECu, 0xCBu, 0xE7u, 0x75u, 0x99u, 0xA2u } };

static float srgb_to_lin(uint8_t c) {
    float s = (float)c / 255.0f;
    return s <= 0.04045f ? s / 12.92f : powf((s + 0.055f) / 1.055f, 2.4f);
}

static QuadInst make_quad(float x, float y, float w, float h, uint8_t r, uint8_t g, uint8_t b) {
    QuadInst q;
    memset(&q, 0, sizeof(q));
    q.rect = (blood_f32x4){ x, y, w, h };
    q.fill = ui_f16x4(srgb_to_lin(r), srgb_to_lin(g), srgb_to_lin(b), 1.0f);
    return q;
}

typedef struct WakeArgs {
    uint64_t host;
    DWORD    delay_ms;
} WakeArgs;

static DWORD WINAPI wake_thread_proc(LPVOID param) {
    WakeArgs *wa = (WakeArgs *)param;
    Sleep(wa->delay_ms);
    (void)blood_ui_post_event(wa->host, 1uLL, 0uLL, 77, 88);
    (void)ui_win_post_wake(wa->host);
    return 0u;
}

typedef struct CloseThreadArgs {
    uint64_t host;
    uint64_t ret;
    DWORD    err;
} CloseThreadArgs;

static DWORD WINAPI close_thread_proc(LPVOID param) {
    CloseThreadArgs *ca = (CloseThreadArgs *)param;
    SetLastError(0u);
    ca->ret = blood_ui_close(ca->host);
    ca->err = GetLastError();
    return 0u;
}

typedef struct AdoptThreadArgs {
    uint64_t host;
    uint64_t ret;
    DWORD    err;
} AdoptThreadArgs;

static DWORD WINAPI adopt_thread_proc(LPVOID param) {
    AdoptThreadArgs *aa = (AdoptThreadArgs *)param;
    SetLastError(0u);
    aa->ret = blood_ui_adopt(aa->host);
    aa->err = GetLastError();
    return 0u;
}

typedef struct HeadlessXferArgs {
    uint64_t  host;
    uint64_t  adopted;
    uint64_t  polled;
    uint64_t  close_ret;
    HostEvent evs[4];
} HeadlessXferArgs;

static DWORD WINAPI headless_xfer_thread_proc(LPVOID param) {
    HeadlessXferArgs *ha = (HeadlessXferArgs *)param;
    ha->adopted = blood_ui_adopt(ha->host);
    ha->polled = blood_ui_poll(ha->host, 0uLL, ha->evs, 4uLL);
    ha->close_ret = blood_ui_close(ha->host);
    return 0u;
}

typedef struct LiveProbe {
    uint64_t calls;
    uint64_t host;
    int32_t  last_a;
    int32_t  last_b;
    bool     reentry_blocked;
} LiveProbe;

static uint64_t live_cb_probe(uint64_t target_host, const HostEvent *ev, uint64_t ctx) {
    LiveProbe *lp = (LiveProbe *)(uintptr_t)ctx;
    lp->calls++;
    lp->last_a = ev->a;
    lp->last_b = ev->b;
    HostEvent dummy = { 0 };
    uint64_t r1 = blood_ui_poll(target_host, 0uLL, &dummy, 1uLL);
    uint64_t r2 = blood_ui_poll_live(target_host, 0uLL, &dummy, 1uLL, live_cb_probe, ctx);
    if (r1 != 0uLL || r2 != 0uLL) lp->reentry_blocked = false;
    return 1uLL;
}

typedef struct CloseProbe {
    uint64_t calls;
} CloseProbe;

static uint64_t live_cb_close(uint64_t target_host, const HostEvent *ev, uint64_t ctx) {
    CloseProbe *cp = (CloseProbe *)(uintptr_t)ctx;
    if (ev->kind == 2u) cp->calls++;
    (void)blood_ui_close(target_host);
    return 1uLL;
}

typedef struct WmSizeProbe {
    uint64_t calls;
    uint64_t target;
    int32_t  last_a;
    int32_t  last_b;
    bool     toggle_blocked;
    bool     reentry_ok;
    bool     close_target;
    HWND     watched_hwnd;
    bool     capture_hwnd;
    bool     closed_still_window;
    bool     send_second_wm_close;
    bool     second_close_consumed;
} WmSizeProbe;

static uint64_t live_cb_wm_size(uint64_t target_host, const HostEvent *ev, uint64_t ctx) {
    WmSizeProbe *sp = (WmSizeProbe *)(uintptr_t)ctx;
    sp->calls++;
    sp->target = target_host;
    sp->last_a = ev->a;
    sp->last_b = ev->b;
    HostEvent dummy = { 0 };
    uint64_t r1 = blood_ui_poll(target_host, 0uLL, &dummy, 1uLL);
    uint64_t r2 = blood_ui_poll_live(target_host, 0uLL, &dummy, 1uLL, live_cb_wm_size, ctx);
    uint64_t tf = blood_ui_toggle_fullscreen(target_host);
    sp->toggle_blocked = (tf == 0uLL);
    if (r1 != 0uLL || r2 != 0uLL || tf != 0uLL) sp->reentry_ok = false;
    if (sp->capture_hwnd && sp->watched_hwnd == NULL) {
        sp->watched_hwnd = (HWND)ui_win_hwnd_for_host(target_host);
    }
    if (sp->close_target) {
        (void)blood_ui_close(target_host);
        if (sp->send_second_wm_close && sp->watched_hwnd != NULL) {
            sp->second_close_consumed = (SendMessageW(sp->watched_hwnd, WM_CLOSE, 0u, 0) == 0);
        }
        if (sp->watched_hwnd != NULL) {
            sp->closed_still_window = (IsWindow(sp->watched_hwnd) != FALSE);
        }
    }
    return 1uLL;
}

typedef struct OpenCloseCtx {
    WmSizeProbe *probe;
    uint64_t     opened;
    bool         timer_fired;
    bool         hook_fired;
    bool         alive_after_wm_size;
    bool         gone_after_open;
} OpenCloseCtx;

static OpenCloseCtx *g_open_close_ctx = NULL;

static LRESULT CALLBACK show_window_size_hook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && lp != 0 && g_open_close_ctx && !g_open_close_ctx->hook_fired) {
        const CWPSTRUCT *cwp = (const CWPSTRUCT *)lp;
        if (cwp->message == WM_SHOWWINDOW && cwp->wParam != 0) {
            wchar_t cls[32] = { 0 };
            if (GetClassNameW(cwp->hwnd, cls, 32) == 0 || wcscmp(cls, L"BloodUiWindowClass") != 0) {
                return CallNextHookEx(NULL, code, wp, lp);
            }
            g_open_close_ctx->hook_fired = true;
            if (g_open_close_ctx->probe && g_open_close_ctx->probe->calls == 0uLL) {
                (void)SendMessageW(cwp->hwnd, WM_SIZE, (WPARAM)SIZE_RESTORED, MAKELPARAM(220, 140));
            }
            // WM_SIZE's wndproc borrow has already exited; blood_ui_open's scoped borrow
            // must keep the HWND alive until ShowWindow returns and blood_ui_open exits.
            if (g_open_close_ctx->probe && g_open_close_ctx->probe->watched_hwnd == cwp->hwnd) {
                g_open_close_ctx->alive_after_wm_size = (IsWindow(cwp->hwnd) != FALSE);
            }
        }
    }
    return CallNextHookEx(NULL, code, wp, lp);
}

static VOID CALLBACK open_visible_timer_proc(HWND hw_unused, UINT msg_unused, UINT_PTR id_ev, DWORD time_unused) {
    (void)hw_unused; (void)msg_unused; (void)time_unused;
    (void)KillTimer(NULL, id_ev);
    OpenCloseCtx *oc = g_open_close_ctx;
    if (!oc || oc->timer_fired) return;
    oc->timer_fired = true;
    static const uint8_t vis_title[] = "Blood Open Close";
    HHOOK hk = SetWindowsHookExW(WH_CALLWNDPROC, show_window_size_hook, NULL, GetCurrentThreadId());
    oc->opened = blood_ui_open(
        200uLL, 120uLL, vis_title, sizeof(vis_title) - 1u,
        UI_WINDOW_STANDARD | UI_WINDOW_NO_KEY
    );
    if (hk) (void)UnhookWindowsHookEx(hk);
    if (oc->probe && oc->probe->watched_hwnd != NULL) {
        oc->gone_after_open = (IsWindow(oc->probe->watched_hwnd) == FALSE);
    }
    if (oc->opened != 0uLL) (void)blood_ui_close(oc->opened);
}

// -----------------------------------------------------------------------------
// 1. Offscreen shell lifecycle, all 43 blood_ui_* symbols, cross-thread wake,
//    live-resize callback, ABA safety & zero leaked handles
// -----------------------------------------------------------------------------
static bool test_offscreen_shell_and_43_symbols(void) {
    uint64_t caps = blood_ui_capabilities();
    bool caps_ok = (caps == UI_CAP_WIN_ALL)
        && ((caps & UI_CAP_TRIS) != 0uLL)
        && ((caps & UI_CAP_GLASS) == 0uLL)
        && ((caps & UI_CAP_HOTKEYS) != 0uLL)
        && ((caps & UI_CAP_EXTERNAL_TEX) != 0uLL)
        && ((caps & UI_CAP_UI_SCALE) != 0uLL)
        && ((caps & UI_CAP_PANEL_ORIGIN) != 0uLL)
        && ((caps & UI_CAP_LAYER_OVERLAY) != 0uLL)
        && ((caps & UI_CAP_SCREEN_SHARE_PRIV) != 0uLL)
        && ((caps & UI_CAP_A11Y) != 0uLL)
        && ((caps & UI_CAP_IME) != 0uLL)
        && ((caps & (UI_CAP_HAPTICS | UI_CAP_DOCK_ICON | UI_CAP_HIDE_TO_APP)) == 0uLL);

    static const uint8_t title[] = "Blood Win Shell Smoke";
    uint64_t host = blood_ui_open(
        320uLL, 200uLL, title, sizeof(title) - 1u,
        UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_SCALE_1X
    );
    if (host == 0uLL) {
        fprintf(stderr, "smoke_shell_win[offscreen]: blood_ui_open failed\n");
        return false;
    }

    // Exercise present + readback + measure_text + font + image + external + glass + IME + a11y.
    QuadInst quads[2];
    quads[0] = make_quad(0.0f, 0.0f, 320.0f, 200.0f, 20u, 22u, 26u);
    quads[1] = make_quad(20.0f, 20.0f, 80.0f, 60.0f, 225u, 45u, 35u);
    (void)blood_ui_present_frame(
        host, quads, 2uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL,
        NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, UI_PRESENT_OFFSCREEN | 2uLL, 0uLL
    );

    uint64_t dims = blood_ui_read_pixels(host, NULL, 0uLL);
    size_t nbytes = 320u * 200u * 4u;
    uint8_t *bgra = calloc(1u, nbytes);
    uint64_t got = bgra ? blood_ui_read_pixels(host, bgra, nbytes) : 0uLL;
    bool px_ok = false;
    if (dims == ((320uLL << 32) | 200uLL) && got == nbytes) {
        const uint8_t *p = bgra + (40u * 320u + 50u) * 4u;
        px_ok = (p[2] > 210u && p[1] < 60u && p[0] < 50u && p[3] == 255u);
    }
    free(bgra);

    static const uint8_t sample_txt[] = "Hello DirectWrite";
    float w_txt = blood_ui_measure_text(host, sample_txt, sizeof(sample_txt) - 1u, 15.0f, 0uLL, NULL, 0uLL);
    bool text_ok = isfinite(w_txt) && w_txt > 50.0f && w_txt < 400.0f;

    static const uint8_t font_spec[] = "Segoe UI";
    static const uint8_t font_reg_spec[] = "Consolas";
    static const uint8_t font_ps_spec[] = "Consolas-Italic";
    static const uint8_t font_ps_bi_spec[] = "Consolas-BoldItalic";
    static const uint8_t font_miss[] = "BloodNoSuchFont-Italic";
    bool font_ok = (blood_ui_font(host, UI_FACE_USER, font_spec, sizeof(font_spec) - 1u, 0uLL) == 1uLL)
                && (blood_ui_font(host, UI_FACE_USER + 1u, font_ps_spec, sizeof(font_ps_spec) - 1u, 0uLL) == 1uLL)
                && (blood_ui_font(host, UI_FACE_USER + 2u, font_miss, sizeof(font_miss) - 1u, 0uLL) == 0uLL);
    {
        // Confirm Consolas-Italic resolves to DWRITE_FONT_STYLE_ITALIC (2) and shapes a distinct
        // italic glyph bitmap (verifying MapCharacters receives slot->style rather than upright).
        UiText *t_reg = ui_text_create(1.0f);
        UiText *t_ital = ui_text_create(1.0f);
        bool italic_ok = false;
        if (t_reg && t_ital) {
            bool reg_ok = ui_text_register_face(t_reg, UI_FACE_USER, font_reg_spec, sizeof(font_reg_spec) - 1u, 0u)
                       && (ui_text_face_style(t_reg, UI_FACE_USER) == 0u)
                       && ui_text_register_face(t_reg, UI_FACE_USER + 1u, font_ps_bi_spec, sizeof(font_ps_bi_spec) - 1u, 0u)
                       && (ui_text_face_style(t_reg, UI_FACE_USER + 1u) == 2u)
                       && !ui_text_register_face(t_reg, UI_FACE_USER + 2u, font_miss, sizeof(font_miss) - 1u, 0u)
                       && (ui_text_face_style(t_reg, UI_FACE_USER + 2u) == UINT32_MAX);
            bool it_ok = ui_text_register_face(t_ital, UI_FACE_USER, font_ps_spec, sizeof(font_ps_spec) - 1u, 0u)
                      && (ui_text_face_style(t_ital, UI_FACE_USER) == 2u);
            if (reg_ok && it_ok) {
                ui_text_begin_frame(t_reg);
                ui_text_begin_frame(t_ital);
                static const uint8_t probe_ch[] = "f";
                TextRun tr;
                memset(&tr, 0, sizeof(tr));
                tr.rect = (blood_f32x4){ 0.0f, 0.0f, 64.0f, 32.0f };
                tr.byte_len = 1u;
                tr.size_milli = (uint16_t)(20u * 16u);
                tr.face = (uint8_t)UI_FACE_USER;
                tr.rgba[0] = 255u; tr.rgba[1] = 255u; tr.rgba[2] = 255u; tr.rgba[3] = 255u;
                GlyphInst g_reg[4], g_ital[4];
                ClipRect c_reg[4], c_ital[4];
                memset(c_reg, 0, sizeof(c_reg));
                memset(c_ital, 0, sizeof(c_ital));
                uint32_t cn_reg = 0u, cn_ital = 0u;
                uint32_t n_reg = ui_text_shape(t_reg, &tr, 1u, probe_ch, 1u, false, g_reg, 0u, 4u, c_reg, &cn_reg, 4u, 0u);
                uint32_t n_ital = ui_text_shape(t_ital, &tr, 1u, probe_ch, 1u, false, g_ital, 0u, 4u, c_ital, &cn_ital, 4u, 0u);
                const uint8_t *a_reg = ui_text_atlas(t_reg);
                const uint8_t *a_ital = ui_text_atlas(t_ital);
                size_t span = (size_t)UI_ATLAS_DIM * 64u;
                bool ital_nonzero = false;
                if (a_ital) {
                    for (size_t bi = 0u; bi < span; bi++) {
                        if (a_ital[bi] != 0u) { ital_nonzero = true; break; }
                    }
                }
                italic_ok = (n_reg == 1u && n_ital == 1u && a_reg && a_ital && ital_nonzero
                          && memcmp(a_reg, a_ital, span) != 0);
            }
        }
        if (t_reg) ui_text_destroy(t_reg);
        if (t_ital) ui_text_destroy(t_ital);
        font_ok = font_ok && italic_ok;
    }

    uint8_t px4[16] = { 255u, 0u, 0u, 255u, 0u, 255u, 0u, 255u, 0u, 0u, 255u, 255u, 255u, 255u, 255u, 255u };
    uint64_t img_id = blood_ui_image(host, 0uLL, px4, sizeof(px4), 2uLL, 2uLL);
    bool img_ok = (img_id > 0uLL) && (blood_ui_image_release(host, img_id) == 1uLL);
    bool ext_ok = (blood_ui_upload_external_pixels(host, 1uLL, px4, sizeof(px4), 2uLL, 2uLL, 8uLL, PixelOrder_Rgba8) == 1uLL)
               && (blood_ui_clear_external_texture(host, 1uLL) == 1uLL);

    GlassKnobs gk = { .glass_opacity = 0.8f, .frost_opacity = 0.4f, .style = GlassStyle_Regular, .appearance = GlassAppearance_Dark };
    bool glass_ok = blood_ui_set_glass(host, &gk, 1uLL) == 0uLL;
    bool lvl_ok = blood_ui_set_window_level(host, UI_WINDOW_LEVEL_FLOATING) == 1uLL;
    bool theme_ok = (blood_ui_set_theme(host, 0uLL) == 1uLL)
                 && (blood_ui_set_theme(host, 1uLL) == 1uLL)
                 && (blood_ui_set_theme(host, 2uLL) == 0uLL);
    bool hk_ok = (blood_ui_register_hotkey(host, 1uLL, 0x4BuLL, UI_MOD_CMD) == 1uLL)
              && (blood_ui_unregister_hotkey(host, 1uLL) == 1uLL);
    bool priv_ok = blood_ui_set_screen_share_private(host, 1uLL) == 1uLL;
    float xy[2] = { 0.0f, 0.0f };
    bool origin_ok = (blood_ui_set_panel_origin(host, 120.0f, 80.0f) == 1uLL)
                  && (blood_ui_panel_origin(host, xy, 2uLL) == 1uLL)
                  && fabsf(xy[0] - 120.0f) < 0.5f && fabsf(xy[1] - 80.0f) < 0.5f
                  && (blood_ui_panel_has_key_focus(host) == 1uLL);

    // Scale (including < 1.0f at 0.75x!), min size, logical size & live resize callback.
    bool scale_75_ok = false;
    if (blood_ui_set_ui_scale(host, 750uLL) == 1uLL && fabsf(blood_ui_ui_scale(host) - 0.75f) < 0.01f) {
        (void)blood_ui_present_frame(
            host, quads, 2uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL,
            NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, UI_PRESENT_OFFSCREEN | 2uLL, 0uLL
        );
        uint64_t dims75 = blood_ui_read_pixels(host, NULL, 0uLL);
        float w75 = blood_ui_measure_text(host, sample_txt, sizeof(sample_txt) - 1u, 15.0f, 0uLL, NULL, 0uLL);
        // At 1x backing scale * 0.75 ui_scale, 320x200 logical pt -> 240x150 physical px.
        size_t n75 = 240u * 150u * 4u;
        uint8_t *b75 = calloc(1u, n75);
        uint64_t g75 = b75 ? blood_ui_read_pixels(host, b75, n75) : 0uLL;
        bool p75_ok = false;
        if (dims75 == ((240uLL << 32) | 150uLL) && g75 == n75) {
            // Red quad at logical (20,20,80,60) -> physical (15,15,60,45); sample (37, 30)
            const uint8_t *p75 = b75 + (30u * 240u + 37u) * 4u;
            p75_ok = (p75[2] > 210u && p75[1] < 60u && p75[0] < 50u && p75[3] == 255u);
        }
        free(b75);
        scale_75_ok = p75_ok && isfinite(w75) && w75 > 50.0f && w75 < 400.0f;
    }
    bool scale_ok = scale_75_ok
                 && (blood_ui_set_ui_scale(host, 1250uLL) == 1uLL)
                 && fabsf(blood_ui_ui_scale(host) - 1.25f) < 0.01f
                 && (blood_ui_set_ui_scale(host, 1000uLL) == 1uLL);
    bool min_ok = blood_ui_set_min_size(host, 240.0f, 160.0f) == 1uLL;
    blood_ui_set_logical_size(host, 180u, 120u); // Should clamp to 240x160
    min_ok &= (blood_ui_read_pixels(host, NULL, 0uLL) == ((240uLL << 32) | 160uLL));
    min_ok &= (blood_ui_set_min_size(host, 260.0f, 180.0f) == 1uLL);
    min_ok &= (blood_ui_read_pixels(host, NULL, 0uLL) == ((260uLL << 32) | 180uLL));
    min_ok &= (blood_ui_set_min_size(host, 240.0f, 160.0f) == 1uLL);
    blood_ui_set_logical_size(host, 180u, 120u); // Restore 240x160 for live_ok below

    LiveProbe lp = { .calls = 0uLL, .host = host, .last_a = 0, .last_b = 0, .reentry_blocked = true };
    (void)blood_ui_post_event(host, 2uLL, 0uLL, 180LL * 16LL, 120LL * 16LL); // EV_RESIZE below min
    HostEvent evs[4];
    uint64_t rem = blood_ui_poll_live(host, 0uLL, evs, 4uLL, live_cb_probe, (uint64_t)(uintptr_t)&lp);
    bool live_ok = (rem == 0uLL && lp.calls == 1uLL && lp.reentry_blocked
                 && lp.last_a == 240 * 16 && lp.last_b == 160 * 16);

    // IME cursor + preedit/commit + a11y + cursor shape.
    UiImeCursor cur = { .x = 40.0f, .y = 60.0f, .w = 2.0f, .h = 18.0f, .sel_start = 0u, .sel_end = 0u, .active = 1u };
    uint8_t ime_buf[64] = { 0 };
    bool ime_ok = (blood_ui_set_ime_cursor(host, &cur, 1uLL) == 1uLL)
               && (blood_ui_ime_preedit(host, ime_buf, sizeof(ime_buf)) == 0uLL)
               && (blood_ui_ime_commit(host, ime_buf, sizeof(ime_buf)) == 0uLL);
    static const uint8_t ann[] = "Build finished";
    // Offscreen host has no HWND, so no UIA notification can be dispatched.
    bool a11y_ok = (blood_ui_a11y_announce(host, ann, sizeof(ann) - 1u, 1uLL) == 0uLL);
    bool cur_ok = (ui_win_set_cursor(host, UI_WIN_CURSOR_IBEAM) == 1uLL)
               && (ui_win_set_cursor(host, UI_WIN_CURSOR_ARROW) == 1uLL);

    // Verify capability-gated stubs return 0 cleanly.
    uint8_t msg_out[16] = { 0 };
    UiDisplayMetrics dm = { 0 };
    bool stubs_ok = (blood_ui_evict_icon(host, ann, 5uLL) == 0uLL)
                 && (blood_ui_haptic(host, UI_HAPTIC_GENERIC) == 0uLL)
                 && (blood_ui_set_dock_icon_visible(host, 1uLL) == 0uLL)
                 && (blood_ui_hide_to_app(host, 1) == 0uLL)
                 && (blood_ui_launch_prev_pid(host) == 0)
                 && (blood_ui_reload_shaders(host, ann, 5uLL) == 0uLL)
                 && (blood_ui_shader_reload_status(host, msg_out, sizeof(msg_out)) == 0uLL)
                 && (blood_ui_set_visible(host, 1uLL) == 0uLL)
                 && (blood_ui_toggle_fullscreen(host) == 0uLL)
                 && (blood_ui_display_at_pointer(host, &dm, 1uLL) == 0uLL)
                 && (blood_ui_window_display(host, &dm, 1uLL) == 0uLL);

    // Cross-thread wake test: poll waits up to 1500 ms; worker wakes at ~20 ms -> must return fast!
    WakeArgs wa = { .host = host, .delay_ms = 20u };
    ULONGLONG t0 = GetTickCount64();
    HANDLE th = CreateThread(NULL, 0u, wake_thread_proc, &wa, 0u, NULL);
    uint64_t wn = blood_ui_poll(host, 1500uLL, evs, 4uLL);
    ULONGLONG elapsed = GetTickCount64() - t0;
    if (th) {
        WaitForSingleObject(th, 2000u);
        CloseHandle(th);
    }
    bool wake_ok = (wn == 1uLL && evs[0].kind == 1u && evs[0].a == 77 && evs[0].b == 88 && elapsed < 500uLL);

    // Re-entrant close from a poll_live EV_RESIZE callback tears down cleanly without UAF.
    uint64_t close_host = blood_ui_open(
        320uLL, 200uLL, title, sizeof(title) - 1u,
        UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_SCALE_1X
    );
    bool close_reentry_ok = false;
    if (close_host != 0uLL) {
        CloseProbe cp = { .calls = 0uLL };
        (void)blood_ui_post_event(close_host, 2uLL, 0uLL, 200LL * 16LL, 120LL * 16LL);
        HostEvent close_evs[4];
        uint64_t close_rem = blood_ui_poll_live(
            close_host, 0uLL, close_evs, 4uLL, live_cb_close, (uint64_t)(uintptr_t)&cp
        );
        close_reentry_ok = (cp.calls == 1uLL && close_rem == 0uLL && blood_ui_close(close_host) == 0uLL);
    }

    uint64_t d3d_errs = ui_win_debug_error_count(host);
    (void)blood_ui_close(host);

    // ABA stale-handle check after close: every call on stale handle returns 0 cleanly.
    bool aba_ok = (blood_ui_post_event(host, 1uLL, 0uLL, 0, 0) == 0uLL)
               && (blood_ui_read_pixels(host, NULL, 0uLL) == 0uLL)
               && (blood_ui_close(host) == 0uLL);

    bool ok = caps_ok && px_ok && text_ok && font_ok && img_ok && ext_ok && glass_ok && lvl_ok
           && theme_ok && hk_ok && priv_ok && origin_ok && scale_ok && min_ok && live_ok && ime_ok && a11y_ok
           && cur_ok && stubs_ok && wake_ok && close_reentry_ok && aba_ok && (d3d_errs == 0uLL);

    printf("smoke_shell_win[offscreen]: caps=%d px=%d scale75=%d text=%.1f font=%d img=%d ext=%d live=%d ime=%d wake=%d(%llums) theme=%d close=%d aba=%d d3d12_errs=%llu -> %s\n",
           caps_ok, px_ok, scale_75_ok, (double)w_txt, font_ok, img_ok, ext_ok, live_ok, ime_ok, wake_ok,
           (unsigned long long)elapsed, theme_ok, close_reentry_ok, aba_ok, (unsigned long long)d3d_errs, ok ? "ok" : "FAILED");
    return ok;
}

// -----------------------------------------------------------------------------
// 2. VK_* -> UI_KEY_* mapping & WM_CHAR UTF-16 surrogate-pair assembly
// -----------------------------------------------------------------------------
static bool test_keys_and_surrogates(void) {
    bool vk_ok = (ui_win_vk_to_key(VK_TAB) == UI_KEY_TAB)
              && (ui_win_vk_to_key(VK_RETURN) == UI_KEY_ENTER)
              && (ui_win_vk_to_key(VK_ESCAPE) == UI_KEY_ESCAPE)
              && (ui_win_vk_to_key(VK_SPACE) == UI_KEY_SPACE)
              && (ui_win_vk_to_key(VK_BACK) == UI_KEY_BACKSPACE)
              && (ui_win_vk_to_key(VK_UP) == UI_KEY_UP)
              && (ui_win_vk_to_key(VK_DOWN) == UI_KEY_DOWN)
              && (ui_win_vk_to_key(VK_LEFT) == UI_KEY_LEFT)
              && (ui_win_vk_to_key(VK_RIGHT) == UI_KEY_RIGHT)
              && (ui_win_vk_to_key(VK_INSERT) == UI_KEY_INSERT)
              && (ui_win_vk_to_key(VK_DELETE) == UI_KEY_DELETE)
              && (ui_win_vk_to_key(VK_HOME) == UI_KEY_HOME)
              && (ui_win_vk_to_key(VK_END) == UI_KEY_END)
              && (ui_win_vk_to_key(VK_PRIOR) == UI_KEY_PAGE_UP)
              && (ui_win_vk_to_key(VK_NEXT) == UI_KEY_PAGE_DOWN)
              && (ui_win_vk_to_key(VK_F1) == UI_KEY_F1)
              && (ui_win_vk_to_key(VK_F2) == UI_KEY_F2)
              && (ui_win_vk_to_key(VK_F3) == UI_KEY_F3)
              && (ui_win_vk_to_key(VK_F4) == UI_KEY_F4)
              && (ui_win_vk_to_key(VK_F5) == UI_KEY_F5)
              && (ui_win_vk_to_key(VK_F6) == UI_KEY_F6)
              && (ui_win_vk_to_key(VK_F7) == UI_KEY_F7)
              && (ui_win_vk_to_key(VK_F8) == UI_KEY_F8)
              && (ui_win_vk_to_key(VK_F9) == UI_KEY_F9)
              && (ui_win_vk_to_key(VK_F10) == UI_KEY_F10)
              && (ui_win_vk_to_key(VK_F11) == UI_KEY_F11)
              && (ui_win_vk_to_key(VK_F12) == UI_KEY_F12)
              && (ui_win_vk_to_key(VK_F13) == 0)
              && (ui_win_vk_to_key('A') == 0);

    uint16_t hi = 0u;
    // Rocket emoji U+1F680 = D83D DE80
    uint32_t s1 = ui_win_decode_wm_char(&hi, 0xD83Du);
    uint32_t s2 = ui_win_decode_wm_char(&hi, 0xDE80u);
    // CJK Extension B U+20000 = D840 DC00
    uint32_t s3 = ui_win_decode_wm_char(&hi, 0xD840u);
    uint32_t s4 = ui_win_decode_wm_char(&hi, 0xDC00u);
    // Stray low surrogate and control chars (<= 0x1F, 0x7F) must be ignored; BMP 'Z', Space (0x20), and 'é' succeed.
    uint32_t s5 = ui_win_decode_wm_char(&hi, 0xDC00u);
    uint32_t s6 = ui_win_decode_wm_char(&hi, 'Z');
    uint32_t s7 = ui_win_decode_wm_char(&hi, 0x20u);
    uint32_t s8 = ui_win_decode_wm_char(&hi, 0x00E9u); // 'é'
    uint32_t s9 = ui_win_decode_wm_char(&hi, 0x1Fu);
    uint32_t s10 = ui_win_decode_wm_char(&hi, 0x7Fu);

    bool sur_ok = (s1 == 0u && s2 == 0x1F680u && s3 == 0u && s4 == 0x20000u
                && s5 == 0u && s6 == 'Z' && s7 == 0x20u && s8 == 0x00E9u
                && s9 == 0u && s10 == 0u && hi == 0u);

    // European AltGr (Ctrl + Right Alt) must allow WM_CHAR printable text (@, €, {, ł, ą),
    // while genuine Ctrl / Win shortcuts suppress WM_CHAR.
    bool altgr_ok = ui_win_should_accept_char(UI_MOD_CMD | UI_MOD_OPT, true)
                 && ui_win_should_accept_char(UI_MOD_CMD | UI_MOD_OPT | UI_MOD_SHIFT, true)
                 && !ui_win_should_accept_char(UI_MOD_CMD, false)
                 && !ui_win_should_accept_char(UI_MOD_CTRL, false)
                 && !ui_win_should_accept_char(UI_MOD_OPT, false)
                 && ui_win_should_accept_char(UI_MOD_SHIFT, false)
                 && (ui_win_mapvk_char_to_scalar(0x80000027u) == 0)
                 && (ui_win_mapvk_char_to_scalar(0x8000005Eu) == 0)
                 && (ui_win_mapvk_char_to_scalar('A') == 'a')
                 && (ui_win_mapvk_char_to_scalar(';') == ';')
                 && (ui_win_mapvk_char_to_scalar(0x00E9u) == 0x00E9)
                 && (ui_win_mapvk_char_to_scalar(0x7Fu) == 0)
                 && (ui_win_mapvk_char_to_scalar(0xD800u) == 0)
                 && (ui_win_mapvk_char_to_scalar(0xF700u) == 0)
                 && (ui_win_mapvk_char_to_scalar(0xF8FFu) == 0)
                 && (ui_win_mapvk_char_to_scalar(0u) == 0)
                 && (ui_win_decode_wm_char(&hi, '@') == '@')
                 && (ui_win_decode_wm_char(&hi, 0x20ACu) == 0x20ACu)  // €
                 && (ui_win_decode_wm_char(&hi, 0x0142u) == 0x0142u)  // ł
                 && (ui_win_decode_wm_char(&hi, 0x0105u) == 0x0105u)  // ą
                 && (ui_win_decode_wm_char(&hi, '{') == '{');

    uint16_t sp_w[1] = { 0x20u };
    uint16_t nbsp_w[1] = { 0x00A0u };
    uint16_t caret_w[1] = { '^' };
    uint16_t ctl_w[1] = { 0x01u };
    uint16_t sur_w[2] = { 0xD83Du, 0xDE80u };
    bool sp_cls_ok = (ui_win_classify_space_key(0u, false, true, 1, sp_w, 1) == UI_WIN_SPACE_SKIP_TRANSLATE)
                  && (ui_win_classify_space_key(0u, false, true, 1, sp_w, 0) == UI_WIN_SPACE_PASS)
                  && (ui_win_classify_space_key(0u, false, false, 0, NULL, 0) == UI_WIN_SPACE_SKIP_TRANSLATE)
                  && (ui_win_classify_space_key(UI_MOD_CMD, false, true, 1, sp_w, 1) == UI_WIN_SPACE_PASS)
                  && (ui_win_classify_space_key(UI_MOD_CMD | UI_MOD_OPT, true, true, 0, sp_w, 1) == UI_WIN_SPACE_PASS)
                  && (ui_win_classify_space_key(UI_MOD_CMD | UI_MOD_OPT, true, true, 1, sp_w, 1) == UI_WIN_SPACE_SKIP_DISPATCH)
                  && (ui_win_classify_space_key(UI_MOD_CMD | UI_MOD_OPT, true, true, 1, nbsp_w, 1) == UI_WIN_SPACE_SKIP_DISPATCH)
                  && (ui_win_classify_space_key(0u, false, true, 1, caret_w, 1) == UI_WIN_SPACE_SKIP_DISPATCH)
                  && (ui_win_classify_space_key(0u, false, true, 2, sur_w, 2) == UI_WIN_SPACE_SKIP_DISPATCH)
                  && (ui_win_classify_space_key(0u, false, true, -1, NULL, 0) == UI_WIN_SPACE_SKIP_DISPATCH)
                  && (ui_win_classify_space_key(UI_MOD_CMD | UI_MOD_OPT, true, true, 1, ctl_w, 1) == UI_WIN_SPACE_PASS);
    sur_ok = sur_ok && sp_cls_ok;

    // WM_KEYDOWN/WM_CHAR lParam repeat classification: bit 30 set and bit 31 clear.

    bool repeat_ok = (ui_win_repeat_mod(0uLL) == 0u)
                  && (ui_win_repeat_mod(1uLL) == 0u)
                  && (ui_win_repeat_mod(1uLL << 29) == 0u)
                  && (ui_win_repeat_mod(1uLL << 30) == UI_MOD_REPEAT)
                  && (ui_win_repeat_mod((1uLL << 30) | 0x001E0001uLL) == UI_MOD_REPEAT)
                  && (ui_win_repeat_mod(1uLL << 31) == 0u)
                  && (ui_win_repeat_mod((1uLL << 30) | (1uLL << 31)) == 0u);

    bool ok = vk_ok && sur_ok && altgr_ok && repeat_ok;
    printf("smoke_shell_win[keys]: vk_map=%d surrogates=%d altgr=%d repeat=%d -> %s\n",
           vk_ok, sur_ok, altgr_ok, repeat_ok, ok ? "ok" : "FAILED");
    return ok;
}

// -----------------------------------------------------------------------------
static bool test_clamp_rect_to_work(void) {
    int32_t cx, cy, cw, ch;
    cx = 100; cy = 40; cw = 320; ch = 200;
    bool c1 = ui_win_clamp_rect_to_work(&cx, &cy, &cw, &ch, 0, 0, 1024, 720)
           && cx == 100 && cy == 40 && cw == 320 && ch == 200;
    cx = 100; cy = 89; cw = 996; ch = 679;
    bool c2 = ui_win_clamp_rect_to_work(&cx, &cy, &cw, &ch, 0, 0, 1024, 720)
           && cx == 28 && cy == 41 && cw == 996 && ch == 679;
    cx = 0; cy = 0; cw = 400; ch = 300;
    bool c3 = ui_win_clamp_rect_to_work(&cx, &cy, &cw, &ch, 60, 48, 1024, 768)
           && cx == 60 && cy == 48 && cw == 400 && ch == 300;
    cx = 50; cy = 50; cw = 1400; ch = 900;
    bool c4 = ui_win_clamp_rect_to_work(&cx, &cy, &cw, &ch, 0, 0, 1024, 720)
           && cx == 0 && cy == 0 && cw == 1024 && ch == 720;
    cx = -50; cy = -20; cw = 400; ch = 300;
    bool c5 = ui_win_clamp_rect_to_work(&cx, &cy, &cw, &ch, -1920, 0, 0, 1040)
           && cx == -400 && cy == 0 && cw == 400 && ch == 300;
    // Extreme spans (INT32_MIN..INT32_MAX), all 4 NULL args, non-positive dims, and output invariance on false.
    cx = INT32_MAX; cy = INT32_MIN; cw = 200; ch = 100;
    bool c6 = ui_win_clamp_rect_to_work(&cx, &cy, &cw, &ch, INT32_MIN, INT32_MIN, INT32_MAX, INT32_MAX)
           && cx == INT32_MAX - 200 && cy == INT32_MIN && cw == 200 && ch == 100;
    cx = 17; cy = 23; cw = 200; ch = 100;
    c6 = c6 && !ui_win_clamp_rect_to_work(NULL, &cy, &cw, &ch, 0, 0, 1024, 720)
            && !ui_win_clamp_rect_to_work(&cx, NULL, &cw, &ch, 0, 0, 1024, 720)
            && !ui_win_clamp_rect_to_work(&cx, &cy, NULL, &ch, 0, 0, 1024, 720)
            && !ui_win_clamp_rect_to_work(&cx, &cy, &cw, NULL, 0, 0, 1024, 720)
            && !ui_win_clamp_rect_to_work(&cx, &cy, &cw, &ch, 100, 0, 100, 720)
            && !ui_win_clamp_rect_to_work(&cx, &cy, &cw, &ch, 0, 200, 100, 100)
            && cx == 17 && cy == 23 && cw == 200 && ch == 100;
    cw = 0; ch = 100;
    c6 = c6 && !ui_win_clamp_rect_to_work(&cx, &cy, &cw, &ch, 0, 0, 1024, 720) && cx == 17 && cw == 0;
    cw = 100; ch = -5;
    c6 = c6 && !ui_win_clamp_rect_to_work(&cx, &cy, &cw, &ch, 0, 0, 1024, 720) && cy == 23 && ch == -5;
    bool ok = c1 && c2 && c3 && c4 && c5 && c6;
    printf("smoke_shell_win[clamp]: c1=%d c2=%d c3=%d c4=%d c5=%d c6=%d -> %s\n",
           c1, c2, c3, c4, c5, c6, ok ? "ok" : "FAILED");
    return ok;
}

static bool test_set_logical_size_clamp(void) {
    static const uint8_t title[] = "Blood SetLogicalSize Clamp";
    uint64_t h = blood_ui_open(
        320uLL, 200uLL, title, sizeof(title) - 1u,
        UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN
    );
    if (h == 0uLL) return false;
    HWND hw = (HWND)ui_win_hwnd_for_host(h);
    if (!hw) { (void)blood_ui_close(h); return false; }

    HostEvent evs[8];
    for (int d = 0; d < 8; d++) {
        if (blood_ui_poll(h, 0uLL, evs, 8uLL) == 0uLL) break;
    }

    HMONITOR mon = MonitorFromWindow(hw, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) { (void)blood_ui_close(h); return false; }
    LONG ww = mi.rcWork.right - mi.rcWork.left;
    LONG wh = mi.rcWork.bottom - mi.rcWork.top;
    if (ww <= 0 || wh <= 0) { (void)blood_ui_close(h); return false; }

    uint32_t over_w = (ww < 15984) ? (uint32_t)(ww + 400) : 16384u;
    uint32_t over_h = (wh < 15984) ? (uint32_t)(wh + 400) : 16384u;
    blood_ui_set_logical_size(h, over_w, over_h);

    RECT wr = { 0 };
    RECT cr = { 0 };
    HMONITOR mon2 = MonitorFromWindow(hw, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi2;
    memset(&mi2, 0, sizeof(mi2));
    mi2.cbSize = sizeof(mi2);
    bool rect_ok = GetWindowRect(hw, &wr) && GetClientRect(hw, &cr)
                && mon2 && GetMonitorInfoW(mon2, &mi2)
                && wr.left >= mi2.rcWork.left && wr.top >= mi2.rcWork.top
                && wr.right <= mi2.rcWork.right && wr.bottom <= mi2.rcWork.bottom;

    UINT dpi = GetDpiForWindow(hw);
    if (dpi < 48u) dpi = 96u;
    float es = (float)dpi / 96.0f;
    long exp_w = lroundf((float)(cr.right - cr.left) / es);
    long exp_h = lroundf((float)(cr.bottom - cr.top) / es);
    if (exp_w < 1L) exp_w = 1L;
    if (exp_h < 1L) exp_h = 1L;

    bool got_resize = false;
    int32_t got_a = 0, got_b = 0;
    for (int d = 0; d < 8; d++) {
        uint64_t n = blood_ui_poll(h, 0uLL, evs, 8uLL);
        if (n == 0uLL) break;
        for (uint64_t i = 0uLL; i < n; i++) {
            if (evs[i].kind == 2u && evs[i].mods == 0u) {
                got_resize = true;
                got_a = evs[i].a;
                got_b = evs[i].b;
            }
        }
    }
    bool resize_ok = got_resize
                  && got_a == (int32_t)(exp_w * 16L) && got_b == (int32_t)(exp_h * 16L)
                  && got_a < (int32_t)(over_w * 16u) && got_b < (int32_t)(over_h * 16u);

    // Re-clamping an already-clamped window still queues a synthetic EV_RESIZE, which a
    // subsequent in-bounds set_logical_size patches in place; once drained, an in-bounds resize
    // emits no spurious EV_RESIZE.
    bool patch_ok = true;
    bool quiet_ok = true;
    if ((double)ww / (double)es >= 400.0 && (double)wh / (double)es >= 300.0) {
        blood_ui_set_logical_size(h, over_w, over_h);
        blood_ui_set_logical_size(h, 240u, 160u);
        bool saw_patch = false;
        int32_t pa = 0, pb = 0;
        for (int d = 0; d < 8; d++) {
            uint64_t n = blood_ui_poll(h, 0uLL, evs, 8uLL);
            if (n == 0uLL) break;
            for (uint64_t i = 0uLL; i < n; i++) {
                if (evs[i].kind == 2u && evs[i].mods == 0u) {
                    saw_patch = true;
                    pa = evs[i].a;
                    pb = evs[i].b;
                }
            }
        }
        patch_ok = saw_patch && pa == 240 * 16 && pb == 160 * 16;

        blood_ui_set_logical_size(h, 288u, 192u);
        uint64_t qn = blood_ui_poll(h, 0uLL, evs, 8uLL);
        for (uint64_t i = 0uLL; i < qn; i++) {
            if (evs[i].kind == 2u) quiet_ok = false;
        }
    }

    (void)blood_ui_close(h);
    bool ok = rect_ok && resize_ok && patch_ok && quiet_ok;
    printf("smoke_shell_win[set_logical_clamp]: rect=%d resize=%d(%ldx%ld) patch=%d quiet=%d -> %s\n",
           rect_ok, resize_ok, exp_w, exp_h, patch_ok, quiet_ok, ok ? "ok" : "FAILED");
    return ok;
}
// 3. C23 UI Automation provider COM verification
// -----------------------------------------------------------------------------
static bool test_uia_provider_com(void) {
    static const uint8_t title[] = "Blood UIA Test";
    uint64_t host = blood_ui_open(
        320uLL, 200uLL, title, sizeof(title) - 1u,
        UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_SCALE_1X
    );
    if (host == 0uLL) return false;

    static const char text_pool[] = "Main GroupRun BuildStatus ReadyOnline";
    // "Main Group" [0..10), "Run Build" [10..19), "Status Ready" [19..31), "Online" [31..37)
    UiA11yNode nodes[3];
    memset(nodes, 0, sizeof(nodes));
    nodes[0].id = 100uLL; nodes[0].parent = 0uLL;
    nodes[0].x = 0.0f; nodes[0].y = 0.0f; nodes[0].w = 320.0f; nodes[0].h = 200.0f;
    nodes[0].label_at = 0u; nodes[0].label_len = 10u;
    nodes[0].role = UI_A11Y_ROLE_GROUP;

    nodes[1].id = 200uLL; nodes[1].parent = 100uLL;
    nodes[1].x = 20.0f; nodes[1].y = 20.0f; nodes[1].w = 120.0f; nodes[1].h = 36.0f;
    nodes[1].label_at = 10u; nodes[1].label_len = 9u;
    nodes[1].pos_in_set = 1u; nodes[1].set_size = 2u;
    nodes[1].role = UI_A11Y_ROLE_BUTTON;

    nodes[2].id = 300uLL; nodes[2].parent = 100uLL;
    nodes[2].x = 20.0f; nodes[2].y = 70.0f; nodes[2].w = 180.0f; nodes[2].h = 24.0f;
    nodes[2].label_at = 19u; nodes[2].label_len = 12u;
    nodes[2].value_at = 31u; nodes[2].value_len = 6u;
    nodes[2].pos_in_set = 2u; nodes[2].set_size = 2u;
    nodes[2].role = UI_A11Y_ROLE_LABEL;

    bool upd_ok = blood_ui_a11y_update(
        host, nodes, 3uLL, NULL, 0uLL, (const uint8_t *)text_pool, sizeof(text_pool) - 1u,
        200uLL, 1uLL
    ) == 1uLL;

    IRawElementProviderSimple *root_s = (IRawElementProviderSimple *)ui_win_a11y_root_for_host(host);
    bool qi_ok = false, prop_ok = false, nav_ok = false, hit_ok = false, focus_ok = false, inv_ok = false;
    bool disabled_hr_ok = false, detached_hr_ok = false;

    if (root_s) {
        IRawElementProviderFragment *root_f = NULL;
        IRawElementProviderFragmentRoot *root_fr = NULL;
        IUnknown *unk = NULL;
        qi_ok = SUCCEEDED(root_s->lpVtbl->QueryInterface(root_s, &TEST_IID_IUnknown, (void **)&unk))
             && SUCCEEDED(root_s->lpVtbl->QueryInterface(root_s, &TEST_IID_Fragment, (void **)&root_f))
             && SUCCEEDED(root_s->lpVtbl->QueryInterface(root_s, &TEST_IID_FragmentRoot, (void **)&root_fr))
             && unk != NULL && root_f != NULL && root_fr != NULL;

        // Verify root Name, ControlType, and HasKeyboardFocus=FALSE while child Button 200 is focused
        VARIANT v_ct, v_name, v_rfoc;
        VariantInit(&v_ct); VariantInit(&v_name); VariantInit(&v_rfoc);
        if (SUCCEEDED(root_s->lpVtbl->GetPropertyValue(root_s, UI_UIA_ControlTypePropertyId, &v_ct))
            && SUCCEEDED(root_s->lpVtbl->GetPropertyValue(root_s, UI_UIA_NamePropertyId, &v_name))
            && SUCCEEDED(root_s->lpVtbl->GetPropertyValue(root_s, UI_UIA_HasKeyboardFocusPropertyId, &v_rfoc))) {
            prop_ok = (v_ct.vt == VT_I4 && v_ct.lVal == UI_UIA_WindowControlTypeId
                    && v_name.vt == VT_BSTR && v_name.bstrVal && wcscmp(v_name.bstrVal, L"Blood UIA Test") == 0
                    && v_rfoc.vt == VT_BOOL && v_rfoc.boolVal == VARIANT_FALSE);
        }
        VariantClear(&v_ct); VariantClear(&v_name); VariantClear(&v_rfoc);

        // Navigate: Root -> FirstChild (Group 100) -> FirstChild (Button 200) -> NextSibling (Label 300)
        IRawElementProviderFragment *grp = NULL, *btn = NULL, *lbl = NULL, *back_p = NULL;
        if (root_f && SUCCEEDED(root_f->lpVtbl->Navigate(root_f, NavigateDirection_FirstChild, &grp)) && grp) {
            if (SUCCEEDED(grp->lpVtbl->Navigate(grp, NavigateDirection_FirstChild, &btn)) && btn) {
                (void)btn->lpVtbl->Navigate(btn, NavigateDirection_NextSibling, &lbl);
                (void)btn->lpVtbl->Navigate(btn, NavigateDirection_Parent, &back_p);

                // Verify Button properties + RuntimeId + IInvokeProvider
                IRawElementProviderSimple *btn_s = NULL;
                if (SUCCEEDED(btn->lpVtbl->QueryInterface(btn, &TEST_IID_Simple, (void **)&btn_s)) && btn_s) {
                    VARIANT bct, bname, bpos, bsize, bfoc, bfable;
                    VariantInit(&bct); VariantInit(&bname); VariantInit(&bpos); VariantInit(&bsize); VariantInit(&bfoc); VariantInit(&bfable);
                    (void)btn_s->lpVtbl->GetPropertyValue(btn_s, UI_UIA_ControlTypePropertyId, &bct);
                    (void)btn_s->lpVtbl->GetPropertyValue(btn_s, UI_UIA_NamePropertyId, &bname);
                    (void)btn_s->lpVtbl->GetPropertyValue(btn_s, UI_UIA_PositionInSetPropertyId, &bpos);
                    (void)btn_s->lpVtbl->GetPropertyValue(btn_s, UI_UIA_SizeOfSetPropertyId, &bsize);
                    (void)btn_s->lpVtbl->GetPropertyValue(btn_s, UI_UIA_HasKeyboardFocusPropertyId, &bfoc);
                    (void)btn_s->lpVtbl->GetPropertyValue(btn_s, UI_UIA_IsKeyboardFocusablePropertyId, &bfable);

                    SAFEARRAY *rid = NULL;
                    HRESULT rhr = btn->lpVtbl->GetRuntimeId(btn, &rid);
                    bool rid_ok = SUCCEEDED(rhr) && rid != NULL;
                    if (rid) SafeArrayDestroy(rid);

                    nav_ok = (lbl != NULL && back_p != NULL && rid_ok
                           && bct.vt == VT_I4 && bct.lVal == UI_UIA_ButtonControlTypeId
                           && bname.vt == VT_BSTR && bname.bstrVal && wcscmp(bname.bstrVal, L"Run Build") == 0
                           && bpos.vt == VT_I4 && bpos.lVal == 1
                           && bsize.vt == VT_I4 && bsize.lVal == 2
                           && bfoc.vt == VT_BOOL && bfoc.boolVal == VARIANT_TRUE
                           && bfable.vt == VT_BOOL && bfable.boolVal == VARIANT_TRUE);

                    VariantClear(&bct); VariantClear(&bname); VariantClear(&bpos); VariantClear(&bsize); VariantClear(&bfoc); VariantClear(&bfable);

                    // Invoke pattern & SetFocus -> must emit UI_EV_A11Y_ACTION into host inbox!
                    IUnknown *pat = NULL;
                    IInvokeProvider *inv = NULL;
                    if (SUCCEEDED(btn_s->lpVtbl->GetPatternProvider(btn_s, UI_UIA_InvokePatternId, &pat)) && pat) {
                        if (SUCCEEDED(pat->lpVtbl->QueryInterface(pat, &TEST_IID_Invoke, (void **)&inv)) && inv) {
                            HRESULT ihr = inv->lpVtbl->Invoke(inv);
                            HRESULT fhr = btn->lpVtbl->SetFocus(btn);
                            HostEvent evs[4];
                            uint64_t n = blood_ui_poll(host, 0uLL, evs, 4uLL);
                            inv_ok = (ihr == S_OK && fhr == S_OK && n == 2uLL
                                   && evs[0].kind == UI_EV_A11Y_ACTION && evs[0].mods == UI_A11Y_ACT_PRESS && evs[0].a == 200
                                   && evs[1].kind == UI_EV_A11Y_ACTION && evs[1].mods == UI_A11Y_ACT_FOCUS && evs[1].a == 200);

                            // Disable node 200 -> Invoke & SetFocus must return UIA_E_ELEMENTNOTENABLED.
                            nodes[1].flags = UI_A11Y_FLAG_DISABLED;
                            (void)blood_ui_a11y_update(
                                host, &nodes[1], 1uLL, NULL, 0uLL,
                                (const uint8_t *)text_pool, sizeof(text_pool) - 1u, 200uLL, 1uLL
                            );
                            disabled_hr_ok = (inv->lpVtbl->Invoke(inv) == UI_UIA_E_ELEMENTNOTENABLED)
                                          && (btn->lpVtbl->SetFocus(btn) == UI_UIA_E_ELEMENTNOTENABLED);

                            // Remove node 200 -> Invoke & SetFocus must return UIA_E_ELEMENTNOTAVAILABLE.
                            uint64_t rem_id = 200uLL;
                            (void)blood_ui_a11y_update(host, NULL, 0uLL, &rem_id, 1uLL, NULL, 0uLL, 0uLL, 0uLL);
                            detached_hr_ok = (inv->lpVtbl->Invoke(inv) == UI_UIA_E_ELEMENTNOTAVAILABLE)
                                          && (btn->lpVtbl->SetFocus(btn) == UI_UIA_E_ELEMENTNOTAVAILABLE);

                            // Restore node 200 for ElementProviderFromPoint / GetFocus below.
                            nodes[1].flags = 0u;
                            (void)blood_ui_a11y_update(
                                host, &nodes[1], 1uLL, NULL, 0uLL,
                                (const uint8_t *)text_pool, sizeof(text_pool) - 1u, 200uLL, 1uLL
                            );
                            inv->lpVtbl->Release(inv);
                        }
                        pat->lpVtbl->Release(pat);
                    }
                    btn_s->lpVtbl->Release(btn_s);
                }
            }
        }
        // Verify Label 300 exposes ValueValue="Online" and does NOT duplicate it into HelpText!
        bool helptext_ok = false;
        if (lbl) {
            IRawElementProviderSimple *ls = NULL;
            if (SUCCEEDED(lbl->lpVtbl->QueryInterface(lbl, &TEST_IID_Simple, (void **)&ls)) && ls) {
                VARIANT vv, vh, lf;
                VariantInit(&vv); VariantInit(&vh); VariantInit(&lf);
                (void)ls->lpVtbl->GetPropertyValue(ls, 30045 /* ValueValue */, &vv);
                (void)ls->lpVtbl->GetPropertyValue(ls, 30013 /* HelpText */, &vh);
                (void)ls->lpVtbl->GetPropertyValue(ls, UI_UIA_IsKeyboardFocusablePropertyId, &lf);
                helptext_ok = (vv.vt == VT_BSTR && vv.bstrVal && wcscmp(vv.bstrVal, L"Online") == 0)
                           && (vh.vt == VT_EMPTY)
                           && (lf.vt == VT_BOOL && lf.boolVal == VARIANT_FALSE);
                VariantClear(&vv); VariantClear(&vh); VariantClear(&lf);
                ls->lpVtbl->Release(ls);
            }
        }
        prop_ok = prop_ok && helptext_ok;
        if (back_p) back_p->lpVtbl->Release(back_p);
        if (lbl) lbl->lpVtbl->Release(lbl);
        if (btn) btn->lpVtbl->Release(btn);
        if (grp) grp->lpVtbl->Release(grp);

        // ElementProviderFromPoint(50, 35) -> hits Button 200; GetFocus() -> returns Button 200
        if (root_fr) {
            IRawElementProviderFragment *hit = NULL, *foc = NULL;
            if (SUCCEEDED(root_fr->lpVtbl->ElementProviderFromPoint(root_fr, 50.0, 35.0, &hit)) && hit) {
                IRawElementProviderSimple *hs = NULL;
                if (SUCCEEDED(hit->lpVtbl->QueryInterface(hit, &TEST_IID_Simple, (void **)&hs)) && hs) {
                    VARIANT vn; VariantInit(&vn);
                    (void)hs->lpVtbl->GetPropertyValue(hs, UI_UIA_NamePropertyId, &vn);
                    hit_ok = (vn.vt == VT_BSTR && vn.bstrVal && wcscmp(vn.bstrVal, L"Run Build") == 0);
                    VariantClear(&vn);
                    hs->lpVtbl->Release(hs);
                }
                hit->lpVtbl->Release(hit);
            }
            if (SUCCEEDED(root_fr->lpVtbl->GetFocus(root_fr, &foc)) && foc) {
                IRawElementProviderSimple *fs = NULL;
                if (SUCCEEDED(foc->lpVtbl->QueryInterface(foc, &TEST_IID_Simple, (void **)&fs)) && fs) {
                    VARIANT vn; VariantInit(&vn);
                    (void)fs->lpVtbl->GetPropertyValue(fs, UI_UIA_NamePropertyId, &vn);
                    focus_ok = (vn.vt == VT_BSTR && vn.bstrVal && wcscmp(vn.bstrVal, L"Run Build") == 0);
                    VariantClear(&vn);
                    fs->lpVtbl->Release(fs);
                }
                foc->lpVtbl->Release(foc);
            }
        }

        // Focus delta contract & ancestor-offset bounds / hit-testing.
        if (root_fr && focus_ok && hit_ok) {
            // 1. focus_changed=0 must preserve Button 200 focus.
            bool keep_ok = (blood_ui_a11y_update(host, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, 0uLL, 0uLL) == 1uLL);
            IRawElementProviderFragment *f_keep = NULL;
            keep_ok = keep_ok && SUCCEEDED(root_fr->lpVtbl->GetFocus(root_fr, &f_keep)) && f_keep != NULL;
            if (f_keep) f_keep->lpVtbl->Release(f_keep);

            // 2. focus_changed=1 with focus_id=0 clears focus (GetFocus returns NULL).
            bool clr_ok = (blood_ui_a11y_update(host, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, 0uLL, 1uLL) == 1uLL);
            IRawElementProviderFragment *f_clr = NULL;
            clr_ok = clr_ok && SUCCEEDED(root_fr->lpVtbl->GetFocus(root_fr, &f_clr)) && f_clr == NULL;
            if (f_clr) f_clr->lpVtbl->Release(f_clr);
            VARIANT v_rfoc_clr;
            VariantInit(&v_rfoc_clr);
            clr_ok = clr_ok && SUCCEEDED(root_s->lpVtbl->GetPropertyValue(root_s, UI_UIA_HasKeyboardFocusPropertyId, &v_rfoc_clr))
                  && v_rfoc_clr.vt == VT_EMPTY;
            VariantClear(&v_rfoc_clr);

            // 3. focus_changed=1 with unknown ID clears focus cleanly.
            bool unk_ok = (blood_ui_a11y_update(host, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, 200uLL, 1uLL) == 1uLL)
                       && (blood_ui_a11y_update(host, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, 0xDEADBEEFuLL, 1uLL) == 1uLL);
            IRawElementProviderFragment *f_unk = NULL;
            unk_ok = unk_ok && SUCCEEDED(root_fr->lpVtbl->GetFocus(root_fr, &f_unk)) && f_unk == NULL;
            if (f_unk) f_unk->lpVtbl->Release(f_unk);
            focus_ok = keep_ok && clr_ok && unk_ok;

            // 4. Moving Group 100 to (100, 40) shifts child Button 200 (20, 20) to (120, 60).
            nodes[0].x = 100.0f; nodes[0].y = 40.0f;
            bool off_ok = (blood_ui_a11y_update(
                host, &nodes[0], 1uLL, NULL, 0uLL,
                (const uint8_t *)text_pool, sizeof(text_pool) - 1u, 0uLL, 0uLL
            ) == 1uLL);
            IRawElementProviderFragment *h_old = NULL, *h_new = NULL;
            if (off_ok && SUCCEEDED(root_fr->lpVtbl->ElementProviderFromPoint(root_fr, 50.0, 35.0, &h_old)) && h_old) {
                IRawElementProviderSimple *os = NULL;
                if (SUCCEEDED(h_old->lpVtbl->QueryInterface(h_old, &TEST_IID_Simple, (void **)&os)) && os) {
                    VARIANT vn; VariantInit(&vn);
                    (void)os->lpVtbl->GetPropertyValue(os, UI_UIA_NamePropertyId, &vn);
                    off_ok = !(vn.vt == VT_BSTR && vn.bstrVal && wcscmp(vn.bstrVal, L"Run Build") == 0);
                    VariantClear(&vn);
                    os->lpVtbl->Release(os);
                } else off_ok = false;
                h_old->lpVtbl->Release(h_old);
            } else {
                off_ok = false;
            }
            if (off_ok && SUCCEEDED(root_fr->lpVtbl->ElementProviderFromPoint(root_fr, 150.0, 75.0, &h_new)) && h_new) {
                struct UiaRect br;
                memset(&br, 0, sizeof(br));
                off_ok = SUCCEEDED(h_new->lpVtbl->get_BoundingRectangle(h_new, &br))
                      && fabs(br.left - 120.0) < 0.5 && fabs(br.top - 60.0) < 0.5
                      && fabs(br.width - 120.0) < 0.5 && fabs(br.height - 36.0) < 0.5;
                h_new->lpVtbl->Release(h_new);
            } else {
                off_ok = false;
            }
            hit_ok = off_ok;
        }

        if (root_fr) root_fr->lpVtbl->Release(root_fr);
        if (root_f) root_f->lpVtbl->Release(root_f);
        if (unk) unk->lpVtbl->Release(unk);
        root_s->lpVtbl->Release(root_s);
    }

    // 512-node O(1) traversal check: 1 root group + 511 children forward and backward!
    bool scale512_ok = false;
    ULONGLONG t512_0 = GetTickCount64();
    UiA11yNode big[512];
    memset(big, 0, sizeof(big));
    big[0].id = 1000uLL; big[0].parent = 0uLL; big[0].role = UI_A11Y_ROLE_LIST;
    for (uint32_t i = 1u; i < 512u; i++) {
        big[i].id = 1000uLL + (uint64_t)i;
        big[i].parent = 1000uLL;
        big[i].role = UI_A11Y_ROLE_LIST_ITEM;
        big[i].pos_in_set = i;
        big[i].set_size = 511u;
    }
    uint64_t old_ids[3] = { 100uLL, 200uLL, 300uLL };
    if (blood_ui_a11y_update(host, big, 512uLL, old_ids, 3uLL, NULL, 0uLL, 1001uLL, 1uLL) == 1uLL) {
        IRawElementProviderSimple *rs2 = (IRawElementProviderSimple *)ui_win_a11y_root_for_host(host);
        IRawElementProviderFragment *rf2 = NULL;
        if (rs2 && SUCCEEDED(rs2->lpVtbl->QueryInterface(rs2, &TEST_IID_Fragment, (void **)&rf2)) && rf2) {
            IRawElementProviderFragment *list_f = NULL;
            if (SUCCEEDED(rf2->lpVtbl->Navigate(rf2, NavigateDirection_FirstChild, &list_f)) && list_f) {
                uint32_t fwd = 0u, bwd = 0u;
                IRawElementProviderFragment *cur = NULL;
                if (SUCCEEDED(list_f->lpVtbl->Navigate(list_f, NavigateDirection_FirstChild, &cur))) {
                    while (cur && fwd < 600u) {
                        fwd++;
                        IRawElementProviderFragment *nxt = NULL;
                        (void)cur->lpVtbl->Navigate(cur, NavigateDirection_NextSibling, &nxt);
                        cur->lpVtbl->Release(cur);
                        cur = nxt;
                    }
                    if (cur) cur->lpVtbl->Release(cur);
                }
                if (SUCCEEDED(list_f->lpVtbl->Navigate(list_f, NavigateDirection_LastChild, &cur))) {
                    while (cur && bwd < 600u) {
                        bwd++;
                        IRawElementProviderFragment *prv = NULL;
                        (void)cur->lpVtbl->Navigate(cur, NavigateDirection_PreviousSibling, &prv);
                        cur->lpVtbl->Release(cur);
                        cur = prv;
                    }
                    if (cur) cur->lpVtbl->Release(cur);
                }
                list_f->lpVtbl->Release(list_f);
                scale512_ok = (fwd == 511u && bwd == 511u);
            }
            rf2->lpVtbl->Release(rf2);
        }
        if (rs2) rs2->lpVtbl->Release(rs2);
    }
    ULONGLONG t512_ms = GetTickCount64() - t512_0;
    scale512_ok = scale512_ok && (t512_ms < 500uLL);

    // Cyclic parent IDs (A -> B -> C -> A) must break the cycle cleanly and remain acyclic.
    bool cycle_ok = false;
    UiA11yNode cyc[3];
    memset(cyc, 0, sizeof(cyc));
    cyc[0].id = 5001uLL; cyc[0].parent = 5003uLL; cyc[0].role = UI_A11Y_ROLE_GROUP;
    cyc[1].id = 5002uLL; cyc[1].parent = 5001uLL; cyc[1].role = UI_A11Y_ROLE_GROUP;
    cyc[2].id = 5003uLL; cyc[2].parent = 5002uLL; cyc[2].role = UI_A11Y_ROLE_GROUP;
    uint64_t drop_big[512];
    for (uint32_t i = 0u; i < 512u; i++) drop_big[i] = 1000uLL + (uint64_t)i;
    if (blood_ui_a11y_update(host, cyc, 3uLL, drop_big, 512uLL, NULL, 0uLL, 5002uLL, 1uLL) == 1uLL) {
        IRawElementProviderSimple *rs3 = (IRawElementProviderSimple *)ui_win_a11y_root_for_host(host);
        IRawElementProviderFragment *rf3 = NULL;
        if (rs3 && SUCCEEDED(rs3->lpVtbl->QueryInterface(rs3, &TEST_IID_Fragment, (void **)&rf3)) && rf3) {
            // Descend FirstChild chain; must reach depth 3 and terminate (no cycle).
            IRawElementProviderFragment *cur = NULL;
            uint32_t depth = 0u;
            if (SUCCEEDED(rf3->lpVtbl->Navigate(rf3, NavigateDirection_FirstChild, &cur))) {
                while (cur && depth < 10u) {
                    depth++;
                    IRawElementProviderFragment *ch = NULL;
                    (void)cur->lpVtbl->Navigate(cur, NavigateDirection_FirstChild, &ch);
                    cur->lpVtbl->Release(cur);
                    cur = ch;
                }
                if (cur) cur->lpVtbl->Release(cur);
            }
            cycle_ok = (depth == 3u);
            rf3->lpVtbl->Release(rf3);
        }
        if (rs3) rs3->lpVtbl->Release(rs3);
    }

    (void)blood_ui_close(host);
    bool ok = upd_ok && qi_ok && prop_ok && nav_ok && hit_ok && focus_ok && inv_ok && disabled_hr_ok && detached_hr_ok && scale512_ok && cycle_ok;
    printf("smoke_shell_win[uia]: upd=%d qi=%d prop=%d nav=%d hit=%d focus=%d invoke=%d dis_hr=%d det_hr=%d n512=%d(%llums) cycle=%d -> %s\n",
           upd_ok, qi_ok, prop_ok, nav_ok, hit_ok, focus_ok, inv_ok, disabled_hr_ok, detached_hr_ok,
           scale512_ok, (unsigned long long)t512_ms, cycle_ok, ok ? "ok" : "FAILED");
    return ok;
}

// -----------------------------------------------------------------------------
// 4. Win32 Clipboard UTF-8 round-trip (preserving prior clipboard text if any)
// -----------------------------------------------------------------------------
static bool test_clipboard_utf8(void) {
    static const uint8_t title[] = "Blood Clip Owner";
    uint64_t host = blood_ui_open(128uLL, 96uLL, title, sizeof(title) - 1u, UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN);
    uint64_t orig_len = ui_win_clipboard_get_utf8(host, NULL, 0uLL);
    uint8_t *orig = NULL;
    if (orig_len > 0uLL && orig_len < 1048576uLL) {
        orig = malloc((size_t)orig_len + 1u);
        if (orig) (void)ui_win_clipboard_get_utf8(host, orig, orig_len + 1u);
    }

    // UTF-8 with ASCII, Latin accented, CJK, and 4-byte emoji surrogate pair
    static const uint8_t payload[] = "Blood Win32 \xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xF0\x9F\x9A\x80";
    size_t plen = sizeof(payload) - 1u;
    bool set_ok = ui_win_clipboard_set_utf8(host, payload, plen);
    uint8_t out[128] = { 0 };
    uint64_t got = set_ok ? ui_win_clipboard_get_utf8(host, out, sizeof(out)) : 0uLL;
    bool match = set_ok && (got == (uint64_t)plen) && (memcmp(out, payload, plen) == 0);

    if (orig) {
        (void)ui_win_clipboard_set_utf8(host, orig, orig_len);
        free(orig);
    }
    if (host != 0uLL) (void)blood_ui_close(host);
    printf("smoke_shell_win[clipboard]: set=%d len=%llu match=%d -> %s\n",
           set_ok, (unsigned long long)got, match, match ? "ok" : "FAILED");
    return match;
}

// -----------------------------------------------------------------------------
// 5. Real hidden Win32 HWND + DirectComposition + DWM + Display Metrics + Handle Leak Check
// -----------------------------------------------------------------------------
static WNDPROC g_kp_prev_wndproc = NULL;
static int g_kp_sc_keymenu_count = 0;
static int g_kp_sc_close_count = 0;

static LRESULT CALLBACK kp_syscommand_spy_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_SYSCOMMAND && (wp & 0xFFF0u) == SC_KEYMENU) {
        g_kp_sc_keymenu_count++;
        return 0; // Avoid entering a blocking modal system-menu loop during smoke tests.
    }
    if (msg == WM_SYSCOMMAND && (wp & 0xFFF0u) == SC_CLOSE) {
        g_kp_sc_close_count++;
        return 0;
    }
    return CallWindowProcW(g_kp_prev_wndproc, hwnd, msg, wp, lp);
}

static bool test_live_key_parity(void) {
    static const uint8_t kp_title[] = "Blood Key Parity";
    uint64_t kh = blood_ui_open(
        240uLL, 160uLL, kp_title, sizeof(kp_title) - 1u,
        UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN
    );
    HWND khw = kh != 0uLL ? (HWND)ui_win_hwnd_for_host(kh) : NULL;
    if (kh == 0uLL || !khw) {
        if (kh != 0uLL) (void)blood_ui_close(kh);
        return false;
    }

    HostEvent evs[32];
    (void)blood_ui_poll(kh, 0uLL, evs, 32uLL);

    BYTE saved_kbd[256];
    memset(saved_kbd, 0, sizeof(saved_kbd));
    bool had_kbd = GetKeyboardState(saved_kbd) != 0;
    BYTE kbd[256];

    g_kp_sc_keymenu_count = 0;
    g_kp_sc_close_count = 0;
    g_kp_prev_wndproc = (WNDPROC)SetWindowLongPtrW(khw, GWLP_WNDPROC, (LONG_PTR)kp_syscommand_spy_proc);

    // 1. Overlapping Shift+2 ('@') and Shift+3 ('#'), releasing '2' before '3', preserves EV_TEXT.a.
    memset(kbd, 0, sizeof(kbd));
    kbd[VK_SHIFT] = 0x80u;
    kbd[VK_LSHIFT] = 0x80u;
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_KEYDOWN, (WPARAM)'2', (LPARAM)(uintptr_t)((0x03u << 16) | 1u));
    (void)SendMessageW(khw, WM_CHAR, (WPARAM)L'@', (LPARAM)(uintptr_t)((0x03u << 16) | 1u));
    (void)SendMessageW(khw, WM_KEYDOWN, (WPARAM)'3', (LPARAM)(uintptr_t)((0x04u << 16) | 1u));
    (void)SendMessageW(khw, WM_CHAR, (WPARAM)L'#', (LPARAM)(uintptr_t)((0x04u << 16) | 1u));
    (void)SendMessageW(khw, WM_KEYUP, (WPARAM)'2', (LPARAM)(uintptr_t)(0xC0000001u | (0x03u << 16)));
    (void)SendMessageW(khw, WM_KEYUP, (WPARAM)'3', (LPARAM)(uintptr_t)(0xC0000001u | (0x04u << 16)));
    uint64_t n = blood_ui_poll(kh, 0uLL, evs, 32uLL);
    HostEvent seq[16];
    uint64_t sn = 0uLL;
    for (uint64_t i = 0uLL; i < n && sn < 16uLL; i++) {
        if (evs[i].kind == UI_INBOX_EV_KEY || evs[i].kind == UI_INBOX_EV_TEXT || evs[i].kind == UI_EV_KEY_UP) {
            seq[sn++] = evs[i];
        }
    }
    bool rollover_ok = (sn == 4uLL)
        && (seq[0].kind == UI_INBOX_EV_TEXT && seq[0].mods == UI_MOD_SHIFT && seq[0].a == '2' && seq[0].b == '@')
        && (seq[1].kind == UI_INBOX_EV_TEXT && seq[1].mods == UI_MOD_SHIFT && seq[1].a == '3' && seq[1].b == '#')
        && (seq[2].kind == UI_EV_KEY_UP && seq[2].mods == UI_MOD_SHIFT && seq[2].a == '2' && seq[2].b == 0x03)
        && (seq[3].kind == UI_EV_KEY_UP && seq[3].mods == UI_MOD_SHIFT && seq[3].a == '3' && seq[3].b == 0x04);

    // 2. Initial F11 decision persists across auto-repeats and modifier changes:
    // - Shift+F11 -> release Shift -> repeat F11 does NOT toggle fullscreen and keeps UI_EV_KEY_UP.
    // - Bare F11 -> repeat -> press Shift -> repeat -> release F11 stays fullscreen and emits no key events.
    LPARAM f11_dn = (LPARAM)(uintptr_t)((0x57u << 16) | 1u);
    LPARAM f11_rep = (LPARAM)(uintptr_t)((1u << 30) | (0x57u << 16) | 1u);
    LPARAM f11_up = (LPARAM)(uintptr_t)(0xC0000001u | (0x57u << 16));
    DWORD style_init = (DWORD)GetWindowLongPtrW(khw, GWL_STYLE) & WS_OVERLAPPEDWINDOW;
    (void)SendMessageW(khw, WM_KEYDOWN, (WPARAM)VK_F11, f11_dn);
    memset(kbd, 0, sizeof(kbd));
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_KEYDOWN, (WPARAM)VK_F11, f11_rep);
    DWORD style_after_shift_rep = (DWORD)GetWindowLongPtrW(khw, GWL_STYLE) & WS_OVERLAPPEDWINDOW;
    (void)SendMessageW(khw, WM_KEYUP, (WPARAM)VK_F11, f11_up);

    (void)SendMessageW(khw, WM_KEYDOWN, (WPARAM)VK_F11, f11_dn);
    (void)SendMessageW(khw, WM_KEYDOWN, (WPARAM)VK_F11, f11_rep);
    DWORD style_after_bare_rep = (DWORD)GetWindowLongPtrW(khw, GWL_STYLE) & WS_OVERLAPPEDWINDOW;
    kbd[VK_SHIFT] = 0x80u;
    kbd[VK_LSHIFT] = 0x80u;
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_KEYDOWN, (WPARAM)VK_F11, f11_rep);
    (void)SendMessageW(khw, WM_KEYUP, (WPARAM)VK_F11, f11_up);
    memset(kbd, 0, sizeof(kbd));
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_KEYDOWN, (WPARAM)VK_F11, f11_dn);
    (void)SendMessageW(khw, WM_KEYUP, (WPARAM)VK_F11, f11_up);
    DWORD style_restored = (DWORD)GetWindowLongPtrW(khw, GWL_STYLE) & WS_OVERLAPPEDWINDOW;

    // Plain Numpad2 keeps base key '2' and still emits UI_EV_KEY_UP even if Alt is pressed before
    // release; KF_UP WM_CHAR leaves EV_TEXT.a == 0 even with a printable scancode (0x12 = 'E').
    (void)SendMessageW(khw, WM_KEYDOWN, (WPARAM)VK_NUMPAD2, (LPARAM)(uintptr_t)((0x50u << 16) | 1u));
    (void)SendMessageW(khw, WM_CHAR, (WPARAM)L'2', (LPARAM)(uintptr_t)((0x50u << 16) | 1u));
    (void)SendMessageW(khw, WM_CHAR, (WPARAM)0x00E9u, (LPARAM)(uintptr_t)(0xC0000001u | (0x12u << 16)));
    kbd[VK_MENU] = 0x80u;
    kbd[VK_LMENU] = 0x80u;
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_SYSKEYUP, (WPARAM)VK_NUMPAD2, (LPARAM)(uintptr_t)(0xC0000001u | (1u << 29) | (0x50u << 16)));
    n = blood_ui_poll(kh, 0uLL, evs, 32uLL);
    sn = 0uLL;
    for (uint64_t i = 0uLL; i < n && sn < 16uLL; i++) {
        if (evs[i].kind == UI_INBOX_EV_KEY || evs[i].kind == UI_INBOX_EV_TEXT || evs[i].kind == UI_EV_KEY_UP) {
            seq[sn++] = evs[i];
        }
    }
    bool f11_shift_ok = (sn == 6uLL)
        && (style_init != 0u && style_after_shift_rep == style_init && style_after_bare_rep == 0u && style_restored == style_init)
        && (seq[0].kind == UI_INBOX_EV_KEY && seq[0].mods == UI_MOD_SHIFT && seq[0].a == UI_KEY_F11 && seq[0].b == 0x57)
        && (seq[1].kind == UI_INBOX_EV_KEY && seq[1].mods == UI_MOD_REPEAT && seq[1].a == UI_KEY_F11 && seq[1].b == 0x57)
        && (seq[2].kind == UI_EV_KEY_UP && seq[2].mods == 0u && seq[2].a == UI_KEY_F11 && seq[2].b == 0x57)
        && (seq[3].kind == UI_INBOX_EV_TEXT && seq[3].a == '2' && seq[3].b == '2')
        && (seq[4].kind == UI_INBOX_EV_TEXT && seq[4].a == 0 && seq[4].b == 0x00E9)
        && (seq[5].kind == UI_EV_KEY_UP && seq[5].mods == UI_MOD_OPT && seq[5].a == '2' && seq[5].b == 0x50);

    // 3. Alt+F, Alt+Numpad (both release orders + overlapping digits), Alt+F4, Alt+Shift+Space
    // (including release Shift + repeat), Win+Alt+Space, and bare Alt+Space (both release orders).
    LPARAM alt_f_lp = (LPARAM)(uintptr_t)((1u << 29) | (0x21u << 16) | 1u);
    LPARAM alt_f4_dn = (LPARAM)(uintptr_t)((1u << 29) | (0x3Eu << 16) | 1u);
    LPARAM alt_f4_up = (LPARAM)(uintptr_t)(0xC0000001u | (1u << 29) | (0x3Eu << 16));
    LPARAM f4_up = (LPARAM)(uintptr_t)(0xC0000001u | (0x3Eu << 16));
    LPARAM alt_sp_lp = (LPARAM)(uintptr_t)((1u << 29) | (0x39u << 16) | 1u);
    LPARAM alt_sp_rep = (LPARAM)(uintptr_t)((1u << 30) | (1u << 29) | (0x39u << 16) | 1u);
    LPARAM alt_sp_up = (LPARAM)(uintptr_t)(0xC0000001u | (1u << 29) | (0x39u << 16));
    LPARAM sp_up = (LPARAM)(uintptr_t)(0xC0000001u | (0x39u << 16));
    LPARAM alt_np6_dn = (LPARAM)(uintptr_t)((1u << 29) | (0x4Du << 16) | 1u);
    LPARAM alt_np6_up = (LPARAM)(uintptr_t)(0xC0000001u | (1u << 29) | (0x4Du << 16));
    LPARAM alt_np5_dn = (LPARAM)(uintptr_t)((1u << 29) | (0x4Cu << 16) | 1u);
    LPARAM np5_up = (LPARAM)(uintptr_t)(0xC0000001u | (0x4Cu << 16));
    memset(kbd, 0, sizeof(kbd));
    kbd[VK_MENU] = 0x80u;
    kbd[VK_LMENU] = 0x80u;
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_SYSKEYDOWN, (WPARAM)'F', alt_f_lp);
    (void)SendMessageW(khw, WM_SYSCHAR, (WPARAM)L'f', alt_f_lp);
    // Alt+Numpad6 released while Alt held; Alt+Numpad5 released AFTER Alt is released.
    (void)SendMessageW(khw, WM_SYSKEYDOWN, (WPARAM)VK_NUMPAD6, alt_np6_dn);
    (void)SendMessageW(khw, WM_SYSKEYDOWN, (WPARAM)VK_NUMPAD5, alt_np5_dn);
    (void)SendMessageW(khw, WM_SYSKEYUP, (WPARAM)VK_NUMPAD6, alt_np6_up);
    // Alt+F4 pressed and released (once with Alt held, once after Alt released): no EV_KEY / KEY_UP.
    (void)SendMessageW(khw, WM_SYSKEYDOWN, (WPARAM)VK_F4, alt_f4_dn);
    (void)SendMessageW(khw, WM_SYSKEYUP, (WPARAM)VK_F4, alt_f4_up);
    (void)SendMessageW(khw, WM_SYSKEYDOWN, (WPARAM)VK_F4, alt_f4_dn);
    memset(kbd, 0, sizeof(kbd));
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_KEYUP, (WPARAM)VK_NUMPAD5, np5_up);
    (void)SendMessageW(khw, WM_KEYUP, (WPARAM)VK_F4, f4_up);
    int km_after_alt_f = g_kp_sc_keymenu_count;

    // Alt+Shift+Space -> release Shift -> repeat -> release Space: stays unconsumed (no SC_KEYMENU).
    kbd[VK_MENU] = 0x80u;
    kbd[VK_LMENU] = 0x80u;
    kbd[VK_SHIFT] = 0x80u;
    kbd[VK_LSHIFT] = 0x80u;
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_SYSKEYDOWN, (WPARAM)VK_SPACE, alt_sp_lp);
    (void)SendMessageW(khw, WM_SYSCHAR, (WPARAM)L' ', alt_sp_lp);
    kbd[VK_SHIFT] = 0u;
    kbd[VK_LSHIFT] = 0u;
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_SYSKEYDOWN, (WPARAM)VK_SPACE, alt_sp_rep);
    (void)SendMessageW(khw, WM_SYSCHAR, (WPARAM)L' ', alt_sp_rep);
    (void)SendMessageW(khw, WM_SYSKEYUP, (WPARAM)VK_SPACE, alt_sp_up);
    int km_after_alt_shift_sp = g_kp_sc_keymenu_count;

    // Win+Alt+Space emits EV_KEY and suppresses WM_SYSCHAR (no SC_KEYMENU).
    kbd[VK_LWIN] = 0x80u;
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_SYSKEYDOWN, (WPARAM)VK_SPACE, alt_sp_lp);
    (void)SendMessageW(khw, WM_SYSCHAR, (WPARAM)L' ', alt_sp_lp);
    int km_after_win_alt_sp = g_kp_sc_keymenu_count;

    // Bare Alt+Space forwards WM_SYSCHAR (SC_KEYMENU) and suppresses EV_KEY + UI_EV_KEY_UP in both
    // release orders (Alt still held, and Alt released before Space).
    kbd[VK_LWIN] = 0u;
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_SYSKEYDOWN, (WPARAM)VK_SPACE, alt_sp_lp);
    (void)SendMessageW(khw, WM_SYSCHAR, (WPARAM)L' ', alt_sp_lp);
    (void)SendMessageW(khw, WM_SYSKEYUP, (WPARAM)VK_SPACE, alt_sp_up);
    (void)SendMessageW(khw, WM_SYSKEYDOWN, (WPARAM)VK_SPACE, alt_sp_lp);
    int km_after_bare_alt_sp = g_kp_sc_keymenu_count;

    // Release Space after Alt is up; also verify WM_KILLFOCUS clears consumed_keys and extended
    // scancode survives on named EV_KEY (VK_DELETE = 0x153).
    memset(kbd, 0, sizeof(kbd));
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_KEYUP, (WPARAM)VK_SPACE, sp_up);
    // Consumed Alt+Numpad5 cleared by WM_KILLFOCUS does not suppress a later key-up.
    kbd[VK_MENU] = 0x80u;
    kbd[VK_LMENU] = 0x80u;
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_SYSKEYDOWN, (WPARAM)VK_NUMPAD5, alt_np5_dn);
    memset(kbd, 0, sizeof(kbd));
    (void)SetKeyboardState(kbd);
    (void)SendMessageW(khw, WM_KILLFOCUS, 0, 0);
    (void)SendMessageW(khw, WM_KEYUP, (WPARAM)VK_NUMPAD5, np5_up);
    (void)SendMessageW(khw, WM_KEYDOWN, (WPARAM)VK_DELETE, (LPARAM)(uintptr_t)((0x153u << 16) | 1u));
    (void)SendMessageW(khw, WM_KEYUP, (WPARAM)'A', (LPARAM)(uintptr_t)(0xC0000001u | (0x1Eu << 16)));

    n = blood_ui_poll(kh, 0uLL, evs, 32uLL);
    sn = 0uLL;
    for (uint64_t i = 0uLL; i < n && sn < 16uLL; i++) {
        if (evs[i].kind == UI_INBOX_EV_KEY || evs[i].kind == UI_INBOX_EV_TEXT || evs[i].kind == UI_EV_KEY_UP) {
            seq[sn++] = evs[i];
        }
    }
    bool alt_ok = (sn == 8uLL)
        && (seq[0].kind == UI_INBOX_EV_KEY && seq[0].mods == UI_MOD_OPT && seq[0].a == 'f' && seq[0].b == 0x21)
        && (seq[1].kind == UI_INBOX_EV_KEY && seq[1].mods == (UI_MOD_OPT | UI_MOD_SHIFT) && seq[1].a == UI_KEY_SPACE && seq[1].b == 0x39)
        && (seq[2].kind == UI_INBOX_EV_KEY && seq[2].mods == (UI_MOD_OPT | UI_MOD_REPEAT) && seq[2].a == UI_KEY_SPACE && seq[2].b == 0x39)
        && (seq[3].kind == UI_EV_KEY_UP && seq[3].mods == UI_MOD_OPT && seq[3].a == UI_KEY_SPACE && seq[3].b == 0x39)
        && (seq[4].kind == UI_INBOX_EV_KEY && seq[4].mods == (UI_MOD_OPT | UI_MOD_CTRL) && seq[4].a == UI_KEY_SPACE && seq[4].b == 0x39)
        && (seq[5].kind == UI_EV_KEY_UP && seq[5].mods == 0u && seq[5].a == '5' && seq[5].b == 0x4C)
        && (seq[6].kind == UI_INBOX_EV_KEY && seq[6].mods == 0u && seq[6].a == UI_KEY_DELETE && seq[6].b == 0x153)
        && (seq[7].kind == UI_EV_KEY_UP && seq[7].mods == 0u && seq[7].a == 'a' && seq[7].b == 0x1E)
        && (km_after_alt_f == 0 && km_after_alt_shift_sp == 0 && km_after_win_alt_sp == 0 && km_after_bare_alt_sp == 1)
        && (g_kp_sc_close_count == 2);

    if (g_kp_prev_wndproc) {
        (void)SetWindowLongPtrW(khw, GWLP_WNDPROC, (LONG_PTR)g_kp_prev_wndproc);
        g_kp_prev_wndproc = NULL;
    }
    if (had_kbd) (void)SetKeyboardState(saved_kbd);
    (void)blood_ui_close(kh);

    bool ok = rollover_ok && f11_shift_ok && alt_ok;
    if (!ok) {
        fprintf(stderr, "smoke_shell_win[key_parity]: rollover=%d f11_shift=%d alt=%d (sn=%llu km=%d/%d/%d/%d close=%d)\n",
                rollover_ok, f11_shift_ok, alt_ok, (unsigned long long)sn,
                km_after_alt_f, km_after_alt_shift_sp, km_after_win_alt_sp, km_after_bare_alt_sp, g_kp_sc_close_count);
    }
    return ok;
}

static bool test_live_hidden_win32_dcomp_and_leaks(void) {
    static const uint8_t title[] = "Blood Hidden DComp";
    // Warm up one window cycle so one-time OS loader/DXGI/DComp/DWM handles settle.
    uint64_t warm = blood_ui_open(256uLL, 160uLL, title, sizeof(title) - 1u, UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN);
    if (warm == 0uLL) {
        fprintf(stderr, "smoke_shell_win[win32_dcomp]: warm blood_ui_open failed\n");
        return false;
    }
    (void)blood_ui_close(warm);

    DWORD h_before = 0u, h_after = 0u;
    (void)GetProcessHandleCount(GetCurrentProcess(), &h_before);

    uint64_t host = blood_ui_open(320uLL, 200uLL, title, sizeof(title) - 1u, UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN);
    if (host == 0uLL) {
        fprintf(stderr, "smoke_shell_win[win32_dcomp]: blood_ui_open failed\n");
        return false;
    }

    UiDisplayMetrics dm_win = { 0 }, dm_ptr = { 0 };
    bool disp_ok = (blood_ui_window_display(host, &dm_win, 1uLL) == 1uLL)
                && (blood_ui_display_at_pointer(host, &dm_ptr, 1uLL) == 1uLL)
                && (dm_win.scale >= 1.0f)
                && ((dm_win.flags & UI_DISPLAY_TOP_LEFT_ORIGIN) != 0u);

    GlassKnobs gk = { .glass_opacity = 0.7f, .frost_opacity = 0.3f, .style = GlassStyle_Regular, .appearance = GlassAppearance_Dark };
    bool dwm_ok = (blood_ui_set_glass(host, &gk, 1uLL) == 0uLL)
               && (blood_ui_set_screen_share_private(host, 1uLL) == 1uLL)
               && (blood_ui_set_screen_share_private(host, 0uLL) == 1uLL);

    // Window.pixel_size() query must return live windowed dimensions BEFORE any offscreen render.
    uint64_t pre_dims = blood_ui_read_pixels(host, NULL, 0uLL);
    uint32_t pre_w = (uint32_t)(pre_dims >> 32);
    uint32_t pre_h = (uint32_t)(pre_dims & 0xFFFFFFFFuLL);
    uint8_t pre_scratch[16] = { 0 };
    bool pre_dims_ok = (pre_w > 0u && pre_h > 0u)
                    && (blood_ui_read_pixels(host, pre_scratch, sizeof(pre_scratch)) == 0uLL);

    // Offscreen present + readback + PNG screenshot (including UTF-8 Unicode path) on a live windowed DComp host!
    QuadInst q = make_quad(0.0f, 0.0f, 320.0f, 200.0f, 30u, 190u, 70u);
    (void)blood_ui_present_frame(
        host, &q, 1uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL,
        NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, UI_PRESENT_OFFSCREEN | 2uLL, 0uLL
    );
    uint64_t dims = blood_ui_read_pixels(host, NULL, 0uLL);
    wchar_t wtmp_dir[MAX_PATH] = { 0 };
    wchar_t wpng_path[MAX_PATH] = { 0 };
    char utf8_png_path[MAX_PATH * 4] = { 0 };
    bool png_ok = false;
    bool utf8_png_ok = false;
    DWORD wtn = GetTempPathW(MAX_PATH, wtmp_dir);
    if (wtn > 0u && wtn < MAX_PATH) {
        int wn = swprintf(wpng_path, MAX_PATH, L"%lsblood_win_caf\x00E9_shot_%lu.png", wtmp_dir, (unsigned long)GetCurrentProcessId());
        if (wn > 0 && wn < MAX_PATH) {
            int u8n = WideCharToMultiByte(CP_UTF8, 0u, wpng_path, -1, utf8_png_path, (int)sizeof(utf8_png_path), NULL, NULL);
            if (u8n > 1) {
                png_ok = (blood_ui_screenshot(host, (const uint8_t *)utf8_png_path, (uint64_t)(u8n - 1)) == 1uLL);
                if (png_ok) {
                    FILE *pf = NULL;
                    if (_wfopen_s(&pf, wpng_path, L"rb") == 0 && pf != NULL) {
                        uint8_t sig[8] = { 0 };
                        static const uint8_t want_sig[8] = { 0x89u, 'P', 'N', 'G', '\r', '\n', 0x1Au, '\n' };
                        utf8_png_ok = (fread(sig, 1u, 8u, pf) == 8u) && (memcmp(sig, want_sig, 8u) == 0);
                        (void)fclose(pf);
                    }
                }
                (void)DeleteFileW(wpng_path);
            }
        }
    }
    bool off_ok = (dims != 0uLL) && (dims == pre_dims) && png_ok && utf8_png_ok;

    // Suppress Alt modal freeze & warning beep: WM_SYSCOMMAND(SC_KEYMENU) -> 0, WM_MENUCHAR -> MNC_CLOSE.
    HWND hw = (HWND)ui_win_hwnd_for_host(host);
    bool menu_ok = (hw != NULL)
        && (SendMessageW(hw, WM_SYSCOMMAND, SC_KEYMENU, 0) == 0)
        && (SendMessageW(hw, WM_SYSCOMMAND, SC_KEYMENU, (LPARAM)L'f') == 0)
        && (SendMessageW(hw, WM_MENUCHAR, MAKEWPARAM(L'f', MF_POPUP), 0) == MAKELRESULT(0, MNC_CLOSE))
        && (SendMessageW(hw, WM_SYSCHAR, (WPARAM)L'f', 0) == 0);

    // Cross-process click-through overlay HUD must carry WS_EX_LAYERED | WS_EX_TRANSPARENT.
    static const uint8_t hud_title[] = "Blood ClickThrough HUD";
    uint64_t hud = blood_ui_open(
        160uLL, 80uLL, hud_title, sizeof(hud_title) - 1u,
        UI_WINDOW_OVERLAY_HUD | UI_WINDOW_START_HIDDEN | UI_WINDOW_IGNORES_MOUSE
    );
    HWND hud_hw = hud != 0uLL ? (HWND)ui_win_hwnd_for_host(hud) : NULL;
    LONG_PTR hud_ex = hud_hw ? GetWindowLongPtrW(hud_hw, GWL_EXSTYLE) : 0;
    bool clickthrough_ok = (hud != 0uLL && hud_hw != NULL)
        && ((hud_ex & (WS_EX_LAYERED | WS_EX_TRANSPARENT)) == (WS_EX_LAYERED | WS_EX_TRANSPARENT));
    if (hud != 0uLL) (void)blood_ui_close(hud);

    // Cross-thread PostMessageW(hwnd, WM_APP+1) wake test on a real HWND!
    WakeArgs wa = { .host = host, .delay_ms = 20u };
    ULONGLONG t0 = GetTickCount64();
    HANDLE th = CreateThread(NULL, 0u, wake_thread_proc, &wa, 0u, NULL);
    HostEvent evs[4];
    uint64_t wn = blood_ui_poll(host, 1500uLL, evs, 4uLL);
    ULONGLONG elapsed = GetTickCount64() - t0;
    if (th) {
        WaitForSingleObject(th, 2000u);
        CloseHandle(th);
    }
    bool wake_ok = (wn >= 1uLL && elapsed < 500uLL);

    // P0/c122 + P1/c124/c125: real-HWND WM_SIZE paths borrow WinShell by HWND and defer
    // sibling teardown until the active window procedure borrow exits.
    bool wm_borrow_ok = false;
    {
        static const uint8_t size_title[] = "Blood WmSize Borrow";
        uint64_t wm_host = blood_ui_open(
            320uLL, 200uLL, size_title, sizeof(size_title) - 1u,
            UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN
        );
        HWND wm_hw = wm_host != 0uLL ? (HWND)ui_win_hwnd_for_host(wm_host) : NULL;
        if (wm_host != 0uLL && wm_hw != NULL) {
            // Seed a stale EV_RESIZE; WM_SIZE live dispatch must drop it before the callback.
            (void)blood_ui_post_event(wm_host, 2uLL, 0uLL, 111LL * 16LL, 222LL * 16LL);
            (void)PostMessageW(wm_hw, WM_SIZE, (WPARAM)SIZE_RESTORED, MAKELPARAM(400, 300));
            WmSizeProbe sp = { 0 };
            sp.reentry_ok = true;
            HostEvent wm_evs[4];
            uint64_t wm_rem = blood_ui_poll_live(
                wm_host, 0uLL, wm_evs, 4uLL, live_cb_wm_size, (uint64_t)(uintptr_t)&sp
            );
            bool stale_dropped = (blood_ui_poll(wm_host, 0uLL, wm_evs, 4uLL) == 0uLL);
            wm_borrow_ok = (sp.calls == 1uLL && sp.target == wm_host && sp.toggle_blocked
                         && sp.reentry_ok && wm_rem == 0uLL && stale_dropped
                         && sp.last_a > 0 && sp.last_b > 0
                         && sp.last_a != 111 * 16 && sp.last_b != 222 * 16);
        }
        if (wm_host != 0uLL) (void)blood_ui_close(wm_host);
    }

    // Sibling B's posted WM_SIZE dispatches during poll_live(A); the live callback closes B,
    // deferring DestroyWindow until B's wndproc borrow exits while A stays alive.
    bool sibling_close_ok = false;
    {
        static const uint8_t sib_a_title[] = "Blood Sibling A";
        static const uint8_t sib_b_title[] = "Blood Sibling B";
        uint64_t sib_a = blood_ui_open(
            320uLL, 200uLL, sib_a_title, sizeof(sib_a_title) - 1u,
            UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN
        );
        uint64_t sib_b = blood_ui_open(
            320uLL, 200uLL, sib_b_title, sizeof(sib_b_title) - 1u,
            UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN
        );
        HWND sib_b_hw = sib_b != 0uLL ? (HWND)ui_win_hwnd_for_host(sib_b) : NULL;
        if (sib_a != 0uLL && sib_b != 0uLL && sib_b_hw != NULL) {
            (void)PostMessageW(sib_b_hw, WM_SIZE, (WPARAM)SIZE_RESTORED, MAKELPARAM(400, 300));
            WmSizeProbe sp = { 0 };
            sp.reentry_ok = true;
            sp.close_target = true;
            sp.send_second_wm_close = true;
            sp.watched_hwnd = sib_b_hw;
            HostEvent sib_evs[4];
            uint64_t sib_rem = blood_ui_poll_live(
                sib_a, 0uLL, sib_evs, 4uLL, live_cb_wm_size, (uint64_t)(uintptr_t)&sp
            );
            bool b_gone = !IsWindow(sib_b_hw)
                       && (ui_win_hwnd_for_host(sib_b) == NULL)
                       && (blood_ui_post_event(sib_b, 1uLL, 0uLL, 0, 0) == 0uLL);
            bool a_alive = (ui_win_hwnd_for_host(sib_a) != NULL);
            sibling_close_ok = (sp.calls == 1uLL && sp.target == sib_b && sp.toggle_blocked
                             && sp.reentry_ok && sp.second_close_consumed
                             && sp.closed_still_window && sib_rem == 0uLL && b_gone && a_alive);
        }
        if (sib_b != 0uLL) (void)blood_ui_close(sib_b);
        if (sib_a != 0uLL) (void)blood_ui_close(sib_a);
    }

    // Posted VK_F11 toggles fullscreen via the borrowing ABI entry; its synchronous WM_SIZE
    // runs the live callback which closes the shell mid-transition without crash or UAF.
    bool f11_live_close_ok = false;
    {
        static const uint8_t f11_title[] = "Blood F11 Live Close";
        uint64_t f11_host = blood_ui_open(
            320uLL, 200uLL, f11_title, sizeof(f11_title) - 1u,
            UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN
        );
        HWND f11_hw = f11_host != 0uLL ? (HWND)ui_win_hwnd_for_host(f11_host) : NULL;
        if (f11_host != 0uLL && f11_hw != NULL) {
            (void)PostMessageW(f11_hw, WM_KEYDOWN, (WPARAM)VK_F11, 0);
            WmSizeProbe sp = { 0 };
            sp.reentry_ok = true;
            sp.close_target = true;
            sp.send_second_wm_close = true;
            sp.watched_hwnd = f11_hw;
            HostEvent f11_evs[4];
            uint64_t f11_rem = blood_ui_poll_live(
                f11_host, 0uLL, f11_evs, 4uLL, live_cb_wm_size, (uint64_t)(uintptr_t)&sp
            );
            bool f11_gone = (ui_win_hwnd_for_host(f11_host) == NULL)
                         && !IsWindow(f11_hw)
                         && (blood_ui_post_event(f11_host, 1uLL, 0uLL, 0, 0) == 0uLL);
            f11_live_close_ok = (sp.calls == 1uLL && sp.target == f11_host && sp.toggle_blocked
                              && sp.reentry_ok && sp.second_close_consumed
                              && sp.closed_still_window && f11_rem == 0uLL && f11_gone);
        }
        if (f11_host != 0uLL) (void)blood_ui_close(f11_host);
    }

    // Direct VK_F11 toggles fullscreen on and off cleanly on a live hidden HWND.
    bool f11_toggle_ok = false;
    {
        static const uint8_t f11_ok_title[] = "Blood F11 Toggle";
        uint64_t f11_ok_host = blood_ui_open(
            320uLL, 200uLL, f11_ok_title, sizeof(f11_ok_title) - 1u,
            UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN
        );
        HWND f11_ok_hw = f11_ok_host != 0uLL ? (HWND)ui_win_hwnd_for_host(f11_ok_host) : NULL;
        if (f11_ok_host != 0uLL && f11_ok_hw != NULL) {
            LONG_PTR style_before = GetWindowLongPtrW(f11_ok_hw, GWL_STYLE);
            LRESULT r_on = SendMessageW(f11_ok_hw, WM_KEYDOWN, (WPARAM)VK_F11, 0);
            LONG_PTR style_on = GetWindowLongPtrW(f11_ok_hw, GWL_STYLE);
            bool alive_on = (ui_win_hwnd_for_host(f11_ok_host) == (void *)f11_ok_hw);
            LRESULT r_off = SendMessageW(f11_ok_hw, WM_KEYDOWN, (WPARAM)VK_F11, 0);
            LONG_PTR style_off = GetWindowLongPtrW(f11_ok_hw, GWL_STYLE);
            bool alive_off = (ui_win_hwnd_for_host(f11_ok_host) == (void *)f11_ok_hw);
            f11_toggle_ok = (r_on == 0 && r_off == 0 && alive_on && alive_off
                          && ((DWORD)style_before & WS_OVERLAPPEDWINDOW) != 0u
                          && ((DWORD)style_on & WS_OVERLAPPEDWINDOW) == 0u
                          && ((DWORD)style_off & WS_OVERLAPPEDWINDOW) == ((DWORD)style_before & WS_OVERLAPPEDWINDOW));
        }
        if (f11_ok_host != 0uLL) (void)blood_ui_close(f11_ok_host);
    }

    // Off-thread blood_ui_close is refused (owner-thread enforced) so a live HWND is never freed
    // remotely and the owner thread's STA CoUninitialize stays balanced.
    bool off_thread_close_ok = false;
    {
        static const uint8_t off_close_title[] = "Blood OffThread Close";
        uint64_t off_host = blood_ui_open(
            200uLL, 120uLL, off_close_title, sizeof(off_close_title) - 1u,
            UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN
        );
        HWND off_hw = off_host != 0uLL ? (HWND)ui_win_hwnd_for_host(off_host) : NULL;
        if (off_host != 0uLL && off_hw != NULL) {
            CloseThreadArgs ca = { .host = off_host, .ret = 0uLL, .err = 0u };
            HANDLE cth = CreateThread(NULL, 0u, close_thread_proc, &ca, 0u, NULL);
            if (cth) {
                if (WaitForSingleObject(cth, 2000u) != WAIT_OBJECT_0) {
                    fprintf(stderr, "smoke_shell_win: off-thread close worker did not finish\n");
                    fflush(stderr);
                    _Exit(2);
                }
                (void)CloseHandle(cth);
                bool refused = (ca.ret == UI_CLOSE_WRONG_THREAD)
                            && (ca.err == (DWORD)ERROR_ACCESS_DENIED)
                            && (IsWindow(off_hw) != FALSE)
                            && (ui_win_hwnd_for_host(off_host) == (void *)off_hw);
                uint64_t owner_close_ret = blood_ui_close(off_host);
                off_thread_close_ok = refused && (owner_close_ret == 0uLL) && !IsWindow(off_hw)
                                   && (ui_win_hwnd_for_host(off_host) == NULL);
            }
        }
        if (off_host != 0uLL) (void)blood_ui_close(off_host);
    }

    // Off-thread blood_ui_adopt rejects windowed shells before mutating hotkeys, IME, cursor, a11y,
    // or the inbox, so a queued event survives intact and the HWND stays live.
    bool off_thread_adopt_ok = false;
    {
        static const uint8_t off_adopt_title[] = "Blood OffThread Adopt";
        uint64_t off_ad_host = blood_ui_open(
            200uLL, 120uLL, off_adopt_title, sizeof(off_adopt_title) - 1u,
            UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN
        );
        HWND off_ad_hw = off_ad_host != 0uLL ? (HWND)ui_win_hwnd_for_host(off_ad_host) : NULL;
        if (off_ad_host != 0uLL && off_ad_hw != NULL) {
            HostEvent drain[8];
            while (blood_ui_poll(off_ad_host, 0uLL, drain, 8uLL) > 0uLL) {}
            bool posted = blood_ui_post_event(off_ad_host, 14uLL, 0uLL, 4242, 777) == 1uLL;
            AdoptThreadArgs aa = { .host = off_ad_host, .ret = 1uLL, .err = 0u };
            HANDLE ath = CreateThread(NULL, 0u, adopt_thread_proc, &aa, 0u, NULL);
            if (ath) {
                if (WaitForSingleObject(ath, 2000u) != WAIT_OBJECT_0) {
                    fprintf(stderr, "smoke_shell_win: off-thread adopt worker did not finish\n");
                    fflush(stderr);
                    _Exit(2);
                }
                (void)CloseHandle(ath);
                HostEvent ad_evs[4];
                uint64_t an = blood_ui_poll(off_ad_host, 0uLL, ad_evs, 4uLL);
                bool event_intact = (an == 1uLL)
                    && (ad_evs[0].kind == 14u)
                    && (ad_evs[0].a == 4242) && (ad_evs[0].b == 777);
                bool refused = posted
                    && (aa.ret == 0uLL)
                    && (aa.err == (DWORD)ERROR_ACCESS_DENIED)
                    && (IsWindow(off_ad_hw) != FALSE)
                    && (ui_win_hwnd_for_host(off_ad_host) == (void *)off_ad_hw)
                    && event_intact;
                uint64_t owner_close_ret = blood_ui_close(off_ad_host);
                off_thread_adopt_ok = refused && (owner_close_ret == 0uLL)
                                   && !IsWindow(off_ad_hw)
                                   && (ui_win_hwnd_for_host(off_ad_host) == NULL);
            }
        }
        if (off_ad_host != 0uLL) (void)blood_ui_close(off_ad_host);
    }

    // DWM immersive dark mode attribute matches default-dark vs UI_WINDOW_LIGHT and set_theme.
    bool theme_dwm_ok = false;
    {
        static const uint8_t light_title[] = "Blood Light Theme";
        uint64_t light_host = blood_ui_open(
            320uLL, 200uLL, light_title, sizeof(light_title) - 1u,
            UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN | UI_WINDOW_LIGHT
        );
        HWND light_hw = light_host != 0uLL ? (HWND)ui_win_hwnd_for_host(light_host) : NULL;
        if (light_host != 0uLL && light_hw != NULL && hw != NULL) {
            bool bad_val_ok = (blood_ui_set_theme(host, 2uLL) == 0uLL);
            BOOL dark_val = FALSE;
            BOOL light_val = TRUE;
            HRESULT dark_hr = DwmGetWindowAttribute(hw, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_val, sizeof(dark_val));
            HRESULT light_hr = DwmGetWindowAttribute(light_hw, DWMWA_USE_IMMERSIVE_DARK_MODE, &light_val, sizeof(light_val));
            bool attr_supported = SUCCEEDED(dark_hr) && SUCCEEDED(light_hr);
            if (attr_supported) {
                bool initial_ok = (dark_val != FALSE) && (light_val == FALSE);
                bool flip_ok = (blood_ui_set_theme(host, 1uLL) == 1uLL)
                            && (blood_ui_set_theme(light_host, 0uLL) == 1uLL);
                BOOL mid_dark = TRUE;
                BOOL mid_light = FALSE;
                HRESULT mid_dark_hr = DwmGetWindowAttribute(hw, DWMWA_USE_IMMERSIVE_DARK_MODE, &mid_dark, sizeof(mid_dark));
                HRESULT mid_light_hr = DwmGetWindowAttribute(light_hw, DWMWA_USE_IMMERSIVE_DARK_MODE, &mid_light, sizeof(mid_light));
                bool mid_ok = SUCCEEDED(mid_dark_hr) && SUCCEEDED(mid_light_hr)
                           && (mid_dark == FALSE) && (mid_light != FALSE);
                bool restore_ok = (blood_ui_set_theme(host, 0uLL) == 1uLL)
                               && (blood_ui_set_theme(light_host, 1uLL) == 1uLL);
                BOOL dark_after = FALSE;
                BOOL light_after = TRUE;
                HRESULT dark_hr2 = DwmGetWindowAttribute(hw, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_after, sizeof(dark_after));
                HRESULT light_hr2 = DwmGetWindowAttribute(light_hw, DWMWA_USE_IMMERSIVE_DARK_MODE, &light_after, sizeof(light_after));
                bool after_ok = SUCCEEDED(dark_hr2) && SUCCEEDED(light_hr2)
                             && (dark_after != FALSE) && (light_after == FALSE);
                theme_dwm_ok = bad_val_ok && initial_ok && flip_ok && mid_ok && restore_ok && after_ok;
            } else {
                uint64_t unsup_r1 = blood_ui_set_theme(host, 1uLL);
                uint64_t unsup_r2 = blood_ui_set_theme(host, 0uLL);
                uint64_t unsup_r3 = blood_ui_set_theme(light_host, 0uLL);
                uint64_t unsup_r4 = blood_ui_set_theme(light_host, 1uLL);
                bool unsupported_ok = (unsup_r1 == 0uLL || unsup_r1 == 1uLL)
                                   && (unsup_r2 == 0uLL || unsup_r2 == 1uLL)
                                   && (unsup_r3 == 0uLL || unsup_r3 == 1uLL)
                                   && (unsup_r4 == 0uLL || unsup_r4 == 1uLL);
                theme_dwm_ok = bad_val_ok && unsupported_ok && FAILED(dark_hr) && FAILED(light_hr);
            }
        }
        if (light_host != 0uLL) (void)blood_ui_close(light_host);
    }

    uint64_t d3d_errs = ui_win_debug_error_count(host);
    (void)blood_ui_close(host);

    (void)GetProcessHandleCount(GetCurrentProcess(), &h_after);
    int64_t h_delta = (int64_t)h_after - (int64_t)h_before;
    bool leak_ok = (h_delta <= 0);

    // Headless shells skip STA COM / HWND and may be adopted, polled, and closed from another
    // thread when externally serialized; 18 sequential transfers exceed UI_MAX_WINDOWS (16)
    // without exhausting slots. Run after h_after so one-time GPU/D3D12 handle caching stays out
    // of handles_delta.
    bool headless_xfer_ok = true;
    {
        uint64_t anchor_hx = 0uLL;
        for (int i = 0; i < 18; i++) {
            if (i == 1) {
                static const uint8_t anchor_title[] = "Blood Headless Xfer Anchor";
                anchor_hx = blood_ui_open(
                    128uLL, 96uLL, anchor_title, sizeof(anchor_title) - 1u,
                    UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_SCALE_1X
                );
                if (anchor_hx == 0uLL) { headless_xfer_ok = false; break; }
            }
            static const uint8_t hx_title[] = "Blood Headless Xfer";
            uint64_t hx = blood_ui_open(
                128uLL, 96uLL, hx_title, sizeof(hx_title) - 1u,
                UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_SCALE_1X
            );
            if (hx == 0uLL) { headless_xfer_ok = false; break; }
            HeadlessXferArgs ha;
            memset(&ha, 0, sizeof(ha));
            ha.host = hx;
            ha.close_ret = UI_CLOSE_WRONG_THREAD;
            HANDLE xth = CreateThread(NULL, 0u, headless_xfer_thread_proc, &ha, 0u, NULL);
            if (!xth) {
                (void)blood_ui_close(hx);
                headless_xfer_ok = false;
                break;
            }
            if (WaitForSingleObject(xth, 10000u) != WAIT_OBJECT_0) {
                fprintf(stderr, "smoke_shell_win: headless transfer worker did not finish\n");
                fflush(stderr);
                _Exit(2);
            }
            (void)CloseHandle(xth);
            bool saw_resize = false;
            bool saw_focus = false;
            for (uint64_t k = 0uLL; k < ha.polled && k < 4uLL; k++) {
                if (ha.evs[k].kind == 2u) saw_resize = true;
                if (ha.evs[k].kind == 13u) saw_focus = true;
            }
            if (ha.adopted != hx || ha.polled < 2uLL || !saw_resize || !saw_focus
                || ha.close_ret != 0uLL || blood_ui_post_event(hx, 1uLL, 0uLL, 0, 0) != 0uLL) {
                (void)blood_ui_close(hx);
                headless_xfer_ok = false;
                break;
            }
        }
        if (anchor_hx != 0uLL) {
            if (blood_ui_close(anchor_hx) != 0uLL) headless_xfer_ok = false;
        }
    }

    // Visible-window blood_ui_open re-entrant close during ShowWindow (after h_after so one-time
    // visible-window DWM handle caching cannot perturb handles_delta).
    bool open_close_ok = false;
    {
        static const uint8_t pump_title[] = "Blood Open Close Pump";
        uint64_t pump_host = blood_ui_open(
            160uLL, 100uLL, pump_title, sizeof(pump_title) - 1u,
            UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN
        );
        if (pump_host != 0uLL) {
            // Drain any setup EV_RESIZE so the live callback fires only for the visible window.
            HostEvent drain_evs[4];
            for (int drained = 0; drained < 8; drained++) {
                if (blood_ui_poll(pump_host, 0uLL, drain_evs, 4uLL) == 0uLL) break;
            }
            WmSizeProbe sp_oc = { 0 };
            sp_oc.reentry_ok = true;
            sp_oc.close_target = true;
            sp_oc.capture_hwnd = true;
            OpenCloseCtx oc = { 0 };
            oc.probe = &sp_oc;
            g_open_close_ctx = &oc;
            UINT_PTR tid = SetTimer(NULL, 0u, 1u, open_visible_timer_proc);
            if (tid != 0u) {
                HostEvent oc_evs[4];
                for (int tries = 0; tries < 20 && !oc.timer_fired; tries++) {
                    (void)blood_ui_poll_live(
                        pump_host, 50uLL, oc_evs, 4uLL, live_cb_wm_size, (uint64_t)(uintptr_t)&sp_oc
                    );
                }
                if (!oc.timer_fired) (void)KillTimer(NULL, tid);
            }
            g_open_close_ctx = NULL;
            open_close_ok = oc.timer_fired && oc.hook_fired && (oc.opened == 0uLL)
                         && (sp_oc.calls == 1uLL) && sp_oc.toggle_blocked && sp_oc.reentry_ok
                         && sp_oc.closed_still_window
                         && oc.alive_after_wm_size && oc.gone_after_open
                         && (sp_oc.target != 0uLL)
                         && (ui_win_hwnd_for_host(sp_oc.target) == NULL);
            (void)blood_ui_close(pump_host);
        }
    }

    // Visible-window animating present + poll pacing (after h_after so visible-window DWM handle
    // caching cannot perturb handles_delta): exercises waitable-swapchain MsgWaitForMultipleObjectsEx,
    // custom poll(0) + present, and repeated polls without an intervening present (no double-wait stall).
    bool anim_pace_ok = false;
    {
        static const uint8_t anim_title[] = "Blood Anim Pace";
        uint64_t anim_host = blood_ui_open(
            160uLL, 100uLL, anim_title, sizeof(anim_title) - 1u, UI_WINDOW_STANDARD | UI_WINDOW_NO_KEY
        );
        if (anim_host != 0uLL) {
            QuadInst aq = make_quad(0.0f, 0.0f, 160.0f, 100.0f, 40u, 90u, 180u);
            HostEvent aevs[16];
            ULONGLONG at0 = GetTickCount64();
            (void)blood_ui_present_frame(
                anim_host, &aq, 1uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL,
                NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, 1uLL | 2uLL, 0uLL
            );
            bool saw_tick = false;
            for (int tries = 0; tries < 8 && !saw_tick; tries++) {
                uint64_t an = blood_ui_poll(anim_host, 50uLL, aevs, 16uLL);
                for (uint64_t k = 0uLL; k < an && k < 16uLL; k++) {
                    if (aevs[k].kind == 1u) saw_tick = true;
                }
            }
            (void)blood_ui_present_frame(
                anim_host, &aq, 1uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL,
                NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, 1uLL | 2uLL, 0uLL
            );
            (void)blood_ui_poll(anim_host, 0uLL, aevs, 16uLL);
            (void)blood_ui_present_frame(
                anim_host, &aq, 1uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL,
                NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, 1uLL | 2uLL, 0uLL
            );
            (void)blood_ui_poll(anim_host, 25uLL, aevs, 16uLL);
            (void)blood_ui_poll(anim_host, 25uLL, aevs, 16uLL);
            ULONGLONG anim_elapsed = GetTickCount64() - at0;
            uint64_t anim_errs = ui_win_debug_error_count(anim_host);
            (void)blood_ui_present_frame(
                anim_host, &aq, 1uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, NULL, 0uLL,
                NULL, 0uLL, NULL, 0uLL, NULL, 0uLL, 0uLL, 0uLL
            );
            (void)blood_ui_close(anim_host);
            anim_pace_ok = saw_tick && (anim_errs == 0uLL) && (anim_elapsed < 2000uLL);
        }
    }

    bool key_parity_ok = test_live_key_parity();

    bool ok = disp_ok && pre_dims_ok && dwm_ok && off_ok && menu_ok && clickthrough_ok && wake_ok
           && wm_borrow_ok && sibling_close_ok && f11_live_close_ok && f11_toggle_ok
           && off_thread_close_ok && off_thread_adopt_ok && headless_xfer_ok
           && theme_dwm_ok && open_close_ok && anim_pace_ok && key_parity_ok
           && leak_ok && (d3d_errs == 0uLL);
    printf("smoke_shell_win[win32_dcomp]: disp=%d(scale=%.2f) pre_dims=%d dwm=%d off=%d utf8_png=%d menu=%d clickthrough=%d wake=%d(%llums) wm_borrow=%d sibling=%d f11_live=%d f11_toggle=%d off_close=%d off_adopt=%d headless_xfer=%d theme_dwm=%d open_close=%d anim_pace=%d key_parity=%d handles_delta=%lld d3d12_errs=%llu -> %s\n",
           disp_ok, (double)dm_win.scale, pre_dims_ok, dwm_ok, off_ok, utf8_png_ok, menu_ok, clickthrough_ok, wake_ok, (unsigned long long)elapsed,
           wm_borrow_ok, sibling_close_ok, f11_live_close_ok, f11_toggle_ok, off_thread_close_ok, off_thread_adopt_ok, headless_xfer_ok, theme_dwm_ok, open_close_ok, anim_pace_ok, key_parity_ok,
           (long long)h_delta, (unsigned long long)d3d_errs, ok ? "ok" : "FAILED");
    return ok;
}

static void drain_smoke_events(uint64_t h) {
    HostEvent tmp[32];
    while (blood_ui_poll(h, 0uLL, tmp, 32uLL) > 0uLL) {}
}

static bool test_pointer_leave_and_wheel(void) {
    static const uint8_t title[] = "Blood Pointer Leave Wheel";
    static const wchar_t expected_cls[] = L"BloodUiWindowClass";
    uint64_t h = blood_ui_open(
        320uLL, 200uLL, title, sizeof(title) - 1u,
        UI_WINDOW_STANDARD | UI_WINDOW_START_HIDDEN
    );
    HWND hw = h != 0uLL ? (HWND)ui_win_hwnd_for_host(h) : NULL;
    if (h == 0uLL || !hw) {
        if (h != 0uLL) (void)blood_ui_close(h);
        printf("smoke_shell_win[pointer]: open=0 -> FAILED\n");
        return false;
    }

    // Resolve the module owning the registered WndProc so this holds for both EXE and DLL builds.
    ULONG_PTR wndproc_addr = GetClassLongPtrW(hw, GCLP_WNDPROC);
    HMODULE self_mod = NULL;
    bool mod_ok = (wndproc_addr != 0u) && GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCWSTR)(uintptr_t)wndproc_addr,
        &self_mod
    ) != 0 && self_mod != NULL;
    wchar_t cls[64] = { 0 };
    bool cls_ok = mod_ok
               && (GetClassNameW(hw, cls, 64) > 0)
               && (wcscmp(cls, expected_cls) == 0)
               && (GetClassLongPtrW(hw, GCLP_HMODULE) == (ULONG_PTR)self_mod);

    UINT dpi = GetDpiForWindow(hw);
    double dpi_scale = dpi >= 48u ? (double)dpi / 96.0 : 1.0;
    HostEvent ev[16];

    // 1. WM_MOUSEWHEEL on a fresh untracked window emits EV_MOVE (client coords) before EV_SCROLL.
    drain_smoke_events(h);
    POINT pt = { 64, 96 };
    (void)ClientToScreen(hw, &pt);
    (void)SendMessageW(hw, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(pt.x, pt.y));
    uint64_t n_wh = blood_ui_poll(h, 0uLL, ev, 16uLL);
    int32_t exp_x = (int32_t)llround((64.0 / dpi_scale) * 16.0);
    int32_t exp_y = (int32_t)llround((96.0 / dpi_scale) * 16.0);
    bool wheel_ok = (n_wh >= 2uLL)
                 && (ev[0].kind == UI_INBOX_EV_MOVE && ev[0].a == exp_x && ev[0].b == exp_y)
                 && (ev[1].kind == UI_INBOX_EV_SCROLL && ev[1].a == 0 && ev[1].b == 24 * 16);

    // 2. WM_MOUSELEAVE emits off-window EV_MOVE(-16, -16) when not captured, skips it during capture.
    drain_smoke_events(h);
    (void)SendMessageW(hw, WM_MOUSELEAVE, 0u, 0);
    uint64_t n_lv = blood_ui_poll(h, 0uLL, ev, 16uLL);
    bool leave_ok = false;
    for (uint64_t i = 0uLL; i < n_lv; i++) {
        if (ev[i].kind == UI_INBOX_EV_MOVE && ev[i].a == -16 && ev[i].b == -16) leave_ok = true;
    }

    (void)SendMessageW(hw, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 50));
    bool cap_ok = (GetCapture() == hw);
    drain_smoke_events(h);
    (void)SendMessageW(hw, WM_MOUSELEAVE, 0u, 0);
    uint64_t n_cap = blood_ui_poll(h, 0uLL, ev, 16uLL);
    bool saw_cap_leave = false;
    for (uint64_t i = 0uLL; i < n_cap; i++) {
        if (ev[i].kind == UI_INBOX_EV_MOVE && ev[i].a == -16 && ev[i].b == -16) saw_cap_leave = true;
    }
    (void)SendMessageW(hw, WM_LBUTTONUP, 0u, MAKELPARAM(40, 50));
    drain_smoke_events(h);
    // Once capture is released, a subsequent WM_MOUSELEAVE resumes emitting off-window EV_MOVE.
    (void)SendMessageW(hw, WM_MOUSELEAVE, 0u, 0);
    uint64_t n_after = blood_ui_poll(h, 0uLL, ev, 16uLL);
    bool leave_after_ok = false;
    for (uint64_t i = 0uLL; i < n_after; i++) {
        if (ev[i].kind == UI_INBOX_EV_MOVE && ev[i].a == -16 && ev[i].b == -16) leave_after_ok = true;
    }
    bool drag_ok = cap_ok && !saw_cap_leave && (GetCapture() != hw) && leave_after_ok;

    // 3. WM_MOUSEHWHEEL after leave emits EV_MOVE divided by effective_scale (including ui_scale).
    (void)blood_ui_set_ui_scale(h, 1250uLL);
    drain_smoke_events(h);
    POINT pt2 = { 100, 50 };
    (void)ClientToScreen(hw, &pt2);
    (void)SendMessageW(hw, WM_MOUSEHWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(pt2.x, pt2.y));
    uint64_t n_hw = blood_ui_poll(h, 0uLL, ev, 16uLL);
    double es2 = (double)((float)dpi_scale * 1.25f);
    int32_t exp_x2 = (int32_t)llround((100.0 / es2) * 16.0);
    int32_t exp_y2 = (int32_t)llround((50.0 / es2) * 16.0);
    bool hwheel_ok = (n_hw >= 2uLL)
                  && (ev[0].kind == UI_INBOX_EV_MOVE && ev[0].a == exp_x2 && ev[0].b == exp_y2)
                  && (ev[1].kind == UI_INBOX_EV_SCROLL && ev[1].a == -24 * 16 && ev[1].b == 0);

    // 4. Synchronous wheel after WM_MOUSEMOVE updates pointer to the wheel's client coordinates.
    (void)blood_ui_set_ui_scale(h, 1000uLL);
    drain_smoke_events(h);
    (void)SendMessageW(hw, WM_MOUSEMOVE, 0u, MAKELPARAM(20, 30));
    POINT pt3 = { 120, 140 };
    (void)ClientToScreen(hw, &pt3);
    (void)SendMessageW(hw, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), MAKELPARAM(pt3.x, pt3.y));
    uint64_t n_tr = blood_ui_poll(h, 0uLL, ev, 16uLL);
    int32_t wh_x3 = (int32_t)llround((120.0 / dpi_scale) * 16.0);
    int32_t wh_y3 = (int32_t)llround((140.0 / dpi_scale) * 16.0);
    bool tracked_ok = (n_tr >= 2uLL)
                   && (ev[0].kind == UI_INBOX_EV_MOVE && ev[0].a == wh_x3 && ev[0].b == wh_y3)
                   && (ev[1].kind == UI_INBOX_EV_SCROLL && ev[1].b == -24 * 16);

    (void)blood_ui_close(h);
    WNDCLASSEXW ci;
    memset(&ci, 0, sizeof(ci));
    ci.cbSize = sizeof(ci);
    bool unreg_ok = mod_ok && (GetClassInfoExW(self_mod, expected_cls, &ci) == 0);
    bool ok = cls_ok && unreg_ok && wheel_ok && leave_ok && drag_ok && hwheel_ok && tracked_ok;
    printf("smoke_shell_win[pointer]: cls=%d unreg=%d leave=%d drag=%d wheel=%d hwheel=%d tracked=%d -> %s\n",
           cls_ok, unreg_ok, leave_ok, drag_ok, wheel_ok, hwheel_ok, tracked_ok, ok ? "ok" : "FAILED");
    return ok;
}

int main(void) {
    bool ok = true;
    ok &= test_offscreen_shell_and_43_symbols();
    ok &= test_keys_and_surrogates();
    ok &= test_clamp_rect_to_work();
    ok &= test_uia_provider_com();
    ok &= test_clipboard_utf8();
    ok &= test_live_hidden_win32_dcomp_and_leaks();
    ok &= test_set_logical_size_clamp();
    ok &= test_pointer_leave_and_wheel();
    printf("smoke_shell_win: overall -> %s\n", ok ? "ok" : "FAILED");
    return ok ? 0 : 1;
}
