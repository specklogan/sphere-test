#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"

// HUD quads in framebuffer pixels (UiVertex in src/Hud.h).
layout(location = 0) in vec2 inPos;
layout(location = 1) in vec2 inUV;
layout(location = 2) in vec4 inColor;  // sRGB colour, alpha
layout(location = 3) in vec4 inTint;   // sRGB tint for tint-masked texels
layout(location = 4) in int inLayer;   // block texture layer, -1: flat colour

layout(location = 0) out vec2 outUV;
layout(location = 1) out vec4 outColor;  // linear
layout(location = 2) out vec3 outTint;   // linear
layout(location = 3) flat out int outLayer;

void main() {
    outUV = inUV;
    outColor = vec4(pow(inColor.rgb, vec3(2.2)), inColor.a);
    outTint = pow(inTint.rgb, vec3(2.2));
    outLayer = inLayer;
    gl_Position = vec4(inPos * frame.viewport.zw * 2.0 - 1.0, 0.0, 1.0);
}
