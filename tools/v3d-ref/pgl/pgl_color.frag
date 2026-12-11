#version 450
// COLOR: flat/gouraud colour, no texture.
layout(location = 1) in vec4 v_col;
layout(location = 0) out vec4 o;
void main() { o = v_col; }
