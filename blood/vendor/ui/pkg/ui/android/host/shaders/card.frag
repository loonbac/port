#version 450
layout(set = 0, binding = 0) uniform sampler2D card;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 out_color;
void main() {
    // Sampling the attachment's own format filters premultiplied RGBA
    // in the same space the main pass uses for blending.
    out_color = texture(card, uv);
}