#version 450
// Ambient occlusion, step 2 (runtime/vk_gtao.c, DKB_AO), from Super Odyssey PC Recomp's apply_fs (see gtao.comp for
// the source and licence): a depth-aware average of step 1 around the pixel (High: 5x5, Medium: 3x3 of the half-size
// image), faded out with distance, multiplied into the picture by the blend (dst x src). a: strength, fade start, fade
// end, debug (the occlusion alone); b: p10, p11 of the projection, step 1's step.
layout(binding = 0) uniform sampler2D aoTex;
layout(binding = 1) uniform sampler2D depthTex;
layout(push_constant) uniform P { vec4 a; vec4 b; } pc;
layout(location = 0) out vec4 o;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy), s = textureSize(aoTex, 0) - 1;
    float d = texelFetch(depthTex, p, 0).r;
    if (d >= 0.999999) { o = vec4(1); return; }
    float z = abs(pc.b.y / ((d * 2.0 - 1.0) + pc.b.x));
    int st = int(pc.b.z), r = st > 1 ? 1 : 2;
    ivec2 c = p / st;
    float sum = 0.0, wsum = 0.0;
    for (int y = -r; y <= r; y++)
        for (int x = -r; x <= r; x++) {
            vec2 t = texelFetch(aoTex, clamp(c + ivec2(x, y), ivec2(0), s), 0).rg;
            float w = t.g > 0.0 ? max(0.0, 1.0 - abs(t.g - z) / (z * 0.04 + 1.0)) : 0.0;
            sum += t.r * w;
            wsum += w;
        }
    if (wsum <= 0.0) { o = vec4(1); return; }
    float fade = 1.0 - smoothstep(pc.a.y, pc.a.z, z);
    float k = mix(1.0, sum / wsum, clamp(pc.a.x * fade, 0.0, 1.0));
    o = vec4(k, k, k, 1);
}
