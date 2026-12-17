#version 450
// Centre-aligned bilinear resolve from a linear XRGB plane to a UIF target.
layout(early_fragment_tests) in;
layout(set=0,binding=2,std430) readonly buffer Pixels { uint src[]; };
layout(push_constant) uniform P { vec2 size; uint pitch; } p;
layout(location=0) in vec2 uv;
layout(location=1) in vec4 col;
layout(location=0) out vec4 o;
vec3 rgb(uint address) { return unpackUnorm4x8(src[address]).bgr; }
void main() {
    vec2 xy=clamp(uv*p.size-.5,vec2(0),p.size-1.);
    uvec2 lo=uvec2(xy), hi=min(lo+1u,uvec2(p.size)-1u);
    vec2 f=fract(xy);
    vec3 a=mix(rgb(lo.y*p.pitch+lo.x),rgb(lo.y*p.pitch+hi.x),f.x);
    vec3 b=mix(rgb(hi.y*p.pitch+lo.x),rgb(hi.y*p.pitch+hi.x),f.x);
    o=vec4(mix(a,b,f.y),1.)*col;
}
