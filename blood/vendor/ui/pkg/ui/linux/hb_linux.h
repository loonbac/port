// Shared HarfBuzz UTF-8 shaping and FreeType sizing helpers for text_linux.c and wgpu_linux.c
// (header-only so wgpu_linux.c need not link text_linux.c).
#ifndef BLOOD_UI_HB_LINUX_H
#define BLOOD_UI_HB_LINUX_H

#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../ui_ime.h"

// Sizes 'face' to 'px_q4' quarter-pixels. Scalable faces (including COLRv0/v1) use
// FT_Set_Char_Size with *bitmap_scale_out = 1.0f; fixed-size bitmap faces (such as CBDT
// NotoColorEmoji.ttf) pick the smallest strike >= want_px (else the largest) via FT_Select_Size
// and return want_px / strike_ppem in *bitmap_scale_out.
static inline bool ui_ft_set_size(FT_Face face, uint32_t px_q4, float *bitmap_scale_out) {
    if (!face) return false;
    if (FT_IS_SCALABLE(face) &&
        FT_Set_Char_Size(face, 0, (FT_F26Dot6)(px_q4 * 16u), 72, 72) == 0) {
        if (bitmap_scale_out) *bitmap_scale_out = 1.0f;
        return true;
    }
    if (FT_HAS_FIXED_SIZES(face) && face->num_fixed_sizes > 0 && face->available_sizes) {
        float want_px = (float)px_q4 * 0.25f;
        int best = -1;
        float best_px = 0.0f;
        for (int i = 0; i < face->num_fixed_sizes; i++) {
            const FT_Bitmap_Size *sz = &face->available_sizes[i];
            float spx = sz->y_ppem > 0 ? (float)sz->y_ppem / 64.0f : (float)sz->height;
            if (!(spx > 0.0f)) continue;
            if (best < 0) {
                best = i; best_px = spx;
            } else if (best_px < want_px) {
                if (spx > best_px) { best = i; best_px = spx; }
            } else if (spx >= want_px && spx < best_px) {
                best = i; best_px = spx;
            }
        }
        if (best >= 0 && FT_Select_Size(face, best) == 0) {
            if (bitmap_scale_out) *bitmap_scale_out = want_px / best_px;
            return true;
        }
    }
    return false;
}

static inline uint32_t ui_utf8_next_off(const uint8_t *s, uint32_t len, uint32_t off) {
    if (off >= len) return len;
    uint32_t i = off + 1u;
    while (i < len && i - off < 4u && (s[i] & 0xC0u) == 0x80u) i++;
    return i;
}

static inline bool ui_is_emoji_ignorable(uint32_t cp) {
    return cp == 0xFE0Eu || cp == 0xFE0Fu || cp == 0x200Du;
}

static inline bool ui_is_emoji_bmp(uint32_t cp) {
    return (cp >= 0x2300u && cp <= 0x23FFu) ||
           (cp >= 0x2600u && cp <= 0x27BFu) ||
           (cp >= 0x2B00u && cp <= 0x2BFFu) ||
           cp == 0x203Cu || cp == 0x2049u || cp == 0x2122u || cp == 0x2139u ||
           cp == 0x3030u || cp == 0x303Du || cp == 0x3297u || cp == 0x3299u;
}

// Upper bound on one emoji candidate span: 32 scalars / 128 UTF-8 bytes covers all RGI ZWJ and
// subdivision flag tag sequences with headroom while keeping per-span shaping bounded.
#define UI_EMOJI_SPAN_MAX_SCALARS 32u
#define UI_EMOJI_SPAN_MAX_BYTES   128u

static inline bool ui_is_emoji_base(uint32_t cp) {
    return (cp >= 0x1F000u && cp <= 0x1FAFFu) || ui_is_emoji_bmp(cp);
}

// Scalars eligible to follow U+200D (ZWJ) in an emoji sequence, including BMP directional arrows
// (U+2194..U+2199) used by head-shaking ZWJ sequences.
static inline bool ui_is_emoji_zwj_part(uint32_t cp) {
    return ui_is_emoji_base(cp) || (cp >= 0x2194u && cp <= 0x2199u);
}

