// C23 shelf-packed text-run atlas (R8 mask and lazy RGBA8), collision-free run cache, and
// `TextRun` quad emitter.
#include "text_atlas_android.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../../ui_clips.h"

#ifndef UI_RUN_OVERLAY
#define UI_RUN_OVERLAY 0x80u
#endif

#define BLOOD_ATLAS_HASH_CAP      4096u
#define BLOOD_ATLAS_HASH_MASK     (BLOOD_ATLAS_HASH_CAP - 1u)
#define BLOOD_ATLAS_MAX_LOAD      2867u
#define BLOOD_ATLAS_KEY_ARENA_CAP (1024u * 1024u)
#define BLOOD_ATLAS_METRICS_SETS  16u
#define BLOOD_ATLAS_METRICS_WAYS  4u
#define BLOOD_ATLAS_METRICS_CAP   (BLOOD_ATLAS_METRICS_SETS * BLOOD_ATLAS_METRICS_WAYS)
#define BLOOD_ATLAS_BUCKETS       (2u * (UI_MAX_DRAW_BAND + 1u))
// Matches `RUN_LOCALE_MAGIC` in `pkg/ui/gpu/encode.blood` ("LOC\0").
#define BLOOD_ATLAS_LOCALE_MAGIC  0x4c4f4300u
#define BLOOD_ATLAS_MAX_LOCALES   128u
#define BLOOD_ATLAS_MAX_LOC_BYTES 64u

static_assert((BLOOD_ATLAS_HASH_CAP & (BLOOD_ATLAS_HASH_CAP - 1u)) == 0u,
              "hash capacity must be a power of two");
static_assert(BLOOD_ATLAS_MAX_LOAD < BLOOD_ATLAS_HASH_CAP,
              "hash max load must leave at least one empty slot");
static_assert((BLOOD_ATLAS_METRICS_CAP & (BLOOD_ATLAS_METRICS_CAP - 1u)) == 0u,
              "metrics cache capacity must be a power of two");
static_assert(BLOOD_ATLAS_MAX_LOC_BYTES <= UINT8_MAX,
              "locale tag length must fit in uint8_t");
static_assert(BLOOD_ANDROID_ATLAS_MAX_KEY_BYTES + sizeof(uint32_t) + BLOOD_ATLAS_MAX_LOC_BYTES
                  <= BLOOD_ATLAS_KEY_ARENA_CAP,
              "single key with ink and locale must fit within key arena");
static_assert(BLOOD_ANDROID_ATLAS_MAX_DIM <= UINT16_MAX,
              "atlas dimension must fit in uint16_t entry coordinates");

typedef struct AtlasEntry {
    uint64_t hash;
    uint32_t key_off;
    uint32_t key_len;
    int32_t offset_x;
    int32_t baseline_y;
    float advance_dp;
    uint16_t size_milli;
    uint16_t x;
    uint16_t y;
    uint16_t w;
    uint16_t h;
    uint32_t face;
    uint64_t last_used;
    uint8_t loc_len;
    bool used;
} AtlasEntry;

typedef struct LocaleSpan {
    uint32_t text_off;
    uint32_t text_len;
    uint32_t loc_off;
    uint32_t loc_len;
} LocaleSpan;

typedef struct MetricsSlot {
    uint16_t size_milli;
    uint8_t face;
    bool valid;
    bool ok;
    float metrics[4];
} MetricsSlot;

typedef enum LookupStatus {
    LOOKUP_OK = 0,
    LOOKUP_FULL = 1,
    LOOKUP_SKIP = 2,
} LookupStatus;

struct BloodAndroidTextAtlas {
    uint32_t dim, height, stride;
    BloodAndroidTextAtlas *color;
    float scale;
    uint32_t scale_bits;
    BloodAndroidTextSource src;

    uint8_t *pixels;
    float channel[256];
    uint32_t cursor_x;
    uint32_t shelf_y;
    uint32_t shelf_h;
    uint32_t dirty_left;
    uint32_t dirty_right;
    uint32_t dirty_top;
    uint32_t dirty_bot;
    uint64_t generation;
    uint64_t frame_seq;

    AtlasEntry entries[BLOOD_ATLAS_HASH_CAP];
    uint32_t entry_count;
    uint8_t *key_arena;
    uint32_t key_used;
    uint32_t key_cap;

    MetricsSlot metrics[BLOOD_ATLAS_METRICS_CAP];
    uint8_t metrics_hand[BLOOD_ATLAS_METRICS_SETS];

    uint32_t *order;
    uint32_t order_cap;
};

static bool dim_valid(uint32_t dim) {
    return dim >= BLOOD_ANDROID_ATLAS_MIN_DIM
        && dim <= BLOOD_ANDROID_ATLAS_MAX_DIM
        && (dim & (dim - 1u)) == 0u;
}

static bool scale_valid(float scale) {
    return isfinite(scale) && scale > 0.0f;
}

static bool rect4_finite(float x, float y, float w, float h) {
    return isfinite(x) && isfinite(y) && isfinite(w) && isfinite(h);
}

static float srgb_u8_to_lin(uint8_t c) {
    float v = (float)c / 255.0f;
    return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
}

static uint64_t fnv1a_step(uint64_t h, const uint8_t *data, size_t len) {
    for (size_t i = 0u; i < len; ++i) {
        h ^= (uint64_t)data[i];
        h *= 1099511628211uLL;
    }
    return h;
}

static uint64_t hash_run_key(uint32_t face, uint16_t size_milli, uint32_t scale_bits,
                             const uint8_t *text, uint32_t byte_len, uint32_t ink,
                             const uint8_t *locale, uint32_t loc_len) {
    uint8_t hdr[15];
    hdr[0] = (uint8_t)face;
    scale_bits ^= face >> 8;
    memcpy(hdr + 1, &size_milli, sizeof(size_milli));
    memcpy(hdr + 3, &scale_bits, sizeof(scale_bits));
    memcpy(hdr + 7, &byte_len, sizeof(byte_len));
    memcpy(hdr + 11, &ink, sizeof(ink));
    uint64_t h = fnv1a_step(14695981039346656037uLL, hdr, sizeof(hdr));
    h = fnv1a_step(h, text, (size_t)byte_len);
    if (loc_len > 0u) {
        uint8_t sep[2] = { 0u, (uint8_t)loc_len };
        h = fnv1a_step(h, sep, sizeof(sep));
        h = fnv1a_step(h, locale, (size_t)loc_len);
    }
    return h == 0uLL ? 1uLL : h;
}

