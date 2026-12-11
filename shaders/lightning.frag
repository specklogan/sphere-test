#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"

// A lightning bolt segment (lightning.vert): a hot core with a little glow, hidden behind the scene and dimmed
// behind cloud that lies in front of it.
layout(set = 1, binding = 0) uniform sampler2D sceneDepth;

layout(location = 0) in vec2 inUv;
layout(location = 1) in vec3 inColor;
layout(location = 2) in float inViewZ;
layout(location = 3) in float inDist;
layout(location = 0) out vec4 outColor;  // premultiplied, alpha 0: added

void main() {
    float sceneZ = viewDepthFromDepth(texelFetch(sceneDepth, ivec2(gl_FragCoord.xy), 0).r);
    if (sceneZ < inViewZ - 0.5) discard;
    float x = abs(inUv.x);
    float k = exp(-x * x * 6.0) + 0.12 * exp(-x * 1.5);
    vec2 uv = gl_FragCoord.xy * frame.viewport.zw;
    float cloudDist = textureLod(cloudDepthTex, uv, 0.0).x;
    if (cloudDist < inDist) k *= textureLod(cloudColorTex, uv, 0.0).a;
    outColor = vec4(inColor * k, 0.0);
}
