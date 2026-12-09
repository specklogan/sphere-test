#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec4 inNormal;  // SNORM: xyz = normal, w * 127 = block texture layer + 1 (0: none)
layout(location = 2) in vec4 inColor;   // rgb = sRGB albedo (textured: tint), a = AO + dry/submerged (packAoAlpha)
layout(location = 3) in uvec2 inUV;     // texture coordinates in blocks
layout(location = 4) in vec4 inSmoothNormal;  // SNORM: xyz = smoothed terrain normal (0: none), w see below
layout(location = 5) in vec4 inFarColor;      // rgb = sRGB albedo far away, a = set flag + block light (packFarAlpha)

layout(push_constant) uniform Push {
    mat4 model;       // camera-relative
    vec4 color;       // rgb = tint, a > 0.5 = emissive
} pc;

layout(location = 0) out vec3 outRelPos;  // camera-relative position
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec4 outColor;
layout(location = 3) out vec2 outUV;
layout(location = 4) flat out int outLayer;  // -1: untextured
layout(location = 5) out vec3 outSmoothNormal;
layout(location = 6) out vec4 outFarColor;  // rgb = linear albedo far away, a = 1 if set
layout(location = 7) flat out int outTorch;  // 1: a torch face (self-lit, uv in texels), 2: lava (self-lit)
layout(location = 8) out float outSky;      // sky light, 0 (none) to 1 (open sky)
layout(location = 9) flat out int outPlant;  // 1: a cut-out plant quad (lit with the planet's up, no shadow)
layout(location = 10) flat out int outCutout;  // 1: alpha-tested, vertex colour tints all (plants and leaves)
layout(location = 11) flat out int outSubmerged;  // 1: the face looks into water
layout(location = 12) out float outBlockLight;    // lava light, 0 (none) to 1
layout(location = 13) flat out uvec4 outCorners;   // unused here (w = 0: no bilinear corner blend)
layout(location = 14) out vec2 outQuadST;

void main() {
    vec4 world = pc.model * vec4(inPosition, 1.0);
    outRelPos = world.xyz;
    // Models use rotation + uniform scale only, so the upper 3x3 is a valid normal matrix.
    outNormal = mat3(pc.model) * inNormal.xyz;
    outSmoothNormal = dot(inSmoothNormal.xyz, inSmoothNormal.xyz) > 0.25 ? mat3(pc.model) * inSmoothNormal.xyz
                                                                          : outNormal;
    // Alpha bytes holding a flag (>= 128) and a value 0..120 offset by 4 or 132 (see packAoAlpha in Mesh.h).
    float aoByte = round(inColor.a * 255.0);
    outSubmerged = aoByte < 128.0 ? 1 : 0;
    outColor = vec4(pow(inColor.rgb, vec3(2.2)), clamp((aoByte - (aoByte < 128.0 ? 4.0 : 132.0)) / 120.0, 0.0, 1.0));
    float farByte = round(inFarColor.a * 255.0);
    outBlockLight = clamp((farByte - (farByte < 128.0 ? 4.0 : 132.0)) / 120.0, 0.0, 1.0);
    // w * 127: -127 marks a torch, -126 lava, -1 - darkness a plant, otherwise the darkness itself: the sky
    // light missing, in eighths of a level of 15 (0 .. 120).
    int flags = int(round(inSmoothNormal.w * 127.0));
    outTorch = flags == -127 ? 1 : flags == -126 ? 2 : 0;
    outPlant = flags < 0 && flags > -126 ? 1 : 0;
    float darkness = outPlant == 1 ? float(-1 - flags) : float(flags);
    outSky = outTorch == 1 ? 1.0 : outTorch == 2 ? 0.0 : clamp(1.0 - darkness / 120.0, 0.0, 1.0);
    outUV = outTorch == 1 ? vec2(inUV) / 16.0 : vec2(inUV);
    // w * 127 = layer + 1, negated for cut-out faces.
    int layerCode = int(round(inNormal.w * 127.0));
    outLayer = abs(layerCode) - 1;
    outCutout = layerCode < 0 || outPlant == 1 ? 1 : 0;
    outFarColor = vec4(pow(inFarColor.rgb, vec3(2.2)), farByte >= 128.0 ? 1.0 : 0.0);
    outCorners = uvec4(0u);
    outQuadST = vec2(0.0);
    gl_Position = frame.viewProj * world;
}
