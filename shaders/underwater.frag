#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"
#include "atmosphere.glsl"
#include "clouds.glsl"
#include "underwater.glsl"

layout(set = 1, binding = 0) uniform sampler2D sceneDepth;

layout(location = 0) in vec3 inRay;
layout(location = 0) out vec4 outColor;  // premultiplied: fog over the scene plus in-scattered shafts

// The half-res shafts (underwater_shafts.comp), upsampled: bilinear weights times depth similarity, so shafts
// stop at silhouettes (as cloud_composite.frag does for the clouds).
vec3 upsampleShafts(ivec2 full, float z) {
    ivec2 halfSize = textureSize(shaftsTex, 0);
    vec2 halfPos = (vec2(full) + 0.5) * 0.5 - 0.5;
    ivec2 base = ivec2(floor(halfPos));
    vec2 f = halfPos - vec2(base);
    vec3 sum = vec3(0.0);
    float weightSum = 0.0;
    vec3 nearest = vec3(0.0);
    float nearestDiff = 1e30;
    float zc = min(z, 60000.0);
    for (int k = 0; k < 4; ++k) {
        ivec2 o = ivec2(k & 1, k >> 1);
        vec4 c = texelFetch(shaftsTex, clamp(base + o, ivec2(0), halfSize - 1), 0);
        float diff = abs(c.a - zc) / max(zc, 1.0);
        float bilinear = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y);
        float w = bilinear / (1e-3 + diff);
        sum += c.rgb * w;
        weightSum += w;
        if (diff < nearestDiff) { nearestDiff = diff; nearest = c.rgb; }
    }
    return nearestDiff > 0.1 ? nearest : sum / max(weightSum, 1e-6);
}

void main() {
    // Reversed-Z with an infinite far plane: depth = near / viewDistance; 0 is the sky.
    float d = texelFetch(sceneDepth, ivec2(gl_FragCoord.xy), 0).r;
    float near = frame.proj[3][2];
    float viewZ = d > 0.0 ? near / d : 1e6;
    float rayScale = length(inRay);
    vec3 dir = inRay / rayScale;
    float dist = viewZ * rayScale;

    UnderwaterLight u = underwaterLight();
    // Fog colour: the water's own glow, darker with depth and when looking down. In a cave pool there is no
    // daylight to glow with: a faint glow in display units (as CAVE_AMBIENT in mesh.frag).
    vec3 light = (vec3(frame.sunColor.a) * 1.5 + u.sun * 0.9) * u.open + vec3(0.6 * daylight() / frame.misc.x) * (1.0 - u.open);
    vec3 fogColor = mix(WATER_DEEP, WATER_SHALLOW * 0.7, (0.5 + 0.5 * dot(dir, u.up)) * u.lightLeft) * light *
                    mix(0.04, 1.0, u.lightLeft);
    float fog = 1.0 - exp(-dist * u.fogDensity);

    vec3 shafts = shaftsVisible(u) ? upsampleShafts(ivec2(gl_FragCoord.xy), viewZ) : vec3(0.0);
    outColor = vec4(fogColor * fog + shafts, fog);
}
