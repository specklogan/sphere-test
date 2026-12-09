#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"
#include "atmosphere.glsl"
#include "clouds.glsl"

// Rain and snow particles: camera-facing quads, generated from the instance index alone (no vertex buffer).
// Each particle lives in a box of world space that wraps around the camera (an inner, denser box and a wider
// outer one), anchored to the planet's lattice so particles stay put in the world as the camera moves. It falls
// (and drifts with the wind, and snow sways), and the weather where it is decides whether it shows (the
// precipitation rate thins the particles out) and whether it is rain or snow. Particles below a roof or the
// ground (the top-down occlusion map) are dropped.
layout(location = 0) out vec2 outUv;        // -1..1 across the quad
layout(location = 1) out vec4 outColor;     // premultiplied light, alpha
layout(location = 2) out float outViewZ;    // view depth of the particle (soft fade against the scene)
layout(location = 3) out float outSnow;     // 1 = snowflake, 0 = rain streak

const int INNER_COUNT = 6000;               // Renderer::kPrecipInner
const int OUTER_COUNT = 8000;               // Renderer::kPrecipOuter
const vec3 INNER_BOX = vec3(32.0, 32.0, 24.0);
const vec3 OUTER_BOX = vec3(64.0, 64.0, 48.0);
// Speeds chosen so that over the wrapped hour of skyParams.x the movement is a whole number of boxes.
const float RAIN_SPEED = 10.0;   // blocks per second (~10 m/s, about a raindrop's terminal velocity)
const float SNOW_SPEED = 1.2;
const vec2 WIND = vec2(1.6, 0.0);  // drift, lattice blocks per second
const float RAIN_LENGTH = 0.55;
const float RAIN_WIDTH = 0.012;
const float SNOW_SIZE = 0.06;

vec4 hash41(uint n) {
    uvec4 v = uvec4(n) * uvec4(1597334677u, 3812015801u, 2798796415u, 1979697957u);
    v = (v.x ^ v.y ^ v.z ^ v.w) * uvec4(1597334677u, 3812015801u, 2798796415u, 1979697957u);
    return vec4(v >> 8u) / 16777216.0;
}

void hide() {
    gl_Position = vec4(0.0, 0.0, -2.0, 1.0);  // outside the clip volume: nothing is drawn
    outUv = vec2(0.0);
    outColor = vec4(0.0);
    outViewZ = 0.0;
    outSnow = 0.0;
}

