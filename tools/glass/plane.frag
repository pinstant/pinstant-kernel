#version 450
// Screen-space RGB layer. Filter premultiplied samples to avoid colour
// fringes. Clip outside the plane and honour nearest-neighbour growth.
layout(early_fragment_tests) in;
layout(set=0,binding=2,std430) readonly buffer Pixels { uint src[]; };
layout(push_constant) uniform P {
    vec2 screen; vec2 origin; vec2 displaySize; vec2 size;
    uint pitch; float opacity; float pixelAlpha; float nearest;
} p;
layout(location=0) in vec2 uv;
layout(location=1) in vec4 col;
layout(location=0) out vec4 o;
vec4 sampleAt(uint address) {
    vec4 c=unpackUnorm4x8(src[address]).bgra;
    float a=mix(1.,c.a,p.pixelAlpha);
    return vec4(c.rgb*a,a);
}
void main() {
    vec2 local=(uv*p.screen-p.origin)/p.displaySize;
    bool inside=all(greaterThanEqual(local,vec2(0))) && all(lessThan(local,vec2(1)));
    vec2 xy=clamp(local*p.size-.5,vec2(0),p.size-1.);
    xy=mix(xy,floor(xy+.5),p.nearest);
    uvec2 lo=uvec2(xy), hi=min(lo+1u,uvec2(p.size)-1u);
    vec2 f=fract(xy);
    vec4 a=mix(sampleAt(lo.y*p.pitch+lo.x),sampleAt(lo.y*p.pitch+hi.x),f.x);
    vec4 b=mix(sampleAt(hi.y*p.pitch+lo.x),sampleAt(hi.y*p.pitch+hi.x),f.x);
    o=mix(a,b,f.y)*(inside ? p.opacity : 0.)*col;
}
