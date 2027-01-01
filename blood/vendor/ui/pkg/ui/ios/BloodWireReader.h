// Private unaligned-safe little-endian byte reader shared by pkg/ui/ios/*.m.
#pragma once

#import <Foundation/Foundation.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct BloodWireReader {
    const uint8_t * _Nonnull data;
    size_t len;
    size_t pos;
} BloodWireReader;

static inline bool wr_has(const BloodWireReader * _Nonnull r, size_t n) {
    return n <= r->len - r->pos;
}

static inline bool wr_u8(BloodWireReader * _Nonnull r, uint8_t * _Nonnull out) {
    if (!wr_has(r, 1u)) return false;
    *out = r->data[r->pos++];
    return true;
}

static inline bool wr_u16(BloodWireReader * _Nonnull r, uint16_t * _Nonnull out) {
    if (!wr_has(r, 2u)) return false;
    const uint8_t *p = r->data + r->pos;
    *out = (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
    r->pos += 2u;
    return true;
}

static inline bool wr_u32(BloodWireReader * _Nonnull r, uint32_t * _Nonnull out) {
    if (!wr_has(r, 4u)) return false;
    const uint8_t *p = r->data + r->pos;
    *out = (uint32_t)p[0]
         | ((uint32_t)p[1] << 8u)
         | ((uint32_t)p[2] << 16u)
         | ((uint32_t)p[3] << 24u);
    r->pos += 4u;
    return true;
}

static inline bool wr_u64(BloodWireReader * _Nonnull r, uint64_t * _Nonnull out) {
    uint32_t lo = 0, hi = 0;
    if (!wr_u32(r, &lo) || !wr_u32(r, &hi)) return false;
    *out = (uint64_t)lo | ((uint64_t)hi << 32u);
    return true;
}

static inline bool wr_f32(BloodWireReader * _Nonnull r, float * _Nonnull out) {
    uint32_t bits = 0;
    if (!wr_u32(r, &bits)) return false;
    memcpy(out, &bits, sizeof(*out));
    return true;
}

static inline NSString * _Nullable wr_utf8(BloodWireReader * _Nonnull r, size_t n, bool reject_nul) {
    if (!wr_has(r, n)) return nil;
    const uint8_t *p = r->data + r->pos;
    if (reject_nul && n > 0u && memchr(p, 0, n) != NULL) return nil;
    r->pos += n;
    if (n == 0u) return @"";
    return [[NSString alloc] initWithBytes:p length:n encoding:NSUTF8StringEncoding];
}
