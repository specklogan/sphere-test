#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"
#include "atmosphere.glsl"
#include "clouds.glsl"

// Sea spray: camera-facing puffs generated from the instance index alone (no vertex buffer), like precip.vert.
// Each instance lives through short cycles, somewhere new each cycle, and shows only where the sea makes spray:
//   whitecap spray  where a wave crest is breaking (the same Gerstner waves the water draws), thrown up and blown
//                   downwind;
//   shore spray     where the swell surges onto a beach or a rock at sea level (the top-down occlusion map gives the
//                   ground's height: land at sea level next to deep water);
//   spindrift       in a gale, long streaks of spray torn off the surface and driven along the wind.
// Counts (sprayParams) come from App: zero in calm weather, far above the sea and underwater.
layout(location = 0) out vec2 outUv;      // -1..1 across the quad
layout(location = 1) out vec4 outColor;   // premultiplied light, alpha
layout(location = 2) out float outViewZ;  // view depth (soft fade against the scene)
layout(location = 3) out float outKind;   // 0 = whitecap or shore puff, 1 = spindrift streak

const int WHITECAP_COUNT = 1500;  // Renderer::kSprayWhitecap
const int SHORE_COUNT = 800;      // Renderer::kSprayShore
const int DRIFT_COUNT = 400;      // Renderer::kSprayDrift
const float WHITECAP_RANGE = 80.0;
const float SHORE_RANGE = 70.0;   // inside the occlusion map (80 blocks each way)
const float DRIFT_RANGE = 90.0;

vec4 hash41(uint n) {
    uvec4 v = uvec4(n) * uvec4(1597334677u, 3812015801u, 2798796415u, 1979697957u);
    v = (v.x ^ v.y ^ v.z ^ v.w) * uvec4(1597334677u, 3812015801u, 2798796415u, 1979697957u);
    return vec4(v >> 8u) / 16777216.0;
}

void hide() {
    gl_Position = vec4(0.0, 0.0, -2.0, 1.0);
    outUv = vec2(0.0);
    outColor = vec4(0.0);
    outViewZ = 0.0;
    outKind = 0.0;
}

void emit(vec3 pos, vec2 corner, vec3 color, float alpha, float kind) {
    // Drawn after TAA: without the frame's sub-pixel jitter.
    vec4 clipPos = frame.viewProj * vec4(pos, 1.0);
    clipPos.xy -= frame.taa.xy * clipPos.w;
    gl_Position = clipPos;
    outUv = corner;
    outColor = vec4(color * alpha, alpha);
    outViewZ = clipPos.w;
    outKind = kind;
}

// Camera-relative point on the rest sea surface below lattice offset (x, y) from the camera.
vec3 seaPoint(vec3 tu, vec3 tv, vec2 xy) {
    vec3 dir = normalize(frame.cameraPos.xyz + tu * xy.x + tv * xy.y);
    return dir * frame.waterExtra.x - frame.cameraPos.xyz;
}

// The Gerstner waves (long ones only) at rel, `ago` seconds in the past: x = height, y = pinch (1 - Jacobian).
vec2 wavesAgo(vec3 rel, vec3 up, float ago) {
    vec2 r = vec2(0.0);
    for (int i = 0; i < WAVE_COUNT; ++i) {
        vec4 a = frame.waves[2 * i];
        vec4 b = frame.waves[2 * i + 1];
        float k = a.w;
        if (b.x <= 0.0 || TAU / k < 3.0) continue;
        float omega = sqrt(9.8 * k) * 0.85;  // water::angularSpeed
        float theta = k * dot(a.xyz, rel) + b.z + omega * ago;
        float sn = sin(theta);
        r += vec2(b.x, b.w) * sn;
    }
    return r;
}

