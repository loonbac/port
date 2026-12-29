#version 450

layout(push_constant) uniform Pc {
    vec2 viewport_dp;
    float scale;
    uint flags;
} pc;

layout(location = 0) in vec4 in_rect;
layout(location = 1) in vec4 in_clip;
layout(location = 2) in vec4 in_radii;
layout(location = 3) in vec4 in_border;
layout(location = 4) in vec4 in_fill;
layout(location = 5) in vec4 in_second_ink;
layout(location = 6) in vec4 in_shadow;
layout(location = 7) in uvec2 in_meta;
layout(location = 8) in vec4 in_clip_radii;

layout(location = 0) out vec2 v_pt;
layout(location = 1) flat out vec4 v_rect;
layout(location = 2) flat out vec4 v_clip;
layout(location = 3) flat out vec4 v_radii;
layout(location = 4) flat out vec4 v_border;
layout(location = 5) out vec4 v_fill;
layout(location = 6) flat out vec4 v_second_ink;
layout(location = 7) flat out vec4 v_shadow;
layout(location = 8) flat out uvec2 v_meta;
layout(location = 9) flat out vec4 v_clip_radii;

// Bits 0..1 of pc.flags encode swapchain preTransform rotation (0/90/180/270 deg CW).
const uint PC_ROT_MASK = 3u;

const vec2 k_corners[6] = vec2[6](
    vec2(0.0, 0.0),
    vec2(1.0, 0.0),
    vec2(0.0, 1.0),
    vec2(1.0, 0.0),
    vec2(1.0, 1.0),
    vec2(0.0, 1.0)
);

const uint TRIANGLE = 100u;
const uint IMAGE = 101u;
const uint STROKE = 102u;

// Convert straight color before interpolation. Coverage and alpha stay linear.
vec4 encoded(vec4 c) {
    if (c.a <= 0.0) return vec4(0.0);
    vec3 l = max(c.rgb / c.a, vec3(0.0));
    vec3 rgb = mix(l * 12.92, 1.055 * pow(l, vec3(1.0 / 2.4)) - 0.055, greaterThan(l, vec3(0.0031308)));
    return vec4(rgb * c.a, c.a);
}

void main() {
    v_rect = in_rect;
    v_clip = in_clip;
    v_radii = in_radii;
    v_border = in_border;
    v_fill = in_fill;
    v_second_ink = in_second_ink;
    v_shadow = in_shadow;
    v_meta = in_meta;
    v_clip_radii = in_clip_radii;

    uint kind = in_meta.x;
    vec2 pt;
    if (kind == TRIANGLE) {
        pt = gl_VertexIndex == 0 ? in_rect.xy : gl_VertexIndex == 1 ? in_rect.zw : in_radii.xy;
        v_fill = gl_VertexIndex == 0 ? in_fill : gl_VertexIndex == 1 ? in_second_ink : in_shadow;
    } else if (kind == STROKE) {
        float pad = in_radii.z + 1.5 / max(pc.scale, 1.0);
        vec2 c = k_corners[gl_VertexIndex];
        if (in_shadow.y == 0.0) {
            vec2 ab = in_radii.xy - in_rect.xy;
            float l2 = dot(ab, ab);
            if (l2 > 1e-8) {
                vec2 dir = ab * inversesqrt(l2);
                vec2 nrm = vec2(-dir.y, dir.x);
                pt = mix(in_rect.xy - dir * pad, in_radii.xy + dir * pad, c.x) + nrm * ((c.y * 2.0 - 1.0) * pad);
            } else {
                pt = mix(in_rect.xy - pad, in_rect.xy + pad, c);
            }
        } else if (in_shadow.y == 2.0) {
            pt = mix(in_rect.xy - in_radii.x - pad, in_rect.xy + in_radii.x + pad, c);
        } else {
            vec2 lo = min(in_rect.xy, min(in_rect.zw, in_radii.xy)) - pad;
            vec2 hi = max(in_rect.xy, max(in_rect.zw, in_radii.xy)) + pad;
            pt = mix(lo, hi, c);
        }
    } else {
        if (!(in_rect.z > 0.0 && in_rect.w > 0.0) || kind == 1u) {
            v_pt = vec2(0.0);
            gl_Position = vec4(-2.0, -2.0, 0.0, 1.0);
            return;
        }
        float pad = kind == IMAGE ? 0.0 : 1.5;
        if (kind == 0u && in_shadow.x > 0.01 && in_shadow.w > 0.001) {
            pad = in_shadow.x * 2.4 + abs(in_shadow.y) + max(in_shadow.z, 0.0) + 2.0;
        }
        pt = mix(in_rect.xy - pad, in_rect.xy + in_rect.zw + pad, k_corners[gl_VertexIndex]);
    }
    if ((pc.flags & 4u) != 0u) {
        v_fill = encoded(v_fill);
        v_second_ink = encoded(v_second_ink);
    }
    vec2 vp = max(pc.viewport_dp, vec2(1.0));

    v_pt = pt;
    // Vulkan NDC has top-left (-1, -1) and bottom-right (+1, +1), matching logical dp.
    vec2 ndc = (pt / vp) * 2.0 - 1.0;
    uint rot = pc.flags & PC_ROT_MASK;
    if (rot == 1u) {
        ndc = vec2(-ndc.y, ndc.x);
    } else if (rot == 2u) {
        ndc = -ndc;
    } else if (rot == 3u) {
        ndc = vec2(ndc.y, -ndc.x);
    }
    gl_Position = vec4(ndc, 0.0, 1.0);
}
