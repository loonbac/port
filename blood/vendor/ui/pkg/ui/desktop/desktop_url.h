/* Shared internal URL syntax validation for `pkg/ui/desktop` (`namespace ui.desktop`).
 *
 * Included by `mac/desktop_mac.m` and `win/desktop_win.c` as defense-in-depth for direct C callers
 * alongside `validate_open_url` in `desktop.blood` (backed by `std.url.parse_view`).
 * Keep includes minimal (no `<wchar.h>`) so external-package MSVC x86 preprocessing stays free of
 * system-header inline assembly.
 */
#ifndef BLOOD_UI_DESKTOP_URL_H
#define BLOOD_UI_DESKTOP_URL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "desktop_abi.h"

typedef enum {
    DESKTOP_URL_SCHEME_NONE = 0,
    DESKTOP_URL_SCHEME_HTTPS = 1,
    DESKTOP_URL_SCHEME_HTTP = 2,
    DESKTOP_URL_SCHEME_MAILTO = 3,
} desktop_url_scheme_t;

static inline uint8_t desktop_ascii_lower(uint8_t b) {
    return (b >= (uint8_t)'A' && b <= (uint8_t)'Z') ? (uint8_t)(b + 32u) : b;
}

static inline int desktop_hex_value(uint8_t b) {
    if (b >= (uint8_t)'0' && b <= (uint8_t)'9') return (int)(b - (uint8_t)'0');
    if (b >= (uint8_t)'a' && b <= (uint8_t)'f') return 10 + (int)(b - (uint8_t)'a');
    if (b >= (uint8_t)'A' && b <= (uint8_t)'F') return 10 + (int)(b - (uint8_t)'A');
    return -1;
}

static inline bool desktop_has_ascii_iprefix(
    const uint8_t *ptr, size_t len, const char *prefix_lower, size_t plen
) {
    if (len < plen) return false;
    for (size_t i = 0u; i < plen; i++) {
        if (desktop_ascii_lower(ptr[i]) != (uint8_t)prefix_lower[i]) return false;
    }
    return true;
}

/* Matches `std.url.is_ipvfuture_byte` (RFC 3986 section 3.2.2 `unreserved / sub-delims / ":"`). */
static inline bool desktop_is_rfc3986_userinfo_byte(uint8_t b) {
    if (b < 64u) {
        return (UINT64_C(0x2fff7fd200000000) & (UINT64_C(1) << b)) != 0u;
    }
    if (b < 128u) {
        return (UINT64_C(0x47fffffe87fffffe) & (UINT64_C(1) << (b - 64u))) != 0u;
    }
    return false;
}

/* Matches `std.url.is_forbidden_host_decoded` (WHATWG forbidden host bytes plus C0/DEL). */
static inline bool desktop_is_forbidden_host_decoded(uint8_t b) {
    return b <= 0x20u || b == 0x7fu ||
           b == (uint8_t)'#' || b == (uint8_t)'/' || b == (uint8_t)':' ||
           b == (uint8_t)'<' || b == (uint8_t)'>' || b == (uint8_t)'?' ||
           b == (uint8_t)'@' || b == (uint8_t)'[' || b == (uint8_t)'\\' ||
           b == (uint8_t)']' || b == (uint8_t)'^' || b == (uint8_t)'|';
}

static inline bool desktop_scan_pct_byte(
    const uint8_t *ptr, size_t i, size_t limit, uint8_t *out
) {
    if (limit - i < 3u) return false;
    int hi = desktop_hex_value(ptr[i + 1u]);
    int lo = desktop_hex_value(ptr[i + 2u]);
    if (hi < 0 || lo < 0) return false;
    *out = (uint8_t)(((unsigned)hi << 4u) | (unsigned)lo);
    return true;
}

static inline bool desktop_scan_ipv4_tail(const uint8_t *ptr, size_t from, size_t close) {
    size_t i = from;
    for (int oct = 0; oct < 4; oct++) {
        if (i >= close || ptr[i] < (uint8_t)'0' || ptr[i] > (uint8_t)'9') return false;
        uint8_t b0 = ptr[i++];
        uint32_t v = (uint32_t)(b0 - (uint8_t)'0');
        if (b0 == (uint8_t)'0') {
            if (i < close && ptr[i] >= (uint8_t)'0' && ptr[i] <= (uint8_t)'9') return false;
        } else {
            while (i < close && ptr[i] >= (uint8_t)'0' && ptr[i] <= (uint8_t)'9') {
                v = v * 10u + (uint32_t)(ptr[i++] - (uint8_t)'0');
                if (v > 255u) return false;
            }
        }
        if (oct < 3) {
            if (i >= close || ptr[i] != (uint8_t)'.') return false;
            i++;
        }
    }
    return i == close;
}

