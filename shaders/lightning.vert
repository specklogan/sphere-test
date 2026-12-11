#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"

// Lightning bolts (src/Lightning.h): one camera-facing quad per bolt segment (frame.bolts), no vertex buffer.
// Drawn after TAA and added to the image; bloom makes the glow.
layout(location = 0) out vec2 outUv;      // x: -1..1 across the segment
layout(location = 1) out vec3 outColor;   // light added at the core
layout(location = 2) out float outViewZ;
layout(location = 3) out float outDist;

const float BOLT_RADIANCE = 40.0;

void main() {
    const vec2 corners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(-1, 1), vec2(-1, 1), vec2(1, -1), vec2(1, 1));
    vec2 corner = corners[gl_VertexIndex];
    vec4 a = frame.bolts[2 * gl_InstanceIndex];
    vec4 b = frame.bolts[2 * gl_InstanceIndex + 1];
    vec3 along = b.xyz - a.xyz;
    float len = max(length(along), 1e-3);
    along /= len;
    vec3 mid = (a.xyz + b.xyz) * 0.5;
    float dist = max(length(mid), 1e-3);
    vec3 toCam = -mid / dist;
    vec3 side = cross(along, toCam);
    float sideLen = length(side);
    side = sideLen > 1e-4 ? side / sideLen : normalize(cross(along, vec3(0.31, 0.83, 0.47)));
    // At least a couple of pixels wide, however far: thinner than that, the light is spread over the pixels.
    float pixel = dist * 2.0 / (abs(frame.proj[1][1]) * frame.viewport.y);
    float width = max(a.w, pixel * 1.2);
    float energy = max(a.w / width, 0.2);
    vec3 end = corner.y < 0.0 ? a.xyz - along * width : b.xyz + along * width;  // overlap at the joints
    vec3 pos = end + side * corner.x * width * 3.0;
    vec4 clipPos = frame.viewProj * vec4(pos, 1.0);
    clipPos.xy -= frame.taa.xy * clipPos.w;  // drawn after TAA: no jitter
    gl_Position = clipPos;
    outUv = vec2(corner.x * 3.0, corner.y);
    // Faded by the air over long distances (a stand-in for the aerial perspective).
    outColor = LIGHTNING_COLOR * b.w * BOLT_RADIANCE * energy * exp(-dist / 30000.0);
    outViewZ = clipPos.w;
    outDist = length(pos);
}
