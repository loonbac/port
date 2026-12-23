#version 450

layout(push_constant) uniform Pc {
    vec2 viewport_dp;
    float scale;
    uint flags;
} pc;

layout(location = 0) in vec2 v_pt;
layout(location = 1) flat in vec4 v_rect;
layout(location = 2) flat in vec4 v_clip;
layout(location = 3) flat in vec4 v_radii;
layout(location = 4) flat in vec4 v_border;
layout(location = 5) flat in vec4 v_fill;
layout(location = 6) flat in vec4 v_second_ink;
layout(location = 7) flat in vec4 v_shadow;
layout(location = 8) flat in uvec2 v_meta;
layout(location = 9) flat in vec4 v_clip_radii;

layout(location = 0) out vec4 out_color;

const uint QUAD_RECT = 0u;
const uint QUAD_VIBRANCY = 1u;
const uint QUAD_GLOW = 4u;
const uint QUAD_GRADIENT = 5u;
const uint QUAD_SQUIRCLE = 1u;

// Exact 4-corner CSG intersection clip coverage in [0, 1], matching pkg/ui/linux/shaders.wgsl.inc.
// All-zero rect is unclipped (1.0); max(radii) <= 0.01 keeps the exact AABB fast path (0 or 1).
// Inherited radii are never shrunk to the sub-rect, avoiding bleed on short lines/nested clips
// and eliminating midline discontinuities when r_i > min(w, h) * 0.5.
float clip_coverage(vec4 c, vec4 cr, vec2 pt, float aa) {
    if (all(equal(c, vec4(0.0)))) {
        return 1.0;
    }
    float x0 = c.x;
    float y0 = c.y;
    float x1 = c.x + c.z;
    float y1 = c.y + c.w;
    if (!(c.z > 0.0 && c.w > 0.0 && c.z < 1e9 && c.w < 1e9) ||
        !(pt.x >= x0 && pt.x <= x1 && pt.y >= y0 && pt.y <= y1)) {
        return 0.0;
    }
    float tl = (cr.x > 0.01 && cr.x < 1e9) ? cr.x : 0.0;
    float tr = (cr.y > 0.01 && cr.y < 1e9) ? cr.y : 0.0;
    float br = (cr.z > 0.01 && cr.z < 1e9) ? cr.z : 0.0;
    float bl = (cr.w > 0.01 && cr.w < 1e9) ? cr.w : 0.0;
    float max_r = max(max(tl, tr), max(br, bl));
    if (max_r <= 0.01) {
        return 1.0;
    }
    vec2 qbox = vec2(max(x0 - pt.x, pt.x - x1), max(y0 - pt.y, pt.y - y1));
    float d = length(max(qbox, vec2(0.0))) + min(max(qbox.x, qbox.y), 0.0);
    if (tl > 0.0 && pt.x < x0 + tl && pt.y < y0 + tl) {
        d = max(d, length(pt - vec2(x0 + tl, y0 + tl)) - tl);
    }
    if (tr > 0.0 && pt.x > x1 - tr && pt.y < y0 + tr) {
        d = max(d, length(pt - vec2(x1 - tr, y0 + tr)) - tr);
    }
    if (br > 0.0 && pt.x > x1 - br && pt.y > y1 - br) {
        d = max(d, length(pt - vec2(x1 - br, y1 - br)) - br);
    }
    if (bl > 0.0 && pt.x < x0 + bl && pt.y > y1 - bl) {
        d = max(d, length(pt - vec2(x0 + bl, y1 - bl)) - bl);
    }
    return clamp(0.5 - d / (2.0 * aa), 0.0, 1.0);
}

float quad_corner_radius(vec2 p, vec4 r) {
    vec2 pair = (p.x > 0.0) ? r.yz : r.xw;
    return max((p.y > 0.0) ? pair.y : pair.x, 0.0);
}

