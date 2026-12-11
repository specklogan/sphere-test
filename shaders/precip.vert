#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"
#include "atmosphere.glsl"
#include "clouds.glsl"

// Rain and snow particles: camera-facing quads, generated from the instance index alone (no vertex buffer).
// Each particle lives in a box of world space that wraps around the camera (an inner, denser box and a wider
// outer one), anchored to the planet's lattice so particles stay put in the world as the camera moves. It falls
// and drifts with the wind (precipWind: the CPU integrates the wind, so a change of wind never makes particles
// jump), and snow sways. The weather where it is decides whether it shows: only under a precipitating cloud
// cell, only below that cloud's base, thinned out by the precipitation rate; and whether it is rain or snow.
// Particles below a roof or the ground (the top-down occlusion map) are dropped.
//
// After the particles come the splashes: short-lived rings on whatever the rain lands on (the occlusion map's
// depth gives the height of the top surface).
layout(location = 0) out vec2 outUv;        // -1..1 across the quad
layout(location = 1) out vec4 outColor;     // premultiplied light, alpha
layout(location = 2) out float outViewZ;    // view depth of the particle (soft fade against the scene)
layout(location = 3) out float outKind;     // 0 = rain streak, 1 = snowflake, 2 = splash ring

const int INNER_COUNT = 10000;              // Renderer::kPrecipInner
const int OUTER_COUNT = 14000;              // Renderer::kPrecipOuter
const int SPLASH_COUNT = 2000;              // Renderer::kPrecipSplashes
const vec3 INNER_BOX = vec3(32.0, 32.0, 24.0);
const vec3 OUTER_BOX = vec3(64.0, 64.0, 48.0);
// Speeds chosen so that over the wrapped hour of skyParams.x the movement is a whole number of boxes.
const float RAIN_SPEED = 10.0;   // blocks per second (~10 m/s, about a raindrop's terminal velocity)
const float SNOW_SPEED = 1.2;
const float RAIN_WIDTH = 0.012;
const float SNOW_SIZE = 0.06;
const float SPLASH_RANGE = 22.0;  // blocks around the camera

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
    outKind = 0.0;
}

// Light on a particle: the sky's (dimmed under cloud) plus the key light through the clouds, plus lightning.
vec3 particleLight(vec3 up, vec4 w) {
    float hAlt = max(frame.atmoRadii.z, 0.0);
    float sunMu = dot(up, frame.sunDir.xyz);
    vec3 sky = overcastAmbient(skyIrradiance(hAlt, sunMu) + moonSkyIrradiance(hAlt, dot(up, frame.moonDir.xyz)), w);
    bool moonKey = keyLightIsMoon();
    vec3 L = moonKey ? frame.moonDir.xyz : frame.sunDir.xyz;
    vec3 keyIllum = moonKey ? frame.moonIllum.rgb : frame.sunIllum.rgb;
    vec3 key = keyIllum / PI * sunTransmittance(hAlt, dot(up, L)) * cloudShadow(frame.cameraPos.xyz, L);
    return sky + key * 0.5 + frame.lightningAmbient.rgb;
}

void emit(vec3 pos, vec2 corner, vec3 color, float alpha, float kind) {
    // Drawn after TAA: without the frame's sub-pixel jitter (TAA shifts ndc by taa.xy).
    vec4 clipPos = frame.viewProj * vec4(pos, 1.0);
    clipPos.xy -= frame.taa.xy * clipPos.w;
    gl_Position = clipPos;
    outUv = corner;
    outColor = vec4(color * alpha, alpha);
    outViewZ = clipPos.w;
    outKind = kind;
}

