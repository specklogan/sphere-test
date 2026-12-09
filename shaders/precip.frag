#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"

// Rain streaks and snowflakes (precip.vert): soft shapes, faded where they meet the scene's depth.
layout(set = 1, binding = 0) uniform sampler2D sceneDepth;

layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;
layout(location = 2) in float inViewZ;
layout(location = 3) in float inSnow;
layout(location = 0) out vec4 outColor;  // premultiplied

void main() {
    float shape;
    if (inSnow > 0.5) {
        shape = 1.0 - smoothstep(0.35, 1.0, length(inUv));  // a soft disc
    } else {
        // Thin across, tapered at both ends.
        shape = (1.0 - smoothstep(0.3, 1.0, abs(inUv.x))) * (1.0 - smoothstep(0.6, 1.0, abs(inUv.y)));
    }
    float sceneZ = viewDepthFromDepth(texelFetch(sceneDepth, ivec2(gl_FragCoord.xy), 0).r);
    float soft = clamp((sceneZ - inViewZ) * 4.0, 0.0, 1.0);
    float k = shape * soft;
    if (k <= 0.0) discard;
    outColor = inColor * k;
}
