#version 450
layout(location=0) in vec4 color;
layout(location=1) in vec2 coords;
layout(location=0) out vec4 pixel;
layout(binding=0) uniform sampler2DArray albedo;
layout(binding=1) uniform sampler2DArray linear_maps;
layout(binding=2,std430) readonly buffer Materials { vec4 values[]; };
layout(push_constant) uniform Draw { uint slot; };
void main() {
    uint i=slot*4;
    vec4 layers=values[i+2];
    float e=values[i+3].x;
    vec4 base=texture(albedo,vec3(coords,floor(values[i+1].z)));
    float n=layers.x<0 ? .5 : texture(linear_maps,vec3(coords,layers.x)).b;
    float r=layers.y<0 ? .5 : texture(linear_maps,vec3(coords,layers.y)).g;
    float m=layers.z<0 ? 0 : texture(linear_maps,vec3(coords,layers.z)).b;
    float ao=layers.w<0 ? 1 : texture(linear_maps,vec3(coords,layers.w)).r;
    vec3 emission=e<0 ? vec3(0) : texture(albedo,vec3(coords,e)).rgb;
    float f=mix(.65,1.,ao)*mix(1.,.8,r)*mix(1.,1.05,m)*clamp(n,.5,1.);
    pixel=vec4(base.rgb*color.rgb*f+emission,base.a*color.a)*values[i];
}
