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
layout(location = 5) in vec4 v_fill;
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

vec4 finalize_color(vec4 premul, float cov) {
    return vec4(max(premul.rgb, vec3(0.0)), clamp(premul.a, 0.0, 1.0)) * cov;
}

const uint TRIANGLE = 100u;
const uint IMAGE = 101u;
const uint STROKE = 102u;

layout(set = 0, binding = 0, std430) readonly buffer Pixels { uint pixels[]; };

// Only the linear target needs the image decoded before filtering.
vec4 texel(ivec2 pos) {
    ivec2 size = ivec2(v_border.xy);
    pos = clamp(pos, ivec2(0), size - 1);
    vec4 c = unpackUnorm4x8(pixels[v_meta.y + uint(pos.y * size.x + pos.x)]);
    // Android filters premultiplied bitmap pixels, so transparent texels cannot leak RGB.
    if ((pc.flags & 4u) != 0u) return vec4(c.rgb * c.a, c.a);
    c.rgb = mix(c.rgb / 12.92, pow((c.rgb + 0.055) / 1.055, vec3(2.4)), greaterThan(c.rgb, vec3(0.04045)));
    return c;
}

vec4 image_color() {
    vec2 uv = mix(v_radii.xy, v_radii.zw, (v_pt - v_rect.xy) / v_rect.zw);
    vec2 p = clamp(uv, 0.0, 1.0) * v_border.xy - 0.5;
    ivec2 at = ivec2(floor(p));
    vec2 t = fract(p);
    vec4 top = mix(texel(at), texel(at + ivec2(1, 0)), t.x);
    vec4 bottom = mix(texel(at + ivec2(0, 1)), texel(at + ivec2(1)), t.x);
    vec4 c = mix(top, bottom, t.y);
    if ((pc.flags & 4u) == 0u) c.rgb *= c.a;
    return c * v_fill;
}

// Match the stroke distance, caps and arc-length windows in linux/shaders.wgsl.inc.
vec2 bezier_at(vec2 p0, vec2 p1, vec2 p2, float t) {
    float m = 1.0 - t;
    return m * m * p0 + 2.0 * m * t * p1 + t * t * p2;
}

// The t on a quadratic Bezier nearest p, by five Newton steps from the midpoint.
float bezier_t(vec2 p, vec2 p0, vec2 p1, vec2 p2) {
    float t = 0.5;
    for (int i = 0; i < 5; i = i + 1) {
        float m = 1.0 - t;
        vec2 db = 2.0 * m * (p1 - p0) + 2.0 * t * (p2 - p1);
        t = clamp(t - dot(bezier_at(p0, p1, p2, t) - p, db) / (dot(db, db) + 1e-5), 0.0, 1.0);
    }
    return t;
}

// Antiderivative of sqrt(u^2 + d2) for exact quadratic Bezier arc length (factor of 2 cancels).
float bezier_speed_int(float x, float d2, float eps) {
    float r = sqrt(x * x + d2);
    float lt = 0.0;
    if (d2 > eps) {
        lt = d2 * sign(x) * log(max((abs(x) + r) / sqrt(d2), 1.0));
    }
    return 0.5 * (x * r + lt);
}

// Half-arc-length integral int_0^t |a + x*b| dx where a = p1 - p0, b = p0 - 2*p1 + p2.
float bezier_arc_len(vec2 a, vec2 b, float t) {
    float c2 = dot(a, a);
    float a2 = dot(b, b);
    if (a2 <= 1e-4 * c2) { return t * length(a + (0.5 * t) * b); }
    float sa = sqrt(a2);
    float u0 = dot(a, b) / sa;
    float u1 = u0 + sa * t;
    float d2 = max(c2 - u0 * u0, 0.0);
    float eps = 1e-10 * max(c2, a2);
    return max((bezier_speed_int(u1, d2, eps) - bezier_speed_int(u0, d2, eps)) / sa, 0.0);
}

// Safeguarded Newton inversion of normalized arc length s_norm in (0, 1) to parameter t.
float bezier_t_for_s(vec2 a, vec2 b, float total, float s_norm) {
    if (s_norm <= 0.0 || s_norm >= 1.0 || total <= 1e-6) { return s_norm; }
    float goal = s_norm * total;
    float lo = 0.0;
    float hi = 1.0;
    float t = s_norm;
    for (int i = 0; i < 6; i = i + 1) {
        float err = bezier_arc_len(a, b, t) - goal;
        if (abs(err) <= 1e-5 * total) { return t; }
        if (err < 0.0) { lo = t; } else { hi = t; }
        float spd = length(a + t * b);
        float mid = 0.5 * (lo + hi);
        float cand = spd > 1e-5 ? t - err / spd : mid;
        t = cand > lo && cand < hi ? cand : mid;
    }
    return t;
}

