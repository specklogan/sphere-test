#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec4 inNormal;  // SNORM, xyz used
layout(location = 2) in vec4 inColor;   // r = water depth below this corner, in quarter blocks; g = 1: cave water
layout(location = 4) in vec4 inSmoothNormal;  // w * 127 = darkness (sky light missing, eighths of a level)
layout(location = 5) in vec4 inFarColor;      // a = block light (packFarAlpha)

layout(push_constant) uniform Push {
    mat4 model;  // camera-relative
    vec4 color;
} pc;

layout(location = 0) out vec3 outRelPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out float outDepth;    // blocks of water below the rest surface
layout(location = 3) out float outSurface;  // 1 on the sea surface, 0 on walls below it (and in caves)
layout(location = 4) out float outSky;      // sky light, 0 (none) to 1 (open sky)
layout(location = 5) out float outBlockLight;

// Geometry only moves near the camera; further out the waves live in the fragment shader's normals.
const float GEOMETRY_FADE_START = 140.0;
const float GEOMETRY_FADE_END = 240.0;

void main() {
    vec3 rel = (pc.model * vec4(inPosition, 1.0)).xyz;
    vec3 up = normalize(rel + frame.cameraPos.xyz);
    float dist = length(rel);

    // Only the sea surface moves: vertices of hole walls below it, and other water surfaces, stay put.
    float radius = length(rel + frame.cameraPos.xyz);
    float surface = 1.0 - smoothstep(0.05, 0.5, abs(radius - frame.waterExtra.x));
    if (inColor.g > 0.5) surface = 0.0;  // water inside the ground: still

    // Waves die down in the shallows so they never rise over the beach: the depth is 0 along the shoreline
    // (matches water::shallowFade).
    float depth = inColor.r * 255.0 / 4.0;
    float shallow = smoothstep(0.25, 3.0, depth);
    float geometry = surface * shallow * (1.0 - smoothstep(GEOMETRY_FADE_START, GEOMETRY_FADE_END, dist));
    if (geometry > 0.0) {
        // The LOD picks cells about dist / 64 wide at this distance, and a wave needs at least 4 cells:
        // dist / 16 is resolvable at every level. It depends on position only, so nodes of different levels
        // displace their shared edges identically and no cracks open between them.
        WaveSample w = sampleWaves(rel, up, max(4.0, dist / 16.0));
        rel += (up * w.height + w.shift) * geometry;
    }

    outRelPos = rel;
    outNormal = mat3(pc.model) * inNormal.xyz;
    outDepth = depth;
    outSurface = surface;
    outSky = clamp(1.0 - round(inSmoothNormal.w * 127.0) / 120.0, 0.0, 1.0);
    float farByte = round(inFarColor.a * 255.0);
    outBlockLight = clamp((farByte - (farByte < 128.0 ? 4.0 : 132.0)) / 120.0, 0.0, 1.0);
    gl_Position = frame.viewProj * vec4(rel, 1.0);
}
