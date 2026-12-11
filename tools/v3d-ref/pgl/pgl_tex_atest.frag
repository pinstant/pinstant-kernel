#version 450
// TEX_ATEST: GL_MODULATE texturing + GL alpha test GL_GREATER 0.666.
layout(set = 0, binding = 0) uniform sampler2D tex;
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_col;
layout(location = 0) out vec4 o;
void main() {
    vec4 c = texture(tex, v_uv) * v_col;
    if (c.a <= 0.666) discard;
    o = c;
}
