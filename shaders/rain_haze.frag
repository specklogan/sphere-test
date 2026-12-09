#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"
#include "atmosphere.glsl"

// Haze in falling rain and snow: the near-field counterpart of the rain curtains in clouds.comp (which start at
// 250 blocks). Exponential fog by distance, in the grey of the overcast sky's light; thicker and whiter in snow.
layout(set = 1, binding = 0) uniform sampler2D sceneDepth;

layout(location = 0) in vec3 inRay;
layout(location = 0) out vec4 outColor;  // premultiplied

const float HAZE_RAIN = 0.0035;  // per block at precipitation rate 1 (a heavy shower closes in to ~300 blocks)
const float HAZE_SNOW = 0.008;   // snow hides the distance far more
const float HAZE_RANGE = 250.0;  // beyond, the curtains take over

void main() {
    float rate = frame.weatherLocal.y;
    float snow = frame.weatherLocal.z;
    float d = texelFetch(sceneDepth, ivec2(gl_FragCoord.xy), 0).r;
    float dist = min(viewDepthFromDepth(d) * length(inRay), HAZE_RANGE);
    float density = rate * mix(HAZE_RAIN, HAZE_SNOW, snow);
    float haze = 1.0 - exp(-dist * density);

    vec3 up = normalize(frame.cameraPos.xyz);
    float hAlt = max(frame.atmoRadii.z, 0.0);
    vec4 w = vec4(frame.weatherLocal.x, frame.weatherLocal.w, rate, snow);
    vec3 sky = overcastAmbient(skyIrradiance(hAlt, dot(up, frame.sunDir.xyz)) +
                               moonSkyIrradiance(hAlt, dot(up, frame.moonDir.xyz)), w);
    vec3 color = sky * mix(0.7, 1.4, snow);
    outColor = vec4(color * haze, haze);
}
