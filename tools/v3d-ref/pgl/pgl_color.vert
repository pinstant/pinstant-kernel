#version 450
// pgl vertex shader for the untextured variant (uv attribute unused).
layout(location = 0) in vec4 pos;
layout(location = 2) in vec4 col;
layout(location = 1) out vec4 v_col;
void main() { gl_Position = pos; v_col = col; }