void main() {
    int instance = gl_InstanceIndex;
    bool inner = instance < INNER_COUNT;
    int index = inner ? instance : instance - INNER_COUNT;
    float countForRate = float(inner ? INNER_COUNT : OUTER_COUNT);
    vec3 box = inner ? INNER_BOX : OUTER_BOX;
    vec4 h = hash41(uint(instance) * 747796405u + 2891336453u);
    vec4 h2 = hash41(uint(instance) * 277803737u + 1442695041u);

    vec3 up = normalize(frame.cameraPos.xyz);
    // Lattice tangents: waterBasisU/V hold the gradients of lattice u, v; the position step per unit is
    // gradient / |gradient|^2 (the lattice is close to orthonormal here).
    vec3 tu = frame.waterBasisU.xyz / dot(frame.waterBasisU.xyz, frame.waterBasisU.xyz);
    vec3 tv = frame.waterBasisV.xyz / dot(frame.waterBasisV.xyz, frame.waterBasisV.xyz);
    tu -= up * dot(tu, up);
    tv -= up * dot(tv, up);

    // Rain or snow, decided by the weather at the camera's column first (refined below, where it falls).
    float t = frame.skyParams.x;
    vec3 boxPos = h.xyz * box;
    float fallSnow = SNOW_SPEED * (0.85 + 0.3 * h2.x);
    float fallRain = RAIN_SPEED * (0.9 + 0.2 * h2.x);
    vec3 camBox = vec3(frame.precipBox.xy, frame.precipBox.z);

    // Where the particle would be as rain, then as snow; the weather there picks one.
    vec3 dRain = boxPos + vec3(WIND * t, -fallRain * t) - camBox;
    dRain = mod(dRain + box * 0.5, box) - box * 0.5;
    vec3 relRain = tu * dRain.x + tv * dRain.y + up * dRain.z;
    vec4 w = textureLod(weatherCube, frame.cameraPos.xyz + relRain, 0.0);
    bool snow = h2.y < w.a;

    vec3 d = dRain;
    if (snow) {
        float sway = 6.2831853 / 3.0;  // 3 s period (a whole number of them in the wrapped hour)
        vec2 swayOffset = vec2(sin(t * sway + h.w * 6.28), cos(t * sway * 0.5 + h2.z * 6.28)) * 0.35;
        d = boxPos + vec3(WIND * t * 0.5 + swayOffset, -fallSnow * t) - camBox;
        d = mod(d + box * 0.5, box) - box * 0.5;
    }
    vec3 rel = tu * d.x + tv * d.y + up * d.z;

    // Thinned out by the precipitation rate where the particle is (and only the share drawn this frame).
    float rate = textureLod(weatherCube, frame.cameraPos.xyz + rel, 0.0).b;
    if ((float(index) + 0.5) / countForRate >= rate || frame.waterParams.y > 0.5) {
        hide();
        return;
    }
    // The inner box's particles stay out of the outer box's core, so density is about even.
    if (!inner && all(lessThan(abs(d), INNER_BOX * 0.5))) {
        hide();
        return;
    }

    // Under a roof, in a cave, below the ground: the top-down depth says something is above.
    if (frame.precipBox.w > 0.5) {
        vec4 clip = frame.precipVP * vec4(rel, 1.0);
        vec2 uv = clip.xy * 0.5 + 0.5;
        if (all(greaterThan(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
            float occluder = textureLod(precipOcclusion, uv, 0.0).r;
            if (clip.z > occluder + 0.002) {
                hide();
                return;
            }
        }
    }

    // Fade towards the box walls (no popping as particles wrap) and right at the camera.
    vec3 edge = abs(d) / (box * 0.5);
    float fade = 1.0 - smoothstep(0.75, 1.0, max(max(edge.x, edge.y), edge.z));
    float dist = length(rel);
    fade *= smoothstep(0.4, 1.2, dist);

    // Light: the sky's (dimmed under cloud) plus the key light through the clouds.
    float hAlt = max(frame.atmoRadii.z, 0.0);
    float sunMu = dot(up, frame.sunDir.xyz);
    vec3 sky = overcastAmbient(skyIrradiance(hAlt, sunMu) + moonSkyIrradiance(hAlt, dot(up, frame.moonDir.xyz)), w);
    bool moonKey = keyLightIsMoon();
    vec3 L = moonKey ? frame.moonDir.xyz : frame.sunDir.xyz;
    vec3 keyIllum = moonKey ? frame.moonIllum.rgb : frame.sunIllum.rgb;
    vec3 key = keyIllum / PI * sunTransmittance(hAlt, dot(up, L)) * cloudShadow(frame.cameraPos.xyz, L);
    vec3 light = sky + key * 0.5;

    // The quad: snow faces the camera; rain is a thin streak along its fall, turned to face the camera.
    vec3 toCam = -rel / max(dist, 1e-3);
    const vec2 corners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(-1, 1), vec2(-1, 1), vec2(1, -1), vec2(1, 1));
    vec2 corner = corners[gl_VertexIndex];
    vec3 pos;
    float alpha;
    vec3 color;
    // A pixel's size at this distance: thin particles are widened to about a pixel, with their alpha scaled
    // down to match, so they neither vanish nor shimmer.
    float pixel = dist * 2.0 / (abs(frame.proj[1][1]) * frame.viewport.y);
    if (snow) {
        float size = max(SNOW_SIZE * (0.7 + 0.6 * h2.w), pixel * 1.2);
        vec3 right = normalize(cross(up, toCam) + vec3(1e-5));
        vec3 upv = cross(toCam, right);
        pos = rel + (right * corner.x + upv * corner.y) * size;
        alpha = 0.85 * min(1.0, SNOW_SIZE / size * SNOW_SIZE / size * 4.0);
        color = light * 1.6;  // flakes scatter most of the light that reaches them
    } else {
        vec3 fall = normalize(-up * fallRain + (tu * WIND.x + tv * WIND.y));
        vec3 side = cross(fall, toCam);
        float sideLen = length(side);
        side = sideLen > 1e-4 ? side / sideLen : normalize(cross(fall, vec3(0.31, 0.83, 0.47)));
        float width = max(RAIN_WIDTH, pixel * 0.75);
        pos = rel + fall * (corner.y * RAIN_LENGTH * 0.5) + side * (corner.x * width);
        alpha = 0.35 * RAIN_WIDTH / width;
        color = light * 0.75;
    }
    alpha *= fade;

    // Drawn after TAA: without the frame's sub-pixel jitter (TAA shifts ndc by taa.xy).
    vec4 clipPos = frame.viewProj * vec4(pos, 1.0);
    clipPos.xy -= frame.taa.xy * clipPos.w;
    gl_Position = clipPos;
    outUv = corner;
    outColor = vec4(color * alpha, alpha);
    outViewZ = clipPos.w;
    outSnow = snow ? 1.0 : 0.0;
}
