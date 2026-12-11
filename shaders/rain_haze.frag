#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"
#include "atmosphere.glsl"

// Weather haze over the finished scene: the near-field counterpart of the rain curtains in clouds.comp (which
// start at 250 blocks), the whiteout of a blizzard, and ground fog.
//  - Rain and snow: exponential fog by distance in the grey of the overcast sky's light; thicker and whiter in
//    snow, closing in to a few dozen blocks in a blizzard.
//  - Fog: an exponential height fog (densest at weatherExtra.y, thinning upwards over FOG_HEIGHT), integrated
//    analytically along the view ray, lit by the sky and glowing towards the sun. From above it is a layer
//    filling the valleys.
layout(set = 1, binding = 0) uniform sampler2D sceneDepth;

layout(location = 0) in vec3 inRay;
layout(location = 0) out vec4 outColor;  // premultiplied

const float HAZE_RAIN = 0.0035;  // per block at precipitation rate 1 (a heavy shower closes in to ~300 blocks)
const float HAZE_SNOW = 0.008;   // snow hides the distance far more
const float HAZE_RANGE = 250.0;  // beyond, the curtains take over
const float BLIZZARD_RANGE = 2500.0;
const float FOG_DENSITY = 0.045;  // per block at the base of thick fog (visibility ~65 blocks)
const float FOG_HEIGHT = 45.0;    // blocks over which fog thins by e
const float FOG_RANGE = 6000.0;

void main() {
    float rate = frame.weatherLocal.y;
    float snow = frame.weatherLocal.z;
    float blizzard = frame.weatherExtra.x;
    float fog = frame.weatherLocal2.x;
    float rayLen = length(inRay);
    vec3 dir = inRay / rayLen;
    float d = texelFetch(sceneDepth, ivec2(gl_FragCoord.xy), 0).r;
    float viewDist = viewDepthFromDepth(d) * rayLen;

    // Falling rain and snow.
    float precipDist = min(viewDist, mix(HAZE_RANGE, BLIZZARD_RANGE, blizzard));
    float precipOD = precipDist * rate * mix(HAZE_RAIN, HAZE_SNOW, snow) * (1.0 + 5.0 * blizzard);

    // Height fog: integral of FOG_DENSITY * fog * exp(-(h - base) / FOG_HEIGHT) along the ray (flat-ground
    // approximation: fine over the few km it covers).
    vec3 up = normalize(frame.cameraPos.xyz);
    float hAlt = frame.atmoRadii.z;
    float fogOD = 0.0;
    if (fog > 0.003) {
        float dist = min(viewDist, FOG_RANGE);
        float above = clamp((hAlt - frame.weatherExtra.y) / FOG_HEIGHT, -0.5, 40.0);
        float k = clamp(dot(dir, up) * dist / FOG_HEIGHT, -2.0, 60.0);
        float shape = abs(k) > 1e-3 ? (1.0 - exp(-k)) / k : 1.0 - 0.5 * k;
        fogOD = FOG_DENSITY * fog * exp(-above) * dist * shape;
    }
    float od = precipOD + fogOD;
    if (od < 1e-4) discard;

    float hSky = max(hAlt, 0.0);
    vec4 w = vec4(frame.weatherLocal.x, frame.weatherLocal.w, rate, snow);
    vec3 sky = overcastAmbient(skyIrradiance(hSky, dot(up, frame.sunDir.xyz)) +
                               moonSkyIrradiance(hSky, dot(up, frame.moonDir.xyz)), w) + frame.lightningAmbient.rgb;
    vec3 precipColor = sky * mix(0.7, 1.4, snow) * (1.0 + 0.5 * blizzard);
    // Fog droplets scatter forwards: a glow towards the sun (or moon), less under cloud.
    bool moonKey = keyLightIsMoon();
    vec3 L = moonKey ? frame.moonDir.xyz : frame.sunDir.xyz;
    vec3 keyIllum = moonKey ? frame.moonIllum.rgb : frame.sunIllum.rgb;
    vec3 key = keyIllum * sunTransmittance(hSky, dot(up, L)) * (1.0 - 0.85 * frame.weatherLocal2.z);
    vec3 fogColor = sky * 0.95 + key * (hgPhase(0.6, dot(dir, L)) * 0.9 + 0.04);

    float haze = 1.0 - exp(-od);
    vec3 color = (precipColor * precipOD + fogColor * fogOD) / od;
    outColor = vec4(color * haze, haze);
}