static inline bool desktop_scan_ipv6_host(const uint8_t *ptr, size_t inner_start, size_t close) {
    size_t i = inner_start;
    uint32_t groups = 0u;
    bool seen_dc = false;
    if (i < close && ptr[i] == (uint8_t)':') {
        if (i + 1u >= close || ptr[i + 1u] != (uint8_t)':') return false;
        seen_dc = true;
        i += 2u;
    }
    while (i < close) {
        size_t gstart = i;
        uint32_t hlen = 0u;
        while (i < close && desktop_hex_value(ptr[i]) >= 0) {
            if (hlen == 4u) return false;
            hlen++;
            i++;
        }
        if (i < close && ptr[i] == (uint8_t)'.') {
            if (!desktop_scan_ipv4_tail(ptr, gstart, close)) return false;
            groups += 2u;
            break;
        }
        if (hlen == 0u) return false;
        groups++;
        if (i == close) break;
        if (ptr[i] != (uint8_t)':') return false;
        i++;
        if (i == close) return false;
        if (ptr[i] == (uint8_t)':') {
            if (seen_dc) return false;
            seen_dc = true;
            i++;
            if (i < close && ptr[i] == (uint8_t)':') return false;
        }
    }
    return seen_dc ? (groups <= 7u) : (groups == 8u);
}

static inline bool desktop_scan_bracket_host(
    const uint8_t *ptr, size_t host_start, size_t auth_end, size_t *out_end
) {
    size_t inner_start = host_start + 1u;
    size_t close = inner_start;
    while (close < auth_end && ptr[close] != (uint8_t)']') {
        close++;
    }
    if (close >= auth_end || close == inner_start) return false;
    uint8_t head = ptr[inner_start];
    if (head == (uint8_t)'v' || head == (uint8_t)'V') {
        size_t i = inner_start + 1u;
        while (i < close && ptr[i] != (uint8_t)'.') {
            if (desktop_hex_value(ptr[i]) < 0) return false;
            i++;
        }
        if (i == inner_start + 1u || i + 1u >= close) return false;
        for (size_t j = i + 1u; j < close; j++) {
            if (!desktop_is_rfc3986_userinfo_byte(ptr[j])) return false;
        }
    } else if (!desktop_scan_ipv6_host(ptr, inner_start, close)) {
        return false;
    }
    *out_end = close + 1u;
    return true;
}

/* Validates `http://` / `https://` authority bytes using the same rules as `std.url.parse_view` so
 * direct C callers cannot slip duplicate `@`, out-of-range ports, malformed `%XX`, percent-encoded
 * forbidden/C1 host bytes, or invalid IP-literals past permissive platform URL parsers. */
static inline bool desktop_url_authority_valid(
    const uint8_t *ptr, size_t auth_start, size_t auth_end
) {
    size_t at_sign = auth_end;
    for (size_t i = auth_start; i < auth_end; i++) {
        if (ptr[i] == (uint8_t)'@') {
            if (at_sign < auth_end) return false;
            at_sign = i;
        }
    }
    if (at_sign < auth_end) {
        size_t i = auth_start;
        while (i < at_sign) {
            uint8_t b = ptr[i];
            if (b == (uint8_t)'%') {
                uint8_t dec = 0u;
                if (!desktop_scan_pct_byte(ptr, i, at_sign, &dec)) return false;
                i += 3u;
            } else if (b >= 128u || desktop_is_rfc3986_userinfo_byte(b)) {
                i++;
            } else {
                return false;
            }
        }
    }
    size_t host_start = (at_sign < auth_end) ? (at_sign + 1u) : auth_start;
    if (host_start >= auth_end) return false;
    size_t host_end = host_start;
    if (ptr[host_start] == (uint8_t)'[') {
        if (!desktop_scan_bracket_host(ptr, host_start, auth_end, &host_end)) return false;
    } else {
        size_t i = host_start;
        bool prev_c2 = false;
        while (i < auth_end && ptr[i] != (uint8_t)':') {
            uint8_t b = ptr[i];
            uint8_t dec = b;
            if (b == (uint8_t)'%') {
                if (!desktop_scan_pct_byte(ptr, i, auth_end, &dec)) return false;
                if (desktop_is_forbidden_host_decoded(dec)) return false;
                i += 3u;
            } else if (b >= 128u || desktop_is_rfc3986_userinfo_byte(b)) {
                i++;
            } else {
                return false;
            }
            if (prev_c2 && dec >= 0x80u && dec <= 0x9fu) return false;
            prev_c2 = (dec == 0xc2u);
        }
        host_end = i;
    }
    if (host_end == host_start) return false;
    if (host_end < auth_end) {
        if (ptr[host_end] != (uint8_t)':') return false;
        uint32_t port = 0u;
        for (size_t i = host_end + 1u; i < auth_end; i++) {
            uint8_t b = ptr[i];
            if (b < (uint8_t)'0' || b > (uint8_t)'9') return false;
            if (port > 6553u || (port == 6553u && b > (uint8_t)'5')) return false;
            port = port * 10u + (uint32_t)(b - (uint8_t)'0');
        }
    }
    return true;
}