static bool shelf_alloc(BloodAndroidTextAtlas *a, uint32_t w, uint32_t h,
                        uint32_t *out_x, uint32_t *out_y) {
    uint32_t limit = a->dim - 1u; // Reserve 1 px zero-alpha outer border on all 4 sides.
    uint32_t max_item = a->dim - 2u;
    if (w == 0u || h == 0u || w > max_item || h > max_item) return false;

    uint32_t cur_x = a->cursor_x;
    uint32_t row_y = a->shelf_y;
    uint32_t row_h = a->shelf_h;
    if (w > limit - cur_x) {
        uint32_t step = row_h + (row_h > 0u ? 1u : 0u);
        if (step > a->height - 1u - row_y) return false;
        row_y += step;
        cur_x = 1u;
        row_h = 0u;
    }
    if (h > a->height - 1u - row_y) return false;

    // Commit only after both dimensions fit so a failed probe never wastes the current shelf.
    a->cursor_x = (w < limit - cur_x) ? (cur_x + w + 1u) : limit;
    a->shelf_y = row_y;
    a->shelf_h = (h > row_h) ? h : row_h;
    // Include the 1 px transparent border on all four sides for bilinear filtering.
    uint32_t left = cur_x - 1u;
    uint32_t right = cur_x + w + 1u;
    uint32_t top = row_y - 1u;
    uint32_t bottom = row_y + h + 1u;
    if (left < a->dirty_left) a->dirty_left = left;
    if (right > a->dirty_right) a->dirty_right = right;
    if (top < a->dirty_top) a->dirty_top = top;
    if (bottom > a->dirty_bot) a->dirty_bot = bottom;
    *out_x = cur_x;
    *out_y = row_y;
    return true;
}

static BloodAndroidTextAtlas *create_atlas(uint32_t dim, float scale,
                                           const BloodAndroidTextSource *src, bool color);

// Return either a matching entry or the insertion slot in this plane.
// Key arena layout: text[byte_len], optional ink[4] (when ink != 0), optional locale[loc_len].
static AtlasEntry *find_slot(BloodAndroidTextAtlas *a, uint64_t h, uint32_t face,
                             uint16_t size_milli, const uint8_t *text, uint32_t byte_len,
                             uint32_t ink, const uint8_t *locale, uint32_t loc_len) {
    uint32_t idx = (uint32_t)h & BLOOD_ATLAS_HASH_MASK;
    uint32_t loc_off = byte_len + (ink ? (uint32_t)sizeof(ink) : 0u);
    for (uint32_t probe = 0u; probe < BLOOD_ATLAS_HASH_CAP; ++probe) {
        AtlasEntry *e = &a->entries[(idx + probe) & BLOOD_ATLAS_HASH_MASK];
        if (!e->used) return e;
        if (e->hash == h && e->face == face && e->size_milli == size_milli
            && e->key_len == byte_len && e->loc_len == loc_len
            && memcmp(a->key_arena + e->key_off, text, byte_len) == 0
            && (!ink || memcmp(a->key_arena + e->key_off + byte_len, &ink, sizeof(ink)) == 0)
            && (loc_len == 0u
                || memcmp(a->key_arena + e->key_off + loc_off, locale, loc_len) == 0)) {
            return e;
        }
    }
    return NULL;
}

static bool atlas_rasterize(const BloodAndroidTextSource *src, const uint8_t *text,
                            uint32_t byte_len, float size_pt, uint32_t face,
                            const uint8_t *locale, uint32_t loc_len,
                            float scale, uint32_t ink, BloodAndroidTextBitmap *out) {
    if (loc_len > 0u && src->rasterize_locale != NULL) {
        return src->rasterize_locale(
            src->ctx, text, byte_len, size_pt, face, locale, loc_len, scale, ink, out);
    }
    return src->rasterize(src->ctx, text, byte_len, size_pt, face, scale, ink, out);
}

static bool plane_has_key_room(const BloodAndroidTextAtlas *a, const AtlasEntry *empty,
                               uint32_t key_size) {
    return empty != NULL
        && a->entry_count < BLOOD_ATLAS_MAX_LOAD
        && key_size <= a->key_cap - a->key_used;
}

