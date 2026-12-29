#version 450
layout(push_constant) uniform Pose {
    vec2 viewport;
    uint transform;
    float angle;
    vec4 rect;
    vec2 pivot;
} pose;
layout(location = 0) out vec2 uv;
const vec2 corners[6] = vec2[6](vec2(0,0),vec2(1,0),vec2(0,1),vec2(1,0),vec2(1,1),vec2(0,1));
void main() {
    uv = corners[gl_VertexIndex];
    vec2 pt = pose.rect.xy + uv * pose.rect.zw;
    float c = cos(pose.angle), s = sin(pose.angle);
    pt = pose.pivot + mat2(c, s, -s, c) * (pt - pose.pivot);
    vec2 ndc = pt / pose.viewport * 2.0 - 1.0;
    if (pose.transform == 1u) ndc = vec2(-ndc.y, ndc.x);
    if (pose.transform == 2u) ndc = -ndc;
    if (pose.transform == 3u) ndc = vec2(ndc.y, -ndc.x);
    gl_Position = vec4(ndc, 0.0, 1.0);
}