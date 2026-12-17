#version 450
// A stratified 4x4 footprint inside each 8x8 block. Vary the subcell
// offsets spatially to avoid missing alternating pixels or thin rules.
layout(early_fragment_tests) in;
layout(set=0,binding=2,std430) readonly buffer Pixels { uint src[]; };
layout(push_constant) uniform P { uint pitch; } p;
layout(location=0) in vec2 uv;
layout(location=1) in vec4 col;
layout(location=0) out vec4 o;
void main() {
    uvec2 xy = min(uvec2(uv * vec2(84,135)),uvec2(83,134));
    uint base = (xy.y*p.pitch + xy.x)*8u;
    uint rb=0u, g=0u;
    for (uint j=0u;j<4u;j++) {
        for (uint i=0u;i<4u;i++) {
            uint d = ((2u*j+(i&1u))*p.pitch + 2u*i + (j&1u));
            uint c = src[base+d];
            rb += c & 0xff00ffu;
            g += c & 0xff00u;
        }
    }
    vec3 rgb=vec3(rb>>16,g>>8,rb&65535u)*(1.0/(16.0*255.0));
    o=vec4(rgb,1.0)*col;
}
