#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"

// Upsamples the half-res clouds over the scene: bilinear weights times depth similarity, so clouds stop at
// silhouettes. Output is premultiplied light + transmittance; blending computes scene * a + rgb.
layout(set = 1, binding = 0) uniform sampler2D sceneDepth;
layout(location = 0) out vec4 outColor;

void main() {
    ivec2 full = ivec2(gl_FragCoord.xy);
    // Most of the screen has no cloud in front of it (all the ground short of the curtains): one bilinear tap
    // decides. Full-res pixels sit at quarter offsets of the half-res grid, so all four texels weigh in.
    if (textureLod(cloudColorTex, gl_FragCoord.xy * frame.viewport.zw, 0.0).a > 0.999) discard;
    float z = viewDepthFromDepth(texelFetch(sceneDepth, full, 0).r);
    ivec2 halfSize = textureSize(cloudColorTex, 0);
    vec2 halfPos = (vec2(full) + 0.5) * 0.5 - 0.5;
    ivec2 base = ivec2(floor(halfPos));
    vec2 f = halfPos - vec2(base);

    vec4 sum = vec4(0.0);
    float weightSum = 0.0;
    vec4 nearest = vec4(0.0, 0.0, 0.0, 1.0);
    float nearestDiff = 1e30;
    for (int k = 0; k < 4; ++k) {
        ivec2 o = ivec2(k & 1, k >> 1);
        ivec2 p = clamp(base + o, ivec2(0), halfSize - 1);
        vec4 c = texelFetch(cloudColorTex, p, 0);
        float zi = texelFetch(cloudDepthTex, p, 0).y;  // the scene view depth (x is the cloud distance)
        float diff = abs(zi - z) / max(z, 1.0);
        float bilinear = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y);
        float w = bilinear / (1e-3 + diff);
        sum += c * w;
        weightSum += w;
        if (diff < nearestDiff) { nearestDiff = diff; nearest = c; }
    }
    vec4 c = nearestDiff > 0.1 ? nearest : sum / max(weightSum, 1e-6);
    if (c.a > 0.999) discard;
    outColor = c;
}