static LookupStatus atlas_get_or_insert(BloodAndroidTextAtlas *a, uint32_t face, uint16_t size_milli,
                                        const uint8_t *text, uint32_t byte_len,
                                        const uint8_t *locale, uint32_t loc_len,
                                        const uint8_t rgba[4],
                                        const AtlasEntry **out_entry, BloodAndroidTextAtlas **plane) {
    if (locale == NULL || loc_len > BLOOD_ATLAS_MAX_LOC_BYTES) {
        locale = NULL;
        loc_len = 0u;
    }
    uint32_t ink = 0xff000000u | ((uint32_t)rgba[0] << 16) | ((uint32_t)rgba[1] << 8) | rgba[2];
    // Let Android apply its foreground-dependent glyph coverage when blending in sRGB.
    uint32_t mask_ink = a->src.encoded ? ink : 0u;
    uint32_t paint = a->src.encoded ? ink : UINT32_MAX;
    uint64_t h = hash_run_key(face, size_milli, a->scale_bits, text, byte_len, mask_ink, locale, loc_len);
    uint64_t frame_seq = a->frame_seq;
    AtlasEntry *empty = find_slot(a, h, face, size_milli, text, byte_len, mask_ink, locale, loc_len);
    if (empty && empty->used) {
        empty->last_used = frame_seq;
        *out_entry = empty;
        return LOOKUP_OK;
    }
    uint64_t color_h = a->src.encoded ? h : 0uLL;
    AtlasEntry *colored = NULL;
    if (a->color) {
        if (!a->src.encoded) {
            color_h = hash_run_key(face, size_milli, a->scale_bits, text, byte_len, ink, locale, loc_len);
        }
        colored = find_slot(a->color, color_h, face, size_milli, text, byte_len, ink, locale, loc_len);
        if (colored && colored->used) {
            colored->last_used = frame_seq;
            *out_entry = colored;
            *plane = a->color;
            return LOOKUP_OK;
        }
    }

    // Avoid rasterizing a miss only to discard it when the table or key arena is full.
    uint32_t mask_key_size = byte_len + (a->src.encoded ? (uint32_t)sizeof(ink) : 0u) + loc_len;
    if (!plane_has_key_room(a, empty, mask_key_size)) {
        return LOOKUP_FULL;
    }

    BloodAndroidTextBitmap bmp = {0};
    float size_pt = (float)size_milli / 64.0f;
    if (!atlas_rasterize(&a->src, text, byte_len, size_pt, face, locale, loc_len, a->scale, paint, &bmp)) {
        return LOOKUP_SKIP;
    }
    // Keep the shaped line intact when it includes a color glyph.
    float probe_scale = a->scale;
    bool color = bmp.argb != NULL;
    bool keyed = color || a->src.encoded;
    uint32_t key_size = mask_key_size;
    if (color) {
        if (!a->color) {
            a->color = create_atlas(a->dim, a->scale, &a->src, true);
            if (!a->color) {
                a->src.free_bitmap(&bmp);
                return LOOKUP_SKIP;
            }
            if (!a->src.encoded) {
                color_h = hash_run_key(face, size_milli, a->scale_bits, text, byte_len, ink, locale, loc_len);
            }
            colored = find_slot(a->color, color_h, face, size_milli, text, byte_len, ink, locale, loc_len);
        }
        a = a->color;
        *plane = a;
        empty = colored;
        h = color_h;
        key_size = byte_len + (uint32_t)sizeof(ink) + loc_len;
        if (!plane_has_key_room(a, empty, key_size)) {
            a->src.free_bitmap(&bmp);
            return LOOKUP_FULL;
        }
        if (ink != paint || a->scale != probe_scale) {
            a->src.free_bitmap(&bmp);
            if (!atlas_rasterize(&a->src, text, byte_len, size_pt, face, locale, loc_len, a->scale, ink, &bmp)) {
                return LOOKUP_SKIP;
            }
        }
    }

    uint32_t max_item = a->dim - 2u;
    if (bmp.width == 0u || bmp.height == 0u || (color ? !bmp.argb : !bmp.alpha)
        || !isfinite(bmp.advance_dp) || bmp.advance_dp < 0.0f
        || bmp.width > max_item || bmp.height > a->height - 2u) {
        a->src.free_bitmap(&bmp);
        return LOOKUP_SKIP;
    }

    uint32_t ax = 0u;
    uint32_t ay = 0u;
    if (!shelf_alloc(a, bmp.width, bmp.height, &ax, &ay)) {
        a->src.free_bitmap(&bmp);
        return LOOKUP_FULL;
    }

    for (uint32_t row = 0u; row < bmp.height; ++row) {
        uint8_t *dst = a->pixels + a->stride * ((size_t)(ay + row) * a->dim + ax);
        if (!color) {
            memcpy(dst, bmp.alpha + (size_t)row * bmp.width, bmp.width);
            continue;
        }
        const uint32_t *src = bmp.argb + (size_t)row * bmp.width;
        for (uint32_t x = 0; x < bmp.width; ++x, dst += 4) {
            uint32_t p = src[x];
            uint8_t alpha = (uint8_t)(p >> 24);
            dst[3] = alpha;
            // Premultiply before bilinear sampling, including translucent edges.
            dst[0] = (uint8_t)(a->channel[(p >> 16) & 255] * alpha + 0.5f);
            dst[1] = (uint8_t)(a->channel[(p >> 8) & 255] * alpha + 0.5f);
            dst[2] = (uint8_t)(a->channel[p & 255] * alpha + 0.5f);
        }
    }

    uint32_t key_off = a->key_used;
    uint32_t tail_off = key_off + byte_len;
    memcpy(a->key_arena + key_off, text, (size_t)byte_len);
    if (keyed) {
        memcpy(a->key_arena + tail_off, &ink, sizeof(ink));
        tail_off += (uint32_t)sizeof(ink);
    }
    if (loc_len > 0u) memcpy(a->key_arena + tail_off, locale, (size_t)loc_len);
    a->key_used = key_off + key_size;

    *empty = (AtlasEntry){
        .hash = h, .key_off = key_off, .key_len = byte_len,
        .offset_x = bmp.offset_x, .baseline_y = bmp.baseline_y, .advance_dp = bmp.advance_dp,
        .size_milli = size_milli,
        .x = (uint16_t)ax, .y = (uint16_t)ay, .w = (uint16_t)bmp.width, .h = (uint16_t)bmp.height,
        .face = face, .last_used = frame_seq, .loc_len = (uint8_t)loc_len, .used = true,
    };
    a->entry_count++;

    a->src.free_bitmap(&bmp);
    *out_entry = empty;
    return LOOKUP_OK;
}

