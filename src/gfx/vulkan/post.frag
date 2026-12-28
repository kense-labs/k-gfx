#version 450
layout(location=0) in vec2 coords;
layout(location=0) out vec4 pixel;
layout(binding=0) uniform sampler2D scene;
layout(binding=2,std430) readonly buffer Materials { vec4 values[]; };
void main() {
    vec4 c=texture(scene,coords);
    pixel=vec4(c.rgb*(exp2(values[1].x)+values[1].y),c.a);
}