float sdf_rrect(vec2 p, vec2 half_size, float r, bool squircle) {
    float min_half = min(half_size.x, half_size.y);
    float rad = min(r, min_half);
    vec2 q = abs(p) - (half_size - vec2(rad));
    vec2 qp = max(q, vec2(0.0));
    float outer;
    if (squircle && rad > 1.5 && rad < min_half * 0.95 && qp.x > 0.0 && qp.y > 0.0) {
        float ratio = rad / max(min_half, 1e-4);
        float exp_p = mix(2.7, 2.0, smoothstep(0.55, 0.95, ratio));
        vec2 n = qp / rad;
        outer = pow(pow(n.x, exp_p) + pow(n.y, exp_p), 1.0 / exp_p) * rad;
    } else {
        outer = length(qp);
    }
    return outer + min(max(q.x, q.y), 0.0) - rad;
}

// Abramowitz & Stegun 7.1.26 polynomial erf (max error < 1.5e-7) for Gaussian box shadows.
float poly_erf(float x) {
    float s = sign(x);
    float a = abs(x);
    float t = 1.0 / (1.0 + 0.3275911 * a);
    float y = 1.0 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * exp(-a * a);
    return s * y;
}

float shadow_corner_radius(vec2 sp, vec4 r, float sigma) {
    float s = max(sigma * 0.5, 0.5);
    float tx = smoothstep(-s, s, sp.x);
    float ty = smoothstep(-s, s, sp.y);
    float top_r = mix(max(r.x, 0.0), max(r.y, 0.0), tx);
    float bot_r = mix(max(r.w, 0.0), max(r.z, 0.0), tx);
    return mix(top_r, bot_r, ty);
}

float shadow_rounded_box(vec2 p, vec2 half_size, float r, float sigma, bool sharp) {
    float s = max(sigma * 0.5, 0.5);
    float inv_s = 1.0 / (1.41421356 * s);
    vec2 qa = abs(p);
    if (sharp) {
        float gx = 0.5 * (poly_erf((half_size.x - qa.x) * inv_s) + poly_erf((half_size.x + qa.x) * inv_s));
        float gy = 0.5 * (poly_erf((half_size.y - qa.y) * inv_s) + poly_erf((half_size.y + qa.y) * inv_s));
        return clamp(gx * gy, 0.0, 1.0);
    }
    float rad = clamp(r, 0.0, min(half_size.x, half_size.y));
    vec2 q = qa - (half_size - vec2(rad));
    float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - rad;
    float base = 0.5 * (1.0 - poly_erf(d * inv_s));
    float delta = 3.0 * s * s / (2.0 * max(rad, 1e-3));
    float arc = 0.6666667 * base + 0.3333333 * (0.5 * (1.0 - poly_erf((d + delta) * inv_s)));
    float corner_w = 0.0;
    if (q.x > 0.0 && q.y > 0.0) {
        corner_w = 1.0;
    } else if (q.y > 0.0) {
        corner_w = clamp(0.5 + q.x * (0.5 / s), 0.0, 1.0);
    } else if (q.x > 0.0) {
        corner_w = clamp(0.5 + q.y * (0.5 / s), 0.0, 1.0);
    }
    return clamp(mix(base, arc, corner_w), 0.0, 1.0);
}

// Color attachment is always an sRGB format (native or via VK_KHR_swapchain_mutable_format),
// so outputs stay in linear premultiplied space for hardware sRGB encoding and blending.
vec4 finalize_color(vec4 premul, float cov) {
    return vec4(max(premul.rgb, vec3(0.0)), clamp(premul.a, 0.0, 1.0)) * cov;
}

