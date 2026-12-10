#version 450
// Ambient occlusion, step 2 (runtime/vk_gtao.c): one triangle over the picture.
void main() {
    vec2 q = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(q * 2.0 - 1.0, 0.0, 1.0);
}
