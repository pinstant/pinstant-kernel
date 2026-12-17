#version 450
// Alpha-only final draw over the fully composited texture.
layout(push_constant) uniform P { vec2 size; float radius; } p;
layout(location=0) in vec2 uv;
layout(location=1) in vec4 col;
layout(location=0) out vec4 o;
void main() {
    vec2 d=max(vec2(0),p.radius-min(uv,1.-uv)*p.size);
    o=col*clamp(p.radius+.5-length(d),0.,1.);
}