// Light on spray: sky and sun as on rain, plus sunlight scattered forward through the droplets (bright towards the
// sun, the way spray glows against a low sun).
vec3 sprayLight(vec3 up, vec3 rel) {
    vec4 w = textureLod(weatherCube, frame.cameraPos.xyz + rel, 0.0);
    float hAlt = max(frame.atmoRadii.z, 0.0);
    float sunMu = dot(up, frame.sunDir.xyz);
    vec3 sky = overcastAmbient(skyIrradiance(hAlt, sunMu) + moonSkyIrradiance(hAlt, dot(up, frame.moonDir.xyz)), w);
    bool moonKey = keyLightIsMoon();
    vec3 L = moonKey ? frame.moonDir.xyz : frame.sunDir.xyz;
    vec3 keyIllum = moonKey ? frame.moonIllum.rgb : frame.sunIllum.rgb;
    vec3 key = keyIllum / PI * sunTransmittance(hAlt, dot(up, L)) * cloudShadow(frame.cameraPos.xyz + rel, L);
    float forward = pow(max(dot(normalize(rel), L), 0.0), 6.0);
    // White water: lit like the foam on the surface (water.frag), brighter than the sea behind it.
    return sky * 2.4 + key * (0.9 + 3.0 * forward) + frame.lightningAmbient.rgb * 1.5;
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
    vec3 tu = frame.waterBasisU.xyz / dot(frame.waterBasisU.xyz, frame.waterBasisU.xyz);
    vec3 tv = frame.waterBasisV.xyz / dot(frame.waterBasisV.xyz, frame.waterBasisV.xyz);
    tu -= up * dot(tu, up);
    tv -= up * dot(tv, up);
    vec3 windDir = normalize(tu * frame.waterWind.x + tv * frame.waterWind.y + vec3(1e-6));
    float windSpeed = length(frame.precipWind.zw);
    float storm = frame.waterWind.z;
    float t = frame.skyParams.x;

    int whitecaps = int(frame.sprayParams.x), shores = int(frame.sprayParams.y), drifts = int(frame.sprayParams.z);
    int kind;
    int index;
    if (instance < WHITECAP_COUNT) {
        kind = 0, index = instance;
        if (index >= whitecaps) { hide(); return; }
    } else if (instance < WHITECAP_COUNT + SHORE_COUNT) {
        kind = 1, index = instance - WHITECAP_COUNT;
        if (index >= shores || frame.precipBox.w < 0.5) { hide(); return; }
    } else {
        kind = 2, index = instance - WHITECAP_COUNT - SHORE_COUNT;
        if (index >= drifts) { hide(); return; }
    }

    vec4 h = hash41(uint(instance) * 2246822519u + 3266489917u);
    float period = kind == 2 ? 2.2 + 1.2 * h.x : kind == 1 ? 1.8 + 1.0 * h.x : 1.3 + 0.9 * h.x;
    float cyc = t / period + h.y;
    float age = fract(cyc);             // 0..1 through this cycle
    float ageS = age * period;          // seconds since it was thrown
    vec4 hk = hash41(uint(instance) * 668265263u + uint(floor(cyc)) * 374761393u);

    vec3 rel;                // where the spray was thrown from (camera-relative)
    float strength = 0.0;    // how much spray: 0 = none
    float size = 1.0;
    vec3 velocity;           // blocks per second at the start
    if (kind == 0) {
        vec2 xy = (hk.xy - 0.5) * 2.0 * WHITECAP_RANGE;
        rel = seaPoint(tu, tv, xy);
        // A crest breaking there when the spray was thrown.
        vec2 wv = wavesAgo(rel, up, ageS);
        float amp = max(frame.waterParams.w, 1e-3);
        float threshold = mix(0.5, 0.26, smoothstep(0.2, 0.9, storm));
        strength = smoothstep(threshold, threshold + 0.18, wv.y) * smoothstep(0.0, 0.4, wv.x / amp);
        rel += up * wv.x;
        size = mix(0.3, 0.9, hk.z) * mix(0.7, 1.3, storm);
        velocity = up * mix(1.5, 4.0, hk.w) * mix(0.7, 1.2, storm) + windDir * windSpeed * 0.35;
    } else if (kind == 1) {
        vec2 xy = (hk.xy - 0.5) * 2.0 * SHORE_RANGE;
        rel = seaPoint(tu, tv, xy);
        // The ground there (top-down depth, linear along up), and the sea a little way off.
        vec4 c0 = frame.precipVP * vec4(rel, 1.0);
        vec4 c1 = frame.precipVP * vec4(rel + up, 1.0);
        float perBlock = c1.z - c0.z;
        vec2 uv = c0.xy * 0.5 + 0.5;
        float ground = (textureLod(precipOcclusion, uv, 0.0).r - c0.z) / perBlock;  // blocks above the sea
        if (ground < -0.3 || ground > 2.0) { hide(); return; }
        // Deep water within 2 blocks: the side it lies on is where the waves come from.
        vec3 seaward = vec3(0.0);
        for (int n = 0; n < 4; ++n) {
            vec2 o = vec2(n == 0 ? 2.0 : n == 1 ? -2.0 : 0.0, n == 2 ? 2.0 : n == 3 ? -2.0 : 0.0);
            vec3 q = rel + tu * o.x + tv * o.y;
            vec4 cq = frame.precipVP * vec4(q, 1.0);
            float gq = (textureLod(precipOcclusion, cq.xy * 0.5 + 0.5, 0.0).r - cq.z) / perBlock;
            if (gq < -1.5) seaward += tu * o.x + tv * o.y;
        }
        if (dot(seaward, seaward) < 0.5) { hide(); return; }
        seaward = normalize(seaward);
        // Bursts when the longest swell surges in.
        float swell = sin(frame.waves[0].w * dot(frame.waves[0].xyz, rel) + frame.waves[1].z + sqrt(9.8 * frame.waves[0].w) * 0.85 * ageS);
        strength = smoothstep(0.55, 0.95, swell) * mix(0.45, 1.0, storm);
        rel += up * max(ground, 0.0) + seaward * 0.4;
        size = mix(0.4, 1.2, hk.z) * mix(0.8, 1.4, storm);
        velocity = up * mix(2.0, 5.0, hk.w) * mix(0.8, 1.3, storm) - seaward * 1.2 + windDir * windSpeed * 0.3;
    } else {
        vec2 xy = (hk.xy - 0.5) * 2.0 * DRIFT_RANGE;
        rel = seaPoint(tu, tv, xy);
        strength = smoothstep(0.5, 0.85, storm) * step(hk.z, 0.4 + 0.6 * storm);
        rel += up * mix(0.3, 1.8, hk.w);
        size = mix(1.5, 4.0, hk.z);
        velocity = windDir * max(windSpeed, 8.0) * 0.8 + up * 0.15;
    }
    if (strength <= 0.01) { hide(); return; }

    // Ballistic flight, slowed by the air, then drifting with the wind.
    float drag = 1.6;
    float fly = (1.0 - exp(-drag * ageS)) / drag;
    vec3 windVel = windDir * windSpeed * 0.6;
    vec3 pos = rel + velocity * fly + windVel * (ageS - fly) - up * (kind == 2 ? 0.0 : 4.9 * ageS * ageS * 0.35);
    float dist = length(pos);
    float range = kind == 0 ? WHITECAP_RANGE : kind == 1 ? SHORE_RANGE : DRIFT_RANGE;
    float fade = (1.0 - smoothstep(range * 0.7, range, length(rel))) * smoothstep(0.5, 2.0, dist);
    float grow = kind == 2 ? 1.0 : mix(0.35, 1.0, sqrt(age));
    float s = size * grow;
    vec3 light = sprayLight(up, pos);
    vec3 toCam = -pos / max(dist, 1e-3);

    if (kind == 2) {
        // A streak along the wind.
        vec3 side = cross(windDir, toCam);
        float sideLen = length(side);
        side = sideLen > 1e-4 ? side / sideLen : normalize(cross(up, toCam) + vec3(1e-5));
        vec3 p = pos + windDir * corner.y * s * 1.8 + side * corner.x * s * 0.25;
        float alpha = 0.10 * strength * fade * sin(age * PI);
        emit(p, corner, light, alpha, 1.0);
    } else {
        vec3 right = normalize(cross(up, toCam) + vec3(1e-5));
        vec3 upv = cross(toCam, right);
        vec3 p = pos + right * corner.x * s + upv * corner.y * s;
        float alpha = 0.3 * strength * fade * (1.0 - age) * (1.0 - age) * smoothstep(0.0, 0.08, age);
        emit(p, corner, light, alpha, 0.0);
    }
}
