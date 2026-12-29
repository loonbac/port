#version 450
layout(push_constant) uniform Pose {
    vec2 viewport;
    uint transform;
    float angle;
    vec4 rect;
    vec2 pivot;
    vec2 stretch;
    vec2 uv_scale;
    float scale;
    float fade_top;
    vec4 clip;
    vec4 clip_radii;
    float alpha;
    float _pad0;
    float _pad1;
    float _pad2;
} pose;
layout(set = 0, binding = 0) uniform sampler2D card;
layout(location = 0) in vec2 uv;
layout(location = 1) in vec2 v_pt;
layout(location = 0) out vec4 out_color;

// Android hwui StretchEffect.cpp (INTERPOLATION_STRENGTH_VALUE = 0.7), normalized to [0, 1].
// Maps output coordinate t in [0, 1] back to the unstretched source coordinate in [0, 1].
const float INTERPOLATION_STRENGTH = 0.7;

float stretch_coord(float t, float overscroll) {
    if (overscroll > 0.0) {
        float dist = 1.0 / (1.0 + overscroll);
        float offset = 1.0 - t;
        float variation = mix(1.0, offset, INTERPOLATION_STRENGTH);
        return dist - offset / (1.0 + overscroll * variation);
    }
    if (overscroll < 0.0) {
        float s = -overscroll;
        float dist = 1.0 / (1.0 + s);
        float variation = mix(1.0, t, INTERPOLATION_STRENGTH);
        return 1.0 - (dist - t / (1.0 + s * variation));
    }
    return t;
}

// Exact 4-corner CSG intersection clip coverage in [0, 1], matching quad.frag and text.frag.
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

void main() {
    float cov = (pose.alpha > 0.0) ? min(pose.alpha, 1.0) : 0.0;
    if (cov <= 0.0005) {
        discard;
    }
    if (!all(equal(pose.clip, vec4(0.0)))) {
        float aa = 0.5 / max(pose.scale, 1.0);
        cov *= clip_coverage(pose.clip, pose.clip_radii, v_pt, aa);
        if (cov <= 0.0005) {
            discard;
        }
    }
    if (pose.fade_top > 1e-3) {
        cov *= clamp((uv.y * pose.rect.w) / pose.fade_top, 0.0, 1.0);
        if (cov <= 0.0005) {
            discard;
        }
    }
    vec2 suv = uv;
    if (pose.stretch.x != 0.0 || pose.stretch.y != 0.0) {
        vec2 src = vec2(stretch_coord(uv.x, pose.stretch.x), stretch_coord(uv.y, pose.stretch.y));
        vec2 max_uv = max(pose.uv_scale - 0.5 / vec2(textureSize(card, 0)), vec2(0.0));
        suv = clamp(src * pose.uv_scale, vec2(0.0), max_uv);
    } else if (pose.uv_scale.x != 1.0 || pose.uv_scale.y != 1.0) {
        vec2 max_uv = max(pose.uv_scale - 0.5 / vec2(textureSize(card, 0)), vec2(0.0));
        suv = clamp(uv * pose.uv_scale, vec2(0.0), max_uv);
    }
    // Sampling the attachment's own format filters premultiplied RGBA
    // in the same space the main pass uses for blending.
    out_color = textureLod(card, suv, 0.0) * cov;
}