// Returns the exclusive UTF-8 byte end (> b0) if the scalar at b0 starts an emoji candidate
// sequence (including VS16, keycap, skin-tone modifiers, ZWJ sequences, tag sequences, and paired
// regional indicators), or 0 when the primary/monochrome path should handle it. Spans stop at
// UI_EMOJI_SPAN_MAX_SCALARS / UI_EMOJI_SPAN_MAX_BYTES on a scalar boundary without a trailing ZWJ.
static inline uint32_t ui_emoji_span_end(
    const uint8_t *s, uint32_t len, uint32_t b0, bool primary_missing
) {
    if (b0 >= len) return 0u;
    uint32_t cp = ui_utf8_scalar_at(s, len, b0);
    uint32_t b1 = ui_utf8_next_off(s, len, b0);
    if (b1 - b0 > UI_EMOJI_SPAN_MAX_BYTES) return 0u;
    uint32_t next_cp = b1 < len ? ui_utf8_scalar_at(s, len, b1) : 0u;
    if (next_cp == 0xFE0Eu) return 0u; // Explicit text presentation (VS15).
    bool has_vs16 = next_cp == 0xFE0Fu;
    bool has_keycap = next_cp == 0x20E3u;
    if (has_vs16 && b1 < len) {
        uint32_t b2 = ui_utf8_next_off(s, len, b1);
        if (b2 < len && ui_utf8_scalar_at(s, len, b2) == 0x20E3u) has_keycap = true;
    }
    bool is_ri = cp >= 0x1F1E6u && cp <= 0x1F1FFu;
    bool is_smp_emoji = (cp >= 0x1F300u && cp <= 0x1FAFFu) || is_ri;
    bool want = has_vs16 || has_keycap || is_smp_emoji ||
                (primary_missing && ui_is_emoji_base(cp));
    if (!want) return 0u;
    bool prev_ri = is_ri;
    uint32_t scalars = 1u;
    while (b1 < len) {
        uint32_t c = ui_utf8_scalar_at(s, len, b1);
        if (c == 0xFE0Fu || c == 0x20E3u ||
            (c >= 0x1F3FBu && c <= 0x1F3FFu) ||
            (c >= 0xE0020u && c <= 0xE007Fu)) {
            if (scalars + 1u > UI_EMOJI_SPAN_MAX_SCALARS) break;
            uint32_t next = ui_utf8_next_off(s, len, b1);
            if (next - b0 > UI_EMOJI_SPAN_MAX_BYTES) break;
            b1 = next;
            scalars += 1u;
            prev_ri = false;
        } else if (c == 0x200Du) {
            if (scalars + 2u > UI_EMOJI_SPAN_MAX_SCALARS) break;
            uint32_t after = ui_utf8_next_off(s, len, b1);
            if (after >= len) break;
            if (!ui_is_emoji_zwj_part(ui_utf8_scalar_at(s, len, after))) break;
            uint32_t next = ui_utf8_next_off(s, len, after);
            if (next - b0 > UI_EMOJI_SPAN_MAX_BYTES) break;
            b1 = next;
            scalars += 2u;
            prev_ri = false;
        } else if (prev_ri && c >= 0x1F1E6u && c <= 0x1F1FFu) {
            if (scalars + 1u > UI_EMOJI_SPAN_MAX_SCALARS) break;
            uint32_t next = ui_utf8_next_off(s, len, b1);
            if (next - b0 > UI_EMOJI_SPAN_MAX_BYTES) break;
            b1 = next;
            scalars += 1u;
            prev_ri = false;
        } else {
            break;
        }
    }
    return b1;
}

// Returns 0 when HarfBuzz shaped 'span' into at least one real glyph and no non-ignorable .notdef.
// Otherwise returns the exclusive span-relative byte offset past the last non-ignorable .notdef
// (or span_len when no real glyph was produced) so callers skip re-shaping suffixes that still
// contain the missing scalar while still trying a valid trailing emoji.
static inline uint32_t ui_emoji_shape_fail_end(
    const hb_glyph_info_t *info, unsigned int count, const uint8_t *span, uint32_t span_len
) {
    bool any = false;
    uint32_t fail_end = 0u;
    for (unsigned int k = 0; k < count; k++) {
        if (info[k].codepoint != 0u) {
            any = true;
        } else if (!ui_is_emoji_ignorable(ui_utf8_scalar_at(span, span_len, info[k].cluster))) {
            uint32_t end = ui_utf8_next_off(span, span_len, info[k].cluster);
            if (end > fail_end) fail_end = end;
        }
    }
    if (fail_end > 0u) return fail_end;
    return any ? 0u : span_len;
}

// Clears 'buf', adds 'len' UTF-8 bytes from 's' with monotone-character clusters, guesses segment
// properties, and shapes with 'hb'.
static inline void ui_hb_shape_utf8(
    hb_font_t *hb, FT_Face ft, hb_buffer_t *buf, const uint8_t *s, uint32_t len
) {
    // Fixed-width fonts such as Nimbus Mono PS fold "fi" into a single-cell glyph under liga/clig.
    // Disable both for fixed-width monochrome faces while keeping rlig, calt, proportional, and
    // color emoji faces intact.
    static const hb_feature_t k_fixed_width_features[2] = {
        { HB_TAG('l', 'i', 'g', 'a'), 0u, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END },
        { HB_TAG('c', 'l', 'i', 'g'), 0u, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END },
    };
    hb_buffer_clear_contents(buf);
    // Keep control bytes in their own clusters so a following combining mark (including in RTL)
    // is never mistaken for the control byte when suppressing tabs, CR, and LF.
    hb_buffer_set_cluster_level(buf, HB_BUFFER_CLUSTER_LEVEL_MONOTONE_CHARACTERS);
    // HarfBuzz's UTF-8 entry points take int lengths; a run longer than int can hold is cut there.
    int hb_len = len > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)len;
    hb_buffer_add_utf8(buf, (const char *)s, hb_len, 0, hb_len);
    hb_buffer_guess_segment_properties(buf);
    bool fixed = ft != NULL && FT_IS_FIXED_WIDTH(ft) && !FT_HAS_COLOR(ft);
    hb_shape(hb, buf, fixed ? k_fixed_width_features : NULL, fixed ? 2u : 0u);
}

#endif
