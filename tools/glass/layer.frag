#version 450
// Integrate a scaled RGB plane over each glass block in screen space.
// Output premultiplied coverage, including the plane's global opacity.
layout(early_fragment_tests) in;
layout(set=0,binding=2,std430) readonly buffer Pixels { uint src[]; };
layout(push_constant) uniform P {
    vec2 origin; vec2 displaySize; vec2 sourceSize; uint pitch; float opacity;
    float pixelAlpha;
} p;
layout(location=0) in vec2 uv;
layout(location=1) in vec4 col;
layout(location=0) out vec4 o;
void main() {
    vec2 base=floor(uv*vec2(84,135))*8.0+p.origin;
    vec4 sum=vec4(0);
    vec2 scale=p.sourceSize/p.displaySize;
    for (int i=0;i<16;++i) {
        ivec2 cell=ivec2(i&3,i>>2);
        vec2 xy=base+vec2(cell*2+(cell.yx&1))+.5;
        bool inside=all(greaterThanEqual(xy,vec2(0))) && all(lessThan(xy,p.displaySize));
        uvec2 s=uvec2(clamp(xy*scale,vec2(0),p.sourceSize-1.));
        vec4 c=unpackUnorm4x8(src[s.y*p.pitch+s.x]).bgra;
        float a=inside ? mix(1.,c.a,p.pixelAlpha) : 0.;
        sum+=vec4(c.rgb*a,a);
    }
    o=sum*(p.opacity/16.)*col;
}