/* Validates URL length, ASCII/C1/backslash byte restrictions, allowed scheme (https/http/mailto),
 * non-empty mailto path or query, and http(s) authority syntax. Writes the matched scheme to
 * `out_scheme` (when non-NULL) on success, or `DESKTOP_URL_SCHEME_NONE` on failure. */
static inline bool desktop_url_syntax_valid(
    const uint8_t *ptr, uint64_t len, desktop_url_scheme_t *out_scheme
) {
    if (out_scheme != NULL) *out_scheme = DESKTOP_URL_SCHEME_NONE;
    if (ptr == NULL || len == 0u || len > BLOOD_DESKTOP_MAX_URL_BYTES ||
        len > (uint64_t)SIZE_MAX) {
        return false;
    }
    size_t n = (size_t)len;
    for (size_t i = 0u; i < n; i++) {
        uint8_t b = ptr[i];
        if (b <= 0x20u || b == 0x7fu || b == (uint8_t)'\\') return false;
        if (b == 0xc2u && i + 1u < n && ptr[i + 1u] >= 0x80u && ptr[i + 1u] <= 0x9fu) {
            return false;
        }
    }
    desktop_url_scheme_t scheme = DESKTOP_URL_SCHEME_NONE;
    size_t auth_start = 0u;
    if (desktop_has_ascii_iprefix(ptr, n, "https://", 8u)) {
        scheme = DESKTOP_URL_SCHEME_HTTPS;
        auth_start = 8u;
    } else if (desktop_has_ascii_iprefix(ptr, n, "http://", 7u)) {
        scheme = DESKTOP_URL_SCHEME_HTTP;
        auth_start = 7u;
    } else if (desktop_has_ascii_iprefix(ptr, n, "mailto:", 7u)) {
        if (n <= 7u || ptr[7] == (uint8_t)'/') return false;
        size_t path_end = 7u;
        while (path_end < n && ptr[path_end] != (uint8_t)'?' && ptr[path_end] != (uint8_t)'#') {
            path_end++;
        }
        bool has_path = (path_end > 7u);
        bool has_query = false;
        if (path_end < n && ptr[path_end] == (uint8_t)'?') {
            size_t q_start = path_end + 1u;
            size_t q_end = q_start;
            while (q_end < n && ptr[q_end] != (uint8_t)'#') {
                q_end++;
            }
            has_query = (q_end > q_start);
        }
        if (!has_path && !has_query) return false;
        if (out_scheme != NULL) *out_scheme = DESKTOP_URL_SCHEME_MAILTO;
        return true;
    } else {
        return false;
    }
    size_t auth_end = auth_start;
    while (auth_end < n &&
           ptr[auth_end] != (uint8_t)'/' &&
           ptr[auth_end] != (uint8_t)'?' &&
           ptr[auth_end] != (uint8_t)'#') {
        auth_end++;
    }
    if (!desktop_url_authority_valid(ptr, auth_start, auth_end)) return false;
    if (out_scheme != NULL) *out_scheme = scheme;
    return true;
}

#endif /* BLOOD_UI_DESKTOP_URL_H */