void main() {
    uint kind = v_meta.x;
    uint flags = v_meta.y;

    if (kind == QUAD_VIBRANCY || !(v_rect.z > 0.0 && v_rect.w > 0.0)) {
        discard;
    }

    float aa = 0.5 / max(pc.scale, 1.0);
    float cov = clip_coverage(v_clip, v_clip_radii, v_pt, aa);
    if (cov <= 0.0) {
        discard;
    }

    vec2 half_sz = v_rect.zw * 0.5;
    vec2 p = v_pt - (v_rect.xy + half_sz);

    if (kind == QUAD_GLOW) {
        vec2 ur = p / max(half_sz, vec2(1e-4));
        float d2 = dot(ur, ur);
        if (d2 >= 1.0) {
            discard;
        }
        float sigma = (v_shadow.x > 0.01) ? v_shadow.x : 0.45;
        float k = 0.5 / (sigma * sigma);
        float edge = exp(-k);
        float fall = clamp((exp(-k * d2) - edge) / max(1.0 - edge, 1e-5), 0.0, 1.0) * (1.0 - d2);
        vec4 col = finalize_color(v_fill * fall, cov);
        if (col.a <= 0.0005) {
            discard;
        }
        out_color = col;
        return;
    }

    float rad = quad_corner_radius(p, v_radii);
    float max_rad = max(max(v_radii.x, v_radii.y), max(v_radii.z, v_radii.w));
    float d = sdf_rrect(p, half_sz, rad, (flags & QUAD_SQUIRCLE) != 0u);

    float fill_cov = clamp(0.5 - d / (2.0 * aa), 0.0, 1.0);
    if (max_rad <= 0.01) {
        fill_cov = (abs(p.x) <= half_sz.x && abs(p.y) <= half_sz.y) ? 1.0 : 0.0;
    }

    if (kind == QUAD_GRADIENT) {
        if (fill_cov <= 0.0005) {
            discard;
        }
        float tx = clamp((v_pt.x - v_rect.x) / max(v_rect.z, 1.0), 0.0, 1.0);
        float ty = clamp((v_pt.y - v_rect.y) / max(v_rect.w, 1.0), 0.0, 1.0);
        vec4 grad = mix(v_fill, v_second_ink, (v_shadow.x > 0.5) ? ty : tx);
        float ra = 0.0;
        if (v_border.x > 0.01 && v_shadow.y > 0.001) {
            float ring = clamp(fill_cov - clamp(0.5 - (d + v_border.x) / (2.0 * aa), 0.0, 1.0), 0.0, 1.0);
            ra = clamp(v_shadow.y * ring, 0.0, 1.0);
        }
        vec4 gcol = finalize_color(vec4(ra) + grad * max(fill_cov - ra, 0.0), cov);
        if (gcol.a <= 0.0005) {
            discard;
        }
        out_color = gcol;
        return;
    }

    vec4 col = vec4(0.0);
    if (kind == QUAD_RECT && v_shadow.x > 0.01 && v_shadow.w > 0.001) {
        vec2 sh_half = half_sz + vec2(v_shadow.z);
        if (sh_half.x > 0.0 && sh_half.y > 0.0) {
            vec2 sp = p - vec2(0.0, v_shadow.y);
            float sh_r = shadow_corner_radius(sp, v_radii, v_shadow.x);
            float sh_a = shadow_rounded_box(sp, sh_half, sh_r, v_shadow.x, max_rad <= 0.01) * v_shadow.w;
            col = vec4(0.0, 0.0, 0.0, sh_a);
        }
    }

    vec4 bc = vec4(0.0);
    float bw = v_border.x;
    if (bw > 0.01 && v_second_ink.a > 0.001) {
        float inner_cov = clamp(0.5 - (d + bw) / (2.0 * aa), 0.0, 1.0);
        bc = v_second_ink * clamp(fill_cov - inner_cov, 0.0, 1.0);
    }
    vec4 quad_col = bc + v_fill * max(fill_cov - bc.a, 0.0);
    col = finalize_color(quad_col + col * (1.0 - clamp(quad_col.a, 0.0, 1.0)), cov);

    if (col.a <= 0.0005) {
        discard;
    }
    out_color = col;
}
