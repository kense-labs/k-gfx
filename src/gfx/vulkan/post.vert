#version 450
layout(location=0) out vec2 coords;
void main() {
    coords=vec2((gl_VertexIndex<<1)&2,gl_VertexIndex&2);
    gl_Position=vec4(coords*2.-1.,0.,1.);
    coords.y=1.-coords.y;
}
