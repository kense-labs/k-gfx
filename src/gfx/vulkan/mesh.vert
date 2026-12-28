#version 450
layout(location=0) in vec4 position;
layout(location=1) in vec4 tint;
layout(location=2) in vec2 uv;
layout(location=0) out vec4 color;
layout(location=1) out vec2 coords;
void main() { gl_Position=position; color=tint; coords=uv; }