static bool atlas_font_metrics(BloodAndroidTextAtlas *a, uint8_t face, uint16_t size_milli,
                               float out[4]) {
    if (a->src.font_metrics == NULL) return false;
    uint32_t sm = (uint32_t)size_milli;
    uint32_t set = (((uint32_t)face * 31u) ^ sm ^ (sm >> 6u)) & (BLOOD_ATLAS_METRICS_SETS - 1u);
    MetricsSlot *base = &a->metrics[set * BLOOD_ATLAS_METRICS_WAYS];
    MetricsSlot *ms = NULL;
    for (uint32_t w = 0u; w < BLOOD_ATLAS_METRICS_WAYS; ++w) {
        if (base[w].valid && base[w].face == face && base[w].size_milli == size_milli) {
            if (!base[w].ok) return false;
            memcpy(out, base[w].metrics, sizeof(base[w].metrics));
            return true;
        }
        if (ms == NULL && !base[w].valid) ms = &base[w];
    }
    if (ms == NULL) {
        uint8_t hand = a->metrics_hand[set] & (BLOOD_ATLAS_METRICS_WAYS - 1u);
        ms = &base[hand];
        a->metrics_hand[set] = (uint8_t)((hand + 1u) & (BLOOD_ATLAS_METRICS_WAYS - 1u));
    }

    float m[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    float size_pt = (float)size_milli / 64.0f;
    bool ok = a->src.font_metrics(a->src.ctx, size_pt, (uint32_t)face, m)
        && isfinite(m[0]) && m[0] > 0.0f
        && isfinite(m[1]) && m[1] >= 0.0f
        && isfinite(m[2]) && m[2] >= 0.0f
        && isfinite(m[3]) && m[3] >= 0.0f;

    ms->size_milli = size_milli;
    ms->face = face;
    ms->valid = true;
    ms->ok = ok;
    if (ok) {
        memcpy(ms->metrics, m, sizeof(m));
        memcpy(out, m, sizeof(m));
    } else {
        memset(ms->metrics, 0, sizeof(ms->metrics));
    }
    return ok;
}

static bool ensure_order_cap(BloodAndroidTextAtlas *a, uint32_t need) {
    if (need <= a->order_cap) return true;
    uint32_t cap = a->order_cap == 0u ? 256u : a->order_cap;
    while (cap < need) {
        cap = (cap >= BLOOD_ANDROID_ATLAS_MAX_RUNS / 2u) ? BLOOD_ANDROID_ATLAS_MAX_RUNS : (cap * 2u);
    }
    uint32_t *buf = (uint32_t *)realloc(a->order, (size_t)cap * sizeof(uint32_t));
    if (buf == NULL) return false;
    a->order = buf;
    a->order_cap = cap;
    return true;
}

static uint32_t sort_runs_by_layer_band(const TextRun *runs, uint32_t scan_n, uint64_t text_len,
                                        uint32_t *order, LocaleSpan *spans) {
    uint32_t counts[BLOOD_ATLAS_BUCKETS];
    memset(counts, 0, sizeof(counts));
    uint32_t span_n = 0u;
    for (uint32_t i = 0u; i < scan_n; ++i) {
        const TextRun *tr = &runs[i];
        uint32_t ov = (tr->align & UI_RUN_OVERLAY) != 0u ? 1u : 0u;
        counts[(ov << 8u) | ui_run_band(tr)]++;
        if (tr->size_milli == 0u && tr->rgba[3] == 0u && tr->align == 0u && tr->face == 0u
            && tr->byte_len > 0u && tr->byte_len <= BLOOD_ATLAS_MAX_LOC_BYTES
            && span_n < BLOOD_ATLAS_MAX_LOCALES) {
            uint32_t meta[4];
            memcpy(meta, &tr->clip, sizeof(meta));
            if (meta[0] == BLOOD_ATLAS_LOCALE_MAGIC && meta[3] == 0u && meta[2] > 0u
                && (uint64_t)tr->byte_off <= text_len
                && (uint64_t)tr->byte_len <= text_len - (uint64_t)tr->byte_off
                && (uint64_t)meta[1] <= text_len
                && (uint64_t)meta[2] <= text_len - (uint64_t)meta[1]) {
                spans[span_n++] = (LocaleSpan){
                    .text_off = meta[1], .text_len = meta[2],
                    .loc_off = tr->byte_off, .loc_len = tr->byte_len,
                };
            }
        }
    }
    uint32_t acc = 0u;
    for (uint32_t b = 0u; b < BLOOD_ATLAS_BUCKETS; ++b) {
        uint32_t c = counts[b];
        counts[b] = acc;
        acc += c;
    }
    for (uint32_t i = 0u; i < scan_n; ++i) {
        uint32_t ov = (runs[i].align & UI_RUN_OVERLAY) != 0u ? 1u : 0u;
        order[counts[(ov << 8u) | ui_run_band(&runs[i])]++] = i;
    }
    return span_n;
}

static bool resolve_run_clip(const TextRun *tr, const ClipRect *clips, uint32_t fb_cn,
                             float rx, float ry, float rw, float rh,
                             float out_clip[4], float out_radii[4],
                             float *out_fade_y, float out_fade_y_bounds[2]) {
    *out_fade_y = 0.0f;
    out_fade_y_bounds[0] = 0.0f;
    out_fade_y_bounds[1] = 0.0f;

    bool clip_indexed = (tr->align & UI_RUN_CLIP_INDEX) != 0u;
    bool banded = (tr->align & (UI_RUN_BANDED | UI_RUN_CLIP_INDEX))
        == (UI_RUN_BANDED | UI_RUN_CLIP_INDEX);

    ClipRect resolved;
    resolved.rect = (blood_f32x4){ rx, ry, rw, rh };
    resolved.radii = (blood_f32x4){ 0.0f, 0.0f, 0.0f, 0.0f };
    ClipRect parent = resolved;
    bool has_parent = false;
    float parent_y = 0.0f;
    float parent_h = 0.0f;

    if (clip_indexed) {
        uint32_t ref_ix = 0u;
        memcpy(&ref_ix, &tr->clip, sizeof(ref_ix));
        if (!(banded && ref_ix == UI_NO_CLIP)) {
            if (clips == NULL || ref_ix >= fb_cn) return false;
            float rrect[4];
            memcpy(rrect, &clips[ref_ix].rect, sizeof(rrect));
            if (!rect4_finite(rrect[0], rrect[1], rrect[2], rrect[3])) return false;
            parent = clips[ref_ix];
            if (rrect[0] != 0.0f || rrect[1] != 0.0f || rrect[2] != 0.0f || rrect[3] != 0.0f) {
                has_parent = rrect[2] > 0.0f && rrect[3] > 0.0f;
                parent_y = rrect[1];
                parent_h = rrect[3];
            }
            resolved = ui_clip_intersect_aabb(parent, rx, ry, rw, rh);
        }
    } else {
        float ic[4];
        memcpy(ic, &tr->clip, sizeof(ic));
        if (ic[0] != 0.0f || ic[1] != 0.0f || ic[2] != 0.0f || ic[3] != 0.0f) {
            if (!rect4_finite(ic[0], ic[1], ic[2], ic[3])) return false;
            parent.rect = (blood_f32x4){ ic[0], ic[1], ic[2], ic[3] };
            parent.radii = (blood_f32x4){ 0.0f, 0.0f, 0.0f, 0.0f };
            has_parent = ic[2] > 0.0f && ic[3] > 0.0f;
            parent_y = ic[1];
            parent_h = ic[3];
            resolved = ui_clip_intersect_aabb(parent, rx, ry, rw, rh);
        }
    }

    memcpy(out_clip, &resolved.rect, sizeof(float) * 4u);
    memcpy(out_radii, &resolved.radii, sizeof(float) * 4u);
    if (!rect4_finite(out_clip[0], out_clip[1], out_clip[2], out_clip[3])
        || !(out_clip[2] > 0.0f) || !(out_clip[3] > 0.0f)) {
        return false;
    }

    // Matches text_linux.c:591-604: preserve original parent vertical clip bounds for feathering.
    if (isfinite(tr->fade_y) && tr->fade_y > 0.0f && has_parent) {
        *out_fade_y = fminf(tr->fade_y, 255.0f);
        out_fade_y_bounds[0] = parent_y;
        out_fade_y_bounds[1] = parent_h;
        ClipRect faded = clip_indexed
            ? ui_clip_intersect_aabb(parent, out_clip[0], parent_y, out_clip[2], parent_h)
            : (ClipRect){
                .rect = { out_clip[0], parent_y, out_clip[2], parent_h },
                .radii = { 0.0f, 0.0f, 0.0f, 0.0f },
            };
        memcpy(out_clip, &faded.rect, sizeof(float) * 4u);
        memcpy(out_radii, &faded.radii, sizeof(float) * 4u);
    }
    return true;
}

BloodAndroidTextAtlas *blood_android_text_atlas_create(uint32_t dim, float scale,
                                                       const BloodAndroidTextSource *src) {
    return create_atlas(dim, scale, src, false);
}

BloodAndroidTextAtlas *blood_android_text_atlas_color(BloodAndroidTextAtlas *a, uint32_t *height) {
    BloodAndroidTextAtlas *color = a ? a->color : NULL;
    if (height) *height = color ? color->height : 0;
    return color;
}

static void set_channels(BloodAndroidTextAtlas *a, bool encoded) {
    a->src.encoded = encoded;
    for (unsigned c = 0; c < 256; ++c) {
        a->channel[c] = encoded ? c / 255.0f : srgb_u8_to_lin((uint8_t)c);
    }
}

static BloodAndroidTextAtlas *create_atlas(uint32_t dim, float scale,
                                           const BloodAndroidTextSource *src, bool color) {
    if (dim == 0u) dim = BLOOD_ANDROID_ATLAS_DEFAULT_DIM;
    if (!dim_valid(dim) || !scale_valid(scale)
        || src == NULL || src->rasterize == NULL || src->free_bitmap == NULL) {
        return NULL;
    }

    BloodAndroidTextAtlas *a = (BloodAndroidTextAtlas *)calloc(1u, sizeof(*a));
    if (a == NULL) return NULL;

    // Preserve the maximum shaped line width, even on wide displays.
    a->height = color && dim > 1024u ? 1024u : dim;
    a->stride = color ? 4u : 1u;
    a->pixels = calloc((size_t)dim * a->height, a->stride);
    set_channels(a, src->encoded);
    a->key_arena = (uint8_t *)malloc(BLOOD_ATLAS_KEY_ARENA_CAP);
    if (a->pixels == NULL || a->key_arena == NULL) {
        blood_android_text_atlas_destroy(a);
        return NULL;
    }

    a->dim = dim;
    a->scale = scale;
    memcpy(&a->scale_bits, &scale, sizeof(a->scale_bits));
    a->src = *src;
    a->cursor_x = 1u;
    a->shelf_y = 1u;
    a->key_cap = BLOOD_ATLAS_KEY_ARENA_CAP;
    // Only upload rects touched by a run; keep one pixel dirty on the mask plane so
    // its first upload still transitions the Vulkan image on a color-only frame.
    a->dirty_left = color ? dim : 0u;
    a->dirty_right = color ? 0u : 1u;
    a->dirty_top = color ? a->height : 0u;
    a->dirty_bot = color ? 0u : 1u;
    a->generation = 1uLL;
    return a;
}

void blood_android_text_atlas_destroy(BloodAndroidTextAtlas *a) {
    if (a == NULL) return;
    blood_android_text_atlas_destroy(a->color);
    free(a->pixels);
    free(a->key_arena);
    free(a->order);
    free(a);
}

static void clear_plane(BloodAndroidTextAtlas *a) {
    if (a == NULL) return;
    uint32_t used = a->shelf_y + a->shelf_h + 1u;
    if (used > a->height) used = a->height;
    memset(a->pixels, 0, (size_t)a->dim * used * a->stride);
    a->cursor_x = 1u;
    a->shelf_y = 1u;
    a->shelf_h = 0u;
    // Reset to full width so the next upload on a cleared plane wipes stale row data;
    // keep row 0 dirty on the mask plane for a color-only frame.
    a->dirty_left = 0u;
    a->dirty_right = a->dim;
    a->dirty_top = 0u;
    a->dirty_bot = a->stride == 4u ? 0u : 1u;
    memset(a->entries, 0, sizeof(a->entries));
    a->entry_count = 0u;
    a->key_used = 0u;
    // Keep a->metrics across capacity evictions: entries hold logical-dp font metrics
    // only, with no atlas coordinates or generation. Explicit clear and scale/encoding
    // changes invalidate it below.
    if (a->generation < UINT64_MAX) a->generation++;
}

// Repack entries used on the current or previous frame so a full atlas at high
// density does not re-rasterize every visible line through JNI in one frame.
// Returns true when at least one entry was kept, false after a full clear.
static bool compact_plane(BloodAndroidTextAtlas *a, uint64_t frame_seq) {
    if (a == NULL) return false;
    uint32_t ink_bytes = (a->stride == 4u || a->src.encoded) ? (uint32_t)sizeof(uint32_t) : 0u;
    size_t plane_bytes = (size_t)a->dim * a->height * a->stride;
    size_t max_pix = plane_bytes / 2u;
    size_t max_keys = (size_t)a->key_cap / 2u;
    uint64_t min_seq = frame_seq > 1u ? frame_seq - 1u : 1u;

    uint32_t keep_n = 0u;
    size_t pix_bytes = 0u;
    size_t key_bytes = 0u;
    for (uint32_t i = 0u; i < BLOOD_ATLAS_HASH_CAP; ++i) {
        const AtlasEntry *e = &a->entries[i];
        if (!e->used || e->last_used < min_seq) continue;
        if (e->w == 0u || e->h == 0u || e->x > a->dim || e->w > a->dim - e->x
            || e->y > a->height || e->h > a->height - e->y) continue;
        size_t ksz = (size_t)e->key_len + ink_bytes + (size_t)e->loc_len;
        if (e->key_off > a->key_used || ksz > (size_t)(a->key_used - e->key_off)) continue;
        size_t psz = (size_t)e->w * (size_t)e->h * a->stride;
        if (psz > max_pix - pix_bytes || ksz > max_keys - key_bytes
            || keep_n >= BLOOD_ATLAS_MAX_LOAD / 2u) {
            clear_plane(a);
            return false;
        }
        pix_bytes += psz;
        key_bytes += ksz;
        keep_n++;
    }
    if (keep_n == 0u || pix_bytes == 0u) {
        clear_plane(a);
        return false;
    }

    AtlasEntry *kept = (AtlasEntry *)malloc((size_t)keep_n * sizeof(*kept));
    uint8_t *kept_pix = (uint8_t *)malloc(pix_bytes);
    uint8_t *kept_keys = (uint8_t *)malloc(key_bytes > 0u ? key_bytes : 1u);
    if (kept == NULL || kept_pix == NULL || kept_keys == NULL) {
        free(kept_keys);
        free(kept_pix);
        free(kept);
        clear_plane(a);
        return false;
    }

    uint32_t n = 0u;
    size_t p_off = 0u;
    size_t k_off = 0u;
    for (uint32_t i = 0u; i < BLOOD_ATLAS_HASH_CAP && n < keep_n; ++i) {
        const AtlasEntry *e = &a->entries[i];
        if (!e->used || e->last_used < min_seq) continue;
        if (e->w == 0u || e->h == 0u || e->x > a->dim || e->w > a->dim - e->x
            || e->y > a->height || e->h > a->height - e->y) continue;
        size_t ksz = (size_t)e->key_len + ink_bytes + (size_t)e->loc_len;
        if (e->key_off > a->key_used || ksz > (size_t)(a->key_used - e->key_off)) continue;
        size_t row_bytes = (size_t)e->w * a->stride;
        for (uint32_t row = 0u; row < e->h; ++row) {
            const uint8_t *src = a->pixels + a->stride * ((size_t)(e->y + row) * a->dim + e->x);
            memcpy(kept_pix + p_off, src, row_bytes);
            p_off += row_bytes;
        }
        memcpy(kept_keys + k_off, a->key_arena + e->key_off, ksz);
        kept[n] = *e;
        k_off += ksz;
        n++;
    }

    clear_plane(a);
    // Repacked and later shelf_alloc calls each include their own 1 px zero
    // border in the dirty rect, so upload only the repacked bounding box.
    // Keep (0, 0) dirty on the mask plane for a color-only frame.
    a->dirty_left = a->stride == 4u ? a->dim : 0u;
    a->dirty_right = a->stride == 4u ? 0u : 1u;
    a->dirty_top = a->stride == 4u ? a->height : 0u;
    a->dirty_bot = a->stride == 4u ? 0u : 1u;

    p_off = 0u;
    k_off = 0u;
    for (uint32_t j = 0u; j < n; ++j) {
        AtlasEntry e = kept[j];
        size_t row_bytes = (size_t)e.w * a->stride;
        size_t psz = row_bytes * (size_t)e.h;
        size_t ksz = (size_t)e.key_len + ink_bytes + (size_t)e.loc_len;
        uint32_t ax = 0u, ay = 0u;
        if (a->entry_count < BLOOD_ATLAS_MAX_LOAD
            && ksz <= (size_t)(a->key_cap - a->key_used)
            && shelf_alloc(a, e.w, e.h, &ax, &ay)) {
            uint32_t idx = (uint32_t)e.hash & BLOOD_ATLAS_HASH_MASK;
            AtlasEntry *dst_slot = NULL;
            for (uint32_t probe = 0u; probe < BLOOD_ATLAS_HASH_CAP; ++probe) {
                AtlasEntry *cand = &a->entries[(idx + probe) & BLOOD_ATLAS_HASH_MASK];
                if (!cand->used) { dst_slot = cand; break; }
            }
            if (dst_slot != NULL) {
                for (uint32_t row = 0u; row < e.h; ++row) {
                    uint8_t *dst = a->pixels + a->stride * ((size_t)(ay + row) * a->dim + ax);
                    memcpy(dst, kept_pix + p_off + (size_t)row * row_bytes, row_bytes);
                }
                memcpy(a->key_arena + a->key_used, kept_keys + k_off, ksz);
                e.x = (uint16_t)ax;
                e.y = (uint16_t)ay;
                e.key_off = a->key_used;
                e.used = true;
                *dst_slot = e;
                a->key_used += (uint32_t)ksz;
                a->entry_count++;
            }
        }
        p_off += psz;
        k_off += ksz;
    }

    free(kept_keys);
    free(kept_pix);
    free(kept);
    return a->entry_count > 0u;
}

void blood_android_text_atlas_clear(BloodAndroidTextAtlas *a) {
    if (!a) return;
    clear_plane(a);
    memset(a->metrics, 0, sizeof(a->metrics));
    if (a->color) {
        clear_plane(a->color);
        memset(a->color->metrics, 0, sizeof(a->color->metrics));
    }
}

void blood_android_text_atlas_set_encoded(BloodAndroidTextAtlas *a, bool encoded) {
    if (a->src.encoded == encoded) return;
    blood_android_text_atlas_clear(a);
    set_channels(a, encoded);
    if (a->color) set_channels(a->color, encoded);
}

bool blood_android_text_atlas_set_scale(BloodAndroidTextAtlas *a, float scale) {
    if (a == NULL || !scale_valid(scale) || a->scale == scale) return false;
    a->scale = scale;
    memcpy(&a->scale_bits, &scale, sizeof(a->scale_bits));
    clear_plane(a);
    memset(a->metrics, 0, sizeof(a->metrics));
    if (a->color) blood_android_text_atlas_set_scale(a->color, scale);
    return true;
}

bool blood_android_text_atlas_shape(
    BloodAndroidTextAtlas *a,
    const TextRun *runs,
    uint32_t run_count,
    const uint8_t *text_bytes,
    uint64_t text_len,
    const ClipRect *clips,
    uint32_t clip_count,
    BloodAndroidTextQuad *out,
    uint32_t out_cap,
    uint32_t *out_base_count,
    uint32_t *out_overlay_count
) {
    if (out_base_count != NULL) *out_base_count = 0u;
    if (out_overlay_count != NULL) *out_overlay_count = 0u;
    if (a == NULL || out_base_count == NULL || out_overlay_count == NULL) return false;
    if (run_count > BLOOD_ANDROID_ATLAS_MAX_RUNS) return false;
    if (run_count == 0u || out_cap == 0u) return true;
    if (runs == NULL || (text_len > 0u && text_bytes == NULL) || out == NULL
        || (clip_count > 0u && clips == NULL)) {
        return false;
    }

    uint32_t scan_n = run_count;
    if (!ensure_order_cap(a, scan_n)) return false;
    LocaleSpan spans[BLOOD_ATLAS_MAX_LOCALES];
    uint32_t span_n = sort_runs_by_layer_band(runs, scan_n, text_len, a->order, spans);

    uint32_t fb_cn = (clips == NULL) ? 0u : (clip_count > UI_CLIP_CAP ? UI_CLIP_CAP : clip_count);
    float sc = a->scale;
    float inv_dim = 1.0f / (float)a->dim;
    if (a->frame_seq < UINT64_MAX) a->frame_seq++;
    if (a->color) a->color->frame_seq = a->frame_seq;
    // 2 = try compacting live entries first, 1 = fall back to full clear, 0 = exhausted.
    uint8_t reset_mask = a->entry_count > 0u ? 2u : 0u;
    uint8_t reset_color = (a->color && a->color->entry_count > 0u) ? 2u : 0u;

    uint32_t emitted = 0u;
    uint32_t base_n = 0u;
    uint32_t ov_n = 0u;

restart:
    for (uint32_t k = 0u; k < scan_n; ++k) {
        if (emitted >= out_cap) break;
        const TextRun *tr = &runs[a->order[k]];

        uint16_t size_milli = tr->size_milli;
        uint32_t byte_off = tr->byte_off;
        uint32_t byte_len = tr->byte_len;
        if (size_milli == 0u || byte_len == 0u || byte_len > BLOOD_ANDROID_ATLAS_MAX_KEY_BYTES) continue;
        if ((uint64_t)byte_off > text_len || (uint64_t)byte_len > text_len - (uint64_t)byte_off) {
            continue;
        }
        if (tr->rgba[3] == 0u) continue;

        float rect[4];
        float shift[2];
        memcpy(rect, &tr->rect, sizeof(rect));
        memcpy(shift, &tr->shift, sizeof(shift));
        if (!rect4_finite(rect[0], rect[1], rect[2], rect[3])) continue;
        if (!(rect[2] > 1.0f && rect[3] > 1.0f)) continue;

        float shift_x = isfinite(shift[0]) ? shift[0] : 0.0f;
        float shift_y = isfinite(shift[1]) ? shift[1] : 0.0f;
        float rx = rect[0] + shift_x;
        float ry = rect[1] + shift_y;
        float rw = rect[2];
        float rh = rect[3];
        if (!isfinite(rx) || !isfinite(ry)) continue;

        float clip_box[4];
        float clip_radii[4];
        float fade_y = 0.0f;
        float fade_clip_y[2] = { 0.0f, 0.0f };
        if (!resolve_run_clip(tr, clips, fb_cn, rx, ry, rw, rh,
                              clip_box, clip_radii, &fade_y, fade_clip_y)) continue;

        uint32_t face_slot = tr->face;
        if ((tr->align & (UI_RUN_CLIP_INDEX | UI_RUN_BANDED)) == (UI_RUN_CLIP_INDEX | UI_RUN_BANDED)) {
            uint32_t style;
            memcpy(&style, (const uint8_t *)&tr->clip + sizeof(uint32_t), sizeof(style));
            face_slot |= style & 0x7ff00u;
        }
        const uint8_t *loc = NULL;
        uint32_t loc_len = 0u;
        if (span_n > 0u) {
            uint64_t run_end = (uint64_t)byte_off + (uint64_t)byte_len;
            for (uint32_t s = 0u; s < span_n; ++s) {
                uint64_t span_end = (uint64_t)spans[s].text_off + (uint64_t)spans[s].text_len;
                if (byte_off >= spans[s].text_off && run_end <= span_end) {
                    loc = text_bytes + spans[s].loc_off;
                    loc_len = spans[s].loc_len;
                    break;
                }
            }
        }
        const AtlasEntry *entry = NULL;
        BloodAndroidTextAtlas *plane = a;
        LookupStatus st = atlas_get_or_insert(
            a, face_slot, size_milli, text_bytes + byte_off, byte_len,
            loc, loc_len, tr->rgba, &entry, &plane);
        if (st == LOOKUP_FULL) {
            uint8_t *allow_reset = plane == a ? &reset_mask : &reset_color;
            // If the visible lines alone fill a fresh color plane, repack at
            // half density. Keep the mask and the original layout untouched.
            bool shrink = plane != a && reset_color == 0u && plane->scale == sc;
            if (*allow_reset > 0u || shrink) {
                if (shrink) {
                    plane->scale = sc * 0.5f;
                    clear_plane(plane);
                } else if (*allow_reset == 2u) {
                    bool kept = compact_plane(plane, a->frame_seq);
                    *allow_reset = kept ? 1u : 0u;
                } else {
                    clear_plane(plane);
                    *allow_reset = 0u;
                }
                emitted = 0u;
                base_n = 0u;
                ov_n = 0u;
                goto restart;
            }
            continue;
        }
        if (st != LOOKUP_OK) continue;

        // Keep the atlas key and font metrics at the declared point size.
        float zoom = ui_run_scale(tr);
        float zoom_y = ui_run_scale_y(tr, zoom);
        float density_x = plane->scale / zoom;
        float density_y = plane->scale / zoom_y;
        float fm[4];
        float asc_dp;
        float desc_dp;
        float cap_dp;
        if (atlas_font_metrics(a, tr->face, size_milli, fm)) {
            asc_dp = fm[0] * zoom_y;
            desc_dp = fm[1] * zoom_y;
            cap_dp = fm[3] * zoom_y;
        } else {
            asc_dp = (float)entry->baseline_y / density_y;
            desc_dp = (float)((int64_t)entry->h - (int64_t)entry->baseline_y) / density_y;
            cap_dp = 0.0f;
        }

        // Snap resting baseline/origin in device pixels before applying shift, blending the
        // rounding residual by TextRun.loose (matching pkg/ui/linux/text_linux.c:416-423).
        // Uniformly scaled runs carry their unscaled resting origin in rect.xy and the scale
        // displacement in shift.xy, so snapping the resting origin avoids a baseline jump
        // when zoom settles to 1.0. Non-uniform stretch (overscroll) stays loose.
        // The 2e-3 px bias keeps exact integer/half-integer origins from flipping by 1 px
        // on float32 rounding when inverting scale.
        const float snap_eps = 2e-3f;
        float loose = isfinite(tr->loose) ? fminf(fmaxf(tr->loose, 0.0f), 1.0f) : 0.0f;
        if (zoom != zoom_y) loose = 1.0f;
        float base_off_dp = ((tr->align & UI_RUN_TRIM_CAP) != 0u && cap_dp > 0.0f)
            ? (rh + cap_dp) * 0.5f
            : (rh + (asc_dp - desc_dp)) * 0.5f;
        float rest_base_px = (rect[1] + base_off_dp / zoom_y) * sc;
        float snap_base_px = roundf(rest_base_px + snap_eps);
        float base_px = (ry + base_off_dp) * sc + (1.0f - loose) * (snap_base_px - rest_base_px);

        float advance = entry->advance_dp * zoom;
        float ox_off_dp = 0.0f;
        uint8_t al = tr->align & 3u;
        if (al == 1u && advance < rw) {
            ox_off_dp = (rw - advance) * 0.5f;
        } else if (al == 2u && advance < rw) {
            ox_off_dp = rw - advance;
        }
        float rest_ox_px = (rect[0] + ox_off_dp / zoom) * sc;
        float snap_ox_px = floorf(rest_ox_px + snap_eps);
        float ox_px = (rx + ox_off_dp) * sc + (1.0f - loose) * (snap_ox_px - rest_ox_px);

        float ratio_x = sc / density_x;
        float ratio_y = sc / density_y;
        float qx = (ox_px + (float)entry->offset_x * ratio_x) / sc;
        float qy = (base_px - (float)entry->baseline_y * ratio_y) / sc;
        float qw = (float)entry->w / density_x;
        float qh = (float)entry->h / density_y;
        if (!rect4_finite(qx, qy, qw, qh)) continue;

        // tr->rect height comes from the primary font's metrics, so fallback
        // scripts (such as Arabic dots below final yeh) can overhang [ry, ry + rh].
        // Expand only the run's own vertical clip to cover the rasterized quad
        // while keeping [rx, rx + rw] and any parent clip intact.
        if (fade_y == 0.0f) {
            float cy0 = fminf(ry, qy);
            float cy1 = fmaxf(ry + rh, qy + qh);
            float ch = cy1 - cy0;
            if ((cy0 < ry || cy1 > ry + rh) && isfinite(cy0) && isfinite(cy1)
                && isfinite(ch) && ch > 0.0f) {
                if (!resolve_run_clip(tr, clips, fb_cn, rx, cy0, rw, ch,
                                      clip_box, clip_radii, &fade_y, fade_clip_y)) continue;
            }
        }

        float alpha_f = (float)tr->rgba[3] / 255.0f;
        bool is_ov = (tr->align & UI_RUN_OVERLAY) != 0u;
        float inv_height = 1.0f / (float)plane->height;
        out[emitted++] = (BloodAndroidTextQuad){
            .rect = { qx, qy, qw, qh },
            .uv = {
                (float)entry->x * inv_dim,
                (float)entry->y * inv_height,
                (float)((uint32_t)entry->x + (uint32_t)entry->w) * inv_dim,
                (float)((uint32_t)entry->y + (uint32_t)entry->h) * inv_height,
            },
            .color = {
                plane != a ? 0.0f : a->channel[tr->rgba[0]] * alpha_f,
                plane != a ? 0.0f : a->channel[tr->rgba[1]] * alpha_f,
                plane != a ? 0.0f : a->channel[tr->rgba[2]] * alpha_f,
                alpha_f,
            },
            .clip = { clip_box[0], clip_box[1], clip_box[2], clip_box[3] },
            .clip_radii = { clip_radii[0], clip_radii[1], clip_radii[2], clip_radii[3] },
            .fade_y = fade_y,
            .fade_clip_y = { fade_clip_y[0], fade_clip_y[1] },
            .overlay = is_ov ? 1u : 0u,
            .band = (uint8_t)ui_run_band(tr),
            .colored = plane != a,
        };
        if (is_ov) ov_n++;
        else base_n++;
    }

    *out_base_count = base_n;
    *out_overlay_count = ov_n;
    return true;
}

bool blood_android_text_atlas_take_dirty_rect(BloodAndroidTextAtlas *a,
                                              uint32_t *out_x0, uint32_t *out_y0,
                                              uint32_t *out_x1, uint32_t *out_y1) {
    if (out_x0 != NULL) *out_x0 = 0u;
    if (out_y0 != NULL) *out_y0 = 0u;
    if (out_x1 != NULL) *out_x1 = 0u;
    if (out_y1 != NULL) *out_y1 = 0u;
    if (a == NULL || a->dirty_bot <= a->dirty_top || a->dirty_right <= a->dirty_left) return false;
    uint32_t left = a->dirty_left;
    uint32_t right = a->dirty_right > a->dim ? a->dim : a->dirty_right;
    uint32_t top = a->dirty_top;
    uint32_t bot = a->dirty_bot > a->height ? a->height : a->dirty_bot;
    a->dirty_left = a->dim;
    a->dirty_right = 0u;
    a->dirty_top = a->height;
    a->dirty_bot = 0u;
    if (right <= left || bot <= top) return false;
    if (out_x0 != NULL) *out_x0 = left;
    if (out_y0 != NULL) *out_y0 = top;
    if (out_x1 != NULL) *out_x1 = right;
    if (out_y1 != NULL) *out_y1 = bot;
    return true;
}

bool blood_android_text_atlas_take_dirty(BloodAndroidTextAtlas *a,
                                         uint32_t *out_y0, uint32_t *out_y1) {
    return blood_android_text_atlas_take_dirty_rect(a, NULL, out_y0, NULL, out_y1);
}

const uint8_t *blood_android_text_atlas_pixels(const BloodAndroidTextAtlas *a, uint32_t *out_dim) {
    if (out_dim != NULL) *out_dim = (a != NULL) ? a->dim : 0u;
    return (a != NULL) ? a->pixels : NULL;
}

uint64_t blood_android_text_atlas_generation(const BloodAndroidTextAtlas *a) {
    return (a != NULL) ? a->generation : 0uLL;
}