vec4 stroke(float clip_cov) {
    float hw = v_radii.z;
    float len = v_radii.w;
    float aa = 0.75 / max(pc.scale, 1.0);
    vec2 p = v_pt;
    vec4 arc = v_border;
    float s0 = arc.x;
    float s1 = arc.y;
    float feather = arc.z;
    float period = arc.w;
    bool dashed = (v_meta.y & 16u) != 0u && period > 0.01;
    bool is_arc = v_shadow.y == 2.0;
    float a0 = v_rect.z;
    float sweep = v_rect.w - a0;
    float d;
    float t;
    if (is_arc) {
        // Where p falls along the swept angle, as a fraction of the sweep. Wrapping forward into
        // [0, 2*pi), or back into (-2*pi, 0] when the sweep runs the other way, keeps a sweep past
        // 180 degrees whole.
        vec2 v = p - v_rect.xy;
        d = abs(length(v) - v_radii.x);
        float ang = a0;
        if (dot(v, v) >= 1e-12) { ang = atan(v.y, v.x); }
        float rel = mod(ang - a0, 6.2831853);
        if (sweep >= 0.0) {
            if (rel < 0.0) { rel = rel + 6.2831853; }
        } else if (rel > 0.0) {
            rel = rel - 6.2831853;
        }
        t = sweep == 0.0 ? 0.0 : rel / sweep;
    } else if (v_shadow.y == 0.0) {
        vec2 ab = v_radii.xy - v_rect.xy;
        float l2 = dot(ab, ab);
        t = l2 > 1e-10 ? clamp(dot(p - v_rect.xy, ab) / l2, 0.0, 1.0) : 0.5;
        d = length(p - (v_rect.xy + ab * t));
    } else {
        t = bezier_t(p, v_rect.xy, v_rect.zw, v_radii.xy);
        d = length(p - bezier_at(v_rect.xy, v_rect.zw, v_radii.xy, t));
    }
    bool use_arc_len = false;
    vec2 ba = vec2(0.0);
    vec2 bb = vec2(0.0);
    float bez_total = 0.0;
    float t_raw = t;
    if (!is_arc && (s0 > 0.0 || s1 < 1.0 || feather > 0.01 || dashed)) {
        vec2 p0 = v_rect.xy;
        vec2 p1 = v_rect.zw;
        vec2 p2 = v_radii.xy;
        ba = p1 - p0;
        bb = p0 - 2.0 * p1 + p2;
        if (dot(bb, bb) > 1e-4 * dot(ba, ba)) {
            bez_total = bezier_arc_len(ba, bb, 1.0);
            if (bez_total > 1e-6) {
                use_arc_len = true;
                if (t_raw <= 0.0) {
                    t = 0.0;
                } else if (t_raw >= 1.0) {
                    t = 1.0;
                } else {
                    t = clamp(bezier_arc_len(ba, bb, t_raw) / bez_total, 0.0, 1.0);
                }
            }
        }
    }
    // A round cap is a disc of the half width at each end of the visible window, so its distance
    // folds in before the window discards anything, and only the ends the window shows get a cap.
    if ((v_meta.y & 1u) != 0u) {
        vec2 e0;
        vec2 e1;
        if (is_arc) {
            float r = v_radii.x;
            e0 = v_rect.xy + r * vec2(cos(a0 + sweep * s0), sin(a0 + sweep * s0));
            e1 = v_rect.xy + r * vec2(cos(a0 + sweep * s1), sin(a0 + sweep * s1));
        } else {
            float t0 = use_arc_len ? bezier_t_for_s(ba, bb, bez_total, s0) : s0;
            float t1 = use_arc_len ? bezier_t_for_s(ba, bb, bez_total, s1) : s1;
            e0 = bezier_at(v_rect.xy, v_rect.zw, v_radii.xy, t0);
            e1 = bezier_at(v_rect.xy, v_rect.zw, v_radii.xy, t1);
        }
        float d0 = length(p - e0);
        float d1 = length(p - e1);
        float cap_d = min(d0, d1);
        if (t < s0 || t > s1) {
            if (cap_d > hw + aa) { discard; }
            d = cap_d;
            t = d0 <= d1 ? s0 : s1;
        } else {
            d = min(d, cap_d);
        }
    } else {
        if (t < s0 || t > s1) { discard; }
        if (!is_arc) {
            vec2 p0 = v_rect.xy;
            vec2 p1 = v_rect.zw;
            vec2 p2 = v_radii.xy;
            if (s0 <= 0.0 && t_raw <= 0.0) {
                vec2 tg0 = p1 - p0;
                if (dot(tg0, tg0) < 1e-8) { tg0 = p2 - p0; }
                if (dot(p - p0, tg0) < 0.0) { discard; }
            }
            if (s1 >= 1.0 && t_raw >= 1.0) {
                vec2 tg1 = p2 - p1;
                if (dot(tg1, tg1) < 1e-8) { tg1 = p2 - p0; }
                if (dot(p - p2, tg1) > 0.0) { discard; }
            }
        }
    }
    float cov = clamp((hw + 0.5 * aa - d) / max(aa, 1e-4), 0.0, 1.0) * clip_cov;
    if (cov <= 0.002) { discard; }
    float fade = 1.0;
    if (feather > 0.01) {
        float span = max(len * pc.scale, 1e-3);
        fade = clamp((t - s0) * span / feather, 0.0, 1.0);
        fade = fade * fade;
    }
    if (dashed) {
        float duty = v_shadow.x / 255.0;
        if (fract(t * len / period) > duty) { discard; }
    }
    vec4 ink = v_fill;
    float a = ink.a * cov * fade;
    if (a <= 0.0005) { discard; }
    return ink * cov * fade;
}

void main() {
    uint kind = v_meta.x;
    uint flags = v_meta.y;

    float aa = 0.5 / max(pc.scale, 1.0);
    float cov = clip_coverage(v_clip, v_clip_radii, v_pt, aa);
    if (cov <= 0.0) {
        discard;
    }
    if (kind == TRIANGLE) {
        out_color = v_fill * cov;
        return;
    }
    if (kind == STROKE) {
        out_color = stroke(cov);
        return;
    }
    if (kind == IMAGE) {
        out_color = image_color() * cov;
        return;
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
