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
layout(location = 0) out vec2 uv;
layout(location = 1) out vec2 v_pt;
const vec2 corners[6] = vec2[6](vec2(0,0),vec2(1,0),vec2(0,1),vec2(1,0),vec2(1,1),vec2(0,1));
void main() {
    uv = corners[gl_VertexIndex];
    vec2 pt = pose.rect.xy + uv * pose.rect.zw;
    if (pose.angle != 0.0) {
        float c = cos(pose.angle), s = sin(pose.angle);
        pt = pose.pivot + mat2(c, s, -s, c) * (pt - pose.pivot);
    }
    v_pt = pt;
    vec2 ndc = pt / pose.viewport * 2.0 - 1.0;
    if (pose.transform == 1u) ndc = vec2(-ndc.y, ndc.x);
    if (pose.transform == 2u) ndc = -ndc;
    if (pose.transform == 3u) ndc = vec2(ndc.y, -ndc.x);
    gl_Position = vec4(ndc, 0.0, 1.0);
}
