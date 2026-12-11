#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"

// Sea spray (spray.vert): soft, lumpy puffs and wind streaks, faded where they meet the scene's depth.
layout(set = 1, binding = 0) uniform sampler2D sceneDepth;

layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;
layout(location = 2) in float inViewZ;
layout(location = 3) in float inKind;
layout(location = 0) out vec4 outColor;  // premultiplied

void main() {
    float sceneZ = viewDepthFromDepth(texelFetch(sceneDepth, ivec2(gl_FragCoord.xy), 0).r);
    float shape;
    if (inKind > 0.5) {
        // A streak: thin across, long tapered ends.
        shape = (1.0 - smoothstep(0.2, 1.0, abs(inUv.x))) * (1.0 - smoothstep(0.3, 1.0, abs(inUv.y)));
    } else {
        // A puff of droplets: a soft disc, broken up into clumps.
        float r = length(inUv);
        vec2 q = inUv * 3.0 + inColor.a * 17.0;
        float lumps = 0.6 + 0.4 * sin(q.x * 2.1 + sin(q.y * 1.7)) * sin(q.y * 2.3 + sin(q.x * 1.3));
        shape = (1.0 - smoothstep(0.2, 1.0, r)) * lumps;
    }
    float soft = clamp((sceneZ - inViewZ) * 1.5, 0.0, 1.0);
    float k = shape * soft;
    if (k <= 0.0) discard;
    // Droplets scatter far more light than they block: little coverage, so spray never darkens what is behind it.
    outColor = vec4(inColor.rgb * k, inColor.a * k * 0.3);
}
