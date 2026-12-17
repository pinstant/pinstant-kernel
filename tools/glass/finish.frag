#version 450
// Dual-filter upsample. Mix with the original reduced scene at low
// strengths so the first slider steps don't jump by a full octave.
layout(set=0,binding=0) uniform sampler2D halfSize;
layout(set=0,binding=1) uniform sampler2D original;
layout(push_constant) uniform P { vec2 stepUV; float strength; float light; vec4 tintKeep; } p;
layout(location=0) in vec2 uv;
layout(location=1) in vec4 col;
layout(location=0) out vec4 o;
void main() {
    vec2 h=p.stepUV;
    vec3 axes=texture(halfSize,uv+vec2(2.*h.x,0.)).rgb+texture(halfSize,uv-vec2(2.*h.x,0.)).rgb
             +texture(halfSize,uv+vec2(0.,2.*h.y)).rgb+texture(halfSize,uv-vec2(0.,2.*h.y)).rgb;
    vec3 diag=texture(halfSize,uv+h).rgb+texture(halfSize,uv-h).rgb
             +texture(halfSize,uv+vec2(h.x,-h.y)).rgb+texture(halfSize,uv-vec2(h.x,-h.y)).rgb;
    vec4 raw=texture(original,uv);
    vec3 c=mix(raw.rgb,(axes+2.*diag)/12.,p.strength);
    c=c*p.tintKeep.a+p.tintKeep.rgb;
    c=min(vec3(1.),c+(1.-p.light)*(1.-uv.y)*(9./255.));
    float l=dot(c,vec3(77.,150.,29.)/256.);
    if(p.light==0.) c*= (72./255.)/max(l,72./255.);
    else c=1.-(1.-c)*((49./255.)/max(1.-l,49./255.));
    o=vec4(c,raw.a)*col;
}
