#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"

// One triangle covering the screen. outRay is the camera-relative view ray, scaled so that its view-space
// depth is 1: multiplying it by the linear depth gives the camera-relative position of the scene point.
layout(location = 0) out vec3 outRay;

void main() {
    vec2 ndc = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2) * 2.0 - 1.0;
    vec3 viewRay = vec3(ndc.x / frame.proj[0][0], ndc.y / frame.proj[1][1], -1.0);
    outRay = inverse(mat3(frame.view)) * viewRay;  // view may carry the undistort stretch
    gl_Position = vec4(ndc, 0.0, 1.0);
}