void main() {
    int instance = gl_InstanceIndex;
    if (frame.waterParams.y > 0.5) {
        hide();
        return;
    }
    const vec2 corners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(-1, 1), vec2(-1, 1), vec2(1, -1), vec2(1, 1));
    vec2 corner = corners[gl_VertexIndex];

    vec3 up = normalize(frame.cameraPos.xyz);
    // Lattice tangents: waterBasisU/V hold the gradients of lattice u, v; the position step per unit is
    // gradient / |gradient|^2 (the lattice is close to orthonormal here).
    vec3 tu = frame.waterBasisU.xyz / dot(frame.waterBasisU.xyz, frame.waterBasisU.xyz);
    vec3 tv = frame.waterBasisV.xyz / dot(frame.waterBasisV.xyz, frame.waterBasisV.xyz);
    tu -= up * dot(tu, up);
    tv -= up * dot(tv, up);
    vec3 windWorld = tu * frame.precipWind.z + tv * frame.precipWind.w;
    float t = frame.skyParams.x;
    float drawnRate = frame.precipParams.z;

    // --- Splashes --------------------------------------------------------------------------------------------
    if (instance >= INNER_COUNT + OUTER_COUNT) {
        int si = instance - INNER_COUNT - OUTER_COUNT;
        if (frame.precipBox.w < 0.5 || (float(si) + 0.5) / float(SPLASH_COUNT) >= drawnRate) {
            hide();
            return;
        }
        // Each slot splashes once per cycle, somewhere new each time.
        vec4 h = hash41(uint(si) * 2246822519u + 3266489917u);
        float period = 0.35 + 0.25 * h.x;
        float cyc = t / period + h.y;
        float age = fract(cyc);
        vec4 hk = hash41(uint(si) * 668265263u + uint(floor(cyc)) * 374761393u);
        vec2 xy = (hk.xy - 0.5) * 2.0 * SPLASH_RANGE;
        vec3 rel = tu * xy.x + tv * xy.y;
        // The top surface below: the occlusion map's depth is linear along up (orthographic).
        vec4 c0 = frame.precipVP * vec4(rel, 1.0);
        vec4 c1 = frame.precipVP * vec4(rel + up, 1.0);
        vec2 uv = c0.xy * 0.5 + 0.5;
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {
            hide();
            return;
        }
        float occluder = textureLod(precipOcclusion, uv, 0.0).r;
        if (occluder >= 0.9999) {  // nothing there (the map's far plane)
            hide();
            return;
        }
        float z = (occluder - c0.z) / (c1.z - c0.z);
        rel += up * (z + 0.04);
        vec4 w = textureLod(weatherCube, frame.cameraPos.xyz + rel, 0.0);
        if (w.a > 0.5 || hk.z >= w.b * precipColumn(frame.cameraPos.xyz + rel, w) * 1.4) {
            hide();
            return;
        }
        float dist = length(rel);
        float size = mix(0.04, 0.16, sqrt(age)) * (0.8 + 0.4 * hk.w);
        vec3 pos = rel + (tu * corner.x + tv * corner.y) * size / length(tu);
        float alpha = 0.3 * (1.0 - age) * (1.0 - age) * (1.0 - smoothstep(SPLASH_RANGE * 0.6, SPLASH_RANGE, dist));
        emit(pos, corner, particleLight(up, w) * 0.9, alpha, 2.0);
        return;
    }

    // --- Falling rain and snow ----------------------------------------------------------------------------------
    bool inner = instance < INNER_COUNT;
    int index = inner ? instance : instance - INNER_COUNT;
    float countForRate = float(inner ? INNER_COUNT : OUTER_COUNT);
    vec3 box = inner ? INNER_BOX : OUTER_BOX;
    vec4 h = hash41(uint(instance) * 747796405u + 2891336453u);
    vec4 h2 = hash41(uint(instance) * 277803737u + 1442695041u);

    vec3 boxPos = h.xyz * box;
    float fallSnow = SNOW_SPEED * (0.85 + 0.3 * h2.x);
    float fallRain = RAIN_SPEED * (0.9 + 0.2 * h2.x);
    vec3 camBox = vec3(frame.precipBox.xy, frame.precipBox.z);
    vec2 drift = frame.precipWind.xy;

    // Where the particle would be as rain; the weather there picks rain or snow.
    vec3 dRain = boxPos + vec3(drift, -fallRain * t) - camBox;
    dRain = mod(dRain + box * 0.5, box) - box * 0.5;
    vec3 relRain = tu * dRain.x + tv * dRain.y + up * dRain.z;
    vec4 w = textureLod(weatherCube, frame.cameraPos.xyz + relRain, 0.0);
    bool snow = h2.y < w.a;

    vec3 d = dRain;
    if (snow) {
        float sway = 6.2831853 / 3.0;  // 3 s period (a whole number of them in the wrapped hour)
        vec2 swayOffset = vec2(sin(t * sway + h.w * 6.28), cos(t * sway * 0.5 + h2.z * 6.28)) * 0.35;
        d = boxPos + vec3(drift + swayOffset, -fallSnow * t) - camBox;
        d = mod(d + box * 0.5, box) - box * 0.5;
    }
    vec3 rel = tu * d.x + tv * d.y + up * d.z;
    vec3 p = frame.cameraPos.xyz + rel;

    // Only below a precipitating cloud cell, thinned out by the rate where the particle is.
    if (snow) w = textureLod(weatherCube, p, 0.0);
    float rate = w.b * precipColumn(p, w);
    if ((float(index) + 0.5) / countForRate >= rate) {
        hide();
        return;
    }
    // Nothing falls above the cloud it comes from (flying up through the rain, or above the clouds).
    float altitude = frame.atmoRadii.z + dot(rel, up);
    float base = rainCloudBase(w);
    if (altitude > base) {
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

    // Fade towards the box walls (no popping as particles wrap), right at the camera and at the cloud base.
    vec3 edge = abs(d) / (box * 0.5);
    float fade = 1.0 - smoothstep(0.75, 1.0, max(max(edge.x, edge.y), edge.z));
    float dist = length(rel);
    fade *= smoothstep(0.4, 1.2, dist);
    fade *= 1.0 - smoothstep(base - 40.0, base, altitude);

    vec3 light = particleLight(up, w);
    vec3 toCam = -rel / max(dist, 1e-3);
    // A pixel's size at this distance: thin particles are widened to about a pixel, with their alpha scaled
    // down to match, so they neither vanish nor shimmer.
    float pixel = dist * 2.0 / (abs(frame.proj[1][1]) * frame.viewport.y);
    vec3 pos;
    float alpha;
    vec3 color;
    if (snow) {
        float size = max(SNOW_SIZE * (0.7 + 0.6 * h2.w), pixel * 1.2);
        // In a blizzard the flakes race sideways: drawn smeared along their motion.
        vec3 motion = windWorld - up * fallSnow;
        float speed = length(motion);
        float smear = clamp(speed * 0.012, 0.0, 0.25) * frame.weatherExtra.x;
        vec3 along = smear > 0.001 ? motion / speed : up;
        vec3 side = cross(along, toCam);
        float sideLen = length(side);
        side = sideLen > 1e-4 ? side / sideLen : normalize(cross(up, toCam) + vec3(1e-5));
        vec3 across = smear > 0.001 ? side : normalize(cross(up, toCam) + vec3(1e-5));
        vec3 upv = smear > 0.001 ? along : cross(toCam, across);
        pos = rel + across * corner.x * size + upv * corner.y * (size + smear);
        alpha = 0.85 * min(1.0, SNOW_SIZE / size * SNOW_SIZE / size * 4.0) * size / (size + smear);
        color = light * 1.6;  // flakes scatter most of the light that reaches them
    } else {
        // Heavier rain: longer, denser streaks. Wind slants them.
        float heavy = smoothstep(0.4, 1.0, drawnRate);
        vec3 fall = normalize(-up * fallRain + windWorld);
        vec3 side = cross(fall, toCam);
        float sideLen = length(side);
        side = sideLen > 1e-4 ? side / sideLen : normalize(cross(fall, vec3(0.31, 0.83, 0.47)));
        float width = max(RAIN_WIDTH * mix(1.0, 1.4, heavy), pixel * 0.75);
        float len = mix(0.5, 0.85, heavy);
        pos = rel + fall * (corner.y * len * 0.5) + side * (corner.x * width);
        alpha = mix(0.35, 0.45, heavy) * RAIN_WIDTH / width;
        color = light * 0.75;
    }
    emit(pos, corner, color, alpha * fade, snow ? 1.0 : 0.0);
}
