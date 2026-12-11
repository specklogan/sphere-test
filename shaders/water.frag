#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"
#include "atmosphere.glsl"
#include "clouds.glsl"
#include "shadows.glsl"

layout(location = 0) in vec3 inRelPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in float inDepth;
layout(location = 3) in float inSurface;
layout(location = 4) in float inSky;
layout(location = 5) in float inBlockLight;

const vec3 LAVA_LIGHT = vec3(1.0, 0.48, 0.16) * 1.6;  // as in mesh.frag
const float CAVE_AMBIENT = 0.02;

layout(location = 0) out vec4 outColor;  // premultiplied alpha

float fresnel(float cosTheta) {
    const float F0 = 0.02;
    return F0 + (1.0 - F0) * pow(1.0 - clamp(cosTheta, 0.0, 1.0), 5.0);
}

void main() {
    // Sliver triangles out at the horizon can interpolate to non-finite values on some GPUs: drop those fragments,
    // or one NaN pixel smears across the bloom.
    if (any(isnan(inRelPos)) || any(isnan(inNormal)) || any(isinf(inRelPos))) discard;
    vec3 rel = inRelPos;
    float dist = length(rel);
    vec3 V = rel / max(dist, 1e-4);  // camera -> surface
    vec3 up = normalize(rel + frame.cameraPos.xyz);
    vec3 L = frame.sunDir.xyz;
    float h = length(rel + frame.cameraPos.xyz) - groundRadius();
    float sunMu = dot(up, L);
    vec3 sunT = sunTransmittance(h, sunMu);
    bool moonKey = keyLightIsMoon();
    float visibility = 0.0;
    if (sunMu > 0.0 && max(sunT.r, max(sunT.g, sunT.b)) > 0.0)
        visibility = (moonKey ? 1.0 : sunShadow(rel, up, sunMu)) * cloudShadow(rel + frame.cameraPos.xyz, L);
    // Moonlight (zero by day), shadowed like the sun when it owns the shadow maps.
    vec3 Lm = frame.moonDir.xyz;
    float moonMu = dot(up, Lm);
    vec3 moon = vec3(0.0);
    if (dot(frame.moonIllum.rgb, vec3(1.0)) > 0.0 && moonMu > 0.0) {
        vec3 moonT = sunTransmittance(h, moonMu);
        float moonVis = (moonKey ? sunShadow(rel, up, moonMu) : 1.0) * cloudShadow(rel + frame.cameraPos.xyz, Lm);
        moon = frame.moonIllum.rgb / PI * moonT * moonVis;
    }
    float t = frame.waterParams.x;

    vec2 uv = waterUV(rel);
    float shallow = smoothstep(0.25, 3.0, inDepth) * inSurface;  // as in water.vert

    // Large, slowly drifting fields that vary the sea from place to place: how far the wave fronts bend,
    // how rough the surface is and where whitecaps gather. They break up the regular interference of the
    // fixed wave set, which otherwise repeats across a wide view.
    vec2 drift = vec2(t * 0.11, t * 0.07);
    // (Each term is only evaluated where it has any weight: these noise lookups dominate the pass.)
    float bendAmount = smoothstep(30.0, 140.0, dist) * 2.5;
    vec2 bend = vec2(0.0);
    if (bendAmount > 0.0)
        bend = (vec2(fbm2(uv + drift, 1.0 / 64.0), fbm2(uv - drift + 91.0, 1.0 / 64.0)) - 0.5) * 2.0 * bendAmount;
    float roughness = mix(0.55, 1.35, fbm2(uv * 1.0 - drift * 1.7 + 37.0, 1.0 / 128.0));

    // Analytic waves at pixel resolution: a wave needs ~4 pixels (1.6e-3 rad per pixel at 70 deg / 900 px).
    float minWavelength = max(dist * 0.0065, 0.25);
    WaveSample w = sampleWaves(rel, up, minWavelength, bend);
    float detail = mix(1.0, roughness, smoothstep(20.0, 80.0, dist));
    float rippleWeight = 1.0 - smoothstep(40.0, 120.0, dist);
    vec3 ripples = rippleWeight > 0.0 ? rippleSlope(rel, up, minWavelength) * roughness * rippleWeight : vec3(0.0);
    vec3 slope = (w.slope * detail + ripples) * mix(0.25, 1.0, shallow);

    vec3 N = mix(normalize(inNormal), normalize(up - slope), inSurface);
    // Which side the camera sees is decided by where the camera is, never by the wave normal: at grazing
    // angles the normal can tilt away from the viewer, which used to flip pixels to the dark underside.
    bool fromBelow = inSurface > 0.5 ? frame.waterParams.y > 0.5 : dot(V, inNormal) > 0.0;
    vec3 Nv = fromBelow ? -N : N;  // normal on the camera's side
    float facing = dot(-V, Nv);
    if (facing < 0.03) Nv = normalize(Nv + V * (facing - 0.03));  // tilt back towards the viewer
    N = fromBelow ? -Nv : Nv;
    float amplitude = max(frame.waterParams.w, 1e-3);
    // Sky light (flood-filled, see mesh.frag): water in caves sees little or none of the sky; lava lights it.
    float skyVis = inSky / (4.0 - 3.0 * inSky);
    float sunGuard = smoothstep(0.0, 0.2, inSky);
    float blockVis = inBlockLight / (4.0 - 3.0 * inBlockLight);
    vec3 skyLight = overcastAmbient(skyIrradiance(h, sunMu) + moonSkyIrradiance(h, moonMu),
                                    textureLod(weatherCube, frame.cameraPos.xyz + rel, 0.0));
    vec3 ambient = (skyLight + frame.lightningAmbient.rgb) * skyVis +
                   (LAVA_LIGHT * blockVis + CAVE_AMBIENT * daylight()) / frame.misc.x + torchLight(rel, up) * 0.5;
    vec3 sun = frame.sunIllum.rgb / PI * sunT * visibility * sunGuard;
    moon *= sunGuard;

    if (fromBelow) {
        // Snell's window: inside it the sky shows through; outside, the surface mirrors the dark depths.
        vec3 Nb = -N;
        vec3 T = refract(V, Nb, WATER_IOR);
        vec3 deep = WATER_DEEP * (ambient * 2.0 + (sun + moon) * 0.6);
        if (dot(T, T) == 0.0) {
            outColor = vec4(deep, 1.0);
            return;
        }
        float window = 1.0 - fresnel(dot(-V, Nb));
        vec3 sky = (skyRadiance(T) * skyVis + sun * pow(max(dot(T, L), 0.0), 300.0) * 6.0 +
                    moon * pow(max(dot(T, Lm), 0.0), 300.0) * 6.0);
        float a = mix(1.0, 0.35, window);
        vec3 color = mix(deep, sky, window);
        outColor = vec4(color * a, a);
        return;
    }

    vec3 R = reflect(V, N);
    float F = fresnel(dot(-V, N));

    // Body colour: shallow water is clear and green, deep water dark blue and opaque.
    float depth = inDepth;
    float absorb = 1.0 - exp(-depth * 0.28);
    vec3 body = mix(WATER_SHALLOW, WATER_DEEP, absorb) *
                (ambient * 1.5 + sun * max(dot(up, L), 0.0) * 0.9 + moon * max(moonMu, 0.0) * 0.9);

    // Light scattering through the backs of crests when looking towards the sun.
    float crestHeight = clamp(w.height / amplitude * 0.5 + 0.5, 0.0, 1.0);
    float scatter = pow(max(dot(V, L), 0.0), 3.0) * crestHeight * crestHeight;
    body += WATER_SCATTER * sun * scatter * 0.8;

    float alpha = mix(0.3, 0.985, absorb);

    // Reflections: sky, a tight sun highlight plus wider glitter that roughens with distance.
    vec3 Rs = R;
    float rUp = dot(Rs, up);
    if (rUp < 0.02) Rs = normalize(Rs + up * (0.02 - rUp));  // waves can reflect below the horizon: use the horizon sky
    vec3 sky = skyRadiance(Rs) * skyVis + LAVA_LIGHT * blockVis / frame.misc.x * 0.3;
    vec3 H = normalize(L - V);
    float glitterPower = mix(900.0, 120.0, smoothstep(50.0, 1500.0, dist));
    float spec = pow(max(dot(N, H), 0.0), glitterPower) * 12.0 + pow(max(dot(N, H), 0.0), 60.0) * 0.12;
    vec3 reflection = sky + sun * spec * step(0.0, dot(R, up));
    if (dot(moon, vec3(1.0)) > 0.0) {  // the moon's path of glitter across the sea
        vec3 Hm = normalize(Lm - V);
        float specM = pow(max(dot(N, Hm), 0.0), glitterPower) * 12.0 + pow(max(dot(N, Hm), 0.0), 60.0) * 0.12;
        reflection += moon * specM * step(0.0, dot(R, up));
    }

    // Foam: white crests where the Gerstner waves pinch, and bands rolling onto the shore.
    float crest = smoothstep(0.30, 0.62, w.pinch) * smoothstep(0.1, 0.5, w.height / amplitude) * shallow;
    float shore = 1.0 - smoothstep(0.0, 1.8, depth);
    float foam = 0.0;
    if ((crest > 0.0 || shore > 0.0) && inSurface > 0.0) {  // most of the sea has neither
        float breakup = valueNoise(uv + vec2(t * 0.35, t * 0.2), 1.0) * 0.6 + valueNoise(uv - vec2(t * 0.3, 0.0), 2.0) * 0.4;
        float crestFoam = 0.0;
        if (crest > 0.0) {
            float whitecaps = smoothstep(0.38, 0.72, fbm2(uv + drift * 2.3 + 211.0, 1.0 / 64.0));
            crest *= mix(0.1, 1.0, whitecaps);
            crestFoam = smoothstep(0.35, 0.65, breakup + crest * 0.45) * crest;
        }
        float bands = smoothstep(0.45, 0.85, 0.5 + 0.5 * sin(depth * 5.0 - t * 1.6 + breakup * 4.0));
        float shoreFoam = shore * max(bands * smoothstep(0.3, 0.6, breakup), 1.0 - smoothstep(0.05, 0.35, depth));
        foam = clamp(max(crestFoam, shoreFoam) * inSurface, 0.0, 1.0);
    }
    vec3 foamColor = vec3(0.9, 0.95, 0.97) * (ambient * 2.0 + sun * max(dot(up, L), 0.0) * 0.9 +
                                              moon * max(moonMu, 0.0) * 0.9);

    // Premultiplied: transmitted body, then reflection on top (the reflection is not see-through).
    vec3 color = body * alpha * (1.0 - F) + reflection * F;
    float a = alpha * (1.0 - F) + F;
    color = mix(color, foamColor, foam);
    a = mix(a, 1.0, foam);

    // Aerial perspective, as for the terrain (premultiplied: the in-scatter scales with coverage).
    if (frame.waterParams.y < 0.5) {
        vec3 inscatter, transmit;
        aerialPerspective(gl_FragCoord.xy * frame.viewport.zw, dist, inscatter, transmit);
        color = color * transmit + inscatter * a;
    }
    outColor = vec4(color, a);
}
