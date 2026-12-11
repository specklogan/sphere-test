#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"

// Rain streaks, snowflakes and splashes (precip.vert): soft shapes, faded where they meet the scene's depth.
layout(set = 1, binding = 0) uniform sampler2D sceneDepth;

layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;
layout(location = 2) in float inViewZ;
layout(location = 3) in float inKind;
layout(location = 0) out vec4 outColor;  // premultiplied

void main() {
    float shape;
    float sceneZ = viewDepthFromDepth(texelFetch(sceneDepth, ivec2(gl_FragCoord.xy), 0).r);
    float soft;
    if (inKind > 1.5) {
        // A splash: a thin ring spreading over the surface it lies on (so it may sit a little behind it).
        float r = length(inUv);
        shape = smoothstep(0.55, 0.8, r) * (1.0 - smoothstep(0.85, 1.0, r));
        soft = clamp((sceneZ - inViewZ) * 3.0 + 1.0, 0.0, 1.0);
    } else {
        if (inKind > 0.5) {
            shape = 1.0 - smoothstep(0.35, 1.0, length(inUv));  // a soft disc
        } else {
            // Thin across, tapered at both ends.
            shape = (1.0 - smoothstep(0.3, 1.0, abs(inUv.x))) * (1.0 - smoothstep(0.6, 1.0, abs(inUv.y)));
        }
        soft = clamp((sceneZ - inViewZ) * 4.0, 0.0, 1.0);
    }
    float k = shape * soft;
    if (k <= 0.0) discard;
    outColor = inColor * k;
}
