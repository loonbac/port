#version 450

layout(push_constant) uniform Pc {
    vec2 viewport_dp;
    float scale;
    uint flags;
} pc;

layout(location = 0) in vec2 v_pt;
layout(location = 1) in vec2 v_uv;
layout(location = 2) flat in vec4 v_color;
layout(location = 3) flat in vec4 v_clip;
layout(location = 4) flat in vec4 v_clip_radii;
layout(location = 5) flat in vec3 v_fade;

layout(set = 0, binding = 0) uniform sampler2D u_atlas;
layout(set = 0, binding = 1) uniform sampler2D u_color;

layout(location = 0) out vec4 out_color;

// Exact 4-corner CSG intersection clip coverage in [0, 1], matching quad.frag and
// pkg/ui/linux/shaders.wgsl.inc.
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
    float aa = 0.5 / max(pc.scale, 1.0);
    float cov = clip_coverage(v_clip, v_clip_radii, v_pt, aa);
    if (cov <= 0.0005) {
        discard;
    }
    if (v_fade.x > 0.0078125 && v_fade.z > 0.0) {
        float edge = min(v_pt.y - v_fade.y, v_fade.y + v_fade.z - v_pt.y);
        cov *= clamp(edge / v_fade.x, 0.0, 1.0);
        if (cov <= 0.0005) {
            discard;
        }
    }
    vec4 col;
    if (v_color.a < 0.0) {
        col = textureLod(u_color, v_uv, 0.0) * (-v_color.a * cov);
    } else {
        col = v_color * (textureLod(u_atlas, v_uv, 0.0).r * cov);
    }
    if (col.a <= 0.0005) {
        discard;
    }
    out_color = col;
}
