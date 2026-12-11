#version 450
// pgl vertex shader for the textured variants: positions arrive in Vulkan
// clip space (transformed on the CPU), uv and colour are passed through.
layout(location = 0) in vec4 pos;
layout(location = 1) in vec2 uv;
layout(location = 2) in vec4 col;
layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_col;
void main() { gl_Position = pos; v_uv = uv; v_col = col; }
